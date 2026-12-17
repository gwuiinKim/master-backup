SPDK_DIR ?= /home/gwuiinkim/vectordb/spdk
SPDK_LIBDIR := $(SPDK_DIR)/build/lib
DPDK_LIBDIR := $(SPDK_DIR)/dpdk/build/lib
ISAL_LIBDIR := $(SPDK_DIR)/isa-l/.libs
ISALC_LIBDIR:= $(SPDK_DIR)/isa-l-crypto/.libs


CFLAGS  += -Iinclude \
           -I$(SPDK_DIR)/include \
           -I$(SPDK_DIR)/build/include \
           -I$(SPDK_DIR)/dpdk/build/include \
           -fPIC -fvisibility=hidden -O2 -g


# 실행 시 + sudo에서도 찾도록 RPATH 포함
LDFLAGS += \
  -Wl,-rpath,'$(abspath .)' \
  -Wl,-rpath,'$(SPDK_LIBDIR)' \
  -Wl,-rpath,'$(DPDK_LIBDIR)' \
  -Wl,-rpath-link,'$(SPDK_LIBDIR)' \
  -Wl,-rpath-link,'$(DPDK_LIBDIR)'

LDLIBS  += \
  -L$(SPDK_LIBDIR) \
    -lspdk_nvme -lspdk_env_dpdk -lspdk_util -lspdk_log -lspdk_vmd \
    -lspdk_keyring -lspdk_sock -lspdk_sock_posix -lspdk_trace -lspdk_dma \
  -L$(DPDK_LIBDIR) \
    -Wl,--no-as-needed \
    -lrte_mempool_ring \
    -Wl,--as-needed \
    -lrte_eal -lrte_mempool -lrte_ring -lrte_mbuf -lrte_bus_pci -lrte_pci \
    -lrte_telemetry -lrte_kvargs -lrte_rcu -lrte_power -lrte_ethdev \
    -lrte_net -lrte_dmadev -lrte_cryptodev -lrte_hash -lrte_log \
  -L$(ISAL_LIBDIR) -lisal \
  -L$(ISALC_LIBDIR) -lisal_crypto \
  -lssl -lcrypto -lpthread -lrt -ldl -lm -lnuma -lfuse3 -lkeyutils -laio

LIB := libmyspdk.so
SRC := myspdk.c
OBJ := $(SRC:.c=.o)

all: $(LIB)
$(LIB): $(OBJ)
	$(CC) -shared -o $@ $^ $(LDFLAGS) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJ) $(LIB)
.PHONY: all clean
