/* Android Auto head-unit protocol core for BMW NBT EVO (mbedTLS 3.6.7).
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_core.c.
 *
 * Wire format:
 *   frame   = channel(u8) | flags(u8) | size(u16 BE) | [total(u32 BE) if FIRST-only] | payload
 *   flags   = bit0 FIRST, bit1 LAST (3=COMPLETE), 0x04 CONTROL, 0x08 ENCRYPTED
 *   payload = msgid(u16 BE) | protobuf body
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "aa_core.h"
#include "aa_video.h"
#include "aa_entropy.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/pk.h"
#include "mbedtls/error.h"

enum { CH_CONTROL = 0, CH_INPUT = 1, CH_SENSOR = 2, CH_VIDEO = 3 };
enum { F_FIRST = 1, F_LAST = 2, F_COMPLETE = 3, F_CONTROL = 4, F_ENC = 8 };
enum {
    M_VER_REQ = 1, M_VER_RESP = 2, M_SSL = 3, M_AUTH = 4, M_SD_REQ = 5, M_SD_RESP = 6,
    M_CH_OPEN_REQ = 7, M_CH_OPEN_RESP = 8, M_PING_REQ = 0x0b, M_PING_RESP = 0x0c,
    M_NAV_FOCUS_REQ = 0x0d, M_NAV_FOCUS_RESP = 0x0e, M_SHUTDOWN_REQ = 0x0f, M_SHUTDOWN_RESP = 0x10,
    M_VOICE_SESSION_REQ = 0x11, M_AUDIO_FOCUS_REQ = 0x12, M_AUDIO_FOCUS_RESP = 0x13
};
enum {
    AV_MEDIA_TS = 0x0000, AV_MEDIA = 0x0001, AV_SETUP_REQ = 0x8000, AV_START = 0x8001,
    AV_STOP = 0x8002, AV_SETUP_RESP = 0x8003, AV_ACK = 0x8004, AV_VIDEO_FOCUS_REQ = 0x8007,
    AV_VIDEO_FOCUS_IND = 0x8008,
    SENSOR_START_REQ = 0x8001, SENSOR_START_RESP = 0x8002, SENSOR_EVENT = 0x8003,
    INPUT_EVENT_IND = 0x8001, INPUT_BINDING_REQ = 0x8002, INPUT_BINDING_RESP = 0x8003
};

/* 1 MiB RX/reassembly buffers: 1280x720 / 1920x1080 IDR frames can exceed 256 KiB. */
#define EVO_RXCAP (1024u * 1024u)

typedef struct {
    unsigned char *data;
    size_t len, cap;
} aa_partial_t;

typedef struct {
    aa_transport_t *t;
    const aa_session_cfg_t *cfg;
    aa_log_fn lg;
    mbedtls_ssl_context *ssl;
    int enc;
    unsigned char *rx;
    size_t rxn;
    unsigned char *msg;
    size_t msgn;
    int msg_ch, msg_flags;
    aa_partial_t partial[8]; /* channels 0..7, independent of polling timeouts */
    unsigned char tin[65536];
    size_t tin_r, tin_w;
    unsigned char tout[65536];
    size_t tout_n;
    unsigned long vbytes, vframes;
    int vsession;
    uint32_t last_cmd_seq;
    uint32_t last_gps_seq;
} aa_t;

static unsigned long long mono_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000ULL + (unsigned long long)t.tv_nsec / 1000ULL;
}

static uint32_t mono_ms32(void) {
    return (uint32_t)(mono_us() / 1000ULL);
}

static const char *ctlname(int id) {
    switch (id) {
    case 1: return "VERSION_REQUEST";
    case 2: return "VERSION_RESPONSE";
    case 3: return "SSL_HANDSHAKE";
    case 4: return "AUTH_COMPLETE";
    case 5: return "SERVICE_DISCOVERY_REQUEST";
    case 6: return "SERVICE_DISCOVERY_RESPONSE";
    case 7: return "CHANNEL_OPEN_REQUEST";
    case 8: return "CHANNEL_OPEN_RESPONSE";
    case 0x0b: return "PING_REQUEST";
    case 0x0c: return "PING_RESPONSE";
    case 0x0d: return "NAVIGATION_FOCUS_REQUEST";
    case 0x0f: return "SHUTDOWN_REQUEST";
    case 0x10: return "SHUTDOWN_RESPONSE";
    case 0x11: return "VOICE_SESSION_REQUEST";
    case 0x12: return "AUDIO_FOCUS_REQUEST";
    default: return "?";
    }
}

static void hexline(aa_t *a, const char *tag, const unsigned char *p, size_t n) {
    char h[3 * 32 + 1];
    size_t i, m = n < 32 ? n : 32;
    for (i = 0; i < m; ++i) snprintf(h + 3 * i, 4, "%02x ", p[i]);
    h[3 * m] = 0;
    a->lg("%s len=%u: %s%s", tag, (unsigned)n, h, n > m ? "..." : "");
}

/* ---------------- protobuf writer ---------------- */
typedef struct {
    unsigned char b[2048];
    size_t n;
} pb_t;

static void pb_var(pb_t *p, unsigned long v) {
    do {
        unsigned char c = (unsigned char)(v & 0x7fu);
        v >>= 7;
        if (p->n < sizeof p->b) p->b[p->n++] = (unsigned char)(c | (v ? 0x80u : 0u));
    } while (v);
}

static void pb_u(pb_t *p, int f, unsigned long v) {
    pb_var(p, (unsigned long)f << 3);
    pb_var(p, v);
}

static void pb_s32(pb_t *p, int f, int v) {
    unsigned long lo = (unsigned long)v;
    int i;
    pb_var(p, (unsigned long)f << 3);
    if (v >= 0) {
        pb_var(p, lo);
        return;
    }
    for (i = 0; i < 4; ++i) {
        if (p->n < sizeof p->b) p->b[p->n++] = (unsigned char)((lo & 0x7fu) | 0x80u);
        lo >>= 7;
    }
    if (p->n < sizeof p->b) p->b[p->n++] = (unsigned char)((lo & 0x0fu) | 0x70u | 0x80u);
    for (i = 0; i < 4; ++i) if (p->n < sizeof p->b) p->b[p->n++] = 0xffu;
    if (p->n < sizeof p->b) p->b[p->n++] = 0x01u;
}

