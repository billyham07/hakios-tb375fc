/*
 * tb375fc_vt_venc.c: iPadOS 16.5 VideoToolbox hardware video encoder plugin
 * backed by MT6897 VCP + VENC (/dev/hakios-venc).
 *
 * Registered inside mediaserverd via VTRegisterVideoEncoderWithInfo for
 * H.264 ('avc1') and HEVC ('hvc1'), so VTCompressionSession / AVAssetWriter /
 * Camera.app video recording automatically accelerate 8-bit 4:2:0 encode up to
 * 4K100 on the dual-core MT6897 hardware encoder.
 *
 * VTVideoEncoderClass v3 & CMBaseClass v1 vtable layouts verified against
 * iPadOS 16.5 (20F66) H264H9.videoencoder and VideoToolbox.framework.
 * Tile encoder slots [17..20] are intentionally NULL so tiled HEIC still
 * photos continue to use the stock tiled encoder path cleanly.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <unistd.h>

/* ---- /dev/hakios-venc ioctl ABI (matches tb375fc_venc.h) ---- */
#define TBVENC_CODEC_H264 13u
#define TBVENC_CODEC_H265 14u

struct tbvenc_open_req {
	uint32_t codec_id;
	uint32_t width;
	uint32_t height;
	uint32_t fps;
	uint32_t bitrate;
	uint32_t gop_size;
	uint32_t profile;
	uint32_t level;
	uint32_t flags;
	uint32_t buf_w;
	uint32_t buf_h;
	uint32_t hdr_len;
};

struct tbvenc_hdr_req {
	uint64_t dst_bs;
	uint32_t bs_cap;
	uint32_t bs_len;
};

struct tbvenc_encode_req {
	uint64_t src_y;
	uint64_t src_uv;
	uint32_t y_stride;
	uint32_t uv_stride;
	uint64_t dst_bs;
	uint32_t bs_cap;
	uint32_t flags;
	uint64_t timestamp;
	uint32_t bs_len;
	uint32_t is_keyframe;
	uint32_t encode_us;
	uint32_t status;
};

#define TBVENC_IOC_OPEN     _IOWR('E', 1, struct tbvenc_open_req)
#define TBVENC_IOC_GET_HDR  _IOWR('E', 2, struct tbvenc_hdr_req)
#define TBVENC_IOC_ENCODE   _IOWR('E', 3, struct tbvenc_encode_req)
#define TBVENC_IOC_CLOSE    _IO('E', 4)

/* ---- VideoToolbox / CoreMedia internal ABI ---- */
typedef const void *CMBaseClassID;
typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueVTVideoEncoder *VTVideoEncoderRef;
typedef struct OpaqueVTEncoderSession *VTEncoderSessionRef;
typedef void *VTEncoderFrameRef;

#define kVTPropertyNotSupportedErr            (-12900)
#define kVTPropertyReadOnlyErr                (-12901)
#define kVTParameterErr                       (-12902)
#define kVTInvalidSessionErr                  (-12903)
#define kVTAllocationFailedErr                (-12904)
#define kVTPixelTransferNotSupportedErr       (-12905)
#define kVTVideoEncoderMalfunctionErr         (-12908)
#define kVTVideoEncoderNotAvailableNowErr     (-12915)

