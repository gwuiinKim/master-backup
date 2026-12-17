<profiling--num:1>

========== myspdk_run profiling ==========
num requests            : 1
total time              : 0.017 ms

-- qpair --
alloc_io_qpair          : 0.004 ms
free_io_qpair           : 0.010 ms

-- submit path (accumulated) --
submit loop total       : 0.000 ms
  data calloc           : 0.000 ms (avg 0.02 us/req)
  dma_zmalloc (2 bufs)  : 0.000 ms (avg 0.10 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.01 us/req)
  cmd submit            : 0.000 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.002 ms
poll iterations         : 203

-- cleanup --
cleanup total           : 0.000 ms

-- completion latency (submit->complete) --
tid=0  cnt=1  avg=1.52 us  max=1.52 us
=========================================


========== myspdk_run profiling ==========
num requests            : 1
total time              : 0.016 ms

-- qpair --
alloc_io_qpair          : 0.004 ms
free_io_qpair           : 0.010 ms

-- submit path (accumulated) --
submit loop total       : 0.000 ms
  data calloc           : 0.000 ms (avg 0.01 us/req)
  dma_zmalloc (2 bufs)  : 0.000 ms (avg 0.10 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.02 us/req)
  cmd build             : 0.000 ms (avg 0.02 us/req)
  cmd submit            : 0.000 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.002 ms
poll iterations         : 202

-- cleanup --
cleanup total           : 0.000 ms

-- completion latency (submit->complete) --
tid=0  cnt=1  avg=1.51 us  max=1.51 us
=========================================


========== myspdk_run profiling ==========
num requests            : 1
total time              : 0.017 ms

-- qpair --
alloc_io_qpair          : 0.005 ms
free_io_qpair           : 0.010 ms

-- submit path (accumulated) --
submit loop total       : 0.000 ms
  data calloc           : 0.000 ms (avg 0.02 us/req)
  dma_zmalloc (2 bufs)  : 0.000 ms (avg 0.10 us/req)
  vtophys (2 bufs)      : 0.000 ms (avg 0.01 us/req)
  cmd build             : 0.000 ms (avg 0.02 us/req)
  cmd submit            : 0.000 ms (avg 0.02 us/req)

-- polling --
poll total              : 0.002 ms
poll iterations         : 284

-- cleanup --
cleanup total           : 0.000 ms

-- completion latency (submit->complete) --
tid=0  cnt=1  avg=1.95 us  max=1.95 us
