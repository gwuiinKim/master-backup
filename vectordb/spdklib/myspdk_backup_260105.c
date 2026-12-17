#include "myspdk.h"

#include "spdk/stdinc.h"

#include "spdk/nvme.h"
#include "spdk/vmd.h"
#include "spdk/env.h"
#include "spdk/string.h"
#include "spdk/log.h"

#include <rte_mempool.h>

#include <rte_errno.h>

#define DATA_BUFFER_STRING "Hello world! from SPDK NVMe driver"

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


static struct ns_entry **g_ns_array = NULL;
static int g_num_namespaces = 0;

/* ---------------------------------------
 * TLS thread context: “이 OS 스레드 전용 qpairs”
 * --------------------------------------- */
struct myspdk_thread_ctx {
    struct spdk_nvme_qpair **qpairs; /* [g_num_na
    struct spdk_nvme_qpair **qpairs; /* [g_num_namespaces] */
    int ns_count;
};

#if defined(__GNUC__) || defined(__clang__)
static __thread struct myspdk_thread_ctx *g_tls_ctx = NULL;
#else
static _Thread_local struct myspdk_thread_ctx *g_tls_ctx = NULL;
#endif


struct spdk_mempool *g_spdk_mempool = NULL;



static void 
myspdk_init_mempool(void)
{
	const char *name;
    int idx = 0;

    // 1. mempool 생성 전에 spdk_malloc이 되는지 먼저 확인
    g_spdk_mempool = spdk_mempool_create(
            "mypool",
            8192,      // 개수 (2^n)
            8192,      // 크기 (8KB로 넉넉하게)
            0,         // 캐시 0 (가장 안전)
            SPDK_ENV_NUMA_ID_ANY);

    if (g_spdk_mempool == NULL) {
    fprintf(stderr, "rte_errno=%d (%s)\n", rte_errno, rte_strerror(rte_errno));

    exit(1);
}
    printf("Successfully created mempool: %s\n", "mypool");
}


static int 
myspdk_build_ns_array(void)
{
	free(g_ns_array);

	g_ns_array = NULL; 
	g_num_namespaces = 0;

	struct ns_entry *ns;
	TAILQ_FOREACH(ns, &g_namespaces, link) {
		g_num_namespaces++;
	}

	if (g_num_namespaces == 0) return 0; 
	
	g_ns_array = calloc((size_t) g_num_namespaces, sizeof(*g_ns_array));
	if (!g_ns_array) return -1; 

	int i = 0;
	TAILQ_FOREACH(ns, &g_namespaces, link) {
		g_ns_array[i++] = ns;

	}
	return 0;
}

static struct myspdk_thread_ctx*
myspdk_thread_ctx_create(void)
{
	if (!g_ns_array || g_num_namespaces <= 0) {
		fprintf(stderr, "Error: g_ns_array not built\n");
		return NULL;
	}

	struct myspdk_thread_ctx *ctx = calloc(1, sizeof(*ctx));
	if (!ctx) return NULL; 

	ctx->ns_count = g_num_namespaces;
	ctx->qpairs = calloc((size_t)g_num_namespaces, sizeof(struct spdk_nvme_qpair *));
	if (!ctx->qpairs) {
		free(ctx);
		return NULL;
	}

	for (int i=0;  i < ctx->ns_count; i++) {
		struct ns_entry *ns_entry = g_ns_array[i];
		ctx->qpairs[i] = spdk_nvme_ctrlr_alloc_io_qpair(ns_entry->ctrlr, NULL, 0);
		if (!ctx->qpairs[i]) {
			// rollback
			for (int j=0; j<i; j++) {
				if (ctx->qpairs[j]) spdk_nvme_ctrlr_free_io_qpair(ctx->qpairs[j]);
			}
			free(ctx->qpairs);
			free(ctx);
			return NULL;
		}
	}

	return ctx;
}

static void
myspdk_thread_ctx_destroy(struct myspdk_thread_ctx *ctx)
{
	if (!ctx) return;
	for (int i = 0; i < ctx->ns_count; i++) {
		if (ctx->qpairs[i]) {
			spdk_nvme_ctrlr_free_io_qpair(ctx->qpairs[i]); 
		}
	}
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
        // 에러가 나도 카운터는 줄여줘야 무한 루프에 안 빠짐
    }

    /*
     * 버퍼 해제는 여기서 바로 하지 않고, myspdk_run에서 일괄 처리하거나
     * 여기서 해도 되지만, 구조체(data) 자체는 밖에서 관리하므로
     * 내부 버퍼만 여기서 해제하는 것이 깔끔할 수 있습니다.
     * 내부 버퍼만 여기서 해제하는 것이 깔끔할 수 있습니다.
     * 여기서는 헷갈리지 않게 myspdk_run에서 일괄 해제하도록 둡니다.
     * (혹은 바로 해제해도 무방합니다. 이번엔 카운터 감소만 수행합니다.)
     */
    
    // [중요] 완료된 요청 수만큼 카운터 감소
    (*data->outstanding_counter)--;
}