struct cm_base_class_enc {
	uintptr_t   version;              /* 1 */
	size_t      derived_storage_size;
	void      (*init)(CMBaseObjectRef);
	void      (*invalidate)(CMBaseObjectRef);
	void      (*finalize)(CMBaseObjectRef);
	CFStringRef (*copy_debug_desc)(CMBaseObjectRef);
	OSStatus  (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus  (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
};

/* Exact VTVideoEncoderClass v3 layout (verified against H264H9.videoencoder @ 0x20b17a9d8) */
struct vt_encoder_class {
	uintptr_t version;                /* 3 */
	OSStatus (*start_session)(VTVideoEncoderRef, VTEncoderSessionRef, CMVideoDimensions, CFDictionaryRef);
	OSStatus (*encode_frame)(VTVideoEncoderRef, VTEncoderFrameRef, CVImageBufferRef,
	                         CMTime, CMTime, CFDictionaryRef, uint32_t *);
	OSStatus (*complete_frames)(VTVideoEncoderRef);
	OSStatus (*copy_supported_props)(VTVideoEncoderRef, CFDictionaryRef *);
	OSStatus (*set_properties)(VTVideoEncoderRef, CFDictionaryRef);
	void     *reserved6;
	OSStatus (*prepare_to_encode)(VTVideoEncoderRef);
	void     *begin_pass;
	void     *end_pass;
	void     *reserved10;
	void     *reserved11;
	void     *reserved12;
	void     *reserved13;
	void     *reserved14;
	void     *reserved15;
	void     *reserved16;
	void     *start_tile_session;     /* NULL: keep tiled HEIC on stock encoder */
	void     *prepare_to_encode_tiles;
	void     *encode_tile;
	void     *complete_tiles;
	void     *reserved21;
};

struct cm_derived_vtable_enc {
	uintptr_t                        reserved; /* 0 */
	const struct cm_base_class_enc  *base;
	const struct vt_encoder_class   *derived;
};

/* Resolved VideoToolbox & CoreMedia symbols */
static OSStatus (*pe_CMDerivedObjectCreate)(CFAllocatorRef, const struct cm_derived_vtable_enc *, CMBaseClassID, void **);
static void *(*pe_CMBaseObjectGetDerivedStorage)(CMBaseObjectRef);
static CMBaseClassID (*pe_VTVideoEncoderGetClassID)(void);
static CMBaseObjectRef (*pe_VTVideoEncoderGetCMBaseObject)(VTVideoEncoderRef);
static OSStatus (*pe_VTEncoderSessionSetPixelBufferAttributes)(VTEncoderSessionRef, CFDictionaryRef);
static OSStatus (*pe_VTEncoderSessionCreateCMBlockBuffer)(VTEncoderSessionRef, size_t, CMBlockBufferRef *);
static OSStatus (*pe_VTEncoderSessionCreateVideoFormatDescription)(VTEncoderSessionRef, uint32_t, int32_t, int32_t, CFDictionaryRef, CMVideoFormatDescriptionRef *);
static OSStatus (*pe_VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets)(VTEncoderSessionRef, size_t, const uint8_t * const *, const size_t *, int, CFDictionaryRef, CMVideoFormatDescriptionRef *);
static OSStatus (*pe_VTEncoderSessionEmitEncodedFrame)(VTEncoderSessionRef, VTEncoderFrameRef, OSStatus, uint32_t, CMSampleBufferRef);
static OSStatus (*pe_VTRegisterVideoEncoderWithInfo)(uint32_t, CFDictionaryRef, void *);

/* ---- Logging (also visible in USB kernel log via kern.tbwifi_note) ---- */
static void
vtenc_log(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0) return;
	if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
	fprintf(stderr, "%s\n", buf);
	sysctlbyname("kern.tbwifi_note", NULL, NULL, buf, (size_t)n + 1);
}

/* ---- Per-encoder instance state ---- */
#define VTENC_BS_CAP (4u * 1024u * 1024u)

struct vt_hw_enc {
	pthread_mutex_t             lock;
	bool                        lock_inited;
	bool                        invalidated;
	uint32_t                    codec_fourcc;
	uint32_t                    codec_id;
	VTEncoderSessionRef         session;
	CMVideoFormatDescriptionRef fmt_desc;
	int32_t                     width;
	int32_t                     height;
	uint32_t                    fps;
	uint32_t                    bitrate;
	uint32_t                    gop_size;
	uint32_t                    profile;
	uint32_t                    level;
	bool                        realtime;
	int                         fd;
	bool                        hw_open;
	uint8_t                    *bs_buf;
	size_t                      bs_cap;
	uint8_t                    *nv12_buf;
	size_t                      nv12_cap;
	uint8_t                     hdr_buf[4096];
	size_t                      hdr_len;
	uint32_t                    frames_out;
	uint64_t                    tot_hw_us;
};

static uint32_t
fourcc_to_tbvenc(uint32_t fcc)
{
	switch (fcc) {
	case 'avc1': return TBVENC_CODEC_H264;
	case 'hvc1': return TBVENC_CODEC_H265;
	default:     return 0;
	}
}

/* ---- Annex-B NALU parser & FormatDescription builder ---- */
struct nal_span {
	const uint8_t *ptr;
	size_t         len;
};

static size_t
find_start_code(const uint8_t *buf, size_t len, size_t pos, size_t *sc_len)
{
	for (size_t i = pos; i + 3 <= len; i++) {
		if (buf[i] == 0 && buf[i + 1] == 0) {
			if (buf[i + 2] == 1) {
				*sc_len = 3;
				return i;
			}
			if (i + 4 <= len && buf[i + 2] == 0 && buf[i + 3] == 1) {
				*sc_len = 4;
				return i;
			}
		}
	}
	*sc_len = 0;
	return len;
}

static size_t
split_annexb_nals(const uint8_t *buf, size_t len, struct nal_span *out, size_t max_nals)
{
	size_t count = 0;
	size_t sc_len = 0;
	size_t pos = find_start_code(buf, len, 0, &sc_len);
	while (pos < len && sc_len > 0 && count < max_nals) {
		size_t start = pos + sc_len;
		size_t next_sc = 0;
		size_t next = find_start_code(buf, len, start, &next_sc);
		size_t nlen = next - start;
		while (nlen > 0 && buf[start + nlen - 1] == 0)
			nlen--;
		if (nlen > 0) {
			out[count].ptr = buf + start;
			out[count].len = nlen;
			count++;
		}
		pos = next;
		sc_len = next_sc;
	}
	return count;
}

static bool
is_param_set_nal(uint32_t codec_id, uint8_t b0)
{
	if (codec_id == TBVENC_CODEC_H264) {
		uint8_t t = b0 & 0x1fu;
		return (t == 7u || t == 8u);
	}
	uint8_t t = (b0 >> 1) & 0x3fu;
	return (t == 32u || t == 33u || t == 34u);
}

static bool
is_idr_nal(uint32_t codec_id, uint8_t b0)
{
	if (codec_id == TBVENC_CODEC_H264)
		return (b0 & 0x1fu) == 5u;
	uint8_t t = (b0 >> 1) & 0x3fu;
	return (t == 19u || t == 20u || t == 21u);
}

static OSStatus
build_format_desc_from_annexb(struct vt_hw_enc *e, const uint8_t *data, size_t len)
{
	if (e->fmt_desc) return noErr;
	struct nal_span nals[16];
	size_t n = split_annexb_nals(data, len, nals, 16);
	const uint8_t *ps_ptrs[8];
	size_t ps_lens[8];
	size_t ps_cnt = 0;
	for (size_t i = 0; i < n && ps_cnt < 8; i++) {
		if (is_param_set_nal(e->codec_id, nals[i].ptr[0])) {
			ps_ptrs[ps_cnt] = nals[i].ptr;
			ps_lens[ps_cnt] = nals[i].len;
			ps_cnt++;
		}
	}
	if (ps_cnt < 2) return kVTVideoEncoderMalfunctionErr;

	CMVideoFormatDescriptionRef desc = NULL;
	OSStatus st;
	if (e->codec_id == TBVENC_CODEC_H264) {
		st = CMVideoFormatDescriptionCreateFromH264ParameterSets(
		    kCFAllocatorDefault, ps_cnt, ps_ptrs, ps_lens, 4, &desc);
	} else {
		if (pe_VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets && e->session) {
			st = pe_VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets(
			    e->session, ps_cnt, ps_ptrs, ps_lens, 4, NULL, &desc);
		} else {
			st = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
			    kCFAllocatorDefault, ps_cnt, ps_ptrs, ps_lens, 4, NULL, &desc);
		}
	}
	if (st == noErr && desc) {
		e->fmt_desc = desc;
		return noErr;
	}
	vtenc_log("tb375fc-vtenc: FormatDesc create failed codec=%u ps=%zu st=%d",
	    e->codec_id, ps_cnt, (int)st);
	return st ? st : kVTVideoEncoderMalfunctionErr;
}

