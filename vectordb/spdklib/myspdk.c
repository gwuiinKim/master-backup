#include "myspdk.h"
#include "spdk/stdinc.h"
#include "spdk/nvme.h"
#include "spdk/vmd.h"
#include "spdk/env.h"
#include "spdk/string.h"
#include "spdk/log.h"
#include <pthread.h>
#include <rte_mempool.h>
#include <rte_errno.h>


struct ctrlr_entry {
	struct spdk_nvme_ctrlr		*ctrlr;
	TAILQ_ENTRY(ctrlr_entry)	link;
	char				name[1024];
};

struct ns_entry {
	struct spdk_nvme_ctrlr	*ctrlr;
	struct spdk_nvme_ns	*ns;
	TAILQ_ENTRY(ns_entry)	link;
};

struct myspdk_data {
	struct ns_entry	*ns_entry;
	char		*buf;
	char 	    *buf2;
	// int		is_completed;
	int		 *outstanding_counter; // 완료된 요청 수를 추적하는 포인터
	struct spdk_nvme_cmd *cmd;
	struct spdk_nvme_qpair *qpair;
};


static TAILQ_HEAD(, ctrlr_entry) g_controllers = TAILQ_HEAD_INITIALIZER(g_controllers);
static TAILQ_HEAD(, ns_entry) g_namespaces = TAILQ_HEAD_INITIALIZER(g_namespaces);
static struct spdk_nvme_transport_id g_trid = {};

static bool g_vmd = false;
static pthread_mutex_t g_qpair_admin_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * listPageCount is measured in 4 KiB pages of the source SPTAG posting list.
 * Float posting lists are modelled as BFP16 in flash, so one 16 KiB physical
 * flash page holds eight source pages rather than four.  Round each list
 * independently: a non-empty cluster must still consume one flash page.
 */
static uint32_t
calculate_vector_flash_page_count(const struct ListInfo *list_info,
                                  uint8_t value_type)
{
    uint32_t source_pages_per_flash_page;

    if (list_info == NULL || list_info->listPageCount == 0) {
        return 0;
    }

    source_pages_per_flash_page = (value_type == 3) ? 8 : 4;
    return (list_info->listPageCount + source_pages_per_flash_page - 1) /
           source_pages_per_flash_page;
}

/*
 * Active 18-bit packed metadata layout:
 * SIFT1B/SpaceV1B use 10 tags/vector (180 bits, rounded to 23 B), while
 * Deep1B uses 20 tags/vector (360 bits, 45 B).  Keep this mapping aligned
 * with nvmevirt/conv_ftl.c, which receives aggregate metadata bytes in cdw13.
 */
static uint32_t
metadata_bytes_per_vector(uint8_t value_type, int vector_dimension)
{
	if (value_type == 3 && vector_dimension == 96)
		return 45; /* Deep1B: BFP16, 18-bit tag x 20 */

	return 23; /* SIFT1B/SpaceV1B: 18-bit tag x 10 */
}


/* ---------------------------------------
 * TLS thread context: “이 OS 스레드 전용 qpairs”
 * --------------------------------------- */
struct myspdk_thread_ctx {
	struct ns_entry *ns_entry;
    struct spdk_nvme_qpair *qpair;
};

#if defined(__GNUC__) || defined(__clang__)
static __thread struct myspdk_thread_ctx *g_tls_ctx = NULL;
#else
static _Thread_local struct myspdk_thread_ctx *g_tls_ctx = NULL;
#endif

struct spdk_mempool *g_spdk_buf_pool = NULL;
struct spdk_mempool *g_spdk_cmd_pool = NULL;
struct spdk_mempool *g_spdk_req_pool = NULL;


static void 
myspdk_init_mempool(void)
{
    // DMA read buffer pool (4KB physical contiguous pages)
    g_spdk_buf_pool = spdk_mempool_create(
            "mypool_buf",
            65536,
            4096,
            0,
            SPDK_ENV_NUMA_ID_ANY);

    if (g_spdk_buf_pool == NULL) {
        fprintf(stderr, "buf pool create failed: rte_errno=%d (%s)\n", rte_errno, rte_strerror(rte_errno));
        exit(1);
    }

    // NVMe cmd pool (small fixed-size objects)
    g_spdk_cmd_pool = spdk_mempool_create(
            "mypool_cmd",
            131072,
            sizeof(struct spdk_nvme_cmd),
            0,
            SPDK_ENV_NUMA_ID_ANY);

    if (g_spdk_cmd_pool == NULL) {
        fprintf(stderr, "cmd pool create failed: rte_errno=%d (%s)\n", rte_errno, rte_strerror(rte_errno));
        exit(1);
    }

    // Request wrapper pool (small fixed-size objects)
    g_spdk_req_pool = spdk_mempool_create(
            "mypool_req",
            131072,
            sizeof(struct myspdk_data),
            0,
            SPDK_ENV_NUMA_ID_ANY);

    if (g_spdk_req_pool == NULL) {
        fprintf(stderr, "req pool create failed: rte_errno=%d (%s)\n", rte_errno, rte_strerror(rte_errno));
        exit(1);
    }

    printf("Successfully created mempools: buf/cmd/req\n");
}


