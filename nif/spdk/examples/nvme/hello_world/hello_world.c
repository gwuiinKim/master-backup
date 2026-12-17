/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (C) 2016 Intel Corporation.
 * All rights reserved.
 */

#include "spdk/stdinc.h"
#include "spdk/nvme.h"
#include "spdk/vmd.h"
#include "spdk/env.h"
#include "spdk/log.h"
#include "spdk/string.h"

#define NUM_REQUESTS 32
#define BUFFER_SIZE  4096

/* 전역 완료 카운터 */
static int g_completed_count = 0;

/* 데이터 구조체 정의 */
struct ctrlr_entry {
    struct spdk_nvme_ctrlr      *ctrlr;
    TAILQ_ENTRY(ctrlr_entry)    link;
    char                name[1024];
};

struct ns_entry {
    struct spdk_nvme_ctrlr  *ctrlr;
    struct spdk_nvme_ns *ns;
    TAILQ_ENTRY(ns_entry)   link;
    struct spdk_nvme_qpair  *qpair;
};

/* 비동기 요청 컨텍스트: 각 I/O가 자신의 ID를 기억하기 위함 */
struct async_req_ctx {
    int id;                 // 요청 인덱스 (0~31)
    char *buf;              // DMA 버퍼
    struct ns_entry *ns_entry;
};

static TAILQ_HEAD(, ctrlr_entry) g_controllers = TAILQ_HEAD_INITIALIZER(g_controllers);
static TAILQ_HEAD(, ns_entry) g_namespaces = TAILQ_HEAD_INITIALIZER(g_namespaces);
static struct spdk_nvme_transport_id g_trid = {};
static bool g_vmd = false;

static void
register_ns(struct spdk_nvme_ctrlr *ctrlr, struct spdk_nvme_ns *ns)
{
    struct ns_entry *entry;

    if (!spdk_nvme_ns_is_active(ns)) {
        return;
    }

    entry = malloc(sizeof(struct ns_entry));
    if (entry == NULL) {
        perror("ns_entry malloc");
        exit(1);
    }

    entry->ctrlr = ctrlr;
    entry->ns = ns;
    TAILQ_INSERT_TAIL(&g_namespaces, entry, link);

    printf("  Namespace ID: %d size: %juGB\n", spdk_nvme_ns_get_id(ns),
           spdk_nvme_ns_get_size(ns) / 1000000000);
}

/* * [콜백 함수] I/O가 완료되면 SPDK가 이 함수를 호출합니다.
 */
static void
read_complete_callback(void *arg, const struct spdk_nvme_cpl *completion)
{
    struct async_req_ctx *req = (struct async_req_ctx *)arg;

    /* 에러 체크 */
    if (spdk_nvme_cpl_is_error(completion)) {
        fprintf(stderr, "I/O error status: %s on Request ID: %d\n", 
                spdk_nvme_cpl_get_status_string(&completion->status), req->id);
    }

    /* 완료 카운트 증가 */
    g_completed_count++;

    /* 결과 출력: 요청 ID와 현재 완료된 총 개수 */
    /* 비동기이므로 ID 순서가 뒤섞여 나올 수 있습니다. */
    printf("[Callback] Request ID: %2d Completed. (Total Finished: %2d/%d)\n", 
            req->id, g_completed_count, NUM_REQUESTS);

    /* 할당했던 메모리 해제 */
    spdk_free(req->buf); // DMA 버퍼 해제
    free(req);           // 구조체 해제
}

/*
 * [메인 로직] 32개 비동기 요청 수행
 */
