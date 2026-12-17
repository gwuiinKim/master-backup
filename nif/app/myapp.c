#include "myspdk.h"
#include <stdio.h>
#include <omp.h>

int main(int argc, const char **argv) {


    int nthreads =32;

    int rc = init_spdk(argc, argv, nthreads);
    if (rc != 0) {
        fprintf(stderr, "Failed to initialize SPDK\n");
        return rc;
    }

    printf("working?\n");

    #pragma omp parallel for num_threads(nthreads)
    for(int i=0; i<1000; i++) {
        myspdk_run(1);
    }
    
    printf("working?2 \n");

    myspdk_fini();
    return 0;
}