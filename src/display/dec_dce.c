/* TI OMAP5432 IVA-HD hardware H.264 decoder backend via runtime dlopen("libdce.so.1").
 *
 * Confirmed in nbt-evo-toolkit/capabilities/plugins/docs/16-3d-rendering-and-surfaces.md:
 *   HmiMain3D on NBT EVO (TI OMAP5432, QNX 6.5.0) links libdce.so.1 and libtilerusr.so.1
 *   for hardware video decode on the OMAP IVA-HD accelerator.
 *
 * Loading libdce.so.1 via dlopen()/dlsym() lets nbtevo_aa_display work without linking
 * proprietary TI/BMW headers at build time, logs the exact resolved symbols on the car,
 * and falls back cleanly to OpenH264 or the bring-up renderer if the unit's libdce ABI
 * differs. Verify symbol exports on your unit with scripts/probe_hu.sh.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "evo_decoder.h"

#if defined(__QNXNTO__) && !defined(EVO_HOST_TEST)
#include <dlfcn.h>

/* Standard TI XDM / VIDDEC3 binary ABI structures (OMAP5 / GLSDK libdce) */
#define XDM_BYTE            1
#define XDM_YUV_420SP       9  /* NV12 */
#define XDM_DECODE_AU       0
#define XDM_SETPARAMS       1
#define XDM_GETBUFINFO      5
#define XDM_RESET           3
#define XDM_MAX_IO_BUFFERS  20

typedef struct {
    int32_t size;
    int32_t maxHeight;
    int32_t maxWidth;
    int32_t maxRefFrameFrameSkip;
    int32_t maxFrameRate;
    int32_t maxBitRate;
    int32_t dataEndianness;
    int32_t forceChromaFormat;
    int32_t operatingMode;
    int32_t displayDelay;
    int32_t displayBufsMode;
    int32_t inputDataMode;
    int32_t outputDataMode;
    int32_t numInputDataUnits;
    int32_t numOutputDataUnits;
    int32_t errorInfoMode;
    int32_t metadataType[3];
} ti_viddec3_params_t;

typedef struct {
    int32_t size;
    int32_t decodeHeader;
    int32_t displayWidth;
    int32_t frameSkipMode;
    int32_t newFrameFlag;
    int32_t lateAcquireArg;
    void   *putDataFxn;
    void   *putDataHandle;
    void   *getDataFxn;
    void   *getDataHandle;
    void   *putBufferFxn;
    void   *putBufferHandle;
} ti_viddec3_dynparams_t;

typedef struct {
    int32_t size;
    int32_t numBytes;
    int32_t inputID;
} ti_viddec3_inargs_t;

typedef struct {
    int32_t bufType;
    int32_t memType;
    union {
        int32_t bytes;
        struct { int32_t width; int32_t height; } tileMem;
    } bufSize;
    void   *buf;
} ti_xdm2_singlebuf_t;

typedef struct {
    int32_t numBufs;
    ti_xdm2_singlebuf_t descs[XDM_MAX_IO_BUFFERS];
} ti_xdm2_bufdesc_t;

/* Opaque status/outargs buffers (oversized to avoid overflow across minor libdce revisions) */
typedef struct {
    int32_t size;
    int32_t extendedError;
    uint8_t rest[1024];
} ti_viddec3_status_t;

typedef struct {
    int32_t size;
    int32_t extendedError;
    int32_t bytesConsumed;
    int32_t outputID[XDM_MAX_IO_BUFFERS];
    int32_t decodedBufs_numPlanes;
    uint8_t rest[2048];
} ti_viddec3_outargs_t;

typedef void *(*fn_dce_init)(void);
typedef void  (*fn_dce_deinit)(void *);
typedef void *(*fn_dce_alloc)(int);
typedef void  (*fn_dce_free)(void *);
typedef void *(*fn_engine_open)(const char *, void *, int *);
typedef void  (*fn_engine_close)(void *);
typedef void *(*fn_viddec3_create)(void *, const char *, void *);
typedef int   (*fn_viddec3_control)(void *, int, void *, void *);
typedef int   (*fn_viddec3_process)(void *, void *, void *, void *, void *);
typedef void  (*fn_viddec3_delete)(void *);

