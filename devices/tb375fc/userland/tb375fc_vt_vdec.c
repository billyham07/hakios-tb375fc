/*
 * tb375fc_vt_vdec.c: iPadOS 16.5 VideoToolbox hardware video decoder plugin
 * backed by MT6897 VCP + VDEC (/dev/hakios-vdec).
 *
 * Registered inside mediaserverd (com.apple.coremedia.decompressionsession) via
 * VTRegisterVideoDecoderWithInfo for H.264 ('avc1'), HEVC ('hvc1'/'hev1'),
 * VP9 ('vp09'), and AV1 ('av01'), so AVFoundation / AVPlayer / Safari / Photos /
 * VTDecompressionSession automatically accelerate 8-bit 4:2:0 decode up to 4K60
 * on the MT6897 hardware decoder.
 *
 * VTVideoDecoderClass v3 & CMBaseClass v1 vtable layouts verified against
 * iPadOS 16.5 (20F66) VCPHEVC.videocodec, AV1SW.videodecoder, and VideoToolbox.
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

/* ---- /dev/hakios-vdec ioctl ABI (matches tb375fc_vcp.h) ---- */
#define TBVDEC_CODEC_H264 1u
#define TBVDEC_CODEC_HEVC 2u
#define TBVDEC_CODEC_VP9  5u
#define TBVDEC_CODEC_AV1  12u

struct tbvdec_open_req {
	uint32_t codec_id;
	uint32_t reserved;
};

struct tbvdec_decode_req {
	uint64_t bs_ptr;
	uint32_t bs_len;
	uint32_t flags;
	uint64_t timestamp;
	uint32_t pic_w;
	uint32_t pic_h;
	uint32_t buf_w;
	uint32_t buf_h;
	uint32_t fourcc;
	uint32_t dpb_sz;
	uint32_t disp_ready;
	uint32_t status;
};

struct tbvdec_frame_req {
	uint64_t dst_y;
	uint64_t dst_uv;
	uint32_t y_cap;
	uint32_t uv_cap;
	uint64_t timestamp;
	uint32_t pic_w;
	uint32_t pic_h;
	uint32_t buf_w;
	uint32_t buf_h;
	uint32_t y_crc32;
	uint32_t uv_crc32;
	uint32_t frame_type;
	uint32_t remaining;
};

#define TBVDEC_IOC_OPEN  _IOW('V', 1, struct tbvdec_open_req)
#define TBVDEC_IOC_DECODE _IOWR('V', 2, struct tbvdec_decode_req)
#define TBVDEC_IOC_DRAIN _IOR('V', 3, uint32_t)
#define TBVDEC_IOC_FRAME _IOWR('V', 4, struct tbvdec_frame_req)
#define TBVDEC_IOC_CLOSE _IO('V', 5)

/* ---- VideoToolbox / CoreMedia internal ABI ---- */
typedef const void *CMBaseClassID;
typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueVTVideoDecoder *VTVideoDecoderRef;
typedef struct OpaqueVTDecoderSession *VTDecoderSessionRef;
typedef void *VTDecoderFrameRef;

#define kVTPropertyNotSupportedErr            (-12900)
#define kVTParameterErr                       (-12902)
#define kVTInvalidSessionErr                  (-12903)
#define kVTAllocationFailedErr                (-12904)
#define kVTVideoDecoderMalfunctionErr         (-12906)
#define kVTVideoDecoderUnsupportedDataFormat  (-12910)
#define kVTVideoDecoderBadDataErr             (-12909)
#define kVTDecodeInfo_FrameDropped            (2u)