MYSPDK_API void 
myspdk_run(int num, struct ListInfo** listInfos)
{

	struct myspdk_thread_ctx *ctx = myspdk_tls_get_or_create();
	if (!ctx) {
		fprintf(stderr, "myspdk_run: thread ctx create failed\n");
		return;
	}

	struct ns_entry *ns_entry;
	struct spdk_nvme_qpair *qpair;
	
	struct myspdk_data *batch_reqs[num];
	int outstanding_io = 0;
	int i, rc;

	int ns_idx = 0;

    TAILQ_FOREACH(ns_entry, &g_namespaces, link) {
        
        // qpair = spdk_nvme_ctrlr_alloc_io_qpair(ns_entry->ctrlr, NULL, 0);
        qpair = (ns_idx < ctx->ns_count) ? ctx->qpairs[ns_idx]: NULL;

		if (!qpair) {
			fprintf(stderr, "myspdk_run: qpair NULL (ns_idx=%d)\n", ns_idx);
            return;
        }

        for (i = 0; i < num; i++) {
            

	        uint64_t size = 0x1000;
    	    uint64_t size2 = 0x2000;


            struct myspdk_data *data = calloc(1, sizeof(struct myspdk_data));
            batch_reqs[i] = data; 

            data->qpair = qpair;
            data->ns_entry = ns_entry;
            data->outstanding_counter = &outstanding_io; // 카운터 주소 공유


			/* 기존의 buffer 할당 방식
            data->buf = spdk_dma_zmalloc(size, 0x1000, NULL);
            data->buf2 = spdk_dma_zmalloc(size2, 0x1000, NULL);
			*/

			data->buf = spdk_mempool_get(g_spdk_mempool);
			data->buf2 = spdk_mempool_get(g_spdk_mempool);
			

            if (data->buf == NULL || data->buf2 == NULL) {
				fprintf(stderr, "No more buffers in mempool\n");
				exit(1);
            }

            uint64_t phys_addr = spdk_vtophys(data->buf, &size);
            uint64_t phys_addr2 = spdk_vtophys(data->buf2, &size2);

            struct spdk_nvme_cmd *cmd = calloc(1, sizeof(struct spdk_nvme_cmd));
            cmd->opc = 0xF1;
            cmd->nsid = spdk_nvme_ns_get_id(ns_entry->ns);
            cmd->cdw10 = size;
            cmd->cdw11 = size2; 
            cmd->dptr.prp.prp1 = phys_addr;
            cmd->dptr.prp.prp2 = phys_addr2;

            data->cmd = cmd;

            // I/O 제출
            rc = spdk_nvme_ctrlr_cmd_io_raw(ns_entry->ctrlr, qpair, cmd,
                            NULL, 0,
                            custom_complete, data);
            
            if (rc != 0) {
                fprintf(stderr, "starting write I/O failed at index %d\n", i);
                exit(1);
            }

            outstanding_io++; // 제출 성공 시 카운터 증가
        }

        // printf("All %d requests submitted. Polling for completions...\n", num);

        // [변경] 모든 요청(outstanding_io)이 0이 될 때까지 대기
        while (outstanding_io > 0) {
            spdk_nvme_qpair_process_completions(qpair, 0);
        }

        // printf("All completions received. Cleaning up.\n");

        // 자원 일괄 해제
        for (i = 0; i < num; i++) {
            struct myspdk_data *data = batch_reqs[i];
            if (data) {
				/* 기존의 buffer 해제 방식
                if (data->buf) spdk_dma_free(data->buf);
                if (data->buf2) spdk_dma_free(data->buf2);
                */
			    if (data->buf) spdk_mempool_put(g_spdk_mempool, data->buf);
				if (data->buf2) spdk_mempool_put(g_spdk_mempool, data->buf2);
				
				if (data->cmd) free(data->cmd);
                free(data);
            }
        }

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
	free(g_ns_array);
	g_ns_array = NULL;
	g_num_namespaces = 0;

	if (g_spdk_mempool) {
		spdk_mempool_free(g_spdk_mempool);
		g_spdk_mempool = NULL;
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




	myspdk_build_ns_array();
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
