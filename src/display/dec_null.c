/* Zero-dependency bring-up decoder ("null") + YUV420/NV12 -> BGRA8888 blitter.
 *
 * When neither TI libdce.so.1 nor libopenh264.so is available yet on a test unit,
 * dec_null validates the incoming H.264 stream and renders a live animated BGRA8888
 * SMPTE colorbar + moving scanbar + frame-activity border so you can verify the entire
 * USB -> TLS -> AA H.264 -> SHM ring -> QNX Screen -> GENIVI ILM pipeline on Screen 0!
 */
#include <stdlib.h>
#include <string.h>
#include "evo_decoder.h"

typedef struct {
    uint32_t w, h;
    uint32_t frame_no;
    uint8_t *bgra;
} null_ctx_t;

static int null_open(evo_decoder_t *d, uint32_t max_w, uint32_t max_h, evo_dec_log_fn lg) {
    null_ctx_t *c = (null_ctx_t *)calloc(1, sizeof *c);
    if (!c) return -1;
    c->w = max_w ? max_w : 1280u;
    c->h = max_h ? max_h : 720u;
    c->bgra = (uint8_t *)calloc((size_t)c->w * (size_t)c->h, 4u);
    if (!c->bgra) { free(c); return -1; }
    d->priv = c;
    if (lg) lg("Bring-up diagnostic decoder initialized (%ux%u BGRA8888)", c->w, c->h);
    return 0;
}

static int null_decode(evo_decoder_t *d, const uint8_t *annexb, size_t len,
                       uint64_t pts_us, evo_frame_t *out) {
    /* 8 SMPTE-like vertical bars in BGRA */
    static const uint8_t kBars[8][4] = {
        {220, 220, 220, 255}, /* white */
        {  0, 220, 220, 255}, /* yellow */
        {220, 220,   0, 255}, /* cyan */
        {  0, 220,   0, 255}, /* green */
        {220,   0, 220, 255}, /* magenta */
        {  0,   0, 220, 255}, /* red */
        {220,   0,   0, 255}, /* blue */
        { 24,  24,  24, 255}  /* dark gray */
    };
    null_ctx_t *c = (null_ctx_t *)d->priv;
    uint32_t y, x, bar_x;
    int is_idr = 0;

    if (!c || !annexb || !len) return -1;
    if (len > 5 && annexb[0] == 0 && annexb[1] == 0 && annexb[2] == 0 && annexb[3] == 1) {
        unsigned t = annexb[4] & 31u;
        if (t == 5u || t == 7u) is_idr = 1;
    }

    c->frame_no++;
    bar_x = (c->frame_no * 16u) % c->w;

    for (y = 0; y < c->h; ++y) {
        uint8_t *row = c->bgra + (size_t)y * (size_t)c->w * 4u;
        int border_y = (y < 6u || y >= c->h - 6u);
        int ticker_y = (y >= c->h / 2u - 12u && y <= c->h / 2u + 12u);
        for (x = 0; x < c->w; ++x) {
            uint8_t *px = row + (size_t)x * 4u;
            if (border_y || x < 6u || x >= c->w - 6u) {
                /* Green border on IDR frames, BMW orange-amber on P frames */
                px[0] = 0;
                px[1] = is_idr ? 230 : 120;
                px[2] = is_idr ? 40  : 255;
                px[3] = 255;
            } else if (ticker_y && x >= bar_x && x < bar_x + 48u) {
                px[0] = 255; px[1] = 255; px[2] = 255; px[3] = 255;
            } else {
                unsigned bi = (x * 8u) / c->w;
                if (bi > 7u) bi = 7u;
                px[0] = kBars[bi][0];
                px[1] = kBars[bi][1];
                px[2] = kBars[bi][2];
                px[3] = 255;
            }
        }
    }

    memset(out, 0, sizeof *out);
    out->fmt       = EVO_PIX_BGRA8888;
    out->width     = c->w;
    out->height    = c->h;
    out->plane[0]  = c->bgra;
    out->stride[0] = c->w * 4u;
    out->pts_us    = pts_us;
    return 1;
}