struct cm_base_class {
	uintptr_t version;              /* 1 */
	size_t    derived_storage_size;
	void    (*init)(CMBaseObjectRef);
	void    (*invalidate)(CMBaseObjectRef);
	void    (*finalize)(CMBaseObjectRef);
	CFStringRef (*copy_debug_desc)(CMBaseObjectRef);
	OSStatus (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
};

struct vt_decoder_class {
	uintptr_t version;              /* 3 */
	OSStatus (*begin_session)(VTVideoDecoderRef, VTDecoderSessionRef, CMVideoFormatDescriptionRef);
	OSStatus (*decode_frame)(VTVideoDecoderRef, VTDecoderFrameRef, CMSampleBufferRef, uint32_t, uint32_t *);
	OSStatus (*copy_supported_props)(VTVideoDecoderRef, CFDictionaryRef *);
	void     *reserved4;
	void     *reserved5;
	Boolean  (*can_accept_format)(VTVideoDecoderRef, CMVideoFormatDescriptionRef);
	OSStatus (*finish_delayed_frames)(VTVideoDecoderRef);
	void     *begin_tile_session;   /* NULL: leave tiled HEIC to VCPHEVC */
	void     *decode_tile;          /* NULL */
	OSStatus (*flush)(VTVideoDecoderRef);
};

struct cm_derived_vtable {
	uintptr_t reserved;             /* 0 */
	const struct cm_base_class    *base;
	const struct vt_decoder_class *derived;
};

/* Resolved VideoToolbox & CoreMedia symbols */
static OSStatus (*p_CMDerivedObjectCreate)(CFAllocatorRef, const struct cm_derived_vtable *, CMBaseClassID, void **);
static void *(*p_CMBaseObjectGetDerivedStorage)(CMBaseObjectRef);
static CMBaseClassID (*p_VTVideoDecoderGetClassID)(void);
static CMBaseObjectRef (*p_VTVideoDecoderGetCMBaseObject)(VTVideoDecoderRef);
static OSStatus (*p_VTDecoderSessionSetPixelBufferAttributes)(VTDecoderSessionRef, CFDictionaryRef);
static CVPixelBufferPoolRef (*p_VTDecoderSessionGetPixelBufferPool)(VTDecoderSessionRef);
static OSStatus (*p_VTDecoderSessionEmitDecodedFrame)(VTDecoderSessionRef, VTDecoderFrameRef, OSStatus, uint32_t, CVImageBufferRef);
static OSStatus (*p_VTRegisterVideoDecoderWithInfo)(uint32_t, CFDictionaryRef, void *);

/* ---- Logging (also visible in USB kernel log via kern.tbwifi_note) ---- */
static void
vtlog(const char *fmt, ...)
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

/* ---- Per-decoder instance state ---- */
#define VT_MAX_INFLIGHT 64

struct vt_inflight {
	uint64_t          tag;
	VTDecoderFrameRef frame_ref;
	bool              used;
};

struct vt_hw_dec {
	pthread_mutex_t             lock;
	bool                        lock_inited;
	bool                        invalidated;
	uint32_t                    codec_fourcc;
	uint32_t                    codec_id;
	VTDecoderSessionRef         session;
	CMVideoFormatDescriptionRef fmt_desc;
	int32_t                     width;
	int32_t                     height;
	int                         nal_len_size;
	int                         fd;
	bool                        hw_open;
	bool                        sent_params;
	uint8_t                    *params;
	size_t                      params_len;
	uint8_t                    *bs_buf;
	size_t                      bs_cap;
	uint8_t                    *nv12_buf;
	size_t                      nv12_cap;
	uint8_t                    *last_idr_buf;
	size_t                      last_idr_cap;
	size_t                      last_idr_len;
	bool                        dpb_drained;
	uint64_t                    next_tag;
	struct vt_inflight          inflight[VT_MAX_INFLIGHT];
	uint32_t                    frames_in;
	uint32_t                    frames_out;
	CVPixelBufferPoolRef        local_pool;
	uint32_t                    local_pool_w;
	uint32_t                    local_pool_h;
	uint32_t                    pool_vt_hits;
	uint32_t                    pool_loc_hits;
	uint32_t                    pool_waits;
};

static uint32_t
fourcc_to_tbvdec(uint32_t fcc)
{
	switch (fcc) {
	case 'avc1': return TBVDEC_CODEC_H264;
	case 'hvc1':
	case 'hev1': return TBVDEC_CODEC_HEVC;
	case 'vp09': return TBVDEC_CODEC_VP9;
	case 'av01': return TBVDEC_CODEC_AV1;
	default:     return 0;
	}
}

static bool
ensure_buf(uint8_t **ptr, size_t *cap, size_t need)
{
	if (need <= *cap) return true;
	size_t nc = (need + 65535u) & ~65535u;
	uint8_t *p = realloc(*ptr, nc);
	if (!p) return false;
	*ptr = p;
	*cap = nc;
	return true;
}

static void
inflight_push(struct vt_hw_dec *d, uint64_t tag, VTDecoderFrameRef fref)
{
	for (int i = 0; i < VT_MAX_INFLIGHT; i++) {
		if (!d->inflight[i].used) {
			d->inflight[i].tag = tag;
			d->inflight[i].frame_ref = fref;
			d->inflight[i].used = true;
			return;
		}
	}
	/* Should not happen (DPB <= 16); evict oldest slot 0 */
	d->inflight[0].tag = tag;
	d->inflight[0].frame_ref = fref;
	d->inflight[0].used = true;
}

static bool
inflight_pop_by_tag(struct vt_hw_dec *d, uint64_t tag, VTDecoderFrameRef *out)
{
	if (tag != 0) {
		for (int i = 0; i < VT_MAX_INFLIGHT; i++) {
			if (d->inflight[i].used && d->inflight[i].tag == tag) {
				*out = d->inflight[i].frame_ref;
				d->inflight[i].used = false;
				return true;
			}
		}
	}
	/* Fallback: pop smallest tag (FIFO) */
	int best = -1;
	for (int i = 0; i < VT_MAX_INFLIGHT; i++) {
		if (d->inflight[i].used) {
			if (best < 0 || d->inflight[i].tag < d->inflight[best].tag)
				best = i;
		}
	}
	if (best >= 0) {
		*out = d->inflight[best].frame_ref;
		d->inflight[best].used = false;
		return true;
	}
	return false;
}

static uint32_t
inflight_count(const struct vt_hw_dec *d)
{
	uint32_t n = 0;
	for (int i = 0; i < VT_MAX_INFLIGHT; i++)
		if (d->inflight[i].used) n++;
	return n;
}

static void
inflight_drop_all(struct vt_hw_dec *d)
{
	for (int i = 0; i < VT_MAX_INFLIGHT; i++) {
		if (d->inflight[i].used) {
			VTDecoderFrameRef fref = d->inflight[i].frame_ref;
			d->inflight[i].used = false;
			if (d->session && p_VTDecoderSessionEmitDecodedFrame) {
				p_VTDecoderSessionEmitDecodedFrame(d->session, fref, noErr,
				    kVTDecodeInfo_FrameDropped, NULL);
			}
		}
	}
}

/* Check 8-bit 4:2:0 compatibility from avcC / hvcC / vpcC / av1C atoms if present */
static bool
check_8bit_420(CMVideoFormatDescriptionRef fmt, uint32_t fcc)
{
	CFDictionaryRef atoms = CMFormatDescriptionGetExtension(fmt,
	    kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
	if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID())
		return true;

	if (fcc == 'avc1') {
		CFDataRef avcc = CFDictionaryGetValue(atoms, CFSTR("avcC"));
		if (avcc && CFGetTypeID(avcc) == CFDataGetTypeID() && CFDataGetLength(avcc) >= 4) {
			const uint8_t *p = CFDataGetBytePtr(avcc);
			uint8_t profile = p[1];
			/* Reject High 10 (110), High 4:2:2 (122), High 4:4:4 (244) */
			if (profile == 110 || profile == 122 || profile == 244)
				return false;
		}
	} else if (fcc == 'hvc1' || fcc == 'hev1') {
		CFDataRef hvcc = CFDictionaryGetValue(atoms, CFSTR("hvcC"));
		if (hvcc && CFGetTypeID(hvcc) == CFDataGetTypeID() && CFDataGetLength(hvcc) >= 22) {
			const uint8_t *p = CFDataGetBytePtr(hvcc);
			uint8_t chroma = p[16] & 0x03;
			uint8_t luma_bd = p[17] & 0x07;
			uint8_t chroma_bd = p[18] & 0x07;
			if (chroma != 1 || luma_bd != 0 || chroma_bd != 0)
				return false;
		}
	} else if (fcc == 'av01') {
		CFDataRef av1c = CFDictionaryGetValue(atoms, CFSTR("av1C"));
		if (av1c && CFGetTypeID(av1c) == CFDataGetTypeID() && CFDataGetLength(av1c) >= 4) {
			const uint8_t *p = CFDataGetBytePtr(av1c);
			uint8_t high_bitdepth = (p[2] >> 6) & 1;
			uint8_t seq_profile = (p[1] >> 5) & 7;
			if (high_bitdepth || seq_profile != 0)
				return false;
		}
	}
	return true;
}

static OSStatus
extract_param_sets(struct vt_hw_dec *d, CMVideoFormatDescriptionRef fmt)
{
	free(d->params);
	d->params = NULL;
	d->params_len = 0;
	d->nal_len_size = 0;

	if (d->codec_id == TBVDEC_CODEC_H264) {
		size_t count = 0;
		int nlen = 4;
		OSStatus st = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, NULL, NULL, &count, &nlen);
		if (st != noErr || count == 0)
			return noErr; /* in-band Annex-B or no avcC */
		d->nal_len_size = (nlen >= 1 && nlen <= 4) ? nlen : 4;
		size_t total = 0;
		for (size_t i = 0; i < count; i++) {
			const uint8_t *ps = NULL;
			size_t psz = 0;
			if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &ps, &psz, NULL, NULL) == noErr && ps && psz)
				total += 4 + psz;
		}
		if (total > 0) {
			d->params = malloc(total);
			if (!d->params) return kVTAllocationFailedErr;
			size_t off = 0;
			for (size_t i = 0; i < count; i++) {
				const uint8_t *ps = NULL;
				size_t psz = 0;
				if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, i, &ps, &psz, NULL, NULL) == noErr && ps && psz) {
					d->params[off++] = 0; d->params[off++] = 0;
					d->params[off++] = 0; d->params[off++] = 1;
					memcpy(d->params + off, ps, psz);
					off += psz;
				}
			}
			d->params_len = off;
		}
	} else if (d->codec_id == TBVDEC_CODEC_HEVC) {
		size_t count = 0;
		int nlen = 4;
		OSStatus st = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, 0, NULL, NULL, &count, &nlen);
		if (st != noErr || count == 0)
			return noErr;
		d->nal_len_size = (nlen >= 1 && nlen <= 4) ? nlen : 4;
		size_t total = 0;
		for (size_t i = 0; i < count; i++) {
			const uint8_t *ps = NULL;
			size_t psz = 0;
			if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, i, &ps, &psz, NULL, NULL) == noErr && ps && psz)
				total += 4 + psz;
		}
		if (total > 0) {
			d->params = malloc(total);
			if (!d->params) return kVTAllocationFailedErr;
			size_t off = 0;
			for (size_t i = 0; i < count; i++) {
				const uint8_t *ps = NULL;
				size_t psz = 0;
				if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fmt, i, &ps, &psz, NULL, NULL) == noErr && ps && psz) {
					d->params[off++] = 0; d->params[off++] = 0;
					d->params[off++] = 0; d->params[off++] = 1;
					memcpy(d->params + off, ps, psz);
					off += psz;
				}
			}
			d->params_len = off;
		}
	}
	return noErr;
}