/* ---- BGRA -> NV12 fallback converter (BT.709 video range) ---- */
static void
bgra_to_nv12(const uint8_t *bgra, size_t bpr, int32_t w, int32_t h, uint8_t *y_dst, uint8_t *uv_dst)
{
	for (int32_t y = 0; y < h; y++) {
		const uint8_t *row = bgra + (size_t)y * bpr;
		uint8_t *yo = y_dst + (size_t)y * (size_t)w;
		for (int32_t x = 0; x < w; x++) {
			int b = row[x * 4 + 0];
			int g = row[x * 4 + 1];
			int r = row[x * 4 + 2];
			int yv = ((47 * r + 157 * g + 16 * b + 128) >> 8) + 16;
			yo[x] = (uint8_t)(yv < 16 ? 16 : (yv > 235 ? 235 : yv));
		}
	}
	for (int32_t y = 0; y < h; y += 2) {
		const uint8_t *r0 = bgra + (size_t)y * bpr;
		const uint8_t *r1 = bgra + (size_t)(y + 1 < h ? y + 1 : y) * bpr;
		uint8_t *uvo = uv_dst + (size_t)(y / 2) * (size_t)w;
		for (int32_t x = 0; x < w; x += 2) {
			int x1 = (x + 1 < w) ? x + 1 : x;
			int b = (r0[x * 4] + r0[x1 * 4] + r1[x * 4] + r1[x1 * 4] + 2) >> 2;
			int g = (r0[x * 4 + 1] + r0[x1 * 4 + 1] + r1[x * 4 + 1] + r1[x1 * 4 + 1] + 2) >> 2;
			int r = (r0[x * 4 + 2] + r0[x1 * 4 + 2] + r1[x * 4 + 2] + r1[x1 * 4 + 2] + 2) >> 2;
			int uv = ((-26 * r - 87 * g + 112 * b + 128) >> 8) + 128;
			int vv = ((112 * r - 102 * g - 10 * b + 128) >> 8) + 128;
			uvo[x]     = (uint8_t)(uv < 16 ? 16 : (uv > 240 ? 240 : uv));
			uvo[x + 1] = (uint8_t)(vv < 16 ? 16 : (vv > 240 ? 240 : vv));
		}
	}
}

static void
venc_hw_close_locked(struct vt_hw_enc *e)
{
	if (e->fd >= 0) {
		if (e->hw_open) {
			(void)ioctl(e->fd, TBVENC_IOC_CLOSE, 0);
			e->hw_open = false;
		}
		close(e->fd);
		e->fd = -1;
	}
}

static OSStatus
venc_hw_ensure_open_locked(struct vt_hw_enc *e)
{
	if (e->hw_open && e->fd >= 0) return noErr;
	if (e->width < 64 || e->height < 64 || e->width > 4352 || e->height > 3200)
		return kVTParameterErr;

	if (!e->bs_buf) {
		e->bs_buf = malloc(VTENC_BS_CAP);
		if (!e->bs_buf) return kVTAllocationFailedErr;
		e->bs_cap = VTENC_BS_CAP;
	}

	if (e->fd < 0) {
		e->fd = open("/dev/hakios-venc", O_RDWR);
		if (e->fd < 0) {
			vtenc_log("tb375fc-vtenc: open /dev/hakios-venc failed errno=%d", errno);
			return kVTVideoEncoderNotAvailableNowErr;
		}
	}

	struct tbvenc_open_req oreq;
	memset(&oreq, 0, sizeof(oreq));
	oreq.codec_id = e->codec_id;
	oreq.width    = (uint32_t)e->width;
	oreq.height   = (uint32_t)e->height;
	oreq.fps      = e->fps ? e->fps : 30u;
	oreq.bitrate  = e->bitrate;
	oreq.gop_size = e->gop_size ? e->gop_size : oreq.fps;
	oreq.profile  = e->profile;
	oreq.level    = e->level;
	oreq.flags    = 2u; /* do not prepend SPS/PPS inside IDR since AVCC/HVCC carries FormatDesc */

	if (ioctl(e->fd, TBVENC_IOC_OPEN, &oreq) < 0) {
		int err = errno;
		vtenc_log("tb375fc-vtenc: IOC_OPEN codec=%u %dx%d failed errno=%d",
		    e->codec_id, e->width, e->height, err);
		close(e->fd);
		e->fd = -1;
		return (err == EBUSY) ? kVTVideoEncoderNotAvailableNowErr : kVTVideoEncoderMalfunctionErr;
	}

	e->hw_open = true;
	e->hdr_len = 0;
	if (oreq.hdr_len > 0 && oreq.hdr_len <= sizeof(e->hdr_buf)) {
		struct tbvenc_hdr_req hreq;
		memset(&hreq, 0, sizeof(hreq));
		hreq.dst_bs = (uint64_t)(uintptr_t)e->hdr_buf;
		hreq.bs_cap = (uint32_t)sizeof(e->hdr_buf);
		if (ioctl(e->fd, TBVENC_IOC_GET_HDR, &hreq) == 0 && hreq.bs_len > 0) {
			e->hdr_len = hreq.bs_len;
			(void)build_format_desc_from_annexb(e, e->hdr_buf, e->hdr_len);
		}
	}

	vtenc_log("tb375fc-vtenc: HW OPEN codec=%u (%c%c%c%c) %dx%d fps=%u bps=%u gop=%u hdr=%zu",
	    e->codec_id,
	    (e->codec_fourcc >> 24) & 0xff, (e->codec_fourcc >> 16) & 0xff,
	    (e->codec_fourcc >> 8) & 0xff, e->codec_fourcc & 0xff,
	    e->width, e->height, oreq.fps, oreq.bitrate, oreq.gop_size, e->hdr_len);
	return noErr;
}