static struct myspdk_thread_ctx*
myspdk_thread_ctx_create(void)
{
	// 첫번째 네임스페이스 가져오기 (어차피 네임스페이스가 하나니까)
	struct ns_entry *ns_entry = TAILQ_FIRST(&g_namespaces);
	if (!ns_entry) {
		fprintf(stderr, "Error: no namespaces found\n");
		return NULL;
	}

	struct myspdk_thread_ctx *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) return NULL; 

	ctx->ns_entry = ns_entry;
	pthread_mutex_lock(&g_qpair_admin_lock);

	struct spdk_nvme_io_qpair_opts qopts;
	// ctx->qpair = spdk_nvme_ctrlr_alloc_io_qpair(ns_entry->ctrlr, NULL, 0);

	spdk_nvme_ctrlr_get_default_io_qpair_opts(ns_entry->ctrlr, &qopts, sizeof(qopts));
	qopts.io_queue_size = 1024;      // 원하는 depth
	qopts.io_queue_requests = 2048;  // 최소 io_queue_size 이상 권장
	ctx->qpair = spdk_nvme_ctrlr_alloc_io_qpair(ns_entry->ctrlr, &qopts, sizeof(qopts));

	pthread_mutex_unlock(&g_qpair_admin_lock);

	if (!ctx->qpair) {
		free(ctx);
		return NULL;
	}

	return ctx;
}

static void
myspdk_thread_ctx_destroy(struct myspdk_thread_ctx *ctx)
{
	if (!ctx) return;
	pthread_mutex_lock(&g_qpair_admin_lock);
	spdk_nvme_ctrlr_free_io_qpair(ctx->qpair);
	pthread_mutex_unlock(&g_qpair_admin_lock);
	free(ctx);
}

MYSPDK_API int
myspdk_thread_register(void)
{
	if (g_tls_ctx) return 0;
	g_tls_ctx = myspdk_thread_ctx_create();
	return g_tls_ctx ? 0 : -1;
}

MYSPDK_API void
myspdk_thread_unregister(void)
{
	if(!g_tls_ctx) return;
	myspdk_thread_ctx_destroy(g_tls_ctx);
	g_tls_ctx = NULL;
}

static inline struct myspdk_thread_ctx*
myspdk_tls_get_or_create(void)
{
	if (!g_tls_ctx) {
		if (myspdk_thread_register() != 0) return NULL;
	}
	return g_tls_ctx;
}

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



static void
custom_complete(void *arg, const struct spdk_nvme_cpl *completion)
{
    struct myspdk_data  *data = arg;

    if (spdk_nvme_cpl_is_error(completion)) {
        spdk_nvme_qpair_print_completion(data->qpair, (struct spdk_nvme_cpl *)completion);
        fprintf(stderr, "I/O error status: %s\n", spdk_nvme_cpl_get_status_string(&completion->status));
        fprintf(stderr, "Write I/O failed\n");
    }
    // [중요] 완료된 요청 수만큼 카운터 감소
    (*data->outstanding_counter)--;

	spdk_mempool_put(g_spdk_buf_pool, data->buf);
	spdk_mempool_put(g_spdk_buf_pool, data->buf2);
	spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
	spdk_mempool_put(g_spdk_req_pool, data);
}


static void
custom_complete_baseline(void *arg, const struct spdk_nvme_cpl *completion)
{
    struct myspdk_data  *data = arg;

    if (spdk_nvme_cpl_is_error(completion)) {
        spdk_nvme_qpair_print_completion(data->qpair, (struct spdk_nvme_cpl *)completion);
        fprintf(stderr, "I/O error status: %s\n", spdk_nvme_cpl_get_status_string(&completion->status));
        fprintf(stderr, "Write I/O failed\n");
    }

    // [중요] 완료된 요청 수만큼 카운터 감소
    (*data->outstanding_counter)--;

	spdk_mempool_put(g_spdk_buf_pool, data->buf);
	spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
	spdk_mempool_put(g_spdk_req_pool, data);
}