typedef struct {
    evo_dec_log_fn lg;
    void *dl;
    void *dce_dev;
    void *engine;
    void *codec;
    fn_dce_init        p_dce_init;
    fn_dce_deinit      p_dce_deinit;
    fn_dce_alloc       p_dce_alloc;
    fn_dce_free        p_dce_free;
    fn_engine_open     p_engine_open;
    fn_engine_close    p_engine_close;
    fn_viddec3_create  p_viddec3_create;
    fn_viddec3_control p_viddec3_control;
    fn_viddec3_process p_viddec3_process;
    fn_viddec3_delete  p_viddec3_delete;

    ti_viddec3_params_t    *params;
    ti_viddec3_dynparams_t *dyn;
    ti_viddec3_status_t    *status;
    ti_viddec3_inargs_t    *inargs;
    ti_viddec3_outargs_t   *outargs;
    ti_xdm2_bufdesc_t      *inbufs;
    ti_xdm2_bufdesc_t      *outbufs;
    uint8_t                *bitstream;
    size_t                  bitstream_cap;
    uint8_t                *nv12_buf;
    size_t                  nv12_cap;
    uint32_t                max_w, max_h;
    int32_t                 input_id;
} dce_ctx_t;

static void *dce_sym(void *dl, const char *name, evo_dec_log_fn lg) {
    void *p = dlsym(dl, name);
    if (!p && lg) lg("DCE missing symbol: %s", name);
    return p;
}