/* ---- CMBaseClass callbacks ---- */
static void
venc_invalidate(CMBaseObjectRef obj)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(obj);
	if (!e || !e->lock_inited) return;
	pthread_mutex_lock(&e->lock);
	if (!e->invalidated) {
		e->invalidated = true;
		if (e->frames_out > 0) {
			double avg_ms = (double)e->tot_hw_us / (1000.0 * (double)e->frames_out);
			vtenc_log("tb375fc-vtenc: session close codec=%u %dx%d frames=%u avg=%.2fms (%.1f fps)",
			    e->codec_id, e->width, e->height, e->frames_out,
			    avg_ms, avg_ms > 0.0 ? (1000.0 / avg_ms) : 0.0);
		}
		venc_hw_close_locked(e);
		e->session = NULL;
	}
	pthread_mutex_unlock(&e->lock);
}

static void
venc_finalize(CMBaseObjectRef obj)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(obj);
	if (!e) return;
	venc_invalidate(obj);
	if (e->fmt_desc) { CFRelease(e->fmt_desc); e->fmt_desc = NULL; }
	free(e->bs_buf);   e->bs_buf = NULL;   e->bs_cap = 0;
	free(e->nv12_buf); e->nv12_buf = NULL; e->nv12_cap = 0;
	if (e->lock_inited) {
		pthread_mutex_destroy(&e->lock);
		e->lock_inited = false;
	}
}

static CFStringRef
venc_copy_debug_desc(CMBaseObjectRef obj)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(obj);
	if (!e) return CFSTR("MT6897 HW VENC");
	return CFStringCreateWithFormat(kCFAllocatorDefault, NULL,
	    CFSTR("MT6897 HW VENC codec=%u %dx%d frames=%u"),
	    e->codec_id, e->width, e->height, e->frames_out);
}

static bool
cf_read_double(CFTypeRef val, double *out)
{
	if (!val || CFGetTypeID(val) != CFNumberGetTypeID()) return false;
	return CFNumberGetValue((CFNumberRef)val, kCFNumberFloat64Type, out);
}

static OSStatus
venc_apply_one_prop_locked(struct vt_hw_enc *e, CFStringRef key, CFTypeRef val)
{
	if (!key) return kVTParameterErr;
	if (CFEqual(key, CFSTR("AverageBitRate"))) {
		double d = 0;
		if (cf_read_double(val, &d) && d > 0) e->bitrate = (uint32_t)d;
		return noErr;
	}
	if (CFEqual(key, CFSTR("ExpectedFrameRate"))) {
		double d = 0;
		if (cf_read_double(val, &d) && d >= 1.0 && d <= 240.0) e->fps = (uint32_t)(d + 0.5);
		return noErr;
	}
	if (CFEqual(key, CFSTR("MaxKeyFrameInterval"))) {
		double d = 0;
		if (cf_read_double(val, &d) && d >= 1.0) e->gop_size = (uint32_t)d;
		return noErr;
	}
	if (CFEqual(key, CFSTR("MaxKeyFrameIntervalDuration"))) {
		double d = 0;
		if (cf_read_double(val, &d) && d > 0.0) {
			uint32_t fps = e->fps ? e->fps : 30u;
			uint32_t g = (uint32_t)(d * (double)fps + 0.5);
			e->gop_size = g ? g : 1u;
		}
		return noErr;
	}
	if (CFEqual(key, CFSTR("RealTime"))) {
		e->realtime = (val == kCFBooleanTrue);
		return noErr;
	}
	if (CFEqual(key, CFSTR("AllowFrameReordering"))) {
		return noErr; /* IPPP zero-reorder; accept cleanly */
	}
	if (CFEqual(key, CFSTR("ProfileLevel"))) {
		if (val && CFGetTypeID(val) == CFStringGetTypeID()) {
			CFStringRef s = (CFStringRef)val;
			if (CFStringFind(s, CFSTR("Main10"), 0).location != kCFNotFound)
				return kVTPropertyNotSupportedErr; /* 8-bit 4:2:0 HW path only */
			if (e->codec_id == TBVENC_CODEC_H264) {
				if (CFStringFind(s, CFSTR("Baseline"), 0).location != kCFNotFound) e->profile = 0u;
				else if (CFStringFind(s, CFSTR("Main"), 0).location != kCFNotFound) e->profile = 2u;
				else e->profile = 4u; /* High */
			} else {
				e->profile = 1u; /* HEVC Main */
			}
		}
		return noErr;
	}
	if (CFEqual(key, CFSTR("H264EntropyMode")) ||
	    CFEqual(key, CFSTR("DataRateLimits")) ||
	    CFEqual(key, CFSTR("Quality")) ||
	    CFEqual(key, CFSTR("MaxFrameDelayCount")) ||
	    CFEqual(key, CFSTR("AllowOpenGOP")) ||
	    CFEqual(key, CFSTR("ColorPrimaries")) ||
	    CFEqual(key, CFSTR("TransferFunction")) ||
	    CFEqual(key, CFSTR("YCbCrMatrix")) ||
	    CFEqual(key, CFSTR("PixelAspectRatio")) ||
	    CFEqual(key, CFSTR("CleanAperture")) ||
	    CFEqual(key, CFSTR("PrioritizeEncodingSpeedOverQuality")) ||
	    CFEqual(key, CFSTR("ConstantBitRate"))) {
		return noErr;
	}
	return kVTPropertyNotSupportedErr;
}