static void pb_bytes(pb_t *p, int f, const void *d, size_t n) {
    pb_var(p, ((unsigned long)f << 3) | 2u);
    pb_var(p, n);
    if (p->n + n <= sizeof p->b) {
        memcpy(p->b + p->n, d, n);
        p->n += n;
    }
}

static void pb_str(pb_t *p, int f, const char *s) {
    pb_bytes(p, f, s, strlen(s));
}

static void pb_msg(pb_t *p, int f, const pb_t *m) {
    pb_bytes(p, f, m->b, m->n);
}

/* ---------------- TLS memory BIO ---------------- */
static int bio_send(void *ctx, const unsigned char *b, size_t n) {
    aa_t *a = (aa_t *)ctx;
    if (a->tout_n + n > sizeof a->tout) n = sizeof a->tout - a->tout_n;
    if (!n) return MBEDTLS_ERR_SSL_WANT_WRITE;
    memcpy(a->tout + a->tout_n, b, n);
    a->tout_n += n;
    return (int)n;
}

static int bio_recv(void *ctx, unsigned char *b, size_t n) {
    aa_t *a = (aa_t *)ctx;
    size_t av = a->tin_w - a->tin_r;
    if (!av) return MBEDTLS_ERR_SSL_WANT_READ;
    if (n > av) n = av;
    memcpy(b, a->tin + a->tin_r, n);
    a->tin_r += n;
    if (a->tin_r == a->tin_w) a->tin_r = a->tin_w = 0;
    return (int)n;
}

static void tin_push(aa_t *a, const unsigned char *p, size_t n) {
    if (a->tin_r) {
        memmove(a->tin, a->tin + a->tin_r, a->tin_w - a->tin_r);
        a->tin_w -= a->tin_r;
        a->tin_r = 0;
    }
    if (a->tin_w + n > sizeof a->tin) n = sizeof a->tin - a->tin_w;
    memcpy(a->tin + a->tin_w, p, n);
    a->tin_w += n;
}

/* ---------------- frame I/O ---------------- */
static int put_frame(aa_t *a, int ch, int flags, const unsigned char *p, size_t n) {
    unsigned char f[4 + 20480];
    if (n > 20480) return -1;
    f[0] = (unsigned char)ch;
    f[1] = (unsigned char)flags;
    f[2] = (unsigned char)(n >> 8);
    f[3] = (unsigned char)n;
    memcpy(f + 4, p, n);
    return a->t->send(a->t->ctx, f, (int)(4 + n)) == (int)(4 + n) ? 0 : -1;
}

static int send_msg(aa_t *a, int ch, int ctrl, int msgid, const unsigned char *body, size_t n) {
    unsigned char m[16384 + 2];
    int flags = F_COMPLETE | (ctrl ? F_CONTROL : 0);
    if (n > 16384) return -1;
    m[0] = (unsigned char)(msgid >> 8);
    m[1] = (unsigned char)msgid;
    if (n) memcpy(m + 2, body, n);
    if (!a->enc) return put_frame(a, ch, flags, m, n + 2);
    {
        int w = mbedtls_ssl_write(a->ssl, m, n + 2);
        if (w != (int)(n + 2)) {
            a->lg("AA ssl_write %d", w);
            return -1;
        }
        w = put_frame(a, ch, flags | F_ENC, a->tout, a->tout_n);
        a->tout_n = 0;
        return w;
    }
}

#include "aa_audio.h"

/* Read one complete AA message (reassembling multi-frame & decrypting per frame).
 * Returns 1 on message, 0 on timeout, <0 on error. */
static int read_msg(aa_t *a, int timeout_ms) {
    int waited = 0;
    for (;;) {
        while (a->rxn >= 4) {
            int ch = a->rx[0], fl = a->rx[1];
            size_t sz = ((size_t)a->rx[2] << 8) | a->rx[3];
            size_t hdr = ((fl & F_COMPLETE) == F_FIRST) ? 8u : 4u;
            if (hdr + sz > EVO_RXCAP) {
                a->lg("AA oversized frame %u", (unsigned)sz);
                return -2;
            }
            if (a->rxn < hdr + sz) break;
            a->msgn = 0;
            if (fl & F_ENC) {
                if (!a->ssl) {
                    /* Drop stale encrypted frames left over from a previous session. */
                    memmove(a->rx, a->rx + hdr + sz, a->rxn - hdr - sz);
                    a->rxn -= hdr + sz;
                    a->lg("AA skipped stale encrypted frame before TLS");
                    continue;
                }
                tin_push(a, a->rx + hdr, sz);
                for (;;) {
                    int r = mbedtls_ssl_read(a->ssl, a->msg + a->msgn, EVO_RXCAP - a->msgn);
                    if (r > 0) { a->msgn += (size_t)r; continue; }
                    if (r == MBEDTLS_ERR_SSL_WANT_READ) break;
                    {
                        char e[96];
                        mbedtls_strerror(r, e, sizeof e);
                        a->lg("AA decrypt -0x%04x %s", -r, e);
                    }
                    return -4;
                }
            } else {
                if (a->msgn + sz > EVO_RXCAP) {
                    a->lg("AA rx overflow");
                    return -2;
                }
                memcpy(a->msg + a->msgn, a->rx + hdr, sz);
                a->msgn += sz;
            }
            memmove(a->rx, a->rx + hdr + sz, a->rxn - hdr - sz);
            a->rxn -= hdr + sz;
            a->msg_ch = ch;
            a->msg_flags = fl;
            if ((fl & F_COMPLETE) == F_COMPLETE) return 1;

            /* Other channels may deliver complete messages between video fragments.
             * Keep decrypted bytes across both dispatch and transport timeouts. */
            if (ch >= (int)(sizeof a->partial / sizeof a->partial[0])) return -2;
            {
                aa_partial_t *part = &a->partial[ch];
                size_t total;
                if (fl & F_FIRST) part->len = 0;
                else if (!part->len) return -2;
                if (!a->msgn || a->msgn > EVO_RXCAP - part->len) return -2;
                total = part->len + a->msgn;
                if (fl & F_LAST) {
                    memmove(a->msg + part->len, a->msg, a->msgn);
                    memcpy(a->msg, part->data, part->len);
                    a->msgn = total;
                    part->len = 0;
                    return 1;
                }
                if (total > part->cap) {
                    size_t cap = total > EVO_RXCAP / 2 ? EVO_RXCAP : total * 2;
                    unsigned char *data = realloc(part->data, cap);
                    if (!data) return -2;
                    part->data = data;
                    part->cap = cap;
                }
                memcpy(part->data + part->len, a->msg, a->msgn);
                part->len = total;
            }
        }
        if (waited >= timeout_ms) return 0;
        if (a->cfg && a->cfg->stop_flag && *a->cfg->stop_flag) return -5;
        {
            int slice = (timeout_ms - waited < 50) ? (timeout_ms - waited) : 50;
            int r = a->t->recv(a->t->ctx, a->rx + a->rxn, (int)(EVO_RXCAP - a->rxn), slice);
            if (r < 0) {
                a->lg("AA transport recv error %d", r);
                return -1;
            }
            if (r == 0) waited += slice;
            else a->rxn += (size_t)r;
        }
    }
}