static int dce_open(evo_decoder_t *d, uint32_t max_w, uint32_t max_h, evo_dec_log_fn lg) {
    dce_ctx_t *c = (dce_ctx_t *)calloc(1, sizeof *c);
    int ec = 0;
    if (!c) return -1;
    c->lg = lg;
    c->max_w = max_w ? max_w : 1280u;
    c->max_h = max_h ? max_h : 720u;

    c->dl = dlopen("libdce.so.1", RTLD_LAZY);
    if (!c->dl) c->dl = dlopen("/usr/lib/libdce.so.1", RTLD_LAZY);
    if (!c->dl) {
        if (lg) lg("DCE dlopen(libdce.so.1) failed: %s", dlerror());
        free(c);
        return -1;
    }

    c->p_dce_init        = (fn_dce_init)dce_sym(c->dl, "dce_init", lg);
    c->p_dce_deinit      = (fn_dce_deinit)dce_sym(c->dl, "dce_deinit", lg);
    c->p_dce_alloc       = (fn_dce_alloc)dce_sym(c->dl, "dce_alloc", lg);
    c->p_dce_free        = (fn_dce_free)dce_sym(c->dl, "dce_free", lg);
    c->p_engine_open     = (fn_engine_open)dce_sym(c->dl, "Engine_open", lg);
    c->p_engine_close    = (fn_engine_close)dce_sym(c->dl, "Engine_close", lg);
    c->p_viddec3_create  = (fn_viddec3_create)dce_sym(c->dl, "VIDDEC3_create", lg);
    c->p_viddec3_control = (fn_viddec3_control)dce_sym(c->dl, "VIDDEC3_control", lg);
    c->p_viddec3_process = (fn_viddec3_process)dce_sym(c->dl, "VIDDEC3_process", lg);
    c->p_viddec3_delete  = (fn_viddec3_delete)dce_sym(c->dl, "VIDDEC3_delete", lg);

    if (!c->p_dce_init || !c->p_dce_alloc || !c->p_engine_open ||
        !c->p_viddec3_create || !c->p_viddec3_control || !c->p_viddec3_process) {
        if (lg) lg("DCE libdce.so.1 lacks standard VIDDEC3 exports (run probe_hu.sh to inspect)");
        dlclose(c->dl);
        free(c);
        return -1;
    }

    c->dce_dev = c->p_dce_init();
    if (!c->dce_dev) {
        if (lg) lg("DCE dce_init() failed");
        dlclose(c->dl);
        free(c);
        return -1;
    }

    c->engine = c->p_engine_open("ivahd_vidsvr", 0, &ec);
    if (!c->engine) {
        if (lg) lg("DCE Engine_open(ivahd_vidsvr) failed ec=%d", ec);
        if (c->p_dce_deinit) c->p_dce_deinit(c->dce_dev);
        dlclose(c->dl);
        free(c);
        return -1;
    }

    c->params  = (ti_viddec3_params_t *)c->p_dce_alloc((int)sizeof *c->params);
    c->dyn     = (ti_viddec3_dynparams_t *)c->p_dce_alloc((int)sizeof *c->dyn);
    c->status  = (ti_viddec3_status_t *)c->p_dce_alloc((int)sizeof *c->status);
    c->inargs  = (ti_viddec3_inargs_t *)c->p_dce_alloc((int)sizeof *c->inargs);
    c->outargs = (ti_viddec3_outargs_t *)c->p_dce_alloc((int)sizeof *c->outargs);
    c->inbufs  = (ti_xdm2_bufdesc_t *)c->p_dce_alloc((int)sizeof *c->inbufs);
    c->outbufs = (ti_xdm2_bufdesc_t *)c->p_dce_alloc((int)sizeof *c->outbufs);
    c->bitstream_cap = 1024u * 1024u;
    c->bitstream = (uint8_t *)c->p_dce_alloc((int)c->bitstream_cap);
    c->nv12_cap  = (size_t)c->max_w * (size_t)c->max_h * 3u / 2u + 65536u;
    c->nv12_buf  = (uint8_t *)c->p_dce_alloc((int)c->nv12_cap);

    if (!c->params || !c->dyn || !c->status || !c->inargs || !c->outargs ||
        !c->inbufs || !c->outbufs || !c->bitstream || !c->nv12_buf) {
        if (lg) lg("DCE dce_alloc failed");
        d->priv = c;
        d->close(d);
        return -1;
    }

    memset(c->params, 0, sizeof *c->params);
    c->params->size = (int32_t)sizeof *c->params;
    c->params->maxWidth  = (int32_t)c->max_w;
    c->params->maxHeight = (int32_t)c->max_h;
    c->params->maxFrameRate = 60000;
    c->params->maxBitRate = 10000000;
    c->params->dataEndianness = XDM_BYTE;
    c->params->forceChromaFormat = XDM_YUV_420SP;
    c->params->operatingMode = 0; /* IVIDEO_DECODE_ONLY */
    c->params->displayDelay = 0;  /* zero-B-frame low latency for Android Auto */
    c->params->displayBufsMode = 1;
    c->params->inputDataMode = 3; /* IVIDEO_ENTIREFRAME */
    c->params->outputDataMode = 3;

    c->codec = c->p_viddec3_create(c->engine, "ivahd_h264dec", c->params);
    if (!c->codec) {
        if (lg) lg("DCE VIDDEC3_create(ivahd_h264dec) failed");
        d->priv = c;
        d->close(d);
        return -1;
    }

    memset(c->dyn, 0, sizeof *c->dyn);
    c->dyn->size = (int32_t)sizeof *c->dyn;
    c->dyn->decodeHeader = XDM_DECODE_AU;
    memset(c->status, 0, sizeof *c->status);
    c->status->size = (int32_t)sizeof *c->status;
    if (c->p_viddec3_control(c->codec, XDM_SETPARAMS, c->dyn, c->status) != 0) {
        if (lg) lg("DCE XDM_SETPARAMS failed extErr=0x%x", (unsigned)c->status->extendedError);
        d->priv = c;
        d->close(d);
        return -1;
    }

    d->priv = c;
    if (lg) lg("DCE IVA-HD H.264 decoder initialized (%ux%u NV12)", c->max_w, c->max_h);
    return 0;
}