static OSStatus
venc_copy_property(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *val_out)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(obj);
	if (!e || !key || !val_out) return kVTParameterErr;

	if (CFEqual(key, CFSTR("UsingHardwareAcceleratedVideoEncoder"))) {
		*(CFTypeRef *)val_out = CFRetain(kCFBooleanTrue);
		return noErr;
	}
	if (CFEqual(key, CFSTR("AllowFrameReordering"))) {
		*(CFTypeRef *)val_out = CFRetain(kCFBooleanFalse);
		return noErr;
	}
	if (CFEqual(key, CFSTR("RealTime"))) {
		*(CFTypeRef *)val_out = CFRetain(e->realtime ? kCFBooleanTrue : kCFBooleanFalse);
		return noErr;
	}
	if (CFEqual(key, CFSTR("AverageBitRate"))) {
		int32_t v = (int32_t)(e->bitrate ? e->bitrate : 8000000u);
		*(CFTypeRef *)val_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &v);
		return noErr;
	}
	if (CFEqual(key, CFSTR("ExpectedFrameRate"))) {
		int32_t v = (int32_t)(e->fps ? e->fps : 30u);
		*(CFTypeRef *)val_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &v);
		return noErr;
	}
	if (CFEqual(key, CFSTR("MaxKeyFrameInterval"))) {
		int32_t v = (int32_t)(e->gop_size ? e->gop_size : 30u);
		*(CFTypeRef *)val_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &v);
		return noErr;
	}
	if (CFEqual(key, CFSTR("MaxFrameDelayCount"))) {
		int32_t v = 0;
		*(CFTypeRef *)val_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &v);
		return noErr;
	}
	return kVTPropertyNotSupportedErr;
}

static OSStatus
venc_set_property(CMBaseObjectRef obj, CFStringRef key, CFTypeRef val)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(obj);
	if (!e) return kVTInvalidSessionErr;
	pthread_mutex_lock(&e->lock);
	OSStatus st = venc_apply_one_prop_locked(e, key, val);
	pthread_mutex_unlock(&e->lock);
	return st;
}

/* ---- VTVideoEncoderClass v3 callbacks ---- */
static OSStatus
venc_start_session(VTVideoEncoderRef enc, VTEncoderSessionRef session,
    CMVideoDimensions dims, CFDictionaryRef encoder_spec)
{
	(void)encoder_spec;
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(
	    pe_VTVideoEncoderGetCMBaseObject(enc));
	if (!e || !session) return kVTParameterErr;

	if (dims.width < 64 || dims.height < 64 || dims.width > 4352 || dims.height > 3200)
		return kVTParameterErr;

	pthread_mutex_lock(&e->lock);
	e->session = session;
	e->width   = dims.width;
	e->height  = dims.height;
	e->fps     = 30u;
	e->gop_size = 30u;
	e->bitrate = 0u;
	e->frames_out = 0u;
	e->tot_hw_us = 0u;
	pthread_mutex_unlock(&e->lock);

	/* Advertise NV12 video/full range pixel formats to VideoToolbox pixel transfer */
	int32_t fmts[2] = {
		kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
		kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
	};
	CFNumberRef n_fmt0 = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmts[0]);
	CFNumberRef n_fmt1 = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmts[1]);
	const void *fmt_arr[2] = { n_fmt0, n_fmt1 };
	CFArrayRef arr_fmts = CFArrayCreate(kCFAllocatorDefault, fmt_arr, 2, &kCFTypeArrayCallBacks);
	CFNumberRef n_w = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &dims.width);
	CFNumberRef n_h = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &dims.height);
	CFDictionaryRef empty_ios = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	const void *keys[] = {
		kCVPixelBufferPixelFormatTypeKey,
		kCVPixelBufferWidthKey,
		kCVPixelBufferHeightKey,
		kCVPixelBufferIOSurfacePropertiesKey,
	};
	const void *vals[] = { arr_fmts, n_w, n_h, empty_ios };
	CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 4,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	OSStatus st = pe_VTEncoderSessionSetPixelBufferAttributes(session, attrs);

	CFRelease(attrs);
	CFRelease(empty_ios);
	CFRelease(n_h);
	CFRelease(n_w);
	CFRelease(arr_fmts);
	CFRelease(n_fmt1);
	CFRelease(n_fmt0);

	if (st != noErr)
		vtenc_log("tb375fc-vtenc: SetPixelBufferAttributes failed st=%d", (int)st);
	return st;
}

static OSStatus
venc_prepare_to_encode(VTVideoEncoderRef enc)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(
	    pe_VTVideoEncoderGetCMBaseObject(enc));
	if (!e) return kVTInvalidSessionErr;
	pthread_mutex_lock(&e->lock);
	OSStatus st = e->invalidated ? kVTInvalidSessionErr : venc_hw_ensure_open_locked(e);
	pthread_mutex_unlock(&e->lock);
	return st;
}

struct set_props_ctx {
	struct vt_hw_enc *e;
};

static void
set_props_applier(const void *key, const void *val, void *ctx)
{
	struct set_props_ctx *c = (struct set_props_ctx *)ctx;
	if (key && CFGetTypeID(key) == CFStringGetTypeID())
		(void)venc_apply_one_prop_locked(c->e, (CFStringRef)key, (CFTypeRef)val);
}

static OSStatus
venc_set_properties(VTVideoEncoderRef enc, CFDictionaryRef props)
{
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(
	    pe_VTVideoEncoderGetCMBaseObject(enc));
	if (!e) return kVTInvalidSessionErr;
	if (!props) return noErr;
	pthread_mutex_lock(&e->lock);
	struct set_props_ctx ctx = { e };
	CFDictionaryApplyFunction(props, set_props_applier, &ctx);
	pthread_mutex_unlock(&e->lock);
	return noErr;
}