static int
submit_raw_with_retry(struct myspdk_thread_ctx *ctx,
                      struct spdk_nvme_cmd *cmd,
                      spdk_nvme_cmd_cb cb_fn,
                      void *cb_arg,
                      int *outstanding_io)
{
    for (;;) {
        int rc = spdk_nvme_ctrlr_cmd_io_raw(
                ctx->ns_entry->ctrlr,
                ctx->qpair,
                cmd,
                NULL, 0,
                cb_fn,
                cb_arg);
        if (rc == 0) {
            (*outstanding_io)++;
            return 0;
        }

        // qpair queue depth full: drain completions and retry
        if (rc == -ENOMEM || rc == -EAGAIN) {
            spdk_nvme_qpair_process_completions(ctx->qpair, 0);
            continue;
        }
        return rc;
    }
}


/*
	SPTAG의 DefinitionList.h에서 관리중

	VectorValueType::Int8      = 0
	VectorValueType::UInt8     = 1
	VectorValueType::Int16     = 2
	VectorValueType::Float     = 3
	VectorValueType::Undefined = 4
*/

// MYSPDK_API void 
// myspdk_run_ifp(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos)
// {

// 	// thread당 qpair는 최초 한번만 thread당 한번 생성 후 다 사용후 qpair 해제해줘야 함 
// 	// 사용자가 직접 thread register/unregister 함수 호출해줘야함.

// 	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
// 	if (!ctx || !ctx->qpair) {
// 		fprintf(stderr, "myspdk_run: thread ctx get failed\n");
// 		return;
// 	}

// 	int outstanding_io = 0;
// 	int i, rc;

// 	struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
// 	if (!data) {
// 		fprintf(stderr, "myspdk_run: get from mempool failed\n");
// 		return;
// 	}
// 	memset(data, 0, sizeof(*data));

// 	data->qpair = ctx->qpair;
// 	data->ns_entry = ctx->ns_entry;
// 	data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
// 	data->buf = spdk_mempool_get(g_spdk_buf_pool);
// 	data->buf2 = spdk_mempool_get(g_spdk_buf_pool);
	
// 	if (data->buf == NULL || data->buf2 == NULL) {
// 		fprintf(stderr, "No more buffers in mempool\n");
// 		exit(1);
// 	}

// 	uint64_t size = 0x1000;
// 	uint64_t size2 = 0x1000;
// 	uint64_t phys_addr = spdk_vtophys(data->buf, &size);
// 	uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

// 	if (size < 0x1000 || size2 < 0x1000) {
// 		fprintf(stderr, "Buffer not physically contiguous\n");
// 		exit(1);
// 	}

// 	struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
// 	if (!cmd) {
// 		fprintf(stderr, "myspdk_run: cmd malloc failed\n");
// 		spdk_mempool_put(g_spdk_buf_pool, data->buf);
// 		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
// 		spdk_mempool_put(g_spdk_req_pool, data);
// 		return;
// 	}	
// 	memset(cmd, 0, sizeof(*cmd));

// 	/* 
// 		읽어야 할 페이지 수 계산. 
// 		호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
// 		호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
// 	*/ 
// 	uint32_t total_flash_page_count = 0;
// 	uint32_t curr_page_count = 0;

// 	for (i = 0; i < num; i++) {
// 		curr_page_count = listInfos[i]->listPageCount;
// 		total_flash_page_count += (curr_page_count + 4 - 1) / 4;
// 	}

// 	cmd->opc = 0xF1;
// 	cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
// 	cmd->dptr.prp.prp1 = phys_addr;
// 	cmd->dptr.prp.prp2 = phys_addr2;
// 	cmd->cdw10 = valueTypeAsInt; // 벡터 값 타입
// 	cmd->cdw11 = vector_dimension; // 벡터 차원
// 	cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 flash 페이지 수 
// 	data->cmd = cmd;

// 	// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
// 	rc = submit_raw_with_retry(ctx, cmd, custom_complete, data, &outstanding_io);
// 	if (rc != 0) {
// 		fprintf(stderr, "myspdk_run cmd failed. rc=%d\n", rc);
// 		spdk_mempool_put(g_spdk_buf_pool, data->buf);
// 		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
// 		spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
// 		spdk_mempool_put(g_spdk_req_pool, data);
// 		exit(1);
// 	}

// 	while (outstanding_io > 0) {
// 		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
// 	}
// }