static int verify_any(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags) {
    aa_t *a = (aa_t *)p;
    char subj[128];
    mbedtls_x509_dn_gets(subj, sizeof subj, &crt->subject);
    a->lg("AA phone cert depth=%d flags=0x%x subject=%s", depth, (unsigned)*flags, subj);
    *flags = 0;
    return 0;
}

/* ---------------- local input queue ---------------- */
static pthread_mutex_t g_inmu = PTHREAD_MUTEX_INITIALIZER;
static struct { int kind, code, val; } g_inq[64];
static unsigned g_inw = 0, g_inr = 0;
static volatile int g_proj = 1;
static volatile int g_proj_req = 0;

int aa_core_input(int kind, int code, int value) {
    int ok = 0;
    pthread_mutex_lock(&g_inmu);
    if (g_inw - g_inr < 64u) {
        unsigned i = g_inw++ & 63u;
        g_inq[i].kind = kind;
        g_inq[i].code = code;
        g_inq[i].val  = value;
        ok = 1;
    }
    pthread_mutex_unlock(&g_inmu);
    return ok ? 0 : -1;
}

int aa_core_projection(void) { return g_proj; }
void aa_core_request_project(void) { g_proj_req = 1; }

/* ---------------- configuration helpers ---------------- */
void aa_res_dimensions(unsigned res_enum, unsigned *w, unsigned *h) {
    switch (res_enum) {
    case EVO_RES_1280x720:  *w = 1280u; *h = 720u; break;
    case EVO_RES_1920x1080: *w = 1920u; *h = 1080u; break;
    case EVO_RES_800x480:
    default:                *w = 800u;  *h = 480u; break;
    }
}

void aa_cfg_defaults(aa_session_cfg_t *cfg, const char *data_dir, unsigned screen_mode) {
    unsigned sw = 1280u, sh = 720u;
    memset(cfg, 0, sizeof *cfg);
    cfg->data_dir = data_dir ? data_dir : EVO_DATA_DIR;
    cfg->fps_enum = EVO_DEF_FPS_ENUM;
    cfg->topleft = 1;
    cfg->touch_enabled = 0;
    cfg->usb_media = 0;
    cfg->usb_media_aac = 0;
    cfg->driver_right = 0;
    cfg->gps_enabled = 1;
    cfg->mic_enabled = 0;
    cfg->audio_card = 0;
    cfg->mic_dev = 0;
    cfg->mic_voices = 1;
    cfg->mic_voice_idx = 0;
    cfg->headunit_name = "BMW NBT EVO";

    switch (screen_mode) {
    case EVO_MODE_CID_1440x540:
        cfg->res_enum = EVO_RES_1280x720;
        cfg->margin_w = 0u;
        cfg->margin_h = 240u; /* 1280x480 (8:3) -> clean 1.125x scale to 1440x540 */
        cfg->dpi      = 160u;
        break;
    case EVO_MODE_SPLIT_800x480:
        cfg->res_enum = EVO_RES_800x480;
        cfg->margin_w = 0u;
        cfg->margin_h = 0u;
        cfg->dpi      = 140u;
        break;
    case EVO_MODE_COMPAT_800x480:
        cfg->res_enum = EVO_RES_800x480;
        cfg->margin_w = 0u;
        cfg->margin_h = 180u; /* 800x300 (8:3) -> scales to 1280x480 at minimal decode CPU */
        cfg->dpi      = 110u;
        break;
    case EVO_MODE_CID_1280x480:
    default:
        cfg->res_enum = EVO_RES_1280x720;
        cfg->margin_w = 0u;
        cfg->margin_h = 240u; /* 1280x480 native 1:1 on 8.8" NBT EVO CID */
        cfg->dpi      = 160u;
        break;
    }
    aa_res_dimensions(cfg->res_enum, &sw, &sh);
    cfg->touch_w = sw;
    cfg->touch_h = sh;
}

static int read_cfg_file(const char *dir, const char *name, char *buf, size_t cap) {
    char path[256];
    int fd;
    ssize_t n;
    if (!dir || !name || cap < 2) return 0;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
    return (int)n;
}

static int cfg_file_exists(const char *dir, const char *name) {
    char path[256];
    if (!dir || !name) return 0;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return access(path, F_OK) == 0;
}