static int dce_decode(evo_decoder_t *d, const uint8_t *annexb, size_t len,
                      uint64_t pts_us, evo_frame_t *out) {
    dce_ctx_t *c = (dce_ctx_t *)d->priv;
    int rc;
    if (!c || !c->codec || !annexb || !len || len > c->bitstream_cap) return -1;

    memcpy(c->bitstream, annexb, len);
    memset(c->inbufs, 0, sizeof *c->inbufs);
    c->inbufs->numBufs = 1;
    c->inbufs->descs[0].memType = 0; /* RAW */
    c->inbufs->descs[0].buf = c->bitstream;
    c->inbufs->descs[0].bufSize.bytes = (int32_t)len;

    memset(c->outbufs, 0, sizeof *c->outbufs);
    c->outbufs->numBufs = 2;
    c->outbufs->descs[0].memType = 0;
    c->outbufs->descs[0].buf = c->nv12_buf;
    c->outbufs->descs[0].bufSize.bytes = (int32_t)(c->max_w * c->max_h);
    c->outbufs->descs[1].memType = 0;
    c->outbufs->descs[1].buf = c->nv12_buf + (c->max_w * c->max_h);
    c->outbufs->descs[1].bufSize.bytes = (int32_t)(c->max_w * c->max_h / 2u);

    memset(c->inargs, 0, sizeof *c->inargs);
    c->inargs->size = (int32_t)sizeof *c->inargs;
    c->inargs->numBytes = (int32_t)len;
    c->inargs->inputID = ++c->input_id;

    memset(c->outargs, 0, sizeof *c->outargs);
    c->outargs->size = (int32_t)sizeof *c->outargs;

    rc = c->p_viddec3_process(c->codec, c->inbufs, c->outbufs, c->inargs, c->outargs);
    if (rc != 0) {
        if (c->lg) c->lg("DCE VIDDEC3_process rc=%d extErr=0x%x", rc, (unsigned)c->outargs->extendedError);
        return -1;
    }
    if (c->outargs->outputID[0] == 0) return 0;

    memset(out, 0, sizeof *out);
    out->fmt       = EVO_PIX_NV12;
    out->width     = c->max_w;
    out->height    = c->max_h;
    out->plane[0]  = c->nv12_buf;
    out->plane[1]  = c->nv12_buf + (c->max_w * c->max_h);
    out->stride[0] = c->max_w;
    out->stride[1] = c->max_w;
    out->pts_us    = pts_us;
    return 1;
}

static void dce_close(evo_decoder_t *d) {
    dce_ctx_t *c = (dce_ctx_t *)d->priv;
    if (!c) return;
    if (c->codec && c->p_viddec3_delete) c->p_viddec3_delete(c->codec);
    if (c->p_dce_free) {
        if (c->nv12_buf)  c->p_dce_free(c->nv12_buf);
        if (c->bitstream) c->p_dce_free(c->bitstream);
        if (c->outbufs)   c->p_dce_free(c->outbufs);
        if (c->inbufs)    c->p_dce_free(c->inbufs);
        if (c->outargs)   c->p_dce_free(c->outargs);
        if (c->inargs)    c->p_dce_free(c->inargs);
        if (c->status)    c->p_dce_free(c->status);
        if (c->dyn)       c->p_dce_free(c->dyn);
        if (c->params)    c->p_dce_free(c->params);
    }
    if (c->engine && c->p_engine_close) c->p_engine_close(c->engine);
    if (c->dce_dev && c->p_dce_deinit)  c->p_dce_deinit(c->dce_dev);
    if (c->dl) dlclose(c->dl);
    free(c);
    d->priv = 0;
}

#else /* Host build: libdce.so.1 is OMAP5432 QNX-only */

static int dce_open(evo_decoder_t *d, uint32_t max_w, uint32_t max_h, evo_dec_log_fn lg) {
    (void)d; (void)max_w; (void)max_h;
    if (lg) lg("DCE IVA-HD backend unavailable on host (QNX OMAP5432 only)");
    return -1;
}
static int dce_decode(evo_decoder_t *d, const uint8_t *annexb, size_t len,
                      uint64_t pts_us, evo_frame_t *out) {
    (void)d; (void)annexb; (void)len; (void)pts_us; (void)out;
    return -1;
}
static void dce_close(evo_decoder_t *d) { (void)d; }

#endif

void evo_dec_init_dce(evo_decoder_t *d) {
    memset(d, 0, sizeof *d);
    d->name   = "dce";
    d->open   = dce_open;
    d->decode = dce_decode;
    d->close  = dce_close;
}