static bool
build_annexb_au(struct vt_hw_dec *d, const uint8_t *src, size_t src_len, size_t *out_len, bool *did_prepend, bool *is_key_out)
{
	if (did_prepend) *did_prepend = false;
	if (is_key_out) *is_key_out = false;
	if (d->codec_id != TBVDEC_CODEC_H264 && d->codec_id != TBVDEC_CODEC_HEVC) {
		if (!ensure_buf(&d->bs_buf, &d->bs_cap, src_len)) return false;
		memcpy(d->bs_buf, src, src_len);
		*out_len = src_len;
		return true;
	}
	if (d->nal_len_size == 0) {
		/* Already Annex-B */
		if (!ensure_buf(&d->bs_buf, &d->bs_cap, src_len)) return false;
		memcpy(d->bs_buf, src, src_len);
		*out_len = src_len;
		return true;
	}

	/* Detect if this AU contains an IDR/IRAP or already includes SPS */
	bool is_key = false;
	bool has_sps = false;
	size_t off = 0;
	int nls = d->nal_len_size;
	size_t nal_count = 0;
	while (off + (size_t)nls <= src_len) {
		uint32_t nlen = 0;
		for (int b = 0; b < nls; b++) nlen = (nlen << 8) | src[off + b];
		off += (size_t)nls;
		if (nlen == 0 || off + nlen > src_len) break;
		uint8_t h0 = src[off];
		if (d->codec_id == TBVDEC_CODEC_H264) {
			uint8_t nt = h0 & 0x1f;
			if (nt == 5) is_key = true;
			if (nt == 7) has_sps = true;
		} else {
			uint8_t nt = (h0 >> 1) & 0x3f;
			if (nt >= 16 && nt <= 21) is_key = true; /* BLA / IDR / CRA */
			if (nt == 33) has_sps = true;
		}
		nal_count++;
		off += nlen;
	}
	if (is_key_out) *is_key_out = is_key;

	bool prepend = (d->params && d->params_len > 0) && (!d->sent_params || (is_key && !has_sps));
	size_t max_need = src_len + nal_count * 4 + (prepend ? d->params_len : 0) + 16;
	if (!ensure_buf(&d->bs_buf, &d->bs_cap, max_need)) return false;

	size_t dst_off = 0;
	if (prepend) {
		memcpy(d->bs_buf + dst_off, d->params, d->params_len);
		dst_off += d->params_len;
		if (did_prepend) *did_prepend = true;
	}

	off = 0;
	while (off + (size_t)nls <= src_len) {
		uint32_t nlen = 0;
		for (int b = 0; b < nls; b++) nlen = (nlen << 8) | src[off + b];
		off += (size_t)nls;
		if (nlen == 0 || off + nlen > src_len) break;
		d->bs_buf[dst_off++] = 0;
		d->bs_buf[dst_off++] = 0;
		d->bs_buf[dst_off++] = 0;
		d->bs_buf[dst_off++] = 1;
		memcpy(d->bs_buf + dst_off, src + off, nlen);
		dst_off += nlen;
		off += nlen;
	}
	*out_len = dst_off;
	return dst_off > 0;
}

