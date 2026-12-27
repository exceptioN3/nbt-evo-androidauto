/* Android Auto audio channels (ch4 media, ch5 speech, ch6 system) -> /nbtevo_aa_audio SHM ring.
 * Included by aa_core.c after protobuf & frame helpers.
 *
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_audio.h with NBT EVO improvements:
 *   - Default mode: BT Audio (ch4 NOT announced -> phone plays music via BMW A2DP
 *     and calls via BMW HFP; steering wheel keys & volume work natively!)
 *   - USB Audio mode (aaaudio.on): ch4 announced as 48 kHz 16-bit stereo PCM (codec 1)
 *     by default (QNX io-audio plays PCM directly with zero AAC decode CPU),
 *     or AAC-LC (codec 2) if cfg->usb_media_aac == 1.
 *   - Ch5 (speech/nav, 16 kHz mono PCM) and Ch6 (system, 16 kHz mono PCM) always
 *     written to /nbtevo_aa_audio for nbtevo_aa_audio (QNX io-audio).
 */
#ifndef EVO_AA_AUDIO_H
#define EVO_AA_AUDIO_H

#include <sys/mman.h>
#include "evo_aring.h"

static evo_aring_hdr_t *g_aring = 0;

static evo_aring_hdr_t *aring_get(void) {
    int fd;
    void *m;
    if (g_aring) return g_aring;
    fd = shm_open(EVO_ARING_NAME, O_RDWR | O_CREAT, 0666);
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)EVO_ARING_BYTES) != 0) {
        close(fd);
        return 0;
    }
    m = mmap(0, EVO_ARING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return 0;
    g_aring = (evo_aring_hdr_t *)m;
    if (g_aring->magic != EVO_ARING_MAGIC || g_aring->chsize != EVO_ARING_CH) {
        memset(g_aring, 0, sizeof *g_aring);
        g_aring->chsize = EVO_ARING_CH;
        g_aring->magic = EVO_ARING_MAGIC;
    }
    return g_aring;
}

static void aring_put(int c, const unsigned char *b, size_t n) {
    evo_aring_hdr_t *h = g_aring;
    uint8_t *d;
    uint32_t w;
    if (!h || c < 0 || c >= 3) return;
    d = evo_aring_data(h, c);
    w = h->wpos[c];
    if (n > EVO_ARING_CH) {
        b += n - EVO_ARING_CH;
        w += (uint32_t)(n - EVO_ARING_CH);
        n = EVO_ARING_CH;
    }
    while (n) {
        uint32_t o = w & (EVO_ARING_CH - 1u);
        uint32_t k = EVO_ARING_CH - o;
        if (k > n) k = (uint32_t)n;
        memcpy(d + o, b, k);
        b += k;
        n -= k;
        w += k;
    }
    evo_mem_barrier();
    h->wpos[c] = w;
}

typedef struct {
    int opened, ready, active;
    unsigned long session, bytes, frames;
} aa_audio_state_t;

static aa_audio_state_t g_audio[3];
static int g_usb_media = 0;
static int g_usb_media_aac = 0;

static void audio_reset(void) {
    memset(g_audio, 0, sizeof g_audio);
}

static void audio_close(void) {
    int i;
    for (i = 0; i < 3; ++i) {
        if (g_aring) g_aring->active[i] = 0;
        g_audio[i].opened = 0;
        g_audio[i].ready = 0;
        g_audio[i].active = 0;
    }
}

/* Protobuf u32 field reader (skips unknown fields, rejects truncated/overflow input). */
static int audio_var(const unsigned char *b, size_t n, size_t *o, unsigned long *v) {
    unsigned i;
    *v = 0;
    for (i = 0; i < 5; ++i) {
        unsigned c;
        if (*o >= n) return -1;
        c = b[(*o)++];
        if (i == 4 && (c & 0xf0u)) return -1;
        *v |= (unsigned long)(c & 127u) << (7u * i);
        if (!(c & 128u)) return 0;
    }
    return -1;
}

static int audio_uint(const unsigned char *b, size_t n, unsigned f, unsigned long *v, int *present) {
    size_t o = 0;
    unsigned long k, x;
    *v = 0;
    *present = 0;
    while (o < n) {
        if (audio_var(b, n, &o, &k) || !(k >> 3)) return -1;
        if ((k & 7u) == 0u) {
            if (audio_var(b, n, &o, &x)) return -1;
            if ((k >> 3) == f) { *v = x; *present = 1; }
        } else {
            if ((k >> 3) == f) return -1;
            if ((k & 7u) == 2u) { if (audio_var(b, n, &o, &x)) return -1; }
            else if ((k & 7u) == 1u) x = 8;
            else if ((k & 7u) == 5u) x = 4;
            else return -1;
            if (x > n - o) return -1;
            o += (size_t)x;
        }
    }
    return 0;
}