static void
run_async_benchmark(void)
{
    struct ns_entry *ns_entry;
    int i, rc;

    TAILQ_FOREACH(ns_entry, &g_namespaces, link) {
        printf("\n====================================================\n");
        printf("Running Async I/O Test on Namespace ID: %d\n", spdk_nvme_ns_get_id(ns_entry->ns));

        /* 1. Queue Pair 할당 (스레드당 1개) */
        ns_entry->qpair = spdk_nvme_ctrlr_alloc_io_qpair(ns_entry->ctrlr, NULL, 0);
        if (ns_entry->qpair == NULL) {
            printf("ERROR: spdk_nvme_ctrlr_alloc_io_qpair() failed\n");
            return;
        }

        g_completed_count = 0;
        printf("Submitting %d requests asynchronously...\n", NUM_REQUESTS);

        /* * 2. Submission Loop (제출 루프)
         * - 32번 반복하며 I/O를 큐에 밀어 넣습니다.
         * - 이 함수들은 Blocking되지 않고 즉시 리턴됩니다.
         */
        for (i = 0; i < NUM_REQUESTS; i++) {
            // 컨텍스트 생성 (각 요청 식별용)
            struct async_req_ctx *req = malloc(sizeof(struct async_req_ctx));
            req->id = i;
            req->ns_entry = ns_entry;

            // DMA 버퍼 할당 (SPDK는 반드시 spdk_dma_zmalloc 사용)
            req->buf = spdk_dma_zmalloc(BUFFER_SIZE, BUFFER_SIZE, NULL);
            if (!req->buf) {
                printf("DMA buffer allocation failed at index %d\n", i);
                free(req);
                break; 
            }

            // 읽기 요청 제출 (LBA를 i로 주어 서로 다른 위치를 읽음)
            rc = spdk_nvme_ns_cmd_read(
                    ns_entry->ns,
                    ns_entry->qpair,
                    req->buf,
                    i,              /* LBA (0, 1, 2 ...) */
                    1,              /* LBA Count (1 block) */
                    read_complete_callback, /* 완료 시 호출될 함수 */
                    req,            /* 콜백에 넘길 인자 */
                    0);

            if (rc != 0) {
                fprintf(stderr, "Submission failed at index %d (rc=%d)\n", i, rc);
                spdk_free(req->buf);
                free(req);
                exit(1);
            }
        }

        printf("All requests submitted. Waiting for completions...\n");

        /* * 3. Polling Loop (완료 확인 루프)
         * - 모든 요청이 콜백을 타고 돌아올 때까지 계속 큐를 확인합니다.
         */
        while (g_completed_count < NUM_REQUESTS) {
            spdk_nvme_qpair_process_completions(ns_entry->qpair, 0);
        }

        printf("All %d I/Os completed successfully.\n", NUM_REQUESTS);

        /* Queue Pair 해제 */
        spdk_nvme_ctrlr_free_io_qpair(ns_entry->qpair);
    }
}

/* 아래는 SPDK 초기화 및 장치 연결을 위한 필수 보일러플레이트 코드입니다. */

static bool
probe_cb(void *cb_ctx, const struct spdk_nvme_transport_id *trid,
     struct spdk_nvme_ctrlr_opts *opts)
{
    printf("Attaching to %s\n", trid->traddr);
    return true;
}

static void
attach_cb(void *cb_ctx, const struct spdk_nvme_transport_id *trid,
      struct spdk_nvme_ctrlr *ctrlr, const struct spdk_nvme_ctrlr_opts *opts)
{
    int nsid;
    struct ctrlr_entry *entry;
    struct spdk_nvme_ns *ns;
    const struct spdk_nvme_ctrlr_data *cdata;

    entry = malloc(sizeof(struct ctrlr_entry));
    if (entry == NULL) {
        perror("ctrlr_entry malloc");
        exit(1);
    }

    printf("Attached to %s\n", trid->traddr);

    cdata = spdk_nvme_ctrlr_get_data(ctrlr);
    snprintf(entry->name, sizeof(entry->name), "%-20.20s (%-20.20s)", cdata->mn, cdata->sn);
    entry->ctrlr = ctrlr;
    TAILQ_INSERT_TAIL(&g_controllers, entry, link);

    for (nsid = spdk_nvme_ctrlr_get_first_active_ns(ctrlr); nsid != 0;
         nsid = spdk_nvme_ctrlr_get_next_active_ns(ctrlr, nsid)) {
        ns = spdk_nvme_ctrlr_get_ns(ctrlr, nsid);
        if (ns == NULL) continue;
        register_ns(ctrlr, ns);
    }
}

