/* Lock-free H.264 video shared-memory ring: nbtevo_aa -> nbtevo_aa_display.
 *
 * Ported & upgraded from bmw-cic-mmi/aa/src/libcicaa/aa_ring.h:
 *   - 4 MiB ring buffer (comfortably holds 1280x720 / 1920x1080 IDR frames)
 *   - Stores raw Annex-B NAL units (00 00 00 01 prefixed) so TI libdce.so.1 (IVA-HD),
 *     OpenH264, and FFmpeg can decode directly without re-framing
 *   - Also caches raw SPS, raw PPS, and ISO avcC in the header so a late-attaching
 *     display process can configure its decoder immediately and request a fresh IDR
 *   - Single producer (aa_video), single consumer (nbtevo_aa_display); producer never blocks.
 */
#ifndef EVO_VRING_H
#define EVO_VRING_H

#include <stdint.h>

#ifdef EVO_HOST_TEST
#define EVO_VRING_NAME  "/nbtevo_aa_video_test"
#else
#define EVO_VRING_NAME  "/nbtevo_aa_video"
#endif

#define EVO_VRING_MAGIC   0x45565632u /* 'EVV2' */
#define EVO_VRING_DATA    (4u * 1024u * 1024u)
#define EVO_VRING_CFGMAX  512u
#define EVO_VRING_SPSMAX  256u
#define EVO_VRING_PPSMAX  256u

#define EVO_VREC_FRAME    2u
#define EVO_VREC_WRAP     0xffffu

typedef struct {
    uint32_t magic;
    uint32_t size;                     /* EVO_VRING_DATA */
    volatile uint32_t wpos;            /* byte offset in data[] */
    volatile uint32_t rpos;            /* byte offset in data[] */
    volatile uint32_t reader_pid;      /* PID of nbtevo_aa_display while attached, 0 when detached */
    volatile uint32_t want_idr;        /* display sets 1 to request a fresh IDR from phone */
    volatile uint32_t cfg_gen;         /* bumped whenever SPS/PPS/avcC changes */
    volatile uint32_t cfg_len;         /* length of avcC[] */
    volatile uint32_t sps_len;         /* length of raw SPS NAL (without start code) */
    volatile uint32_t pps_len;         /* length of raw PPS NAL (without start code) */
    volatile uint32_t frames_in;
    volatile uint32_t frames_drop;
    volatile uint32_t width;           /* requested stream width (e.g. 1280 or 800) */
    volatile uint32_t height;          /* requested stream height (e.g. 720 or 480) */
    volatile uint32_t margin_w;        /* AA width_margin requested from phone */
    volatile uint32_t margin_h;        /* AA height_margin requested from phone */
    volatile uint32_t topleft;         /* 1 = UI anchored top-left via ui_config, 0 = centred */
    volatile uint32_t fps;             /* 30 or 60 */
    uint8_t avcc[EVO_VRING_CFGMAX];
    uint8_t sps[EVO_VRING_SPSMAX];
    uint8_t pps[EVO_VRING_PPSMAX];
    uint32_t pad[8];
} evo_vring_hdr_t;

/* Frame record inside data[] (4-byte aligned; payload is Annex-B H.264 NALs). */
typedef struct {
    uint32_t kind;    /* EVO_VREC_FRAME or EVO_VREC_WRAP */
    uint32_t len;     /* payload bytes following header */
    uint32_t idr;     /* 1 if frame contains an IDR slice (NAL type 5) */
    uint32_t flags;   /* bit0: includes SPS/PPS prefix */
    uint64_t pts_us;  /* monotonic arrival timestamp in microseconds */
} evo_vring_rec_t;

#define EVO_VRING_BYTES (sizeof(evo_vring_hdr_t) + EVO_VRING_DATA)

#endif /* EVO_VRING_H */