static CVPixelBufferRef
alloc_from_capped_pool(struct vt_hw_dec *d, CVPixelBufferPoolRef pool, uint32_t w, uint32_t h)
{
	bool is_4k = ((uint64_t)w * (uint64_t)h >= 3840ULL * 2160ULL);
	bool is_hi = ((uint64_t)w * (uint64_t)h >= 2000ULL * 1500ULL);
	int max_live = is_4k ? 8 : (is_hi ? 10 : 12);
	int max_tries = is_hi ? 150 : 16; /* >=2K/4K: 300ms pacing caps live IOSurfaces (avoids Mali BO OOM) */
	CFNumberRef cap_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &max_live);
	const void *akeys[] = { kCVPixelBufferPoolAllocationThresholdKey };
	const void *avals[] = { cap_num };
	CFDictionaryRef aux = cap_num ? CFDictionaryCreate(kCFAllocatorDefault, akeys, avals, 1,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) : NULL;

	CVPixelBufferRef pb = NULL;
	CVReturn rc = kCVReturnError;
	if (aux) {
		for (int tries = 0; tries < max_tries; tries++) {
			rc = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(kCFAllocatorDefault, pool, aux, &pb);
			if (rc != kCVReturnWouldExceedAllocationThreshold) break;
			d->pool_waits++;
			usleep(2000);
		}
	}
	if (aux) CFRelease(aux);
	if (cap_num) CFRelease(cap_num);

	if (rc != kCVReturnSuccess || pb == NULL) {
		/* Non-blocking fallback if caller holds >max_live frames synchronously */
		rc = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
	}
	if (rc == kCVReturnSuccess && pb != NULL) {
		if (CVPixelBufferGetWidth(pb) == w && CVPixelBufferGetHeight(pb) == h)
			return pb;
		CFRelease(pb);
	}
	return NULL;
}

static CVPixelBufferRef
alloc_output_pb(struct vt_hw_dec *d, uint32_t w, uint32_t h)
{
	CVPixelBufferRef pb = NULL;
	CVPixelBufferPoolRef pool = p_VTDecoderSessionGetPixelBufferPool ?
	    p_VTDecoderSessionGetPixelBufferPool(d->session) : NULL;
	if (pool != NULL) {
		pb = alloc_from_capped_pool(d, pool, w, h);
		if (pb != NULL) {
			d->pool_vt_hits++;
			return pb;
		}
	}
	/* Reusable local IOSurface pool (prevents unbounded IOSurface/GPU texture churn on 4K) */
	if (d->local_pool && (d->local_pool_w != w || d->local_pool_h != h)) {
		CFRelease(d->local_pool);
		d->local_pool = NULL;
	}
	if (!d->local_pool) {
		int iw = (int)w, ih = (int)h;
		int fmt = (int)kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
		CFNumberRef nw = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &iw);
		CFNumberRef nh = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &ih);
		CFNumberRef nf = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &fmt);
		CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const void *pkeys[] = {
			kCVPixelBufferWidthKey, kCVPixelBufferHeightKey,
			kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey
		};
		const void *pvals[] = { nw, nh, nf, empty };
		CFDictionaryRef pattrs = CFDictionaryCreate(kCFAllocatorDefault, pkeys, pvals, 4,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		if (CVPixelBufferPoolCreate(kCFAllocatorDefault, NULL, pattrs, &d->local_pool) == kCVReturnSuccess) {
			d->local_pool_w = w;
			d->local_pool_h = h;
		}
		if (pattrs) CFRelease(pattrs);
		if (empty) CFRelease(empty);
		if (nw) CFRelease(nw);
		if (nh) CFRelease(nh);
		if (nf) CFRelease(nf);
	}
	if (d->local_pool) {
		pb = alloc_from_capped_pool(d, d->local_pool, w, h);
		if (pb != NULL) {
			d->pool_loc_hits++;
			return pb;
		}
	}
	/* Last-resort fallback */
	CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const void *keys[] = { kCVPixelBufferIOSurfacePropertiesKey };
	const void *vals[] = { empty };
	CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 1,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, attrs, &pb);
	if (attrs) CFRelease(attrs);
	if (empty) CFRelease(empty);
	return pb;
}

static OSStatus
pop_and_emit_one(struct vt_hw_dec *d, uint32_t expected_w, uint32_t expected_h)
{
	uint32_t w = expected_w ? expected_w : (uint32_t)d->width;
	uint32_t h = expected_h ? expected_h : (uint32_t)d->height;
	if (w == 0 || h == 0) return kVTVideoDecoderMalfunctionErr;

	CVPixelBufferRef pb = alloc_output_pb(d, w, h);
	if (!pb) return kVTAllocationFailedErr;

	if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
		CFRelease(pb);
		return kVTVideoDecoderMalfunctionErr;
	}

	uint8_t *pb_y  = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
	uint8_t *pb_uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
	size_t pb_ystr  = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
	size_t pb_uvstr = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
	size_t pb_w = CVPixelBufferGetWidth(pb);
	size_t pb_h = CVPixelBufferGetHeight(pb);

	uint32_t y_bytes = w * h;
	uint32_t uv_bytes = w * (h / 2u);
	bool direct = (pb_y != NULL && pb_uv != NULL && pb_w >= w && pb_h >= h &&
	               pb_ystr >= w && pb_uvstr >= w);

	struct tbvdec_frame_req fr;
	memset(&fr, 0, sizeof(fr));
	if (direct) {
		fr.frame_type = 0x80000001u; /* L2-hot strip detile + direct stride copyout */
		fr.y_crc32    = (uint32_t)pb_ystr;
		fr.uv_crc32   = (uint32_t)pb_uvstr;
		fr.dst_y      = (uint64_t)(uintptr_t)pb_y;
		fr.dst_uv     = (uint64_t)(uintptr_t)pb_uv;
		fr.y_cap      = (uint32_t)(pb_ystr * h);
		fr.uv_cap     = (uint32_t)(pb_uvstr * (h / 2u));
	} else {
		fr.frame_type = 0x80000000u; /* skip kernel CRC32 for max FPS */
		if (!ensure_buf(&d->nv12_buf, &d->nv12_cap, (size_t)y_bytes + uv_bytes)) {
			CVPixelBufferUnlockBaseAddress(pb, 0);
			CFRelease(pb);
			return kVTAllocationFailedErr;
		}
		fr.dst_y = (uint64_t)(uintptr_t)d->nv12_buf;
		fr.dst_uv = (uint64_t)(uintptr_t)(d->nv12_buf + y_bytes);
		fr.y_cap = y_bytes;
		fr.uv_cap = uv_bytes;
	}

	int r = ioctl(d->fd, TBVDEC_IOC_FRAME, &fr);
	if (r < 0) {
		int e = errno;
		if (e != EAGAIN) vtlog("tb375fc-vt: IOC_FRAME fail errno=%d %ux%u", e, w, h);
		CVPixelBufferUnlockBaseAddress(pb, 0);
		CFRelease(pb);
		return (e == EAGAIN) ? noErr : kVTVideoDecoderMalfunctionErr;
	}

	if (!direct && pb_y && pb_uv) {
		uint32_t cw = fr.pic_w < pb_w ? fr.pic_w : (uint32_t)pb_w;
		uint32_t ch = fr.pic_h < pb_h ? fr.pic_h : (uint32_t)pb_h;
		const uint8_t *sy = d->nv12_buf;
		const uint8_t *suv = d->nv12_buf + (size_t)fr.pic_w * fr.pic_h;
		for (uint32_t row = 0; row < ch; row++)
			memcpy(pb_y + row * pb_ystr, sy + (size_t)row * fr.pic_w, cw);
		for (uint32_t row = 0; row < ch / 2u; row++)
			memcpy(pb_uv + row * pb_uvstr, suv + (size_t)row * fr.pic_w, cw);
	}
	CVPixelBufferUnlockBaseAddress(pb, 0);

	if (fr.timestamp == 0) {
		/* Re-fed IDR prime frame used only to rebuild DPB after FinishDelayedFrames; discard duplicate */
		CFRelease(pb);
		return noErr;
	}
	VTDecoderFrameRef fref = NULL;
	if (inflight_pop_by_tag(d, fr.timestamp, &fref)) {
		d->frames_out++;
		p_VTDecoderSessionEmitDecodedFrame(d->session, fref, noErr, 0, pb);
	}
	CFRelease(pb);
	return noErr;
}