MYSPDK_API void 
myspdk_run_ifp(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity)
{

	// thread당 qpair는 최초 한번만 thread당 한번 생성 후 다 사용후 qpair 해제해줘야 함 
	// 사용자가 직접 thread register/unregister 함수 호출해줘야함.

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx || !ctx->qpair) {
		fprintf(stderr, "myspdk_run: thread ctx get failed\n");
		return;
	}

	int outstanding_io = 0;
	int i, rc;

	struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
	if (!data) {
		fprintf(stderr, "myspdk_run: get from mempool failed\n");
		return;
	}
	memset(data, 0, sizeof(*data));

	data->qpair = ctx->qpair;
	data->ns_entry = ctx->ns_entry;
	data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
	data->buf = spdk_mempool_get(g_spdk_buf_pool);
	data->buf2 = spdk_mempool_get(g_spdk_buf_pool);
	
	if (data->buf == NULL || data->buf2 == NULL) {
		fprintf(stderr, "No more buffers in mempool\n");
		exit(1);
	}

	uint64_t size = 0x1000;
	uint64_t size2 = 0x1000;
	uint64_t phys_addr = spdk_vtophys(data->buf, &size);
	uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

	if (size < 0x1000 || size2 < 0x1000) {
		fprintf(stderr, "Buffer not physically contiguous\n");
		exit(1);
	}

	struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
	if (!cmd) {
		fprintf(stderr, "myspdk_run: cmd malloc failed\n");
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_req_pool, data);
		return;
	}	
	memset(cmd, 0, sizeof(*cmd));

	/* 
		읽어야 할 페이지 수 계산. 
		호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
		호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
	*/ 
	uint32_t total_flash_page_count = 0;


	// 여기서 curr은 현재 cluster, total은 이번 query로 probe할 cluster 대상 숫자임 // 

	/* Filtered ANNS를 위한 수정 */
	// Previous 32-bit x 20-tag layout: 80 B/vector.
	uint32_t metadata_size_per_vector =
		metadata_bytes_per_vector(valueTypeAsInt, vector_dimension);
	uint64_t curr_metadata_size = 0;
	uint32_t curr_metadata_flash_page_count = 0;
	uint32_t total_metadata_size = 0;
	uint32_t total_metadata_flash_page_count = 0;
	/* Filtered ANNS를 위한 수정 */

	for (i = 0; i < num; i++) {
		total_flash_page_count +=
			calculate_vector_flash_page_count(listInfos[i], valueTypeAsInt);

		/* Filtered ANNS를 위한 수정   */
		curr_metadata_size = (uint64_t)listInfos[i]->listEleCount * metadata_size_per_vector;
		curr_metadata_flash_page_count = (curr_metadata_size + (16 * 1024) - 1) / (16 * 1024);
		total_metadata_size += curr_metadata_size;
		total_metadata_flash_page_count += curr_metadata_flash_page_count;
		/* Filtered ANNS를 위한 수정   */


	}

	cmd->opc = 0xF1;
	cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
	cmd->dptr.prp.prp1 = phys_addr;
	cmd->dptr.prp.prp2 = phys_addr2;
	cmd->cdw10 = valueTypeAsInt; // 벡터 값 타입
	cmd->cdw11 = vector_dimension; // 벡터 차원
	cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 flash 페이지 수 

	/* Filtered ANNS를 위한 수정   */
	// metadata로 인해 읽어야할 총 flash page 숫자랑, 채널을 통해 꺼내야 하는 총 metadata byte
	cmd->cdw13 = total_metadata_size;  
	cmd->cdw14 = total_metadata_flash_page_count;
	cmd->cdw15 = (uint32_t)(selectivity * 100.0 + 0.5); // 0.5% -> 50

	/* Filtered ANNS를 위한 수정   */



	data->cmd = cmd;

	// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
	rc = submit_raw_with_retry(ctx, cmd, custom_complete, data, &outstanding_io);
	if (rc != 0) {
		fprintf(stderr, "myspdk_run cmd failed. rc=%d\n", rc);
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
		spdk_mempool_put(g_spdk_req_pool, data);
		exit(1);
	}

	while (outstanding_io > 0) {
		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
	}
}



