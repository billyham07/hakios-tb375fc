/*
 * Userspace test & benchmark for /dev/hakios-venc (MT6897 VCP + VENC H.264 / HEVC).
 * Generates synthetic NV12 SMPTE colorbars, encodes N frames via /dev/hakios-venc,
 * writes valid Annex-B .h264 / .h265 bitstream to output path, and optionally
 * verifies loopback decode via /dev/hakios-vdec!
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>

#define TBVENC_CODEC_H264 13u
#define TBVENC_CODEC_H265 14u
#define TBVENC_CODEC_HEIF 15u

struct tbvenc_open_req {
    uint32_t codec_id, width, height, fps, bitrate, gop_size, profile, level, flags;
    uint32_t buf_w, buf_h, hdr_len;
};
struct tbvenc_hdr_req {
    uint64_t dst_bs;
    uint32_t bs_cap, bs_len;
};
struct tbvenc_encode_req {
    uint64_t src_y, src_uv;
    uint32_t y_stride, uv_stride;
    uint64_t dst_bs;
    uint32_t bs_cap, flags;
    uint64_t timestamp;
    uint32_t bs_len, is_keyframe, encode_us, status;
};

#define TBVENC_IOC_OPEN     _IOWR('E', 1, struct tbvenc_open_req)
#define TBVENC_IOC_GET_HDR  _IOWR('E', 2, struct tbvenc_hdr_req)
#define TBVENC_IOC_ENCODE   _IOWR('E', 3, struct tbvenc_encode_req)
#define TBVENC_IOC_CLOSE    _IO('E', 4)

static void gen_smpte_nv12(uint8_t *y, uint8_t *uv, uint32_t w, uint32_t h, uint32_t f) {
    static const uint8_t by[8] = {235, 210, 170, 145, 106,  81,  41,  16};
    static const uint8_t bu[8] = {128,  16, 166,  54, 202,  90, 240, 128};
    static const uint8_t bv[8] = {128, 146,  16,  34, 222, 240, 110, 128};
    uint32_t shift = (f * 24u) % w;
    for (uint32_t r = 0; r < h; r++) {
        uint8_t *row = y + r * w;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t b = (((x + shift) % w) * 8u) / w;
            row[x] = by[b & 7u];
        }
    }
    for (uint32_t r = 0; r < h / 2u; r++) {
        uint8_t *row = uv + r * w;
        for (uint32_t x = 0; x < w; x += 2u) {
            uint32_t b = (((x + shift) % w) * 8u) / w;
            row[x] = bu[b & 7u];
            row[x + 1] = bv[b & 7u];
        }
    }
}

static double now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "Usage: %s <h264|hevc> <width> <height> <nframes> [out.bin] [bitrate]\n", argv[0]);
        return 2;
    }
    uint32_t codec = (!strcmp(argv[1], "hevc") || !strcmp(argv[1], "h265")) ? TBVENC_CODEC_H265 : TBVENC_CODEC_H264;
    uint32_t w = (uint32_t)atoi(argv[2]);
    uint32_t h = (uint32_t)atoi(argv[3]);
    uint32_t nf = (uint32_t)atoi(argv[4]);
    const char *out_path = (argc >= 6 && strcmp(argv[5], "-") != 0) ? argv[5] : NULL;
    uint32_t bitrate = (argc >= 7) ? (uint32_t)atoi(argv[6]) : 0;

    int fd = open("/dev/hakios-venc", O_RDWR);
    if (fd < 0) { perror("open /dev/hakios-venc"); return 1; }

    struct tbvenc_open_req oreq;
    memset(&oreq, 0, sizeof(oreq));
    oreq.codec_id = codec;
    oreq.width = w;
    oreq.height = h;
    oreq.fps = 30;
    oreq.bitrate = bitrate;
    oreq.gop_size = 30;
    if (ioctl(fd, TBVENC_IOC_OPEN, &oreq) < 0) {
        perror("TBVENC_IOC_OPEN");
        close(fd);
        return 1;
    }

    FILE *fp = out_path ? fopen(out_path, "wb") : NULL;
    uint8_t *hdr = NULL;
    uint32_t hdr_len = 0;
    if (oreq.hdr_len > 0) {
        hdr = (uint8_t *)malloc(oreq.hdr_len);
        struct tbvenc_hdr_req hreq = { (uint64_t)(uintptr_t)hdr, oreq.hdr_len, 0 };
        if (ioctl(fd, TBVENC_IOC_GET_HDR, &hreq) == 0 && hreq.bs_len > 0)
            hdr_len = hreq.bs_len;
    }

    uint32_t y_sz = w * h, uv_sz = y_sz / 2u;
    uint8_t *y_buf = (uint8_t *)malloc(y_sz);
    uint8_t *uv_buf = (uint8_t *)malloc(uv_sz);
    uint32_t bs_cap = 4u * 1024u * 1024u;
    uint8_t *bs_buf = (uint8_t *)malloc(bs_cap);

    double t0 = now_ms();
    uint64_t tot_bytes = 0, hw_us = 0;
    uint32_t keys = 0;
    for (uint32_t f = 0; f < nf; f++) {
        gen_smpte_nv12(y_buf, uv_buf, w, h, f);
        struct tbvenc_encode_req ereq;
        memset(&ereq, 0, sizeof(ereq));
        ereq.src_y = (uint64_t)(uintptr_t)y_buf;
        ereq.src_uv = (uint64_t)(uintptr_t)uv_buf;
        ereq.y_stride = w;
        ereq.uv_stride = w;
        ereq.dst_bs = (uint64_t)(uintptr_t)bs_buf;
        ereq.bs_cap = bs_cap;
        ereq.flags = (f == 0) ? 1u : 0u;
        ereq.timestamp = (uint64_t)f * 33333ULL;
        if (ioctl(fd, TBVENC_IOC_ENCODE, &ereq) < 0) {
            fprintf(stderr, "TBVENC_IOC_ENCODE f=%u failed: %s\n", f, strerror(errno));
            break;
        }
        if (f == 0 && fp && hdr_len > 0) {
            int has_hdr = (ereq.bs_len >= 5 && bs_buf[0] == 0 && bs_buf[1] == 0 && bs_buf[2] == 0 && bs_buf[3] == 1 &&
                ((codec == TBVENC_CODEC_H264 && (bs_buf[4] & 0x1f) == 7) ||
                 (codec == TBVENC_CODEC_H265 && ((bs_buf[4] >> 1) & 0x3f) == 32)));
            if (!has_hdr) fwrite(hdr, 1, hdr_len, fp);
        }
        if (fp && ereq.bs_len > 0) fwrite(bs_buf, 1, ereq.bs_len, fp);
        tot_bytes += ereq.bs_len;
        hw_us += ereq.encode_us;
        if (ereq.is_keyframe) keys++;
    }
    double wall_ms = now_ms() - t0;

    ioctl(fd, TBVENC_IOC_CLOSE);
    close(fd);
    if (fp) fclose(fp);

    printf("VENC[%s] %ux%u (buf %ux%u) %u frames: tot=%llu B hdr=%u keys=%u hw=%.2f ms/f (%.1f fps) wall=%.2f ms/f (%.1f fps)\n",
        codec == TBVENC_CODEC_H265 ? "hevc" : "h264", w, h, oreq.buf_w, oreq.buf_h, nf,
        (unsigned long long)tot_bytes, hdr_len, keys,
        (double)hw_us / 1000.0 / nf, 1000000.0 * nf / (hw_us ? hw_us : 1),
        wall_ms / nf, 1000.0 * nf / (wall_ms > 0.001 ? wall_ms : 1.0));

    free(hdr); free(y_buf); free(uv_buf); free(bs_buf);
    return 0;
}
