/* Android Auto head-unit protocol core (transport-independent).
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_core.h and extended for BMW NBT EVO:
 *   - Supports 800x480, 1280x720 (native 1280x480 CID), and 1920x1080 (1440x540 CID)
 *   - Supports rotary + DPAD + optional capacitive Touchscreen (ID6 EVO displays)
 *   - Lock-free IPC bridge to libAAPlugin.so and nbtevo_aa_display via evo_ipc_t
 *   - Clean cancellation via volatile stop_flag
 */
#ifndef EVO_AA_CORE_H
#define EVO_AA_CORE_H

#include <stddef.h>
#include <stdint.h>
#include "evo_ipc.h"

typedef struct aa_transport {
    void *ctx;
    /* return bytes written (all n) or <0 on error */
    int (*send)(void *ctx, const unsigned char *b, int n);
    /* return bytes read (>0), 0 on timeout, <0 on error */
    int (*recv)(void *ctx, unsigned char *b, int n, int timeout_ms);
} aa_transport_t;

typedef void (*aa_log_fn)(const char *fmt, ...);
typedef void (*aa_status_fn)(const char *s);

typedef struct aa_pki {
    const unsigned char *crt;
    size_t crt_len;     /* PEM incl. NUL, or DER */
    const unsigned char *key;
    size_t key_len;
    const char *origin; /* path label for logs */
} aa_pki_t;

typedef struct aa_session_cfg {
    const char *data_dir;     /* writable config dir (video.txt, driver.txt, etc.) */
    unsigned res_enum;        /* EVO_RES_800x480(1), EVO_RES_1280x720(2), EVO_RES_1920x1080(3) */
    unsigned fps_enum;        /* EVO_FPS_60(1), EVO_FPS_30(2) */
    unsigned margin_w;        /* AA width_margin */
    unsigned margin_h;        /* AA height_margin */
    unsigned dpi;             /* AA display density */
    int topleft;              /* 1 = ui_config margins anchor UI top-left, 0 = centred */
    int touch_enabled;        /* 1 = announce capacitive touchscreen in InputChannel */
    unsigned touch_w;         /* touchscreen logical width (matches stream width) */
    unsigned touch_h;         /* touchscreen logical height (matches stream height) */
    int usb_media;            /* 0 = BT Audio (default), 1 = advertise AA media ch4 over USB */
    int usb_media_aac;        /* 0 = PCM 48kHz stereo (NBT EVO default), 1 = AAC-LC */
    int driver_right;         /* 0 = LHD, 1 = RHD */
    int gps_enabled;          /* 1 = advertise LOCATION sensor & forward vehicle.location */
    int mic_enabled;          /* 1 = allow QNX io-audio mic capture (if built with asound) */
    int audio_card;           /* QNX io-audio card index (default 0) */
    int mic_dev;              /* QNX io-audio capture device (default 0) */
    int mic_voices;           /* capture channel count (default 1 or 4) */
    int mic_voice_idx;        /* 0-based channel index carrying speech */
    const char *headunit_name;/* default "BMW NBT EVO" */
    evo_ipc_t *ipc;           /* optional shared IPC block */
    volatile int *stop_flag;  /* optional external stop signal */
} aa_session_cfg_t;

/* Populate cfg with NBT EVO defaults for the given screen_mode (EVO_MODE_*). */
void aa_cfg_defaults(aa_session_cfg_t *cfg, const char *data_dir, unsigned screen_mode);

/* Load optional overrides (video.txt, driver.txt, gps.txt, touch.on, aaaudio.on, audio.txt). */
void aa_cfg_load_files(aa_session_cfg_t *cfg);

/* Map res_enum -> stream pixel width & height. */
void aa_res_dimensions(unsigned res_enum, unsigned *w, unsigned *h);

/* Run full AA session (Version -> TLS 1.2 -> Auth -> Service Discovery -> Media/Input loop).
 * Returns highest stage reached:
 *   0 none, 1 version, 2 TLS, 3 auth, 4 SD answered, 5 input bound, 6 video start, 7 video data. */
int aa_session(aa_transport_t *t, const aa_pki_t *pki, const aa_session_cfg_t *cfg,
               aa_log_fn lg, aa_status_fn st, char *summary, size_t summary_len);

/* Thread-safe local input enqueue (also drained alongside cfg->ipc rings). */
int aa_core_input(int kind, int code, int value);
int aa_core_projection(void);
void aa_core_request_project(void);

#endif /* EVO_AA_CORE_H */