MYSPDK_API void 
myspdk_run_ifp_ideal(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity)
{

	// thread당 qpair는 최초 한번만 thread당 한번 생성 후 다 사용후 qpair 해제해줘야 함 
	// 사용자가 직접 thread register/unregister 함수 호출해줘야함.

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx || !ctx->qpair) {
		fprintf(stderr, "myspdk_run: thread ctx get failed\n");
		return;
	}

	int outstanding_io = 0;
	int i, rc;

	struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
	if (!data) {
		fprintf(stderr, "myspdk_run: get from mempool failed\n");
		return;
	}
	memset(data, 0, sizeof(*data));

	data->qpair = ctx->qpair;
	data->ns_entry = ctx->ns_entry;
	data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
	data->buf = spdk_mempool_get(g_spdk_buf_pool);
	data->buf2 = spdk_mempool_get(g_spdk_buf_pool);
	
	if (data->buf == NULL || data->buf2 == NULL) {
		fprintf(stderr, "No more buffers in mempool\n");
		exit(1);
	}

	uint64_t size = 0x1000;
	uint64_t size2 = 0x1000;
	uint64_t phys_addr = spdk_vtophys(data->buf, &size);
	uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

	if (size < 0x1000 || size2 < 0x1000) {
		fprintf(stderr, "Buffer not physically contiguous\n");
		exit(1);
	}

	struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
	if (!cmd) {
		fprintf(stderr, "myspdk_run: cmd malloc failed\n");
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_req_pool, data);
		return;
	}	
	memset(cmd, 0, sizeof(*cmd));

	/* 
		읽어야 할 페이지 수 계산. 
		호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
		호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
	*/ 
	uint32_t total_flash_page_count = 0;


	// 여기서 curr은 현재 cluster, total은 이번 query로 probe할 cluster 대상 숫자임 // 

	/* Filtered ANNS를 위한 수정 */
	// Previous 32-bit x 20-tag layout: 80 B/vector.
	uint32_t metadata_size_per_vector =
		metadata_bytes_per_vector(valueTypeAsInt, vector_dimension);
	uint64_t curr_metadata_size = 0;
	uint32_t curr_metadata_flash_page_count = 0;
	uint32_t total_metadata_size = 0;
	uint32_t total_metadata_flash_page_count = 0;
	/* Filtered ANNS를 위한 수정 */

	for (i = 0; i < num; i++) {
		total_flash_page_count +=
			calculate_vector_flash_page_count(listInfos[i], valueTypeAsInt);

		/* Filtered ANNS를 위한 수정   */
		curr_metadata_size = (uint64_t)listInfos[i]->listEleCount * metadata_size_per_vector;
		curr_metadata_flash_page_count = (curr_metadata_size + (16 * 1024) - 1) / (16 * 1024);
		total_metadata_size += curr_metadata_size;
		total_metadata_flash_page_count += curr_metadata_flash_page_count;
		/* Filtered ANNS를 위한 수정   */


	}

	cmd->opc = 0xF4;
	cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
	cmd->dptr.prp.prp1 = phys_addr;
	cmd->dptr.prp.prp2 = phys_addr2;
	cmd->cdw10 = valueTypeAsInt; // 벡터 값 타입
	cmd->cdw11 = vector_dimension; // 벡터 차원
	cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 flash 페이지 수 

	/* Filtered ANNS를 위한 수정   */
	// metadata로 인해 읽어야할 총 flash page 숫자랑, 채널을 통해 꺼내야 하는 총 metadata byte
	cmd->cdw13 = total_metadata_size;  
	cmd->cdw14 = total_metadata_flash_page_count;
	cmd->cdw15 = (uint32_t)(selectivity * 100.0 + 0.5); // 0.5% -> 50

	/* Filtered ANNS를 위한 수정   */



	data->cmd = cmd;

	// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
	rc = submit_raw_with_retry(ctx, cmd, custom_complete, data, &outstanding_io);
	if (rc != 0) {
		fprintf(stderr, "myspdk_run cmd failed. rc=%d\n", rc);
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
		spdk_mempool_put(g_spdk_req_pool, data);
		exit(1);
	}

	while (outstanding_io > 0) {
		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
	}
}


MYSPDK_API void 
myspdk_run_ifp_reis(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, int rerankingNum)
{

	// thread당 qpair는 최초 한번만 thread당 한번 생성 후 다 사용후 qpair 해제해줘야 함 
	// 사용자가 직접 thread register/unregister 함수 호출해줘야함.

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx || !ctx->qpair) {
		fprintf(stderr, "myspdk_run: thread ctx get failed\n");
		return;
	}

	int outstanding_io = 0;
	int i, rc;

	struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
	if (!data) {
		fprintf(stderr, "myspdk_run: get from mempool failed\n");
		return;
	}
	memset(data, 0, sizeof(*data));

	data->qpair = ctx->qpair;
	data->ns_entry = ctx->ns_entry;
	data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
	data->buf = spdk_mempool_get(g_spdk_buf_pool);
	data->buf2 = spdk_mempool_get(g_spdk_buf_pool);
	
	if (data->buf == NULL || data->buf2 == NULL) {
		fprintf(stderr, "No more buffers in mempool\n");
		exit(1);
	}

	uint64_t size = 0x1000;
	uint64_t size2 = 0x1000;
	uint64_t phys_addr = spdk_vtophys(data->buf, &size);
	uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

	if (size < 0x1000 || size2 < 0x1000) {
		fprintf(stderr, "Buffer not physically contiguous\n");
		exit(1);
	}

	struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
	if (!cmd) {
		fprintf(stderr, "myspdk_run: cmd malloc failed\n");
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_req_pool, data);
		return;
	}	
	memset(cmd, 0, sizeof(*cmd));

	/* 
		읽어야 할 페이지 수 계산. 
		호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
		호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
	*/ 
	uint32_t total_flash_page_count = 0;
	uint32_t curr_page_count = 0;

	for (i = 0; i < num; i++) {
		curr_page_count = listInfos[i]->listPageCount;
		total_flash_page_count += (curr_page_count + 4 - 1) / 4;
	}

	cmd->opc = 0xF5;
	cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
	cmd->dptr.prp.prp1 = phys_addr;
	cmd->dptr.prp.prp2 = phys_addr2;
	cmd->cdw10 = valueTypeAsInt; // 벡터 값 타입
	cmd->cdw11 = vector_dimension; // 벡터 차원
	cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 flash 페이지 수 
	cmd->cdw13 = rerankingNum; // reranking 해야하는 결과
	data->cmd = cmd;

	// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
	rc = submit_raw_with_retry(ctx, cmd, custom_complete, data, &outstanding_io);
	if (rc != 0) {
		fprintf(stderr, "myspdk_run cmd failed. rc=%d\n", rc);
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
		spdk_mempool_put(g_spdk_req_pool, data);
		exit(1);
	}

	while (outstanding_io > 0) {
		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
	}
}