static void
hw_close_locked(struct vt_hw_dec *d)
{
	if (d->fd >= 0) {
		if (d->hw_open) {
			(void)ioctl(d->fd, TBVDEC_IOC_CLOSE, 0);
			d->hw_open = false;
		}
		close(d->fd);
		d->fd = -1;
	}
	d->sent_params = false;
}

/* ---- CMBaseClass v1 callbacks ---- */
static void
vdec_invalidate(CMBaseObjectRef obj)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(obj);
	if (!d) return;
	if (d->lock_inited) pthread_mutex_lock(&d->lock);
	if (!d->invalidated) {
		d->invalidated = true;
		if (d->frames_in > 0) {
			vtlog("tb375fc-vt: session end fcc=%c%c%c%c %dx%d in=%u out=%u vtp=%u locp=%u waits=%u",
			    (d->codec_fourcc >> 24) & 0xff, (d->codec_fourcc >> 16) & 0xff,
			    (d->codec_fourcc >> 8) & 0xff, d->codec_fourcc & 0xff,
			    d->width, d->height, d->frames_in, d->frames_out,
			    d->pool_vt_hits, d->pool_loc_hits, d->pool_waits);
		}
		inflight_drop_all(d);
		hw_close_locked(d);
		if (d->local_pool) { CFRelease(d->local_pool); d->local_pool = NULL; }
		if (d->fmt_desc) { CFRelease(d->fmt_desc); d->fmt_desc = NULL; }
		free(d->params); d->params = NULL; d->params_len = 0;
		free(d->bs_buf); d->bs_buf = NULL; d->bs_cap = 0;
		free(d->nv12_buf); d->nv12_buf = NULL; d->nv12_cap = 0;
		free(d->last_idr_buf); d->last_idr_buf = NULL; d->last_idr_cap = 0; d->last_idr_len = 0;
		d->dpb_drained = false;
		d->session = NULL;
	}
	if (d->lock_inited) pthread_mutex_unlock(&d->lock);
}

static void
vdec_finalize(CMBaseObjectRef obj)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(obj);
	if (!d) return;
	vdec_invalidate(obj);
	if (d->lock_inited) {
		pthread_mutex_destroy(&d->lock);
		d->lock_inited = false;
	}
}

static CFStringRef
vdec_copy_debug_desc(CMBaseObjectRef obj)
{
	(void)obj;
	return CFRetain(CFSTR("<HakiosMT6897VDEC>"));
}

static OSStatus
vdec_copy_property(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *value_out)
{
	(void)obj; (void)alloc;
	if (!key || !value_out) return kVTParameterErr;
	if (CFEqual(key, CFSTR("UsingHardwareAcceleratedVideoDecoder"))) {
		*(CFTypeRef *)value_out = CFRetain(kCFBooleanTrue);
		return noErr;
	}
	return kVTPropertyNotSupportedErr;
}

static OSStatus
vdec_set_property(CMBaseObjectRef obj, CFStringRef key, CFTypeRef value)
{
	(void)obj; (void)key; (void)value;
	return kVTPropertyNotSupportedErr;
}