static void audio_discovery(pb_t *sd, const aa_session_cfg_t *scfg) {
    int i;
    g_usb_media = scfg->usb_media ? 1 : 0;
    g_usb_media_aac = scfg->usb_media_aac ? 1 : 0;

    for (i = 0; i < 3; ++i) {
        pb_t ch, sub, cfg;
        if (i == 0 && !g_usb_media) continue;
        memset(&ch, 0, sizeof ch);
        memset(&sub, 0, sizeof sub);
        memset(&cfg, 0, sizeof cfg);
        /* AudioConfig: 1=sample_rate, 2=bit_depth, 3=channel_count */
        pb_u(&cfg, 1, i == 0 ? 48000u : 16000u);
        pb_u(&cfg, 2, 16u);
        pb_u(&cfg, 3, i == 0 ? 2u : 1u);
        /* AVChannel: 1=codec (1=PCM, 2=AAC_LC), 2=stream_type (3=MEDIA, 1=GUIDANCE, 2=SYSTEM), 3=audio_cfg, 5=available_while_in_call */
        pb_u(&sub, 1, (i == 0 && g_usb_media_aac) ? 2u : 1u);
        pb_u(&sub, 2, i == 0 ? 3u : (i == 1 ? 1u : 2u));
        pb_msg(&sub, 3, &cfg);
        pb_u(&sub, 5, 1u);
        pb_u(&ch, 1, (unsigned)(4 + i));
        pb_msg(&ch, 3, &sub);
        pb_msg(sd, 1, &ch);
    }

    /* Channel 7: AVInputChannel (microphone, 16 kHz 16-bit mono PCM) */
    {
        pb_t ch, sub, cfg;
        memset(&ch, 0, sizeof ch);
        memset(&sub, 0, sizeof sub);
        memset(&cfg, 0, sizeof cfg);
        pb_u(&cfg, 1, 16000u);
        pb_u(&cfg, 2, 16u);
        pb_u(&cfg, 3, 1u);
        pb_u(&sub, 1, 1u); /* PCM */
        pb_msg(&sub, 2, &cfg);
        pb_u(&sub, 3, 1u); /* max_unacked */
        pb_u(&ch, 1, 7u);
        pb_msg(&ch, 5, &sub);
        pb_msg(sd, 1, &ch);
    }
}

#include "aa_mic.h"

static int audio_open(aa_t *a, int ch) {
    aa_audio_state_t *s = &g_audio[ch - 4];
    if (s->opened) return 0;
    if (!aring_get()) {
        a->lg("AA audio shm_open(%s) failed ch=%d", EVO_ARING_NAME, ch);
        return -1;
    }
    s->opened = 1;
    a->lg("AA audio ch=%d -> shm ring %s", ch, EVO_ARING_NAME);
    return 0;
}

static int audio_dispatch(aa_t *a, int ch, int id, const unsigned char *b, size_t n) {
    aa_audio_state_t *s = &g_audio[ch - 4];
    pb_t r;
    unsigned long cfg = 0, session = 0;
    int has = 0;
    memset(&r, 0, sizeof r);

    if (id == AV_SETUP_REQ) {
        int ok = (s->opened != 0);
        (void)audio_uint(b, n, 1, &cfg, &has);
        s->ready = ok;
        s->active = 0;
        pb_u(&r, 1, ok ? 2u : 1u); /* READY or ERROR */
        pb_u(&r, 2, 1u);           /* max_unacked */
        if (ok) pb_u(&r, 3, 0u);   /* config_index 0 */
        a->lg("AA audio setup ch=%d accepted=%d cfg=%lu", ch, ok, cfg);
        return send_msg(a, ch, 0, AV_SETUP_RESP, r.b, r.n) != 0;
    }
    if (id == AV_START) {
        if (!s->ready || audio_uint(b, n, 1, &session, &has) || !has ||
            session > 0x7fffffffUL || audio_uint(b, n, 2, &cfg, &has)) {
            a->lg("AA audio invalid start ch=%d", ch);
            return 1;
        }
        s->session = session;
        s->active = 1;
        if (g_aring) {
            if (ch == 4) g_aring->codec0 = g_usb_media_aac ? EVO_ACODEC_AAC : EVO_ACODEC_PCM;
            g_aring->gen[ch - 4]++;
            g_aring->active[ch - 4] = 1;
        }
        a->lg("AA audio start ch=%d session=%lu", ch, session);
        return 0;
    }
    if (id == AV_STOP) {
        s->active = 0;
        if (g_aring) g_aring->active[ch - 4] = 0;
        a->lg("AA audio stop ch=%d bytes=%lu", ch, s->bytes);
        return 0;
    }
    if (id == AV_MEDIA || id == AV_MEDIA_TS) {
        size_t off = (id == AV_MEDIA_TS) ? 8u : 0u;
        size_t count;
        if (!s->active) return 0;
        if (n <= off) return 1;
        count = n - off;
        if ((ch != 4 || !g_usb_media_aac) && (count % (ch == 4 ? 4u : 2u)) != 0u) {
            a->lg("AA audio malformed PCM ch=%d len=%u", ch, (unsigned)count);
            return 1;
        }
        if (ch == 4 && g_usb_media_aac) {
            unsigned char hl[2];
            if (count > 65535u) return 1;
            hl[0] = (unsigned char)count;
            hl[1] = (unsigned char)(count >> 8);
            aring_put(0, hl, 2u);
            aring_put(0, b + off, count);
        } else {
            aring_put(ch - 4, b + off, count);
            if (!s->frames) a->lg("AA audio ch=%d first PCM %u bytes", ch, (unsigned)count);
        }
        s->bytes += (unsigned long)count;
        s->frames++;
        pb_u(&r, 1, s->session);
        pb_u(&r, 2, 1u);
        return send_msg(a, ch, 0, AV_ACK, r.b, r.n) != 0;
    }
    a->lg("AA audio unhandled ch=%d id=0x%x", ch, id);
    return 0;
}

#endif /* EVO_AA_AUDIO_H */