// myspdk_run과 거의 동일한데 opcode만 다르다
MYSPDK_API void 
myspdk_run_isp(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity)
{

	// thread당 qpair는 최초 한번만 thread당 한번 생성 후 다 사용후 qpair 해제해줘야 함 
	// 사용자가 직접 thread register/unregister 함수 호출해줘야함.

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx || !ctx->qpair) {
		fprintf(stderr, "myspdk_run: thread ctx get failed\n");
		return;
	}

	int outstanding_io = 0;
	int i, rc;

	struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
	if (!data) {
		fprintf(stderr, "myspdk_run: get from mempool failed\n");
		return;
	}
	memset(data, 0, sizeof(*data));

	data->qpair = ctx->qpair;
	data->ns_entry = ctx->ns_entry;
	data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
	data->buf = spdk_mempool_get(g_spdk_buf_pool);
	data->buf2 = spdk_mempool_get(g_spdk_buf_pool);
	
	if (data->buf == NULL || data->buf2 == NULL) {
		fprintf(stderr, "No more buffers in mempool\n");
		exit(1);
	}

	uint64_t size = 0x1000;
	uint64_t size2 = 0x1000;
	uint64_t phys_addr = spdk_vtophys(data->buf, &size);
	uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

	if (size < 0x1000 || size2 < 0x1000) {
		fprintf(stderr, "Buffer not physically contiguous\n");
		exit(1);
	}

	struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
	if (!cmd) {
		fprintf(stderr, "myspdk_run: cmd malloc failed\n");
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_req_pool, data);
		return;
	}	
	memset(cmd, 0, sizeof(*cmd));


	/* 
		읽어야 할 페이지 수 계산. 
		호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
		호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
	*/ 
	uint32_t total_flash_page_count = 0;


	/* Filtered ANNS를 위한 수정 */
	// Previous 32-bit x 20-tag layout: 80 B/vector.
	uint32_t metadata_size_per_vector =
		metadata_bytes_per_vector(valueTypeAsInt, vector_dimension);
	uint64_t curr_metadata_size = 0;
	uint32_t curr_metadata_flash_page_count = 0;
	uint32_t total_metadata_size = 0;
	uint32_t total_metadata_flash_page_count = 0;
	/* Filtered ANNS를 위한 수정 */

	for (i = 0; i < num; i++) {
		total_flash_page_count +=
			calculate_vector_flash_page_count(listInfos[i], valueTypeAsInt);


		/* Filtered ANNS를 위한 수정   */
		curr_metadata_size = (uint64_t)listInfos[i]->listEleCount * metadata_size_per_vector;
		curr_metadata_flash_page_count = (curr_metadata_size + (16 * 1024) - 1) / (16 * 1024);
		total_metadata_size += curr_metadata_size;
		total_metadata_flash_page_count += curr_metadata_flash_page_count;

		/* Filtered ANNS를 위한 수정   */

	}

	cmd->opc = 0xF3;
	cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
	cmd->dptr.prp.prp1 = phys_addr;
	cmd->dptr.prp.prp2 = phys_addr2;
	cmd->cdw10 = valueTypeAsInt; // 벡터 값 타입
	cmd->cdw11 = vector_dimension; // 벡터 차원
	cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 flash 페이지 수 


	/* Filtered ANNS를 위한 수정   */
	// metadata로 인해 읽어야할 총 flash page 숫자랑, 채널을 통해 꺼내야 하는 총 metadata byte
	cmd->cdw13 = total_metadata_size;  
	cmd->cdw14 = total_metadata_flash_page_count;
	cmd->cdw15 = (uint32_t)(selectivity * 100.0 + 0.5); // 0.5% -> 50

	/* Filtered ANNS를 위한 수정   */


	data->cmd = cmd;

	// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
	rc = submit_raw_with_retry(ctx, cmd, custom_complete, data, &outstanding_io);
	if (rc != 0) {
		fprintf(stderr, "myspdk_run cmd failed. rc=%d\n", rc);
		spdk_mempool_put(g_spdk_buf_pool, data->buf);
		spdk_mempool_put(g_spdk_buf_pool, data->buf2);
		spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
		spdk_mempool_put(g_spdk_req_pool, data);
		exit(1);
	}

	while (outstanding_io > 0) {
		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
	}
}


