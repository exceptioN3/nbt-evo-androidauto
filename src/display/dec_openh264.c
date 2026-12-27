/* Optional Cisco OpenH264 software H.264 decoder backend (Baseline CAVLC + Main/High).
 *
 * Dual ARM Cortex-A15 @ 1.5 GHz with NEON on NBT EVO easily decodes 800x480@30fps and
 * 1280x480@30fps in software without any undocumented TI DCE/TILER ABI risk.
 *
 * Uses runtime dlopen("libopenh264.so") (or compile-time -DEVO_HAVE_OPENH264), so
 * dropping a QNX ARMv7 build of libopenh264.so next to nbtevo_aa_display enables
 * software H.264 decoding automatically!
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include "evo_decoder.h"

/* Minimal OpenH264 C ABI declarations (stable across OpenH264 2.x) */
typedef struct {
    int   iBufferStatus;
    unsigned long long uiInBsTimeStamp;
    unsigned long long uiOutYuvTimeStamp;
    union {
        struct {
            int iWidth;
            int iHeight;
            int iFormat;
            int iStride[2];
        } sSystemBuffer;
    } UsrData;
    unsigned char *pDst[3];
} oh264_bufinfo_t;

typedef struct {
    char *pFileNameRestructed;
    unsigned int uiCpuLoad;
    unsigned char uiTargetDqLayer;
    unsigned char eEcActiveIdc;
    unsigned char bParseOnly;
    int eOutputColorFormat; /* 23 = videoFormatI420 */
    unsigned int uiMaxNalSize;
    int iVideoProperty;
} oh264_param_t;

/* C++ vtable layout of ISVCDecoder (OpenH264 C wrapper / vtable) */
typedef struct oh264_vtbl {
    long (*Initialize)(void *self, const oh264_param_t *p);
    long (*Uninitialize)(void *self);
    int  (*DecodeFrame)(void *self, const unsigned char *pSrc, int iSrcLen,
                        unsigned char **ppDst, int *pStride, int *iWidth, int *iHeight);
    int  (*DecodeFrameNoDelay)(void *self, const unsigned char *pSrc, int iSrcLen,
                               unsigned char **ppDst, oh264_bufinfo_t *pDstInfo);
    int  (*DecodeFrame2)(void *self, const unsigned char *pSrc, int iSrcLen,
                         unsigned char **ppDst, oh264_bufinfo_t *pDstInfo);
} oh264_vtbl_t;

typedef struct { const oh264_vtbl_t *v; } oh264_dec_t;
typedef long (*fn_create_dec)(oh264_dec_t **pp);
typedef void (*fn_destroy_dec)(oh264_dec_t *p);

typedef struct {
    evo_dec_log_fn lg;
    void *dl;
    oh264_dec_t *dec;
    fn_destroy_dec p_destroy;
} oh264_ctx_t;

static int oh264_open(evo_decoder_t *d, uint32_t max_w, uint32_t max_h, evo_dec_log_fn lg) {
    static const char *const kLibs[] = {
        "./libopenh264.so",
        "/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin/libopenh264.so",
        "/var/nbtevo_aa/libopenh264.so",
        "libopenh264.so",
        "libopenh264.so.7",
        "libopenh264.so.6",
        0
    };
    oh264_ctx_t *c;
    fn_create_dec p_create = 0;
    oh264_param_t param;
    int i;
    (void)max_w; (void)max_h;

    c = (oh264_ctx_t *)calloc(1, sizeof *c);
    if (!c) return -1;
    c->lg = lg;

    for (i = 0; kLibs[i]; ++i) {
        c->dl = dlopen(kLibs[i], RTLD_LAZY);
        if (c->dl) break;
    }
    if (!c->dl) {
        if (lg) lg("OpenH264: libopenh264.so not found (optional software fallback)");
        free(c);
        return -1;
    }

    p_create     = (fn_create_dec)dlsym(c->dl, "WelsCreateDecoder");
    c->p_destroy = (fn_destroy_dec)dlsym(c->dl, "WelsDestroyDecoder");
    if (!p_create || !c->p_destroy) {
        if (lg) lg("OpenH264: WelsCreateDecoder symbol missing");
        dlclose(c->dl);
        free(c);
        return -1;
    }
    if (p_create(&c->dec) != 0 || !c->dec) {
        if (lg) lg("OpenH264: WelsCreateDecoder failed");
        dlclose(c->dl);
        free(c);
        return -1;
    }

    memset(&param, 0, sizeof param);
    param.eOutputColorFormat = 23; /* videoFormatI420 */
    param.eEcActiveIdc = 2;        /* ERROR_CON_SLICE_COPY */
    if (c->dec->v->Initialize(c->dec, &param) != 0) {
        if (lg) lg("OpenH264: Initialize failed");
        c->p_destroy(c->dec);
        dlclose(c->dl);
        free(c);
        return -1;
    }

    d->priv = c;
    if (lg) lg("OpenH264 software H.264 decoder initialized");
    return 0;
}

static int oh264_decode(evo_decoder_t *d, const uint8_t *annexb, size_t len,
                        uint64_t pts_us, evo_frame_t *out) {
    oh264_ctx_t *c = (oh264_ctx_t *)d->priv;
    unsigned char *dst[3] = {0, 0, 0};
    oh264_bufinfo_t info;
    int rc;

    if (!c || !c->dec || !annexb || !len) return -1;
    memset(&info, 0, sizeof info);
    info.uiInBsTimeStamp = pts_us;
    rc = c->dec->v->DecodeFrameNoDelay(c->dec, annexb, (int)len, dst, &info);
    if (rc != 0) return -1;
    if (info.iBufferStatus != 1 || !dst[0] || !dst[1] || !dst[2]) return 0;

    memset(out, 0, sizeof *out);
    out->fmt       = EVO_PIX_I420;
    out->width     = (uint32_t)info.UsrData.sSystemBuffer.iWidth;
    out->height    = (uint32_t)info.UsrData.sSystemBuffer.iHeight;
    out->plane[0]  = dst[0];
    out->plane[1]  = dst[1];
    out->plane[2]  = dst[2];
    out->stride[0] = (uint32_t)info.UsrData.sSystemBuffer.iStride[0];
    out->stride[1] = (uint32_t)info.UsrData.sSystemBuffer.iStride[1];
    out->stride[2] = (uint32_t)info.UsrData.sSystemBuffer.iStride[1];
    out->pts_us    = pts_us;
    return 1;
}

static void oh264_close(evo_decoder_t *d) {
    oh264_ctx_t *c = (oh264_ctx_t *)d->priv;
    if (!c) return;
    if (c->dec) {
        c->dec->v->Uninitialize(c->dec);
        if (c->p_destroy) c->p_destroy(c->dec);
    }
    if (c->dl) dlclose(c->dl);
    free(c);
    d->priv = 0;
}

void evo_dec_init_openh264(evo_decoder_t *d) {
    memset(d, 0, sizeof *d);
    d->name   = "openh264";
    d->open   = oh264_open;
    d->decode = oh264_decode;
    d->close  = oh264_close;
}