void aa_cfg_load_files(aa_session_cfg_t *cfg) {
    char b[128];
    if (!cfg || !cfg->data_dir) return;

    if (cfg_file_exists(cfg->data_dir, EVO_SW_AAUDIO_ON)) cfg->usb_media = 1;
    if (cfg_file_exists(cfg->data_dir, EVO_SW_TOUCH_ON))  cfg->touch_enabled = 1;

    if (read_cfg_file(cfg->data_dir, EVO_CFG_DRIVER, b, sizeof b) > 0) {
        const char *p = b;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        cfg->driver_right = (*p == 'r' || *p == 'R') ? 1 : 0;
    }
    if (read_cfg_file(cfg->data_dir, EVO_CFG_GPS, b, sizeof b) > 0) {
        const char *p = b;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if ((p[0] == 'o' || p[0] == 'O') && (p[1] == 'f' || p[1] == 'F'))
            cfg->gps_enabled = 0;
    }
    /* video.txt: "res_enum fps_enum margin_w margin_h dpi [topleft|center]" */
    if (read_cfg_file(cfg->data_dir, EVO_CFG_VIDEO, b, sizeof b) > 0) {
        unsigned r = 0, fps = 0, mw = 0, mh = 0, dpi = 0;
        int k = sscanf(b, "%u %u %u %u %u", &r, &fps, &mw, &mh, &dpi);
        if (k >= 1 && r >= 1 && r <= 3) cfg->res_enum = r;
        if (k >= 2 && (fps == 1 || fps == 2)) cfg->fps_enum = fps;
        if (k >= 4) {
            unsigned sw, sh;
            aa_res_dimensions(cfg->res_enum, &sw, &sh);
            if (mw < sw - 200u && mh < sh - 160u) {
                cfg->margin_w = mw;
                cfg->margin_h = mh;
            }
        }
        if (k >= 5 && dpi >= 60u && dpi <= 400u) cfg->dpi = dpi;
        if (strstr(b, "center")) cfg->topleft = 0;
        else if (strstr(b, "top")) cfg->topleft = 1;
        aa_res_dimensions(cfg->res_enum, &cfg->touch_w, &cfg->touch_h);
    }
    /* audio.txt: "card media_dev voice_dev mic_dev mic_voices mic_voice_idx" */
    if (read_cfg_file(cfg->data_dir, EVO_CFG_AUDIO, b, sizeof b) > 0) {
        int card = 0, mdev = 0, vdev = 1, cdev = 0, cvoices = 1, cvidx = 0;
        int k = sscanf(b, "%d %d %d %d %d %d", &card, &mdev, &vdev, &cdev, &cvoices, &cvidx);
        (void)mdev; (void)vdev;
        if (k >= 4 && cdev >= 0) {
            cfg->audio_card = card;
            cfg->mic_dev = cdev;
            cfg->mic_enabled = 1;
            if (k >= 5 && cvoices > 0) cfg->mic_voices = cvoices;
            if (k >= 6 && cvidx >= 0)  cfg->mic_voice_idx = cvidx;
        }
    }
}

/* ---------------- service discovery & sensor events ---------------- */
static int send_sd_response(aa_t *a) {
    const aa_session_cfg_t *scfg = a->cfg;
    pb_t sd, ch, sub, cfg, item;
    unsigned sw = 1280u, sh = 720u;

    memset(&sd, 0, sizeof sd);
    aa_res_dimensions(scfg->res_enum, &sw, &sh);

    /* Channel 2: Sensors — DRIVING_STATUS(13), optional LOCATION(1) */
    memset(&ch, 0, sizeof ch);
    memset(&sub, 0, sizeof sub);
    memset(&item, 0, sizeof item);
    pb_u(&item, 1, 13u);
    pb_msg(&sub, 1, &item);
    if (scfg->gps_enabled) {
        memset(&item, 0, sizeof item);
        pb_u(&item, 1, 1u);
        pb_msg(&sub, 1, &item);
    }
    pb_u(&ch, 1, CH_SENSOR);
    pb_msg(&ch, 2, &sub);
    pb_msg(&sd, 1, &ch);

    /* Channel 3: Video (H.264) */
    memset(&ch, 0, sizeof ch);
    memset(&sub, 0, sizeof sub);
    memset(&cfg, 0, sizeof cfg);
    pb_u(&cfg, 1, scfg->res_enum);
    pb_u(&cfg, 2, scfg->fps_enum);
    pb_u(&cfg, 3, scfg->margin_w);
    pb_u(&cfg, 4, scfg->margin_h);
    pb_u(&cfg, 5, scfg->dpi);
    if (scfg->topleft && (scfg->margin_w || scfg->margin_h)) {
        pb_t ins, ui;
        memset(&ins, 0, sizeof ins);
        memset(&ui, 0, sizeof ui);
        if (scfg->margin_h) pb_u(&ins, 2, scfg->margin_h); /* bottom */
        if (scfg->margin_w) pb_u(&ins, 4, scfg->margin_w); /* right */
        pb_msg(&ui, 1, &ins);
        pb_msg(&cfg, 11, &ui);
    }
    pb_u(&sub, 1, 3u /* MEDIA_CODEC_VIDEO_H264_BP */);
    pb_msg(&sub, 4, &cfg);
    pb_u(&sub, 5, 1u);
    pb_u(&ch, 1, CH_VIDEO);
    pb_msg(&ch, 3, &sub);
    pb_msg(&sd, 1, &ch);

    /* Channel 1: Input (iDrive rotary + DPAD + media keys + optional touchscreen) */
    memset(&ch, 0, sizeof ch);
    memset(&sub, 0, sizeof sub);
    {
        static const unsigned kc[] = {3, 4, 19, 20, 21, 22, 23, 65536, 84, 85, 87, 88, 126, 127};
        unsigned i;
        for (i = 0; i < sizeof kc / sizeof kc[0]; ++i) pb_u(&sub, 1, kc[i]);
    }
    if (scfg->touch_enabled) {
        pb_t tc;
        memset(&tc, 0, sizeof tc);
        pb_u(&tc, 1, scfg->touch_w ? scfg->touch_w : sw);
        pb_u(&tc, 2, scfg->touch_h ? scfg->touch_h : sh);
        pb_u(&tc, 3, 1u /* CAPACITIVE */);
        pb_msg(&sub, 2, &tc);
    }
    pb_u(&ch, 1, CH_INPUT);
    pb_msg(&ch, 4, &sub);
    pb_msg(&sd, 1, &ch);

    /* Channels 4/5/6/7: Audio & Mic */
    audio_discovery(&sd, scfg);

    /* Head-unit identity */
    pb_str(&sd, 2, scfg->headunit_name ? scfg->headunit_name : "BMW NBT EVO");
    pb_str(&sd, 3, "BMW NBT EVO");
    pb_str(&sd, 4, "2018");
    pb_str(&sd, 5, "NBTEVO0001");
    pb_u(&sd, 6, scfg->driver_right ? 1u : 0u);
    pb_str(&sd, 7, "BMW");
    pb_str(&sd, 8, "HU_NBT2");
    pb_str(&sd, 9, "1");
    pb_str(&sd, 10, EVO_AA_VERSION);
    pb_u(&sd, 11, 0u);
    pb_u(&sd, 12, 0u);

    if (send_msg(a, CH_CONTROL, 0, M_SD_RESP, sd.b, sd.n)) {
        a->lg("AA SERVICE_DISCOVERY_RESPONSE send failed");
        return -1;
    }
    a->lg("AA tx SERVICE_DISCOVERY_RESPONSE %u bytes: %ux%u (UI %ux%u, dpi %u, %ufps, touch=%d, audio=%s, driver=%s)",
          (unsigned)sd.n, sw, sh, sw - scfg->margin_w, sh - scfg->margin_h, scfg->dpi,
          scfg->fps_enum == EVO_FPS_60 ? 60u : 30u, scfg->touch_enabled,
          g_usb_media ? (g_usb_media_aac ? "USB-AAC" : "USB-PCM") : "BT-A2DP",
          scfg->driver_right ? "RHD" : "LHD");
    return 0;
}