/* ---- VTVideoDecoderClass v3 callbacks ---- */
static OSStatus
vdec_begin_session(VTVideoDecoderRef dec, VTDecoderSessionRef session, CMVideoFormatDescriptionRef fmt)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(p_VTVideoDecoderGetCMBaseObject(dec));
	if (!d || !session || !fmt) return kVTParameterErr;

	pthread_mutex_lock(&d->lock);
	if (d->invalidated) {
		pthread_mutex_unlock(&d->lock);
		return kVTInvalidSessionErr;
	}

	CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(fmt);
	uint32_t fcc = CMFormatDescriptionGetMediaSubType(fmt);
	uint32_t cid = fourcc_to_tbvdec(fcc);
	if (!cid || dim.width < 64 || dim.height < 64 || dim.width > 4352 || dim.height > 4352 ||
	    (uint64_t)dim.width * (uint64_t)dim.height > (4096ULL * 2304ULL) ||
	    !check_8bit_420(fmt, fcc)) {
		vtlog("tb375fc-vt: BeginSession reject fcc=%c%c%c%c %dx%d",
		    (fcc >> 24) & 0xff, (fcc >> 16) & 0xff, (fcc >> 8) & 0xff, fcc & 0xff,
		    dim.width, dim.height);
		pthread_mutex_unlock(&d->lock);
		return kVTVideoDecoderUnsupportedDataFormat;
	}

	d->codec_fourcc = fcc;
	d->codec_id = cid;
	d->width = dim.width;
	d->height = dim.height;
	d->session = session;
	if (d->fmt_desc) CFRelease(d->fmt_desc);
	d->fmt_desc = (CMVideoFormatDescriptionRef)CFRetain(fmt);

	OSStatus st = extract_param_sets(d, fmt);
	if (st != noErr) {
		pthread_mutex_unlock(&d->lock);
		return st;
	}

	hw_close_locked(d);
	/* Retry briefly on EBUSY: Photos/AVFoundation often opens a ~190ms preview/poster
	 * decode session 30us before opening the main AVPlayer playback session. */
	int open_err = 0;
	for (int attempt = 0; attempt < 25; attempt++) {
		d->fd = open("/dev/hakios-vdec", O_RDWR);
		if (d->fd >= 0) break;
		open_err = errno;
		if (open_err != EBUSY) break;
		usleep(20000);
	}
	if (d->fd < 0) {
		vtlog("tb375fc-vt: open /dev/hakios-vdec fail errno=%d (SW fallback)", open_err);
		pthread_mutex_unlock(&d->lock);
		return kVTVideoDecoderMalfunctionErr;
	}
	struct tbvdec_open_req oreq = { .codec_id = cid, .reserved = 0 };
	if (ioctl(d->fd, TBVDEC_IOC_OPEN, &oreq) < 0) {
		int e = errno;
		vtlog("tb375fc-vt: IOC_OPEN codec=%u fail errno=%d", cid, e);
		hw_close_locked(d);
		pthread_mutex_unlock(&d->lock);
		return kVTVideoDecoderMalfunctionErr;
	}
	d->hw_open = true;
	d->sent_params = false;
	d->frames_in = 0;
	d->frames_out = 0;

	/* Tell VideoToolbox we output IOSurface-backed NV12 ('420v' / '420f') */
	int32_t pf_v = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	int32_t pf_f = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
	CFNumberRef n_pfv = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pf_v);
	CFNumberRef n_pff = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pf_f);
	const void *pfs[2] = { n_pfv, n_pff };
	CFArrayRef pf_arr = CFArrayCreate(kCFAllocatorDefault, pfs, 2, &kCFTypeArrayCallBacks);
	CFNumberRef n_w = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &dim.width);
	CFNumberRef n_h = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &dim.height);
	CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	const void *akeys[4] = {
		kCVPixelBufferPixelFormatTypeKey,
		kCVPixelBufferWidthKey,
		kCVPixelBufferHeightKey,
		kCVPixelBufferIOSurfacePropertiesKey,
	};
	const void *avals[4] = { pf_arr, n_w, n_h, empty };
	CFDictionaryRef pb_attrs = CFDictionaryCreate(kCFAllocatorDefault, akeys, avals, 4,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	st = p_VTDecoderSessionSetPixelBufferAttributes(session, pb_attrs);
	CFRelease(pb_attrs);
	CFRelease(empty);
	CFRelease(n_h);
	CFRelease(n_w);
	CFRelease(pf_arr);
	CFRelease(n_pff);
	CFRelease(n_pfv);

	vtlog("tb375fc-vt: BeginSession fcc=%c%c%c%c codec=%u %dx%d params=%zu nls=%d st=%d",
	    (fcc >> 24) & 0xff, (fcc >> 16) & 0xff, (fcc >> 8) & 0xff, fcc & 0xff,
	    cid, dim.width, dim.height, d->params_len, d->nal_len_size, (int)st);

	pthread_mutex_unlock(&d->lock);
	return st;
}