static OSStatus
venc_copy_supported_props(VTVideoEncoderRef enc, CFDictionaryRef *dict_out)
{
	(void)enc;
	if (!dict_out) return noErr;
	static CFDictionaryRef props;
	if (!props) {
		CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const void *keys[] = {
			CFSTR("UsingHardwareAcceleratedVideoEncoder"),
			CFSTR("AverageBitRate"),
			CFSTR("ExpectedFrameRate"),
			CFSTR("MaxKeyFrameInterval"),
			CFSTR("MaxKeyFrameIntervalDuration"),
			CFSTR("AllowFrameReordering"),
			CFSTR("RealTime"),
			CFSTR("ProfileLevel"),
			CFSTR("H264EntropyMode"),
			CFSTR("DataRateLimits"),
			CFSTR("Quality"),
			CFSTR("MaxFrameDelayCount"),
			CFSTR("PrioritizeEncodingSpeedOverQuality"),
		};
		const size_t nk = sizeof(keys) / sizeof(keys[0]);
		const void *vals[13];
		for (size_t i = 0; i < nk; i++) vals[i] = empty;
		props = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, (CFIndex)nk,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFRelease(empty);
	}
	*dict_out = (CFDictionaryRef)CFRetain(props);
	return noErr;
}

static OSStatus
venc_encode_frame(VTVideoEncoderRef enc, VTEncoderFrameRef frame_ref,
    CVImageBufferRef image_buf, CMTime pts, CMTime duration,
    CFDictionaryRef frame_props, uint32_t *info_flags_out)
{
	if (info_flags_out) *info_flags_out = 0;
	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(
	    pe_VTVideoEncoderGetCMBaseObject(enc));
	if (!e) return kVTInvalidSessionErr;

	pthread_mutex_lock(&e->lock);
	if (e->invalidated || !e->session) {
		pthread_mutex_unlock(&e->lock);
		return kVTInvalidSessionErr;
	}
	OSStatus st = venc_hw_ensure_open_locked(e);
	if (st != noErr) {
		pthread_mutex_unlock(&e->lock);
		return st;
	}
	if (!image_buf) {
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTParameterErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	uint32_t enc_flags = 0;
	if (frame_props) {
		CFTypeRef fk = CFDictionaryGetValue(frame_props, CFSTR("ForceKeyFrame"));
		if (fk == kCFBooleanTrue) enc_flags |= 1u;
	}

	CVPixelBufferRef pb = (CVPixelBufferRef)image_buf;
	OSType pfmt = CVPixelBufferGetPixelFormatType(pb);
	if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	const uint8_t *src_y = NULL, *src_uv = NULL;
	uint32_t y_stride = 0, uv_stride = 0;
	if ((pfmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
	     pfmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) &&
	    CVPixelBufferGetPlaneCount(pb) >= 2) {
		src_y     = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
		src_uv    = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
		y_stride  = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
		uv_stride = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
	} else if (pfmt == kCVPixelFormatType_32BGRA) {
		size_t y_sz = (size_t)e->width * (size_t)e->height;
		size_t need = y_sz + y_sz / 2u;
		if (e->nv12_cap < need) {
			uint8_t *nb = realloc(e->nv12_buf, need);
			if (!nb) {
				CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
				pthread_mutex_unlock(&e->lock);
				return kVTAllocationFailedErr;
			}
			e->nv12_buf = nb;
			e->nv12_cap = need;
		}
		const uint8_t *bgra = (const uint8_t *)CVPixelBufferGetBaseAddress(pb);
		size_t bpr = CVPixelBufferGetBytesPerRow(pb);
		bgra_to_nv12(bgra, bpr, e->width, e->height, e->nv12_buf, e->nv12_buf + y_sz);
		src_y = e->nv12_buf;
		src_uv = e->nv12_buf + y_sz;
		y_stride = (uint32_t)e->width;
		uv_stride = (uint32_t)e->width;
	} else {
		CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
		vtenc_log("tb375fc-vtenc: unsupported pixel format 0x%08x", (unsigned)pfmt);
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTPixelTransferNotSupportedErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	struct tbvenc_encode_req ereq;
	memset(&ereq, 0, sizeof(ereq));
	ereq.src_y     = (uint64_t)(uintptr_t)src_y;
	ereq.src_uv    = (uint64_t)(uintptr_t)src_uv;
	ereq.y_stride  = y_stride;
	ereq.uv_stride = uv_stride;
	ereq.dst_bs    = (uint64_t)(uintptr_t)e->bs_buf;
	ereq.bs_cap    = (uint32_t)e->bs_cap;
	ereq.flags     = enc_flags;
	ereq.timestamp = (pts.timescale > 0) ? (uint64_t)((pts.value * 1000000LL) / pts.timescale) : 0ULL;

	int r = ioctl(e->fd, TBVENC_IOC_ENCODE, &ereq);
	CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);

	if (r < 0 || ereq.bs_len == 0 || ereq.bs_len > e->bs_cap) {
		vtenc_log("tb375fc-vtenc: IOC_ENCODE fail r=%d errno=%d len=%u", r, errno, ereq.bs_len);
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	/* Split Annex-B output (handles both single-slice H.264 and multi-slice HEVC) */
	struct nal_span nals[256];
	size_t n_nals = split_annexb_nals(e->bs_buf, ereq.bs_len, nals, 256);
	if (!e->fmt_desc)
		(void)build_format_desc_from_annexb(e, e->bs_buf, ereq.bs_len);

	size_t avcc_len = 0;
	bool is_key = (ereq.is_keyframe != 0);
	for (size_t i = 0; i < n_nals; i++) {
		if (is_param_set_nal(e->codec_id, nals[i].ptr[0])) continue;
		if (is_idr_nal(e->codec_id, nals[i].ptr[0])) is_key = true;
		avcc_len += 4u + nals[i].len;
	}

	if (!e->fmt_desc || avcc_len == 0) {
		vtenc_log("tb375fc-vtenc: empty frame or missing FormatDesc nals=%zu avcc=%zu", n_nals, avcc_len);
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	CMBlockBufferRef bb = NULL;
	OSStatus bst = pe_VTEncoderSessionCreateCMBlockBuffer(e->session, avcc_len, &bb);
	if (bst != noErr || !bb) {
		bst = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, avcc_len,
		    kCFAllocatorDefault, NULL, 0, avcc_len, kCMBlockBufferAssureMemoryNowFlag, &bb);
	}
	if (bst != noErr || !bb) {
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTAllocationFailedErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	char *dst_ptr = NULL;
	size_t dst_avail = 0;
	bool copied = false;
	if (CMBlockBufferGetDataPointer(bb, 0, &dst_avail, NULL, &dst_ptr) == kCMBlockBufferNoErr &&
	    dst_avail >= avcc_len && dst_ptr != NULL) {
		size_t off = 0;
		for (size_t i = 0; i < n_nals; i++) {
			if (is_param_set_nal(e->codec_id, nals[i].ptr[0])) continue;
			uint32_t nl = (uint32_t)nals[i].len;
			dst_ptr[off + 0] = (char)((nl >> 24) & 0xff);
			dst_ptr[off + 1] = (char)((nl >> 16) & 0xff);
			dst_ptr[off + 2] = (char)((nl >> 8) & 0xff);
			dst_ptr[off + 3] = (char)(nl & 0xff);
			memcpy(dst_ptr + off + 4, nals[i].ptr, nl);
			off += 4u + nl;
		}
		copied = true;
	} else {
		size_t off = 0;
		copied = true;
		for (size_t i = 0; i < n_nals; i++) {
			if (is_param_set_nal(e->codec_id, nals[i].ptr[0])) continue;
			uint32_t nl = (uint32_t)nals[i].len;
			uint8_t lhdr[4] = { (uint8_t)(nl >> 24), (uint8_t)(nl >> 16), (uint8_t)(nl >> 8), (uint8_t)nl };
			if (CMBlockBufferReplaceDataBytes(lhdr, bb, off, 4) != kCMBlockBufferNoErr ||
			    CMBlockBufferReplaceDataBytes(nals[i].ptr, bb, off + 4, nl) != kCMBlockBufferNoErr) {
				copied = false;
				break;
			}
			off += 4u + nl;
		}
	}

	if (!copied) {
		CFRelease(bb);
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	CMSampleTimingInfo timing;
	timing.duration = duration;
	timing.presentationTimeStamp = pts;
	timing.decodeTimeStamp = pts; /* IPPP zero-B-frame: DTS == PTS */

	CMSampleBufferRef sbuf = NULL;
	OSStatus sst = CMSampleBufferCreateReady(kCFAllocatorDefault, bb, e->fmt_desc,
	    1, 1, &timing, 1, &avcc_len, &sbuf);
	CFRelease(bb);
	if (sst != noErr || !sbuf) {
		vtenc_log("tb375fc-vtenc: CMSampleBufferCreateReady fail st=%d", (int)sst);
		pe_VTEncoderSessionEmitEncodedFrame(e->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&e->lock);
		return noErr;
	}

	CFArrayRef att_arr = CMSampleBufferGetSampleAttachmentsArray(sbuf, true);
	if (att_arr && CFArrayGetCount(att_arr) > 0) {
		CFMutableDictionaryRef att = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(att_arr, 0);
		if (att) {
			CFDictionarySetValue(att, kCMSampleAttachmentKey_NotSync,
			    is_key ? kCFBooleanFalse : kCFBooleanTrue);
			CFDictionarySetValue(att, kCMSampleAttachmentKey_DependsOnOthers,
			    is_key ? kCFBooleanFalse : kCFBooleanTrue);
		}
	}

	e->frames_out++;
	e->tot_hw_us += ereq.encode_us;
	if (e->frames_out == 1) {
		vtenc_log("tb375fc-vtenc: first HW frame codec=%u %dx%d avcc=%zuB key=%d hw=%uus nals=%zu",
		    e->codec_id, e->width, e->height, avcc_len, is_key ? 1 : 0, ereq.encode_us, n_nals);
	}

	VTEncoderSessionRef sess = e->session;
	pthread_mutex_unlock(&e->lock);

	OSStatus est = pe_VTEncoderSessionEmitEncodedFrame(sess, frame_ref, noErr, 0, sbuf);
	CFRelease(sbuf);
	return est;
}

static OSStatus
venc_complete_frames(VTVideoEncoderRef enc)
{
	(void)enc;
	/* All frames are emitted synchronously inside EncodeFrame (IPPP zero-reorder). */
	return noErr;
}

static const struct cm_base_class_enc g_enc_base_class = {
	.version              = 1,
	.derived_storage_size = sizeof(struct vt_hw_enc),
	.init                 = NULL,
	.invalidate           = venc_invalidate,
	.finalize             = venc_finalize,
	.copy_debug_desc      = venc_copy_debug_desc,
	.copy_property        = venc_copy_property,
	.set_property         = venc_set_property,
};

static const struct vt_encoder_class g_enc_class = {
	.version                 = 3,
	.start_session           = venc_start_session,
	.encode_frame            = venc_encode_frame,
	.complete_frames         = venc_complete_frames,
	.copy_supported_props    = venc_copy_supported_props,
	.set_properties          = venc_set_properties,
	.reserved6               = NULL,
	.prepare_to_encode       = venc_prepare_to_encode,
	.begin_pass              = NULL,
	.end_pass                = NULL,
	.reserved10              = NULL,
	.reserved11              = NULL,
	.reserved12              = NULL,
	.reserved13              = NULL,
	.reserved14              = NULL,
	.reserved15              = NULL,
	.reserved16              = NULL,
	.start_tile_session      = NULL,
	.prepare_to_encode_tiles = NULL,
	.encode_tile             = NULL,
	.complete_tiles          = NULL,
	.reserved21              = NULL,
};

static const struct cm_derived_vtable_enc g_enc_vtable = {
	.reserved = 0,
	.base     = &g_enc_base_class,
	.derived  = &g_enc_class,
};

static OSStatus
hakios_venc_create_instance(uint32_t codec_type, CFAllocatorRef allocator, VTVideoEncoderRef *encoder_out)
{
	if (!encoder_out) return kVTParameterErr;
	*encoder_out = NULL;
	if (!fourcc_to_tbvenc(codec_type))
		return kVTVideoEncoderNotAvailableNowErr;

	void *obj = NULL;
	OSStatus st = pe_CMDerivedObjectCreate(allocator, &g_enc_vtable, pe_VTVideoEncoderGetClassID(), &obj);
	if (st != noErr || !obj)
		return st ? st : kVTAllocationFailedErr;

	struct vt_hw_enc *e = (struct vt_hw_enc *)pe_CMBaseObjectGetDerivedStorage(
	    pe_VTVideoEncoderGetCMBaseObject((VTVideoEncoderRef)obj));
	memset(e, 0, sizeof(*e));
	pthread_mutex_init(&e->lock, NULL);
	e->lock_inited  = true;
	e->codec_fourcc = codec_type;
	e->codec_id     = fourcc_to_tbvenc(codec_type);
	e->fd           = -1;

	*encoder_out = (VTVideoEncoderRef)obj;
	return noErr;
}

int
tb375fc_vt_venc_register(void)
{
	static int registered = 0;
	if (registered) return 0;

	if (access("/dev/hakios-venc", R_OK | W_OK) != 0) {
		vtenc_log("tb375fc-vtenc: /dev/hakios-venc not accessible (errno=%d); skipped", errno);
		return -1;
	}

	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW | RTLD_GLOBAL);
	if (!vt || !cm) {
		vtenc_log("tb375fc-vtenc: dlopen VideoToolbox/CoreMedia failed");
		return -1;
	}

	pe_CMDerivedObjectCreate = dlsym(cm, "CMDerivedObjectCreate");
	pe_CMBaseObjectGetDerivedStorage = dlsym(cm, "CMBaseObjectGetDerivedStorage");
	pe_VTVideoEncoderGetClassID = dlsym(vt, "VTVideoEncoderGetClassID");
	pe_VTVideoEncoderGetCMBaseObject = dlsym(vt, "VTVideoEncoderGetCMBaseObject");
	pe_VTEncoderSessionSetPixelBufferAttributes = dlsym(vt, "VTEncoderSessionSetPixelBufferAttributes");
	pe_VTEncoderSessionCreateCMBlockBuffer = dlsym(vt, "VTEncoderSessionCreateCMBlockBuffer");
	pe_VTEncoderSessionCreateVideoFormatDescription = dlsym(vt, "VTEncoderSessionCreateVideoFormatDescription");
	pe_VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets = dlsym(vt, "VTEncoderSessionCreateVideoFormatDescriptionFromHEVCParameterSets");
	pe_VTEncoderSessionEmitEncodedFrame = dlsym(vt, "VTEncoderSessionEmitEncodedFrame");
	pe_VTRegisterVideoEncoderWithInfo = dlsym(vt, "VTRegisterVideoEncoderWithInfo");

	if (!pe_CMDerivedObjectCreate || !pe_CMBaseObjectGetDerivedStorage ||
	    !pe_VTVideoEncoderGetClassID || !pe_VTVideoEncoderGetCMBaseObject ||
	    !pe_VTEncoderSessionSetPixelBufferAttributes || !pe_VTEncoderSessionCreateCMBlockBuffer ||
	    !pe_VTEncoderSessionEmitEncodedFrame || !pe_VTRegisterVideoEncoderWithInfo) {
		vtenc_log("tb375fc-vtenc: missing VideoToolbox/CoreMedia encoder symbols");
		return -1;
	}

	static const struct {
		uint32_t    fourcc;
		const char *id;
		const char *name;
	} codecs[] = {
		{ 'avc1', "com.hakios.videoencoder.mt6897.h264", "MT6897 H.264 VENC" },
		{ 'hvc1', "com.hakios.videoencoder.mt6897.hevc", "MT6897 HEVC VENC"  },
	};

	int32_t rating = 1000;
	CFNumberRef n_rating = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &rating);
	int ok_cnt = 0;

	for (size_t i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++) {
		CFStringRef cid = CFStringCreateWithCString(kCFAllocatorDefault, codecs[i].id, kCFStringEncodingUTF8);
		CFStringRef cname = CFStringCreateWithCString(kCFAllocatorDefault, codecs[i].name, kCFStringEncodingUTF8);
		const void *keys[] = {
			CFSTR("VTIsHardwareAccelerated"),
			CFSTR("CMClassImplementationID"),
			CFSTR("VTRating"),
			CFSTR("EncoderName"),
			CFSTR("IsHardwareAccelerated"),
			CFSTR("PerformanceRating"),
		};
		const void *vals[] = {
			kCFBooleanTrue,
			cid,
			n_rating,
			cname,
			kCFBooleanTrue,
			n_rating,
		};
		CFDictionaryRef info = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 6,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		OSStatus st = pe_VTRegisterVideoEncoderWithInfo(codecs[i].fourcc, info, (void *)hakios_venc_create_instance);
		CFRelease(info);
		CFRelease(cname);
		CFRelease(cid);
		if (st == noErr) ok_cnt++;
		else vtenc_log("tb375fc-vtenc: register %s failed st=%d", codecs[i].id, (int)st);
	}
	CFRelease(n_rating);

	registered = 1;
	vtenc_log("tb375fc-vtenc: registered %d/2 MT6897 HW VideoToolbox encoders (avc1/hvc1)", ok_cnt);
	return ok_cnt > 0 ? 0 : -1;
}

#ifndef TB375FC_VT_NO_CTOR
__attribute__((constructor))
static void
tb375fc_vt_venc_ctor(void)
{
#ifndef TB375FC_VT_ANY_PROC
	const char *name = getprogname();
	if (!name || strcmp(name, "mediaserverd") != 0)
		return;
#endif
	(void)tb375fc_vt_venc_register();
}
#endif