static void send_sensor_events(aa_t *a) {
    pb_t ev, s;
    memset(&ev, 0, sizeof ev);
    memset(&s, 0, sizeof s);
    pb_u(&s, 1, 0u); /* DRIVING_STATUS_UNRESTRICTED */
    pb_msg(&ev, 13, &s);
    send_msg(a, CH_SENSOR, 0, SENSOR_EVENT, ev.b, ev.n);
    a->lg("AA tx sensor event (driving=unrestricted)");
}

static void send_video_focus(aa_t *a, int projected) {
    pb_t f;
    memset(&f, 0, sizeof f);
    pb_u(&f, 1, projected ? 1u : 2u); /* 1=PROJECTED, 2=NATIVE */
    pb_u(&f, 2, 0u);                  /* unrequested=false */
    send_msg(a, CH_VIDEO, 0, AV_VIDEO_FOCUS_IND, f.b, f.n);
}

static void send_input_event(aa_t *a, int kind, int code, int val) {
    pb_t ev, outer, item;
    unsigned long long ts;

    if (kind == EVO_IN_BYEBYE) {
        memset(&ev, 0, sizeof ev);
        pb_u(&ev, 1, 1u); /* USER_SELECTION */
        send_msg(a, CH_CONTROL, 0, M_SHUTDOWN_REQ, ev.b, ev.n);
        a->lg("AA disconnect: SHUTDOWN_REQUEST sent");
        return;
    }
    if (kind == EVO_IN_PROJECT) {
        g_proj = val ? 1 : 0;
        if (a->cfg && a->cfg->ipc) a->cfg->ipc->projected = (uint32_t)g_proj;
        send_video_focus(a, g_proj);
        a->lg("AA video focus requested -> %s", g_proj ? "PROJECTED" : "NATIVE");
        return;
    }
    if (kind == EVO_IN_LOCATION) {
        int lat_e7 = (int)(((long long)code * 1800000000LL) >> 31);
        int lon_e7 = (int)(((long long)val  * 1800000000LL) >> 31);
        if (!a->vframes || !a->cfg->gps_enabled) return;
        memset(&ev, 0, sizeof ev);
        memset(&item, 0, sizeof item);
        ts = mono_us();
        pb_u(&item, 1, (unsigned long)(ts & 0xffffffffUL));
        pb_s32(&item, 2, lat_e7);
        pb_s32(&item, 3, lon_e7);
        pb_u(&item, 4, 10000u); /* 10 m accuracy */
        pb_msg(&ev, 1, &item);
        send_msg(a, CH_SENSOR, 0, SENSOR_EVENT, ev.b, ev.n);
        return;
    }

    memset(&ev, 0, sizeof ev);
    memset(&outer, 0, sizeof outer);
    memset(&item, 0, sizeof item);
    ts = mono_us();
    pb_u(&ev, 1, (unsigned long)(ts & 0xffffffffUL));

    if (kind == EVO_IN_KEY) {
        pb_u(&item, 1, (unsigned long)code);
        pb_u(&item, 2, val ? 1u : 0u);
        pb_u(&item, 3, 0u); /* metastate */
        pb_u(&item, 4, 0u); /* longpress */
        pb_msg(&outer, 1, &item);
        pb_msg(&ev, 4, &outer);
    } else if (kind == EVO_IN_REL) {
        pb_u(&item, 1, (unsigned long)code);
        pb_s32(&item, 2, val);
        pb_msg(&outer, 1, &item);
        pb_msg(&ev, 6, &outer);
    } else if (kind == EVO_IN_TOUCH) {
        unsigned tx  = EVO_TOUCH_UNPACK_X(code);
        unsigned ty  = EVO_TOUCH_UNPACK_Y(code);
        unsigned act = EVO_TOUCH_UNPACK_ACT(val);
        unsigned pid = EVO_TOUCH_UNPACK_PID(val);
        pb_u(&item, 1, tx);
        pb_u(&item, 2, ty);
        pb_u(&item, 3, pid);
        pb_msg(&outer, 1, &item);
        pb_u(&outer, 2, 0u);  /* action_index */
        pb_u(&outer, 3, act); /* TouchAction */
        pb_msg(&ev, 3, &outer);
    } else {
        return;
    }
    send_msg(a, CH_INPUT, 0, INPUT_EVENT_IND, ev.b, ev.n);
}