static OSStatus
vdec_decode_frame(VTVideoDecoderRef dec, VTDecoderFrameRef frame_ref, CMSampleBufferRef sbuf,
    uint32_t decode_flags, uint32_t *info_flags_out)
{
	(void)decode_flags;
	if (info_flags_out) *info_flags_out = 0;

	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(p_VTVideoDecoderGetCMBaseObject(dec));
	if (!d) return kVTInvalidSessionErr;

	pthread_mutex_lock(&d->lock);
	if (d->invalidated || d->fd < 0) {
		pthread_mutex_unlock(&d->lock);
		return kVTInvalidSessionErr;
	}
	if (!d->hw_open) {
		struct tbvdec_open_req oreq = { .codec_id = d->codec_id, .reserved = 0 };
		if (ioctl(d->fd, TBVDEC_IOC_OPEN, &oreq) < 0) {
			pthread_mutex_unlock(&d->lock);
			return kVTVideoDecoderMalfunctionErr;
		}
		d->hw_open = true;
		d->sent_params = false;
	}

	CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sbuf);
	if (!bb) {
		p_VTDecoderSessionEmitDecodedFrame(d->session, frame_ref, kVTVideoDecoderBadDataErr, 0, NULL);
		pthread_mutex_unlock(&d->lock);
		return noErr;
	}

	size_t total_len = CMBlockBufferGetDataLength(bb);
	if (total_len == 0) {
		p_VTDecoderSessionEmitDecodedFrame(d->session, frame_ref, noErr, kVTDecodeInfo_FrameDropped, NULL);
		pthread_mutex_unlock(&d->lock);
		return noErr;
	}

	char *contig_ptr = NULL;
	size_t len_at_off = 0;
	uint8_t *tmp_copy = NULL;
	const uint8_t *src = NULL;
	if (CMBlockBufferGetDataPointer(bb, 0, &len_at_off, NULL, &contig_ptr) == kCMBlockBufferNoErr &&
	    len_at_off >= total_len && contig_ptr != NULL) {
		src = (const uint8_t *)contig_ptr;
	} else {
		tmp_copy = malloc(total_len);
		if (!tmp_copy) {
			pthread_mutex_unlock(&d->lock);
			return kVTAllocationFailedErr;
		}
		if (CMBlockBufferCopyDataBytes(bb, 0, total_len, tmp_copy) != kCMBlockBufferNoErr) {
			free(tmp_copy);
			p_VTDecoderSessionEmitDecodedFrame(d->session, frame_ref, kVTVideoDecoderBadDataErr, 0, NULL);
			pthread_mutex_unlock(&d->lock);
			return noErr;
		}
		src = tmp_copy;
	}

	size_t au_len = 0;
	bool did_prepend = false;
	bool is_key = false;
	bool ok = build_annexb_au(d, src, total_len, &au_len, &did_prepend, &is_key);
	free(tmp_copy);
	if (!ok || au_len == 0) {
		vtlog("tb375fc-vt: build_annexb_au fail total=%zu nls=%d params=%zu",
		    total_len, d->nal_len_size, d->params_len);
		p_VTDecoderSessionEmitDecodedFrame(d->session, frame_ref, kVTVideoDecoderBadDataErr, 0, NULL);
		pthread_mutex_unlock(&d->lock);
		return noErr;
	}

	/*
	 * Cache the latest IDR AU (with parameter sets) so if AVPlayer calls FinishDelayedFrames
	 * after priming frame 0 (which flushes VCP's DPB via VDEC_DRAIN) and then submits non-IDR
	 * P/B frames referencing frame 0, we silently re-feed the cached IDR (tag=0) to restore DPB.
	 */
	if (is_key) {
		if (ensure_buf(&d->last_idr_buf, &d->last_idr_cap, au_len)) {
			memcpy(d->last_idr_buf, d->bs_buf, au_len);
			d->last_idr_len = au_len;
		}
		d->dpb_drained = false;
	} else if (d->dpb_drained && d->last_idr_len > 0) {
		struct tbvdec_decode_req ireq;
		memset(&ireq, 0, sizeof(ireq));
		ireq.bs_ptr = (uint64_t)(uintptr_t)d->last_idr_buf;
		ireq.bs_len = (uint32_t)d->last_idr_len;
		ireq.timestamp = 0; /* tag=0 => discard duplicate emitted frame */
		if (ioctl(d->fd, TBVDEC_IOC_DECODE, &ireq) == 0) {
			uint32_t pw0 = ireq.pic_w ? ireq.pic_w : (uint32_t)d->width;
			uint32_t ph0 = ireq.pic_h ? ireq.pic_h : (uint32_t)d->height;
			for (uint32_t i = 0; i < ireq.disp_ready; i++)
				(void)pop_and_emit_one(d, pw0, ph0);
		}
		d->dpb_drained = false;
	}

	uint64_t tag = ++d->next_tag;
	inflight_push(d, tag, frame_ref);

	struct tbvdec_decode_req dreq;
	memset(&dreq, 0, sizeof(dreq));
	dreq.bs_ptr = (uint64_t)(uintptr_t)d->bs_buf;
	dreq.bs_len = (uint32_t)au_len;
	dreq.flags = 0;
	dreq.timestamp = tag;

	int r = ioctl(d->fd, TBVDEC_IOC_DECODE, &dreq);
	if (r < 0) {
		int e = errno;
		vtlog("tb375fc-vt: IOC_DECODE fail errno=%d len=%zu", e, au_len);
		VTDecoderFrameRef fref = NULL;
		if (inflight_pop_by_tag(d, tag, &fref))
			p_VTDecoderSessionEmitDecodedFrame(d->session, fref, kVTVideoDecoderMalfunctionErr, 0, NULL);
		pthread_mutex_unlock(&d->lock);
		return kVTVideoDecoderMalfunctionErr;
	}

	if (did_prepend) d->sent_params = true;
	d->frames_in++;
	uint32_t ready = dreq.disp_ready;
	uint32_t pw = dreq.pic_w ? dreq.pic_w : (uint32_t)d->width;
	uint32_t ph = dreq.pic_h ? dreq.pic_h : (uint32_t)d->height;
	for (uint32_t i = 0; i < ready; i++) {
		OSStatus es = pop_and_emit_one(d, pw, ph);
		if (es != noErr) {
			pthread_mutex_unlock(&d->lock);
			return es;
		}
	}

	pthread_mutex_unlock(&d->lock);
	return noErr;
}

static OSStatus
vdec_copy_supported_props(VTVideoDecoderRef dec, CFDictionaryRef *dict_out)
{
	(void)dec;
	if (!dict_out) return noErr;
	static CFDictionaryRef props;
	if (!props) {
		CFDictionaryRef empty = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		const void *k = CFSTR("UsingHardwareAcceleratedVideoDecoder");
		const void *v = empty;
		props = CFDictionaryCreate(kCFAllocatorDefault, &k, &v, 1,
		    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFRelease(empty);
	}
	*dict_out = (CFDictionaryRef)CFRetain(props);
	return noErr;
}

static Boolean
vdec_can_accept_format(VTVideoDecoderRef dec, CMVideoFormatDescriptionRef new_fmt)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(p_VTVideoDecoderGetCMBaseObject(dec));
	if (!d || !new_fmt || !d->fmt_desc) return false;
	CMVideoDimensions nd = CMVideoFormatDescriptionGetDimensions(new_fmt);
	uint32_t nfcc = CMFormatDescriptionGetMediaSubType(new_fmt);
	return (nfcc == d->codec_fourcc && nd.width == d->width && nd.height == d->height);
}

static OSStatus
vdec_finish_delayed_frames(VTVideoDecoderRef dec)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(p_VTVideoDecoderGetCMBaseObject(dec));
	if (!d) return kVTInvalidSessionErr;

	pthread_mutex_lock(&d->lock);
	uint32_t inf = inflight_count(d);
	if (!d->invalidated && d->hw_open && d->fd >= 0 && inf > 0) {
		uint32_t n_disp = 0;
		if (ioctl(d->fd, TBVDEC_IOC_DRAIN, &n_disp) == 0) {
			for (uint32_t i = 0; i < n_disp; i++)
				(void)pop_and_emit_one(d, (uint32_t)d->width, (uint32_t)d->height);
			d->dpb_drained = true;
		}
		/* Keep HW VDEC session & FBs open across FinishDelayedFrames (AVPlayer calls this after frame 0) */
	}
	inflight_drop_all(d);
	pthread_mutex_unlock(&d->lock);
	return noErr;
}

static OSStatus
vdec_flush(VTVideoDecoderRef dec)
{
	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(p_VTVideoDecoderGetCMBaseObject(dec));
	if (!d) return kVTInvalidSessionErr;

	pthread_mutex_lock(&d->lock);
	inflight_drop_all(d);
	if (!d->invalidated && d->fd >= 0 && d->hw_open && d->frames_in > 0) {
		(void)ioctl(d->fd, TBVDEC_IOC_CLOSE, 0);
		d->hw_open = false;
		d->sent_params = false;
	}
	pthread_mutex_unlock(&d->lock);
	return noErr;
}