static void
cleanup(void)
{
    struct ns_entry *ns_entry, *tmp_ns_entry;
    struct ctrlr_entry *ctrlr_entry, *tmp_ctrlr_entry;
    struct spdk_nvme_detach_ctx *detach_ctx = NULL;

    TAILQ_FOREACH_SAFE(ns_entry, &g_namespaces, link, tmp_ns_entry) {
        TAILQ_REMOVE(&g_namespaces, ns_entry, link);
        free(ns_entry);
    }

    TAILQ_FOREACH_SAFE(ctrlr_entry, &g_controllers, link, tmp_ctrlr_entry) {
        TAILQ_REMOVE(&g_controllers, ctrlr_entry, link);
        spdk_nvme_detach_async(ctrlr_entry->ctrlr, &detach_ctx);
        free(ctrlr_entry);
    }

    if (detach_ctx) {
        spdk_nvme_detach_poll(detach_ctx);
    }
}

static void
usage(const char *program_name)
{
    printf("%s [options]", program_name);
    printf("\t\n");
    printf("options:\n");
    printf("\t[-d DPDK huge memory size in MB]\n");
    printf("\t[-g use single file descriptor for DPDK memory segments]\n");
    printf("\t[-i shared memory group ID]\n");
    printf("\t[-r transport ID]\n");
    printf("\t[-V enumerate VMD]\n");
}

static int
parse_args(int argc, char **argv, struct spdk_env_opts *env_opts)
{
    int op;

    spdk_nvme_trid_populate_transport(&g_trid, SPDK_NVME_TRANSPORT_PCIE);
    snprintf(g_trid.subnqn, sizeof(g_trid.subnqn), "%s", SPDK_NVMF_DISCOVERY_NQN);

    while ((op = getopt(argc, argv, "d:ghi:r:L:V")) != -1) {
        switch (op) {
        case 'V':
            g_vmd = true;
            break;
        case 'i':
            env_opts->shm_id = spdk_strtol(optarg, 10);
            break;
        case 'g':
            env_opts->hugepage_single_segments = true;
            break;
        case 'r':
            if (spdk_nvme_transport_id_parse(&g_trid, optarg) != 0) {
                fprintf(stderr, "Error parsing transport address\n");
                return 1;
            }
            break;
        case 'd':
            env_opts->mem_size = spdk_strtol(optarg, 10);
            break;
        case 'L':
            spdk_log_set_flag(optarg);
            break;
        case 'h':
            usage(argv[0]);
            exit(EXIT_SUCCESS);
        default:
            usage(argv[0]);
            return 1;
        }
    }
    return 0;
}

int
main(int argc, char **argv)
{
    int rc;
    struct spdk_env_opts opts;

    spdk_env_opts_init(&opts);
    rc = parse_args(argc, argv, &opts);
    if (rc != 0) return rc;

    opts.name = "hello_async";
    if (spdk_env_init(&opts) < 0) {
        fprintf(stderr, "Unable to initialize SPDK env\n");
        return 1;
    }

    if (g_vmd && spdk_vmd_init()) {
        fprintf(stderr, "Failed to initialize VMD.\n");
    }

    printf("Initializing NVMe Controllers...\n");
    rc = spdk_nvme_probe(&g_trid, NULL, probe_cb, attach_cb, NULL);
    if (rc != 0) {
        fprintf(stderr, "spdk_nvme_probe() failed\n");
        goto exit;
    }

    if (TAILQ_EMPTY(&g_controllers)) {
        fprintf(stderr, "no NVMe controllers found\n");
        goto exit;
    }

    printf("Initialization complete.\n");

    /* 비동기 벤치마크 실행 */
    run_async_benchmark();

exit:
    cleanup();
    if (g_vmd) spdk_vmd_fini();
    spdk_env_fini();
    return rc;
}