static void input_drain(aa_t *a) {
    evo_ipc_t *ipc = a->cfg ? a->cfg->ipc : 0;

    mic_poll(a);

    /* 1. Drain local queue */
    for (;;) {
        int kind, code, val;
        pthread_mutex_lock(&g_inmu);
        if (g_inr == g_inw) { pthread_mutex_unlock(&g_inmu); break; }
        {
            unsigned i = g_inr++ & 63u;
            kind = g_inq[i].kind;
            code = g_inq[i].code;
            val  = g_inq[i].val;
        }
        pthread_mutex_unlock(&g_inmu);
        send_input_event(a, kind, code, val);
    }

    /* 2. Drain IPC SHM rings (plugin + display touch) & commands & GPS */
    if (ipc && ipc->magic == EVO_IPC_MAGIC) {
        evo_input_evt_t ev;
        int n = 0;
        while (n++ < 32 && evo_ipc_pop_input(ipc, &ev)) {
            send_input_event(a, ev.kind, ev.code, ev.value);
        }
        if (ipc->gps_seq != a->last_gps_seq) {
            int32_t lat = ipc->gps_lat_raw;
            int32_t lon = ipc->gps_lon_raw;
            a->last_gps_seq = ipc->gps_seq;
            if (lat || lon) send_input_event(a, EVO_IN_LOCATION, lat, lon);
        }
        if (ipc->cmd_seq != a->last_cmd_seq) {
            uint32_t c = ipc->cmd;
            a->last_cmd_seq = ipc->cmd_seq;
            ipc->cmd_ack_seq = a->last_cmd_seq;
            if (c == EVO_CMD_DISCONNECT || c == EVO_CMD_STOP_DAEMON) {
                send_input_event(a, EVO_IN_BYEBYE, 0, 0);
            } else if (c == EVO_CMD_SHOW_DISPLAY) {
                g_proj_req = 1;
            } else if (c == EVO_CMD_HIDE_DISPLAY) {
                send_input_event(a, EVO_IN_PROJECT, 0, 0);
            }
        }
        ipc->heartbeat_ms = mono_ms32();
    }

    /* 3. Handle IDR request from display or projection re-request */
    {
        int idr = evo_video_want_idr();
        if (idr || g_proj_req) {
            g_proj_req = 0;
            g_proj = 1;
            if (ipc) ipc->projected = 1;
            if (idr) send_video_focus(a, 0); /* NATIVE -> PROJECTED forces fresh IDR */
            send_video_focus(a, 1);
            a->lg("AA focus PROJECTED (%s)", idr ? "IDR request" : "plugin request");
        }
    }
}

static int on_video(aa_t *a, int id, const unsigned char *p, size_t n) {
    size_t off = (id == AV_MEDIA_TS) ? 8u : 0u;
    if (n <= off || evo_video_push(id, p, n) != 0) {
        a->lg("AA VIDEO_REJECTED id=%d bytes=%u; no ACK", id, (unsigned)n);
        return -1;
    }
    a->vbytes += (unsigned long)(n - off);
    a->vframes++;
    if (a->vframes <= 3) hexline(a, "AA video", p + off, n - off);
    if (a->vframes % 60 == 1)
        a->lg("AA video frames=%lu bytes=%lu", a->vframes, a->vbytes);

    if (a->cfg && a->cfg->ipc) {
        uint32_t fin = 0, fdrop = 0;
        evo_video_stats(&fin, &fdrop);
        a->cfg->ipc->video_frames = fin;
        a->cfg->ipc->video_drops  = fdrop;
        a->cfg->ipc->state        = EVO_STATE_VIDEO_ON;
    }

    {
        pb_t ack;
        memset(&ack, 0, sizeof ack);
        pb_u(&ack, 1, (unsigned long)a->vsession);
        pb_u(&ack, 2, 1u);
        if (send_msg(a, CH_VIDEO, 0, AV_ACK, ack.b, ack.n)) return -1;
    }

    if (evo_video_want_idr()) {
        send_video_focus(a, 0);
        send_video_focus(a, 1);
        a->lg("AA IDR request: video focus toggled");
    }
    return 0;
}

