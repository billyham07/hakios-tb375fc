/* Policy regression: a write disguised as a read and DMA/range corruption
 * must be refused by the exact predicate used before real doorbells. */
#include "ufs_ro.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
int stage0_record_blob(uint8_t *, const char *, const uint8_t *, uint32_t);
static uint32_t d[8];
static uint8_t c[1152] __attribute__((aligned(128)));
static void build(void)
{
    memset(d, 0, sizeof(d)); memset(c, 0, sizeof(c));
    d[0] = 0x14000000; d[2] = 15; d[4] = 0x123400; d[6] = 0x800080; d[7] = 0x1000001;
    c[0] = 1; c[1] = 0x40; c[2] = 2; c[14] = 0x10;
    c[16] = 0x28; c[21] = 8; c[24] = 1;
    uint32_t *p = (uint32_t *)(c + 1024); p[0] = 0x200000; p[3] = 4095;
}
#define OK() ufs_ro_permitted(d,c,0x123400,0x200000)
int main(int argc, char **argv)
{
    build(); assert(OK());
    c[16] = 0x2a; assert(!OK());
    build(); c[1] |= 0x20; assert(!OK());
    build(); d[0] = 0x12000000; assert(!OK());
    build(); c[2] = 0xc4; assert(!OK());
    build(); c[21] = 9; assert(!OK());
    build(); c[24] = 2; assert(!OK());
    build(); d[4] += 128; assert(!OK());
    build(); ((uint32_t *)(c + 1024))[0] += 4096; assert(!OK());
    /* The additional device-management path permits only NOP and the
     * initialization flag. No persistent flags or generic writes. */
    memset(c,0,sizeof(c));memset(d,0,sizeof(d));
    d[0]=0x10000000;d[2]=15;d[4]=0x123400;d[6]=0x800080;d[7]=0x1000000;
    assert(ufs_init_permitted(d,c,0x123400));
    c[0]=0x16;c[5]=0x81;c[12]=6;c[13]=1;
    assert(ufs_init_permitted(d,c,0x123400));
    c[13]=2;assert(!ufs_init_permitted(d,c,0x123400));c[13]=1;
    c[12]=4;assert(!ufs_init_permitted(d,c,0x123400));
    c[12]=5;c[5]=1;assert(ufs_init_permitted(d,c,0x123400));
    c[20]=1;assert(!ufs_init_permitted(d,c,0x123400));c[20]=0;
    d[7]|=1;assert(!ufs_init_permitted(d,c,0x123400));
    build(); d[0] |= 1u << 23; assert(!OK());
    build(); c[14] = 0; c[13] = 1; c[21] = 120; c[24] = 16;
    ((uint32_t *)(c + 1024))[3] = 65535; assert(OK());
    /* M1a write policy: ONLY WRITE(10) to LUN 2 LBA 120 (1 block) or LBA 121 (15 blocks).
     * Never LBA 8 (bootctrl), never LBA 120 with 16 blocks, never other LUNs. */
    memset(d, 0, sizeof(d)); memset(c, 0, sizeof(c));
    d[0] = 0x12000000; d[2] = 15; d[4] = 0x123400; d[6] = 0x800080; d[7] = 0x1000001;
    c[0] = 1; c[1] = 0x20; c[2] = 2; c[14] = 0x10;
    c[16] = 0x2a; c[21] = 120; c[24] = 1;
    ((uint32_t *)(c + 1024))[0] = 0x200000; ((uint32_t *)(c + 1024))[3] = 4095;
    assert(ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 8; assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 119; assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 120; c[24] = 2; c[14] = 0x20; ((uint32_t *)(c + 1024))[3] = 8191;
    assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 121; c[24] = 15; c[13] = 0; c[14] = 0xf0; ((uint32_t *)(c + 1024))[3] = 61439;
    assert(ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 121; c[24] = 16; c[13] = 1; c[14] = 0; ((uint32_t *)(c + 1024))[3] = 65535;
    assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    c[21] = 121; c[24] = 15; c[13] = 0; c[14] = 0xf0; ((uint32_t *)(c + 1024))[3] = 61439;
    c[2] = 0; assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000)); c[2] = 2;
    d[0] |= 1u << 23; assert(!ufs_m1a_write_permitted(d, c, 0x123400, 0x200000));
    struct ufs_ro_result r = {.status=UFS_RO_RESPONSE,.tail_bytes=65536};
    uint8_t wire[UFS_RO_RESULT_BYTES]; ufs_ro_encode(&r, wire);
    assert(!memcmp(wire, "UFS1", 4) && wire[11] == UFS_RO_RESPONSE && wire[49] == 1);
    if (argc >= 3) {
        const char *property = argc >= 4 ? argv[3] : UFS_RO_PROP;
        uint8_t hce_wire[1024] = {0};
        const uint8_t *payload = argc >= 4 ? hce_wire : wire;
        unsigned payload_bytes = argc >= 4 ? 260 : sizeof(wire);
        if(argc>=5)payload_bytes=(unsigned)strtoul(argv[4],NULL,10);
        assert(payload_bytes<=sizeof(hce_wire));
        FILE *f = fopen(argv[1], "rb"); assert(f);
        uint8_t *blob = aligned_alloc(4096, 8u << 20); assert(blob);
        size_t n = fread(blob, 1, (8u << 20) - 4096, f); fclose(f); assert(n > 40);
        size_t page_end = (n + 4095) & ~4095ul;
        memset(blob + n, 0xa5, (8u << 20) - n);
        if(argc>=5) {
            /* Same real FDT/payload, but ending exactly at the page boundary:
             * refusal must leave the entire allocation byte-identical. */
            size_t off=(4096-(n&4095))&4095;
            uint8_t *tight=aligned_alloc(4096,8u<<20), *original=malloc(8u<<20);
            assert(tight && original);
            memset(tight,0xa5,8u<<20);memcpy(tight+off,blob,n);
            memcpy(original,tight,8u<<20);
            assert(stage0_record_blob(tight+off,property,payload,payload_bytes)==5);
            assert(!memcmp(original,tight,8u<<20));
            free(original);free(tight);
        }
        assert(stage0_record_blob(blob, property, payload, payload_bytes) == 0);
        size_t total = (size_t)blob[4] << 24 | (size_t)blob[5] << 16 | (size_t)blob[6] << 8 | blob[7];
        for (size_t i = page_end; i < (8u << 20); i++) assert(blob[i] == 0xa5);
        uint8_t *copy = malloc(total); assert(copy); memcpy(copy, blob, total);
        assert(stage0_record_blob(blob, property, payload, payload_bytes) == 4);
        assert(!memcmp(copy, blob, total)); free(copy);
        f = fopen(argv[2], "wb"); assert(f); assert(fwrite(blob, 1, total, f) == total); fclose(f);
        free(blob);
    }
    puts("UFS read policy and wire encoding passed");
}
