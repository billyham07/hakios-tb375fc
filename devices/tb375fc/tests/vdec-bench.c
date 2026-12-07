/*
 * TB375FC /dev/hakios-vdec userspace hardware video decoder test & benchmark.
 *
 * Usage:
 *   vdec-bench <h264|hevc|vp9|av1> <au_stream.bin> [ref_crc.txt] [copyout:0|1]
 *
 * Input file format: repeated [uint32_t le_len][le_len bytes of one access unit].
 * Optional ref_crc.txt: lines of "<y_crc_hex> <uv_crc_hex>" per display frame.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define TBVDEC_CODEC_H264 1u
#define TBVDEC_CODEC_HEVC 2u
#define TBVDEC_CODEC_VP9  5u
#define TBVDEC_CODEC_AV1  12u

struct tbvdec_open_req {
    uint32_t codec_id;
    uint32_t flags;
};

struct tbvdec_decode_req {
    uint64_t bs_ptr;
    uint32_t bs_len;
    uint32_t flags;
    uint64_t timestamp;
    uint32_t pic_w, pic_h, buf_w, buf_h, fourcc, dpb_sz;
    uint32_t disp_ready;
    uint32_t status;
};

struct tbvdec_frame_req {
    uint64_t dst_y;
    uint64_t dst_uv;
    uint32_t y_cap;
    uint32_t uv_cap;
    uint64_t timestamp;
    uint32_t pic_w, pic_h, buf_w, buf_h;
    uint32_t y_crc32, uv_crc32;
    uint32_t frame_type;
    uint32_t remaining;
};

#define TBVDEC_IOC_OPEN   _IOW('V', 1, struct tbvdec_open_req)
#define TBVDEC_IOC_DECODE _IOWR('V', 2, struct tbvdec_decode_req)
#define TBVDEC_IOC_DRAIN  _IOR('V', 3, uint32_t)
#define TBVDEC_IOC_FRAME  _IOWR('V', 4, struct tbvdec_frame_req)
#define TBVDEC_IOC_CLOSE  _IO('V', 5)

static double
now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint32_t crc_tab[256];
static int crc_tab_ok;

static uint32_t
crc32_bytes(const uint8_t *buf, uint32_t len)
{
    if (!crc_tab_ok) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xedb88320u & -(c & 1u));
            crc_tab[i] = c;
        }
        crc_tab_ok = 1;
    }
    uint32_t crc = 0xffffffffu;
    for (uint32_t i = 0; i < len; i++)
        crc = (crc >> 8) ^ crc_tab[(crc ^ buf[i]) & 0xffu];
    return crc ^ 0xffffffffu;
}

static uint32_t exp_y[256], exp_uv[256];
static int exp_n = 0;

static void
load_refs(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (exp_n < 256 && fscanf(f, "%x %x", &exp_y[exp_n], &exp_uv[exp_n]) == 2)
        exp_n++;
    fclose(f);
}

int
main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <h264|hevc|vp9|av1> <au_stream.bin> [ref_crc.txt] [copyout]\n", argv[0]);
        return 2;
    }
    uint32_t codec = 0;
    if (!strcmp(argv[1], "h264")) codec = TBVDEC_CODEC_H264;
    else if (!strcmp(argv[1], "hevc") || !strcmp(argv[1], "h265")) codec = TBVDEC_CODEC_HEVC;
    else if (!strcmp(argv[1], "vp9")) codec = TBVDEC_CODEC_VP9;
    else if (!strcmp(argv[1], "av1")) codec = TBVDEC_CODEC_AV1;
    else { fprintf(stderr, "unknown codec %s\n", argv[1]); return 2; }

    if (argc >= 4 && argv[3][0] && strcmp(argv[3], "-") != 0) load_refs(argv[3]);
    int do_copy = (argc >= 5) ? atoi(argv[4]) : 1;

    FILE *fp = fopen(argv[2], "rb");
    if (!fp) { perror("fopen stream"); return 1; }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *filebuf = malloc((size_t)fsz);
    if (!filebuf || fread(filebuf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fprintf(stderr, "read stream failed\n"); return 1;
    }
    fclose(fp);

    int fd = open("/dev/hakios-vdec", O_RDWR);
    if (fd < 0) { perror("open /dev/hakios-vdec"); return 1; }

    double t_open0 = now_ms();
    struct tbvdec_open_req oreq = { codec, 0 };
    if (ioctl(fd, TBVDEC_IOC_OPEN, &oreq) < 0) {
        perror("TBVDEC_IOC_OPEN"); close(fd); return 1;
    }
    double t_open1 = now_ms();

    uint8_t *ybuf = NULL, *uvbuf = NULL;
    uint32_t ycap = 0, uvcap = 0;
    uint32_t aus = 0, frames = 0, exact_ok = 0, copy_ok = 0;
    uint32_t pic_w = 0, pic_h = 0, buf_w = 0, buf_h = 0;

    double t0 = now_ms();
    size_t pos = 0;
    while (pos + 4 <= (size_t)fsz) {
        uint32_t len = 0;
        memcpy(&len, filebuf + pos, 4);
        pos += 4;
        if (pos + len > (size_t)fsz) break;

        struct tbvdec_decode_req dreq;
        memset(&dreq, 0, sizeof(dreq));
        dreq.bs_ptr = (uint64_t)(uintptr_t)(filebuf + pos);
        dreq.bs_len = len;
        dreq.timestamp = (uint64_t)(aus + 1u) * 1000ULL;
        pos += len;
        aus++;

        if (ioctl(fd, TBVDEC_IOC_DECODE, &dreq) < 0) {
            fprintf(stderr, "DECODE AU#%u (len=%u) failed: %s\n", aus, len, strerror(errno));
            break;
        }
        if (dreq.pic_w && !pic_w) {
            pic_w = dreq.pic_w; pic_h = dreq.pic_h;
            buf_w = dreq.buf_w; buf_h = dreq.buf_h;
            if (do_copy) {
                ycap = pic_w * pic_h;
                uvcap = pic_w * (pic_h / 2u);
                ybuf = malloc(ycap);
                uvbuf = malloc(uvcap);
            }
        }
        while (dreq.disp_ready > 0) {
            struct tbvdec_frame_req freq;
            memset(&freq, 0, sizeof(freq));
            if (do_copy && ybuf && uvbuf) {
                freq.dst_y = (uint64_t)(uintptr_t)ybuf;
                freq.dst_uv = (uint64_t)(uintptr_t)uvbuf;
                freq.y_cap = ycap;
                freq.uv_cap = uvcap;
            }
            if (do_copy == 2) freq.frame_type = 0x80000000u; /* pure throughput bench (skip CRC32) */
            if (ioctl(fd, TBVDEC_IOC_FRAME, &freq) < 0) break;
            int ex = (do_copy != 2) && (frames < (uint32_t)exp_n) &&
                     (freq.y_crc32 == exp_y[frames] && freq.uv_crc32 == exp_uv[frames]);
            if (ex) exact_ok++;
            if (do_copy == 1 && ybuf && uvbuf) {
                if (crc32_bytes(ybuf, ycap) == freq.y_crc32 &&
                    crc32_bytes(uvbuf, uvcap) == freq.uv_crc32) copy_ok++;
            }
            if (do_copy != 2 && (frames < 5 || (exp_n && !ex)))
                printf("  frame #%u ts=%llu %ux%u Y=0x%08x UV=0x%08x %s\n",
                    frames, (unsigned long long)freq.timestamp, freq.pic_w, freq.pic_h,
                    freq.y_crc32, freq.uv_crc32,
                    exp_n ? (ex ? "EXACT" : "MISMATCH") : "");
            frames++;
            dreq.disp_ready = freq.remaining;
        }
    }

    uint32_t rem = 0;
    if (ioctl(fd, TBVDEC_IOC_DRAIN, &rem) == 0) {
        while (rem > 0) {
            struct tbvdec_frame_req freq;
            memset(&freq, 0, sizeof(freq));
            if (do_copy && ybuf && uvbuf) {
                freq.dst_y = (uint64_t)(uintptr_t)ybuf;
                freq.dst_uv = (uint64_t)(uintptr_t)uvbuf;
                freq.y_cap = ycap;
                freq.uv_cap = uvcap;
            }
            if (do_copy == 2) freq.frame_type = 0x80000000u;
            if (ioctl(fd, TBVDEC_IOC_FRAME, &freq) < 0) break;
            int ex = (do_copy != 2) && (frames < (uint32_t)exp_n) &&
                     (freq.y_crc32 == exp_y[frames] && freq.uv_crc32 == exp_uv[frames]);
            if (ex) exact_ok++;
            if (do_copy == 1 && ybuf && uvbuf) {
                if (crc32_bytes(ybuf, ycap) == freq.y_crc32 &&
                    crc32_bytes(uvbuf, uvcap) == freq.uv_crc32) copy_ok++;
            }
            if (do_copy != 2 && (frames < 5 || (exp_n && !ex)))
                printf("  frame #%u (drain) ts=%llu %ux%u Y=0x%08x UV=0x%08x %s\n",
                    frames, (unsigned long long)freq.timestamp, freq.pic_w, freq.pic_h,
                    freq.y_crc32, freq.uv_crc32,
                    exp_n ? (ex ? "EXACT" : "MISMATCH") : "");
            frames++;
            rem = freq.remaining;
        }
    }
    double t1 = now_ms();
    double dt = t1 - t0;
    double fps = (dt > 0.0) ? ((double)frames * 1000.0 / dt) : 0.0;

    printf("RESULT codec=%s %ux%u (buf %ux%u) aus=%u frames=%u open=%.1fms decode=%.1fms (%.1f fps, %.2f ms/frame) exact=%u/%d copyout_ok=%u/%u\n",
        argv[1], pic_w, pic_h, buf_w, buf_h, aus, frames, t_open1 - t_open0, dt, fps,
        frames ? dt / frames : 0.0, exact_ok, exp_n, copy_ok, do_copy ? frames : 0u);

    ioctl(fd, TBVDEC_IOC_CLOSE);
    close(fd);
    free(ybuf); free(uvbuf); free(filebuf);
    return (frames > 0 && (!exp_n || exact_ok == (uint32_t)exp_n)) ? 0 : 1;
}