static const struct cm_base_class g_base_class = {
	.version              = 1,
	.derived_storage_size = sizeof(struct vt_hw_dec),
	.init                 = NULL,
	.invalidate           = vdec_invalidate,
	.finalize             = vdec_finalize,
	.copy_debug_desc      = vdec_copy_debug_desc,
	.copy_property        = vdec_copy_property,
	.set_property         = vdec_set_property,
};

static const struct vt_decoder_class g_decoder_class = {
	.version               = 3,
	.begin_session         = vdec_begin_session,
	.decode_frame          = vdec_decode_frame,
	.copy_supported_props  = vdec_copy_supported_props,
	.reserved4             = NULL,
	.reserved5             = NULL,
	.can_accept_format     = vdec_can_accept_format,
	.finish_delayed_frames = vdec_finish_delayed_frames,
	.begin_tile_session    = NULL,
	.decode_tile           = NULL,
	.flush                 = vdec_flush,
};

static const struct cm_derived_vtable g_vtable = {
	.reserved = 0,
	.base     = &g_base_class,
	.derived  = &g_decoder_class,
};

static OSStatus
hakios_vdec_create_instance(uint32_t codec_type, CFAllocatorRef allocator, VTVideoDecoderRef *decoder_out)
{
	if (!decoder_out) return kVTParameterErr;
	*decoder_out = NULL;
	if (!fourcc_to_tbvdec(codec_type))
		return kVTVideoDecoderUnsupportedDataFormat;

	void *obj = NULL;
	OSStatus st = p_CMDerivedObjectCreate(allocator, &g_vtable, p_VTVideoDecoderGetClassID(), &obj);
	if (st != noErr || !obj)
		return st ? st : kVTAllocationFailedErr;

	struct vt_hw_dec *d = (struct vt_hw_dec *)p_CMBaseObjectGetDerivedStorage(
	    p_VTVideoDecoderGetCMBaseObject((VTVideoDecoderRef)obj));
	memset(d, 0, sizeof(*d));
	pthread_mutex_init(&d->lock, NULL);
	d->lock_inited = true;
	d->codec_fourcc = codec_type;
	d->codec_id = fourcc_to_tbvdec(codec_type);
	d->fd = -1;

	*decoder_out = (VTVideoDecoderRef)obj;
	return noErr;
}

int
tb375fc_vt_vdec_register(void)
{
	static int registered = 0;
	if (registered) return 0;

	if (access("/dev/hakios-vdec", R_OK | W_OK) != 0) {
		vtlog("tb375fc-vt: /dev/hakios-vdec not accessible (errno=%d); skipped", errno);
		return -1;
	}

	void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW | RTLD_GLOBAL);
	if (!vt || !cm) {
		vtlog("tb375fc-vt: dlopen VideoToolbox/CoreMedia failed");
		return -1;
	}

	p_CMDerivedObjectCreate = dlsym(cm, "CMDerivedObjectCreate");
	p_CMBaseObjectGetDerivedStorage = dlsym(cm, "CMBaseObjectGetDerivedStorage");
	p_VTVideoDecoderGetClassID = dlsym(vt, "VTVideoDecoderGetClassID");
	p_VTVideoDecoderGetCMBaseObject = dlsym(vt, "VTVideoDecoderGetCMBaseObject");
	p_VTDecoderSessionSetPixelBufferAttributes = dlsym(vt, "VTDecoderSessionSetPixelBufferAttributes");
	p_VTDecoderSessionGetPixelBufferPool = dlsym(vt, "VTDecoderSessionGetPixelBufferPool");
	p_VTDecoderSessionEmitDecodedFrame = dlsym(vt, "VTDecoderSessionEmitDecodedFrame");
	p_VTRegisterVideoDecoderWithInfo = dlsym(vt, "VTRegisterVideoDecoderWithInfo");

	if (!p_CMDerivedObjectCreate || !p_CMBaseObjectGetDerivedStorage ||
	    !p_VTVideoDecoderGetClassID || !p_VTVideoDecoderGetCMBaseObject ||
	    !p_VTDecoderSessionSetPixelBufferAttributes || !p_VTDecoderSessionGetPixelBufferPool ||
	    !p_VTDecoderSessionEmitDecodedFrame || !p_VTRegisterVideoDecoderWithInfo) {
		vtlog("tb375fc-vt: missing VideoToolbox/CoreMedia symbols");
		return -1;
	}

	static const struct {
		uint32_t    fourcc;
		const char *id;
		const char *name;
	} codecs[] = {
		{ 'avc1', "com.hakios.videodecoder.mt6897.h264", "MT6897 H.264 VDEC" },
		{ 'hvc1', "com.hakios.videodecoder.mt6897.hevc", "MT6897 HEVC VDEC" },
		{ 'hev1', "com.hakios.videodecoder.mt6897.hev1", "MT6897 HEVC VDEC" },
		{ 'vp09', "com.hakios.videodecoder.mt6897.vp9",  "MT6897 VP9 VDEC"  },
		{ 'av01', "com.hakios.videodecoder.mt6897.av1",  "MT6897 AV1 VDEC"  },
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
			CFSTR("DecoderName"),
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
		OSStatus st = p_VTRegisterVideoDecoderWithInfo(codecs[i].fourcc, info, (void *)hakios_vdec_create_instance);
		CFRelease(info);
		CFRelease(cname);
		CFRelease(cid);
		if (st == noErr) ok_cnt++;
		else vtlog("tb375fc-vt: register %s failed st=%d", codecs[i].id, (int)st);
	}
	CFRelease(n_rating);

	registered = 1;
	vtlog("tb375fc-vt: registered %d/5 MT6897 HW VideoToolbox decoders (avc1/hvc1/hev1/vp09/av01)", ok_cnt);
	return ok_cnt > 0 ? 0 : -1;
}

#ifndef TB375FC_VT_NO_CTOR
__attribute__((constructor))
static void
tb375fc_vt_vdec_ctor(void)
{
#ifndef TB375FC_VT_ANY_PROC
	const char *name = getprogname();
	if (!name || strcmp(name, "mediaserverd") != 0)
		return;
#endif
	(void)tb375fc_vt_vdec_register();
}
#endif
