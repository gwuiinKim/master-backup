<profiling--num:32>

========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.089 ms

-- qpair --
alloc_io_qpair          : 0.004 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.042 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.039 ms (avg 1.21 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 367

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=11.37 us  max=42.15 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.108 ms

-- qpair --
alloc_io_qpair          : 0.006 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.053 ms
  data calloc           : 0.001 ms (avg 0.02 us/req)
  dma_zmalloc (2 bufs)  : 0.048 ms (avg 1.50 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.002 ms (avg 0.05 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.004 ms
poll iterations         : 309

-- cleanup --
cleanup total           : 0.031 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=13.87 us  max=52.88 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.103 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.043 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.040 ms (avg 1.25 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.007 ms
poll iterations         : 479

-- cleanup --
cleanup total           : 0.036 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=12.00 us  max=42.77 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.119 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.044 ms
  data calloc           : 0.001 ms (avg 0.02 us/req)
  dma_zmalloc (2 bufs)  : 0.040 ms (avg 1.26 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 305

-- cleanup --
cleanup total           : 0.053 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=11.49 us  max=43.65 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.099 ms

-- qpair --
alloc_io_qpair          : 0.009 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.047 ms
  data calloc           : 0.001 ms (avg 0.03 us/req)
  dma_zmalloc (2 bufs)  : 0.042 ms (avg 1.32 us/req)
  vtophys (2 bufs)      : 0.001 ms (avg 0.02 us/req)
  cmd build             : 0.001 ms (avg 0.02 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.007 ms
poll iterations         : 515

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=11.83 us  max=45.70 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.101 ms

-- qpair --
alloc_io_qpair          : 0.006 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.052 ms
  data calloc           : 0.001 ms (avg 0.03 us/req)
  dma_zmalloc (2 bufs)  : 0.049 ms (avg 1.52 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 324

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=12.79 us  max=52.00 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.089 ms

-- qpair --
alloc_io_qpair          : 0.004 ms
free_io_qpair           : 0.011 ms

-- submit path (accumulated) --
submit loop total       : 0.043 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.039 ms (avg 1.23 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 380

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=11.40 us  max=42.62 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.090 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.011 ms

-- submit path (accumulated) --
submit loop total       : 0.044 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.040 ms (avg 1.26 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 349

-- cleanup --
cleanup total           : 0.024 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=10.44 us  max=44.03 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.091 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.042 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.039 ms (avg 1.22 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.007 ms
poll iterations         : 523

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=10.75 us  max=42.37 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.094 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.047 ms
  data calloc           : 0.001 ms (avg 0.04 us/req)
  dma_zmalloc (2 bufs)  : 0.043 ms (avg 1.34 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.03 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 373

-- cleanup --
cleanup total           : 0.024 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=10.79 us  max=46.56 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.088 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.042 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.038 ms (avg 1.20 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.006 ms
poll iterations         : 389

-- cleanup --
cleanup total           : 0.024 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=10.32 us  max=41.75 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.089 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.012 ms

-- submit path (accumulated) --
submit loop total       : 0.043 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.040 ms (avg 1.26 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.004 ms
poll iterations         : 201

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=10.36 us  max=43.34 us
=========================================


========== myspdk_run profiling ==========
num requests            : 32
total time              : 0.119 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.027 ms

-- submit path (accumulated) --
submit loop total       : 0.056 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.053 ms (avg 1.67 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.001 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.005 ms
poll iterations         : 327

-- cleanup --
cleanup total           : 0.025 ms

-- completion latency (submit->complete) --
tid=0  cnt=32  avg=12.12 us  max=56.17 us
=========================================