MYSPDK_API void 
myspdk_run_baseline(int num, struct ListInfo** listInfos)
{

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx) {
		fprintf(stderr, "myspdk_run_baseline: thread ctx create/get failed\n");
		return;
	}
	int outstanding_io = 0;
	int i, rc;
	
	for (i = 0; i < num; i++) {
		struct myspdk_data *data = spdk_mempool_get(g_spdk_req_pool);
		if (!data) {
			fprintf(stderr, "myspdk_run_baseline: get from mempool failed\n");
			return;
		}
		memset(data, 0, sizeof(*data));

		data->qpair = ctx->qpair;
		data->ns_entry = ctx->ns_entry;
		data->outstanding_counter = &outstanding_io; // 카운터 주소 공유
		data->buf = spdk_mempool_get(g_spdk_buf_pool);
		if (data->buf == NULL) {
			fprintf(stderr, "No more buffers in mempool\n");
			exit(1);
		}

		uint64_t size = 0x1000;
		uint64_t phys_addr = spdk_vtophys(data->buf, &size);

		if (size < 0x1000) {
			fprintf(stderr, "Buffer not physically contiguous\n");
			exit(1);
		}

		struct spdk_nvme_cmd *cmd = spdk_mempool_get(g_spdk_cmd_pool);
		if (!cmd) {
			fprintf(stderr, "myspdk_run_baseline: cmd malloc failed\n");
			spdk_mempool_put(g_spdk_buf_pool, data->buf);
			spdk_mempool_put(g_spdk_req_pool, data);
			return;
		}	
		memset(cmd, 0, sizeof(*cmd));
		/* 
			읽어야 할 페이지 수 계산. 
			호스트에서는 4KB 단위이지만, NVMeVirt에서는 16KB 단위
			호스트입장 6page면 16KB 단위로 2페이지 읽어야 함.
	*/ 
		uint32_t total_flash_page_count = 0;
		uint32_t curr_page_count = 0;
		curr_page_count = listInfos[i]->listPageCount;
		total_flash_page_count += (curr_page_count + 4 - 1) / 4;

		cmd->opc = 0xF2;
		cmd->nsid = spdk_nvme_ns_get_id(ctx->ns_entry->ns);
		cmd->dptr.prp.prp1 = phys_addr;
		cmd->cdw12 = total_flash_page_count; // 총 읽어야 할 페이지 수 
		data->cmd = cmd;

		// I/O 제출 (qpair depth full 시 completion을 소모하며 재시도)
		rc = submit_raw_with_retry(ctx, cmd, custom_complete_baseline, data, &outstanding_io);
		if (rc != 0) {
			fprintf(stderr, "Submission failed. rc=%d\n", rc);
			spdk_mempool_put(g_spdk_buf_pool, data->buf);
			spdk_mempool_put(g_spdk_cmd_pool, data->cmd);
			spdk_mempool_put(g_spdk_req_pool, data);
			exit(1);
		}
	}

	while (outstanding_io > 0) {
		spdk_nvme_qpair_process_completions(ctx->qpair, 0);
	}
}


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

	/*
	 * spdk_nvme_ctrlr is the logical abstraction in SPDK for an NVMe
	 *  controller.  During initialization, the IDENTIFY data for the
	 *  controller is read using an NVMe admin command, and that data
	 *  can be retrieved using spdk_nvme_ctrlr_get_data() to get
	 *  detailed information on the controller.  Refer to the NVMe
	 *  specification for more details on IDENTIFY for NVMe controllers.
	 */
	cdata = spdk_nvme_ctrlr_get_data(ctrlr);

	snprintf(entry->name, sizeof(entry->name), "%-20.20s (%-20.20s)", cdata->mn, cdata->sn);

	entry->ctrlr = ctrlr;
	TAILQ_INSERT_TAIL(&g_controllers, entry, link);

	/*
	 * Each controller has one or more namespaces.  An NVMe namespace is basically
	 *  equivalent to a SCSI LUN.  The controller's IDENTIFY data tells us how
	 *  many namespaces exist on the controller.  For Intel(R) P3X00 controllers,
	 *  it will just be one namespace.
	 *
	 * Note that in NVMe, namespace IDs start at 1, not 0.
	 */
	for (nsid = spdk_nvme_ctrlr_get_first_active_ns(ctrlr); nsid != 0;
	     nsid = spdk_nvme_ctrlr_get_next_active_ns(ctrlr, nsid)) {
		ns = spdk_nvme_ctrlr_get_ns(ctrlr, nsid);
		if (ns == NULL) {
			continue;
		}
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
	// spdk_nvme_transport_id_usage(stdout, 0);
	printf("\t[-V enumerate VMD]\n");
#ifdef DEBUG
	printf("\t[-L enable debug logging]\n");
#else
	printf("\t[-L enable debug logging (flag disabled, must reconfigure with --enable-debug)]\n");
#endif
}