static int dispatch(aa_t *a, int *stage, char *summary, size_t sn) {
    int ch = a->msg_ch, id;
    const unsigned char *b;
    size_t n;
    pb_t r;

    if (a->msgn < 2) return 0;
    id = ((int)a->msg[0] << 8) | a->msg[1];
    b  = a->msg + 2;
    n  = a->msgn - 2;
    memset(&r, 0, sizeof r);

    if (!((ch == CH_VIDEO || (ch >= 4 && ch <= 6)) && (id == AV_MEDIA || id == AV_MEDIA_TS))) {
        a->lg("AA rx ch=%d flags=0x%02x msg=0x%04x %s len=%u", ch, a->msg_flags, id,
              (ch == CH_CONTROL || (a->msg_flags & F_CONTROL)) ? ctlname(id) : "service",
              (unsigned)n);
    }

    if ((a->msg_flags & F_CONTROL) && id == M_CH_OPEN_REQ) {
        if (ch >= 4 && ch <= 6 && audio_open(a, ch) != 0) {
            pb_u(&r, 1, 1u);
            send_msg(a, ch, 1, M_CH_OPEN_RESP, r.b, r.n);
            return 1;
        }
        pb_u(&r, 1, 0u);
        send_msg(a, ch, 1, M_CH_OPEN_RESP, r.b, r.n);
        a->lg("AA channel %d opened", ch);
        if (ch == CH_SENSOR) send_sensor_events(a);
        return 0;
    }

    if (ch == CH_CONTROL) {
        switch (id) {
        case M_SD_REQ:
            if (send_sd_response(a) != 0) return 1;
            if (*stage < 4) *stage = 4;
            snprintf(summary, sn, "SD answered; waiting for channels");
            return 0;
        case M_PING_REQ:
            pb_u(&r, 1, 0u);
            send_msg(a, CH_CONTROL, 0, M_PING_RESP, r.b, r.n);
            return 0;
        case M_AUDIO_FOCUS_REQ: {
            unsigned long focus = 0;
            int present = 0;
            unsigned state;
            if (audio_uint(b, n, 1, &focus, &present) || !present || focus < 1 || focus > 4)
                return 1;
            state = (focus == 4) ? 3u : (focus == 3) ? 7u : (unsigned)focus;
            pb_u(&r, 1, state);
            a->lg("AA audio focus req=%lu -> state=%u", focus, state);
            return send_msg(a, CH_CONTROL, 0, M_AUDIO_FOCUS_RESP, r.b, r.n) != 0;
        }
        case M_NAV_FOCUS_REQ:
            pb_u(&r, 1, 2u); /* PROJECTED */
            send_msg(a, CH_CONTROL, 0, M_NAV_FOCUS_RESP, r.b, r.n);
            return 0;
        case M_SHUTDOWN_REQ:
            send_msg(a, CH_CONTROL, 0, M_SHUTDOWN_RESP, 0, 0);
            a->lg("AA phone requested shutdown");
            return 1;
        case M_SHUTDOWN_RESP:
            a->lg("AA phone confirmed shutdown");
            return 1;
        default:
            return 0;
        }
    }

    if (ch >= 4 && ch <= 6) return audio_dispatch(a, ch, id, b, n);
    if (ch == 7) return microphone_dispatch(a, id, b, n);

    if (ch == CH_SENSOR && id == SENSOR_START_REQ) {
        pb_u(&r, 1, 0u);
        send_msg(a, CH_SENSOR, 0, SENSOR_START_RESP, r.b, r.n);
        send_sensor_events(a);
        return 0;
    }
    if (ch == CH_INPUT && id == INPUT_BINDING_REQ) {
        pb_u(&r, 1, 0u);
        send_msg(a, CH_INPUT, 0, INPUT_BINDING_RESP, r.b, r.n);
        if (*stage < 5) *stage = 5;
        return 0;
    }
    if (ch == CH_VIDEO) {
        if (id == AV_SETUP_REQ) {
            pb_u(&r, 1, 2u); /* READY */
            pb_u(&r, 2, 1u); /* max_unacked */
            pb_u(&r, 3, 0u); /* config 0 */
            send_msg(a, CH_VIDEO, 0, AV_SETUP_RESP, r.b, r.n);
            send_video_focus(a, 1);
            a->lg("AA video setup answered + focus given");
            return 0;
        }
        if (id == AV_START) {
            unsigned sw = 1280u, sh = 720u;
            if (n >= 2 && b[0] == 0x08) a->vsession = b[1] & 0x7f;
            aa_res_dimensions(a->cfg->res_enum, &sw, &sh);
            if (evo_video_open(a->lg, sw, sh, a->cfg->margin_w, a->cfg->margin_h,
                               a->cfg->topleft, a->cfg->fps_enum == EVO_FPS_60 ? 60u : 30u) != 0) {
                snprintf(summary, sn, "video SHM ring open failed");
                return 1;
            }
            if (a->cfg && a->cfg->ipc) {
                a->cfg->ipc->video_width  = sw;
                a->cfg->ipc->video_height = sh;
            }
            if (*stage < 6) *stage = 6;
            snprintf(summary, sn, "VIDEO START %ux%u session %d", sw, sh, a->vsession);
            return 0;
        }
        if (id == AV_STOP) {
            evo_video_close();
            a->lg("AA video stop");
            return 0;
        }
        if (id == AV_VIDEO_FOCUS_REQ) {
            unsigned long mode = 0;
            int has = 0;
            if (audio_uint(b, n, 2, &mode, &has) || !has) mode = 1;
            g_proj = (mode == 2) ? 0 : 1;
            if (a->cfg && a->cfg->ipc) a->cfg->ipc->projected = (uint32_t)g_proj;
            send_video_focus(a, g_proj);
            a->lg("AA video focus -> %s", g_proj ? "PROJECTED" : "NATIVE");
            return 0;
        }
        if (id == AV_MEDIA || id == AV_MEDIA_TS) {
            if (on_video(a, id, b, n) != 0) {
                snprintf(summary, sn, "video stream error");
                return 1;
            }
            if (*stage < 7) *stage = 7;
            snprintf(summary, sn, "VIDEO H.264: %lu frames, %lu KB", a->vframes, a->vbytes / 1024u);
            return 0;
        }
    }
    return 0;
}

static void ipc_update_stage(const aa_session_cfg_t *cfg, int stage, uint32_t state) {
    if (!cfg || !cfg->ipc || cfg->ipc->magic != EVO_IPC_MAGIC) return;
    cfg->ipc->aa_stage = (uint32_t)stage;
    cfg->ipc->state = state;
}

