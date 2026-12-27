/* Pluggable H.264 decoder interface for BMW NBT EVO Android Auto.
 *
 * Supported backends:
 *   - "dce"      : TI OMAP5432 IVA-HD hardware H.264 decoder via runtime dlopen("libdce.so.1")
 *   - "openh264" : Cisco OpenH264 software decoder (Baseline CAVLC + Main/High, ARMv7 NEON)
 *   - "null"     : Built-in zero-dependency bring-up / diagnostic test-pattern renderer
 */
#ifndef EVO_DECODER_H
#define EVO_DECODER_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    EVO_PIX_NONE = 0,
    EVO_PIX_NV12 = 1,    /* Y plane + interleaved CbCr plane (TI IVA-HD native) */
    EVO_PIX_I420 = 2,    /* Y, U, V planar 4:2:0 (OpenH264 / FFmpeg native) */
    EVO_PIX_BGRA8888 = 3 /* 32-bit packed B,G,R,A (QNX Screen SCREEN_FORMAT_RGBA8888 LE) */
} evo_pixfmt_t;

typedef struct {
    evo_pixfmt_t fmt;
    uint32_t width;
    uint32_t height;
    const uint8_t *plane[3];
    uint32_t stride[3];
    uint64_t pts_us;
} evo_frame_t;

typedef struct evo_decoder evo_decoder_t;

typedef void (*evo_dec_log_fn)(const char *fmt, ...);

struct evo_decoder {
    const char *name;
    void *priv;
    int  (*open)(evo_decoder_t *d, uint32_t max_w, uint32_t max_h, evo_dec_log_fn lg);
    /* Decode one Annex-B access unit (may contain SPS/PPS + slice).
     * Returns 1 if *out contains a decoded picture, 0 if buffered/no picture yet, <0 on error. */
    int  (*decode)(evo_decoder_t *d, const uint8_t *annexb, size_t len,
                   uint64_t pts_us, evo_frame_t *out);
    void (*close)(evo_decoder_t *d);
};

/* Backend factories */
void evo_dec_init_dce(evo_decoder_t *d);
void evo_dec_init_openh264(evo_decoder_t *d);
void evo_dec_init_null(evo_decoder_t *d);

/* Crop + scale + convert any evo_frame_t into a BGRA8888 destination buffer. */
void evo_frame_blit_bgra(const evo_frame_t *src,
                         int sx, int sy, int sw, int sh,
                         uint8_t *dst_bgra, uint32_t dst_stride,
                         int dx, int dy, int dw, int dh,
                         int dst_w, int dst_h);

#endif /* EVO_DECODER_H */
