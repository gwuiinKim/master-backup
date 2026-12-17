#include <linux/types.h>
#include <linux/nvme_ioctl.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    char *dev = "/dev/nvme1n1";
    int fd = open(dev, O_RDWR);

    if (fd < 0) {
        perror("open");
        fprintf(stderr, "Failed to open device %s\n", dev);
        return 1;
    }

    enum {BUFSZ = 4096*3};
    // static unsigned char buf[BUFSZ];
    static unsigned char *buf;
    posix_memalign((void**)&buf, 4096, BUFSZ);
    memset(buf, 0, sizeof(buf));

    char *msg = "hello from userspace";
    memcpy(buf, msg, strlen(msg));


    struct nvme_passthru_cmd64 c = {};
    c.opcode = 0xF1; // NVMe READ opcode
    c.flags = 0;
    c.rsvd1 = 0;
    c.nsid = 1;
    c.cdw2 = 0;
    c.cdw3 = 0;
    // c.metadata = (unsigned long)meta_buf; // 메타데이터 버퍼 주소
    c.addr = (unsigned long)buf;          // 데이터 버퍼 주소
    // c.metadata_len = BUFSZ;               // 메타데이터 크기
    c.data_len = BUFSZ;                   // 데이터 크기

    c.cdw10 = 0; // slba 하위 32bit (시작 LBA)
    c.cdw11 = 0; // slba 상위 32bit
    c.cdw12 = (BUFSZ/512-1); // lba개수 - 1 (여기선 1개)
    c.cdw13 = 512;
    c.cdw14 = 0;
    c.cdw15 = 0;
    c.timeout_ms = 2000;

    printf("User buffer address (addr): 0x%lx\n", (unsigned long)c.addr);

    if(ioctl(fd, NVME_IOCTL_IO64_CMD, &c) < 0) {
        perror("ioctl");
        fprintf(stderr, "NVMe passthrough READ command failed\n");
        close(fd);
        return 1;
    }

    // printf("NVMe passthrough READ succeeded, result: %lld\n", c.result);
    // int i;
    // for(i=4096; i<4096+20; i++) {
    //     printf("%c", buf[i]);
    // }

    // for(i=8192; i<8192+20; i++) {
    //     printf("%c", buf[i]);
    // }
    // printf("\n");

    close(fd);
    return 0;
}