static int
parse_args(int argc, char **argv, struct spdk_env_opts *env_opts)
{
	int op, rc;

	spdk_nvme_trid_populate_transport(&g_trid, SPDK_NVME_TRANSPORT_PCIE);
	snprintf(g_trid.subnqn, sizeof(g_trid.subnqn), "%s", SPDK_NVMF_DISCOVERY_NQN);

	while ((op = getopt(argc, argv, "d:ghi:r:L:V")) != -1) {
		switch (op) {
		case 'V':
			g_vmd = true;
			break;
		case 'i':
			env_opts->shm_id = spdk_strtol(optarg, 10);
			if (env_opts->shm_id < 0) {
				fprintf(stderr, "Invalid shared memory ID\n");
				return env_opts->shm_id;
			}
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
			if (env_opts->mem_size < 0) {
				fprintf(stderr, "Invalid DPDK memory size\n");
				return env_opts->mem_size;
			}
			break;
		case 'L':
			rc = spdk_log_set_flag(optarg);
			if (rc < 0) {
				fprintf(stderr, "unknown flag\n");
				usage(argv[0]);
				exit(EXIT_FAILURE);
			}
#ifdef DEBUG
			spdk_log_set_print_level(SPDK_LOG_DEBUG);
#endif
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



MYSPDK_API void myspdk_fini(void)
{
	if (g_spdk_req_pool) {
		spdk_mempool_free(g_spdk_req_pool);
		g_spdk_req_pool = NULL;
	}
	if (g_spdk_cmd_pool) {
		spdk_mempool_free(g_spdk_cmd_pool);
		g_spdk_cmd_pool = NULL;
	}
	if (g_spdk_buf_pool) {
		spdk_mempool_free(g_spdk_buf_pool);
		g_spdk_buf_pool = NULL;
	}

	fflush(stdout);
	cleanup();
	if (g_vmd) {
		spdk_vmd_fini();
	}

	spdk_env_fini();
}



MYSPDK_API int init_spdk(int argc, const char **argv)
{
	int rc;
	struct spdk_env_opts opts;

	/*
	 * SPDK relies on an abstraction around the local environment
	 * named env that handles memory allocation and PCI device operations.
	 * This library must be initialized first.
	 *
	 */
	opts.opts_size = sizeof(opts);
	spdk_env_opts_init(&opts);
	rc = parse_args(argc, argv, &opts);
	if (rc != 0) {
		return rc;
	}


	opts.name = "VectorDB";


	if (spdk_env_init(&opts) < 0) {
		fprintf(stderr, "Unable to initialize SPDK env\n");
		return 1;
	}

	printf("Initializing NVMe Controllers\n");

	if (g_vmd && spdk_vmd_init()) {
		fprintf(stderr, "Failed to initialize VMD."
			" Some NVMe devices can be unavailable.\n");
	}

	/*
	 * Start the SPDK NVMe enumeration process.  probe_cb will be called
	 *  for each NVMe controller found, giving our application a choice on
	 *  whether to attach to each controller.  attach_cb will then be
	 *  called for each controller after the SPDK NVMe driver has completed
	 *  initializing the controller we chose to attach.
	 */
	rc = spdk_nvme_probe(&g_trid, NULL, probe_cb, attach_cb, NULL);
	if (rc != 0) {
		fprintf(stderr, "spdk_nvme_probe() failed\n");
		rc = 1;
		goto exit;
	}

	if (TAILQ_EMPTY(&g_controllers)) {
		fprintf(stderr, "no NVMe controllers found\n");
		rc = 1;
		goto exit;
	}

	myspdk_init_mempool();
	printf("Initialization complete.\n");
	return rc;

exit:
	fflush(stdout);
	cleanup();
	if (g_vmd) {
		spdk_vmd_fini();
	}

	spdk_env_fini();
	return rc;
}