int aa_session(aa_transport_t *t, const aa_pki_t *pki, const aa_session_cfg_t *cfg,
               aa_log_fn lg, aa_status_fn st, char *summary, size_t sn) {
    aa_t a;
    aa_session_cfg_t def_cfg;
    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context rng;
    mbedtls_x509_crt crt;
    mbedtls_pk_context key;
    mbedtls_ssl_config ssl_cfg;
    mbedtls_ssl_context ssl;
    unsigned char body[8];
    int stage = 0, rc, i, idle = 0;
    char e[100];

    if (!cfg) {
        aa_cfg_defaults(&def_cfg, EVO_DATA_DIR, EVO_MODE_CID_1280x480);
        cfg = &def_cfg;
    }

    memset(&a, 0, sizeof a);
    a.t = t;
    a.cfg = cfg;
    a.lg = lg;
    a.rx  = (unsigned char *)malloc(EVO_RXCAP);
    a.msg = (unsigned char *)malloc(EVO_RXCAP);
    if (!a.rx || !a.msg) {
        free(a.rx);
        free(a.msg);
        snprintf(summary, sn, "out of memory");
        return 0;
    }
    if (cfg->ipc && cfg->ipc->magic == EVO_IPC_MAGIC) {
        a.last_cmd_seq = cfg->ipc->cmd_seq;
        a.last_gps_seq = cfg->ipc->gps_seq;
    }

    audio_reset();
    mic_init_cfg(cfg);
    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&rng);
    mbedtls_x509_crt_init(&crt);
    mbedtls_pk_init(&key);
    mbedtls_ssl_config_init(&ssl_cfg);
    mbedtls_ssl_init(&ssl);
    snprintf(summary, sn, "no response from phone");

    /* 1. Version exchange */
    ipc_update_stage(cfg, 0, EVO_STATE_HANDSHAKE);
    st("AA: VERSION_REQUEST");
    body[0] = 0; body[1] = 1; body[2] = 0; body[3] = 1;
    if (send_msg(&a, CH_CONTROL, 0, M_VER_REQ, body, 4)) {
        lg("AA send version failed");
        goto out;
    }
    rc = read_msg(&a, 5000);
    if (rc != 1) {
        lg("AA no VERSION_RESPONSE rc=%d", rc);
        goto out;
    }
    if (a.msgn >= 8 && (((int)a.msg[0] << 8) | a.msg[1]) == M_VER_RESP) {
        int maj = ((int)a.msg[2] << 8) | a.msg[3];
        int min = ((int)a.msg[4] << 8) | a.msg[5];
        int stt = ((int)a.msg[6] << 8) | a.msg[7];
        lg("AA VERSION_RESPONSE %d.%d status=%d", maj, min, stt);
        snprintf(summary, sn, "version %d.%d %s", maj, min, stt == 0 ? "OK" : "MISMATCH");
        if (stt != 0) goto out;
        stage = 1;
        ipc_update_stage(cfg, stage, EVO_STATE_HANDSHAKE);
    } else {
        lg("AA unexpected message instead of VERSION_RESPONSE");
        goto out;
    }

    /* 2. TLS 1.2 handshake (head unit = TLS client) */
    st("AA: TLS handshake");
    mbedtls_entropy_add_source(&ent, evo_aa_entropy, 0, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    if ((rc = mbedtls_ctr_drbg_seed(&rng, mbedtls_entropy_func, &ent,
                                    (const unsigned char *)"nbtevoaa", 8))) {
        lg("AA drbg -0x%04x", -rc);
        goto out;
    }
    if ((rc = mbedtls_x509_crt_parse(&crt, pki->crt, pki->crt_len))) {
        mbedtls_strerror(rc, e, sizeof e);
        lg("AA HU cert parse -0x%04x %s", -rc, e);
        goto out;
    }
    if ((rc = mbedtls_pk_parse_key(&key, pki->key, pki->key_len, 0, 0,
                                   mbedtls_ctr_drbg_random, &rng))) {
        mbedtls_strerror(rc, e, sizeof e);
        lg("AA HU key parse -0x%04x %s", -rc, e);
        goto out;
    }
    mbedtls_ssl_config_defaults(&ssl_cfg, MBEDTLS_SSL_IS_CLIENT,
                                MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_min_tls_version(&ssl_cfg, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&ssl_cfg, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&ssl_cfg, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_verify(&ssl_cfg, verify_any, &a);
    mbedtls_ssl_conf_rng(&ssl_cfg, mbedtls_ctr_drbg_random, &rng);
    {
        static const int suites[] = {
            MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
            MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
            MBEDTLS_TLS_RSA_WITH_AES_128_GCM_SHA256,
            MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
            0
        };
        mbedtls_ssl_conf_ciphersuites(&ssl_cfg, suites);
    }
    if ((rc = mbedtls_ssl_conf_own_cert(&ssl_cfg, &crt, &key))) {
        lg("AA own cert -0x%04x", -rc);
        goto out;
    }
    if ((rc = mbedtls_ssl_setup(&ssl, &ssl_cfg))) {
        lg("AA ssl setup -0x%04x", -rc);
        goto out;
    }
    mbedtls_ssl_set_bio(&ssl, &a, bio_send, bio_recv, 0);

    for (i = 0; i < 60; ++i) {
        rc = mbedtls_ssl_handshake(&ssl);
        if (a.tout_n) {
            if (send_msg(&a, CH_CONTROL, 0, M_SSL, a.tout, a.tout_n)) {
                lg("AA send SSL_HANDSHAKE failed");
                goto out;
            }
            a.tout_n = 0;
        }
        if (rc == 0) break;
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            mbedtls_strerror(rc, e, sizeof e);
            lg("AA TLS FAIL -0x%04x %s", -rc, e);
            snprintf(summary, sn, "version OK, TLS failed -0x%04x", -rc);
            goto out;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            int r = read_msg(&a, 8000);
            if (r != 1) {
                lg("AA TLS wait phone rc=%d", r);
                snprintf(summary, sn, "version OK, TLS timeout");
                goto out;
            }
            if (a.msgn >= 2 && (((int)a.msg[0] << 8) | a.msg[1]) == M_SSL) {
                tin_push(&a, a.msg + 2, a.msgn - 2);
            }
        }
    }
    if (rc != 0) { lg("AA TLS did not finish"); goto out; }
    lg("AA TLS_OK %s %s", mbedtls_ssl_get_version(&ssl), mbedtls_ssl_get_ciphersuite(&ssl));
    stage = 2;
    ipc_update_stage(cfg, stage, EVO_STATE_HANDSHAKE);
    snprintf(summary, sn, "TLS OK %s", mbedtls_ssl_get_ciphersuite(&ssl));

    /* 3. AUTH_COMPLETE in clear -> switch to encrypted frames */
    body[0] = 0x08; body[1] = 0x00;
    if (send_msg(&a, CH_CONTROL, 0, M_AUTH, body, 2)) goto out;
    stage = 3;
    a.ssl = &ssl;
    a.enc = 1;
    ipc_update_stage(cfg, stage, EVO_STATE_ACTIVE);
    st("AA: session active");

    /* 4. Main session loop (20 ms slices for responsive input/touch; 60 s silence timeout) */
    g_proj = 1;
    g_proj_req = 0;
    if (cfg->ipc && cfg->ipc->magic == EVO_IPC_MAGIC) cfg->ipc->projected = 1;

    while (idle < 3000) {
        int r;
        if (cfg->stop_flag && *cfg->stop_flag) {
            send_input_event(&a, EVO_IN_BYEBYE, 0, 0);
            break;
        }
        if (evo_video_failed()) {
            snprintf(summary, sn, "video ring error");
            break;
        }
        input_drain(&a);
        r = read_msg(&a, 20);
        if (r == 0) { ++idle; continue; }
        if (r < 0) { lg("AA session read rc=%d", r); break; }
        idle = 0;
        if (dispatch(&a, &stage, summary, sn)) break;
        if (cfg->ipc && cfg->ipc->magic == EVO_IPC_MAGIC) {
            cfg->ipc->aa_stage = (uint32_t)stage;
        }
        if (stage >= 7 && a.vframes % 60 == 0) {
            char m[96];
            snprintf(m, sizeof m, "AA: video %lu frames %lu KB", a.vframes, a.vbytes / 1024u);
            st(m);
        }
    }

out:
    mic_session_end();
    audio_close();
    evo_video_close();
    lg("AA stage=%d summary=%s frames=%lu bytes=%lu", stage, summary, a.vframes, a.vbytes);
    a.ssl = 0;
    a.enc = 0;
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&ssl_cfg);
    mbedtls_pk_free(&key);
    mbedtls_x509_crt_free(&crt);
    mbedtls_ctr_drbg_free(&rng);
    mbedtls_entropy_free(&ent);
    free(a.rx);
    free(a.msg);
    for (i = 0; i < (int)(sizeof a.partial / sizeof a.partial[0]); ++i)
        free(a.partial[i].data);
    return stage;
}
