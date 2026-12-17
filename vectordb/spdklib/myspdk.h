#include <stddef.h>
#include <stdint.h>

#pragma once
#ifdef __cplusplus
extern "C" {
#endif

#ifndef MYSPDK_API
#define MYSPDK_API __attribute__((visibility("default")))
#endif


// from SPTAG 
typedef struct ListInfo
{
    size_t listTotalBytes ;
    int listEleCount ;
    uint16_t listPageCount ;
    uint64_t listOffset ;
    uint16_t pageOffset ;
} ListInfo;


// 환경 초기화 및 컨트롤러/네임스페이스 attach
MYSPDK_API int init_spdk(int argc, const char **argv);


MYSPDK_API  int myspdk_thread_register(void);
MYSPDK_API void myspdk_thread_unregister(void);

MYSPDK_API void myspdk_run_ifp(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity);
MYSPDK_API void myspdk_run_ifp_ideal(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity);
MYSPDK_API void myspdk_run_ifp_reis(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, int rerankingNum);


MYSPDK_API void myspdk_run_isp(int num, int vector_dimension, uint8_t valueTypeAsInt, struct ListInfo** listInfos, double selectivity);
MYSPDK_API void myspdk_run_baseline(int num, struct ListInfo** listInfos);


// detach + env 정리
MYSPDK_API void myspdk_fini(void);


#ifdef __cplusplus
}
#endif