static void null_close(evo_decoder_t *d) {
    null_ctx_t *c = (null_ctx_t *)d->priv;
    if (!c) return;
    free(c->bgra);
    free(c);
    d->priv = 0;
}

void evo_dec_init_null(evo_decoder_t *d) {
    memset(d, 0, sizeof *d);
    d->name   = "null";
    d->open   = null_open;
    d->decode = null_decode;
    d->close  = null_close;
}

/* ---------------- Universal crop + scale + YUV/BGRA -> BGRA8888 blitter ---------------- */
static inline uint8_t clamp8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void evo_frame_blit_bgra(const evo_frame_t *src,
                         int sx, int sy, int sw, int sh,
                         uint8_t *dst_bgra, uint32_t dst_stride,
                         int dx, int dy, int dw, int dh,
                         int dst_w, int dst_h) {
    int y, x;
    if (!src || !dst_bgra || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;

    /* Clamp source rect to actual decoded picture */
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if ((uint32_t)(sx + sw) > src->width)  sw = (int)src->width - sx;
    if ((uint32_t)(sy + sh) > src->height) sh = (int)src->height - sy;
    if (sw <= 0 || sh <= 0) return;

    /* Clear letterbox/pillarbox margins if destination doesn't cover full buffer */
    if (dx > 0 || dy > 0 || dx + dw < dst_w || dy + dh < dst_h) {
        for (y = 0; y < dst_h; ++y)
            memset(dst_bgra + (size_t)y * dst_stride, 0, (size_t)dst_w * 4u);
    }

    for (y = 0; y < dh; ++y) {
        int out_y = dy + y;
        int in_y;
        uint8_t *drow;
        if (out_y < 0 || out_y >= dst_h) continue;
        in_y = sy + (int)((int64_t)y * sh / dh);
        drow = dst_bgra + (size_t)out_y * dst_stride;

        if (src->fmt == EVO_PIX_BGRA8888) {
            const uint8_t *srow = src->plane[0] + (size_t)in_y * src->stride[0];
            if (sw == dw && dx >= 0 && dx + dw <= dst_w) {
                memcpy(drow + (size_t)dx * 4u, srow + (size_t)sx * 4u, (size_t)dw * 4u);
            } else {
                for (x = 0; x < dw; ++x) {
                    int out_x = dx + x;
                    int in_x;
                    if (out_x < 0 || out_x >= dst_w) continue;
                    in_x = sx + (int)((int64_t)x * sw / dw);
                    memcpy(drow + (size_t)out_x * 4u, srow + (size_t)in_x * 4u, 4u);
                }
            }
        } else if (src->fmt == EVO_PIX_NV12 || src->fmt == EVO_PIX_I420) {
            const uint8_t *py  = src->plane[0] + (size_t)in_y * src->stride[0];
            const uint8_t *puv = src->plane[1] + (size_t)(in_y >> 1) * src->stride[1];
            const uint8_t *pv  = (src->fmt == EVO_PIX_I420)
                                 ? (src->plane[2] + (size_t)(in_y >> 1) * src->stride[2]) : 0;
            for (x = 0; x < dw; ++x) {
                int out_x = dx + x;
                int in_x, Y, U, V, C, D, E;
                uint8_t *px;
                if (out_x < 0 || out_x >= dst_w) continue;
                in_x = sx + (int)((int64_t)x * sw / dw);
                Y = (int)py[in_x];
                if (src->fmt == EVO_PIX_NV12) {
                    U = (int)puv[(in_x & ~1)];
                    V = (int)puv[(in_x & ~1) + 1];
                } else {
                    U = (int)puv[in_x >> 1];
                    V = (int)pv[in_x >> 1];
                }
                C = Y - 16;
                D = U - 128;
                E = V - 128;
                px = drow + (size_t)out_x * 4u;
                px[0] = clamp8((298 * C + 516 * D + 128) >> 8);           /* B */
                px[1] = clamp8((298 * C - 100 * D - 208 * E + 128) >> 8); /* G */
                px[2] = clamp8((298 * C + 409 * E + 128) >> 8);           /* R */
                px[3] = 255;
            }
        }
    }
}
