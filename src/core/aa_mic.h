/* Android Auto Microphone channel (ch7) capture for BMW NBT EVO (QNX io-audio).
 * Included by aa_audio.h.
 *
 * When compiled for QNX with -DEVO_HAVE_ASOUND and cfg->mic_enabled == 1, opens the
 * configured QNX io-audio capture device (card/dev/voices/voice_idx from audio.txt)
 * and streams 16 kHz mono S16LE PCM in 1024-byte (32 ms) frames on AA channel 7.
 * Otherwise cleanly replies status=1 (unavailable) to 0x8005 open requests without
 * disrupting the AA session.
 */
#ifndef EVO_AA_MIC_H
#define EVO_AA_MIC_H

#if !defined(EVO_HAVE_ASOUND) || defined(EVO_HOST_TEST)

static volatile int g_speech_want = 0;

static void mic_init_cfg(const aa_session_cfg_t *scfg) { (void)scfg; g_speech_want = 0; }
static void mic_session_end(void) { g_speech_want = 0; }
static void mic_poll(aa_t *a) {
    int voice = (g_aring && g_aring->active[1]) ? 1 : 0;
    g_speech_want = voice;
    if (a->cfg && a->cfg->ipc) a->cfg->ipc->speech_want = (uint32_t)g_speech_want;
}

static int microphone_dispatch(aa_t *a, int id, const unsigned char *b, size_t n) {
    unsigned long open_req = 0;
    int present = 0;
    pb_t r;
    if (id != 0x8005) return 0;
    if (audio_uint(b, n, 1, &open_req, &present) || open_req > 1) return 1;
    if (!open_req) return 0;
    memset(&r, 0, sizeof r);
    pb_u(&r, 1, 0u); /* session */
    pb_u(&r, 2, 1u); /* status = ERROR/unavailable */
    a->lg("AA mic open refused (capture disabled or host build)");
    return send_msg(a, 7, 0, 0x8006, r.b, r.n) != 0;
}

#else

#include <pthread.h>
#include <sys/asoundlib.h>

#define EVO_MIC_CHUNK 1024u         /* 512 samples = 32 ms @ 16 kHz mono S16LE */
#define EVO_MIC_RING  (64u * 1024u) /* power of two */
#define EVO_MIC_MASK  (EVO_MIC_RING - 1u)
#define EVO_MIC_KEEP  4800u

static volatile int g_speech_want = 0;
static volatile int g_mic_run = 0, g_mic_alive = 0, g_mic_on = 0;
static volatile int g_mic_unacked = 0, g_mic_maxun = 2;
static unsigned char g_mic_ring[EVO_MIC_RING];
static volatile unsigned g_mic_w = 0, g_mic_r = 0;
static int g_mic_card = 0, g_mic_dev = 0, g_mic_voices = 1, g_mic_voice_idx = 0;
static int g_mic_enabled = 0;
static unsigned long g_mic_sent = 0, g_mic_acks = 0;
static aa_log_fn g_mic_lg = 0;

static void *evo_mic_thread(void *arg) {
    snd_pcm_t *pcm = 0;
    snd_pcm_channel_params_t pp;
    snd_pcm_channel_setup_t su;
    static short in[4096];
    int frag, r;
    (void)arg;

    if (snd_pcm_open(&pcm, g_mic_card, g_mic_dev, SND_PCM_OPEN_CAPTURE) < 0) {
        if (g_mic_lg) g_mic_lg("EVO mic: snd_pcm_open(card=%d,dev=%d) failed", g_mic_card, g_mic_dev);
        g_mic_run = 0;
        g_mic_alive = 0;
        return 0;
    }
    snd_pcm_plugin_set_disable(pcm, PLUGIN_DISABLE_MMAP);
    memset(&pp, 0, sizeof pp);
    pp.channel = SND_PCM_CHANNEL_CAPTURE;
    pp.mode = SND_PCM_MODE_BLOCK;
    pp.format.interleave = 1;
    pp.format.format = SND_PCM_SFMT_S16_LE;
    pp.format.rate = 16000;
    pp.format.voices = g_mic_voices > 0 ? g_mic_voices : 1;
    pp.start_mode = SND_PCM_START_DATA;
    pp.stop_mode = SND_PCM_STOP_STOP;
    pp.buf.block.frag_size = 2048;
    pp.buf.block.frags_min = 1;
    pp.buf.block.frags_max = -1;

    if (snd_pcm_plugin_params(pcm, &pp) < 0 ||
        snd_pcm_plugin_prepare(pcm, SND_PCM_CHANNEL_CAPTURE) < 0) {
        if (g_mic_lg) g_mic_lg("EVO mic: capture params refused");
        snd_pcm_close(pcm);
        g_mic_run = 0;
        g_mic_alive = 0;
        return 0;
    }
    memset(&su, 0, sizeof su);
    su.channel = SND_PCM_CHANNEL_CAPTURE;
    snd_pcm_plugin_setup(pcm, &su);
    frag = su.buf.block.frag_size;
    if (frag <= 0 || frag > (int)sizeof in) frag = 2048;
    frag -= frag % (pp.format.voices * 2);

    if (g_mic_lg) {
        g_mic_lg("EVO mic: capture started card=%d dev=%d rate=%d voices=%d pick=%d frag=%d",
                 g_mic_card, g_mic_dev, su.format.rate, su.format.voices, g_mic_voice_idx, frag);
    }

    while (g_mic_run) {
        int i, n;
        r = snd_pcm_plugin_read(pcm, in, frag);
        if (r <= 0) {
            snd_pcm_plugin_prepare(pcm, SND_PCM_CHANNEL_CAPTURE);
            usleep(20000);
            continue;
        }
        n = r / (pp.format.voices * 2);
        for (i = 0; i < n; ++i) {
            int ch_idx = (g_mic_voice_idx < pp.format.voices) ? g_mic_voice_idx : 0;
            short s = in[i * pp.format.voices + ch_idx];
            unsigned w = g_mic_w;
            g_mic_ring[w & EVO_MIC_MASK] = (unsigned char)(s & 0xff);
            g_mic_ring[(w + 1u) & EVO_MIC_MASK] = (unsigned char)((s >> 8) & 0xff);
            g_mic_w = w + 2u;
        }
    }

    snd_pcm_close(pcm);
    g_mic_alive = 0;
    return 0;
}

static void mic_init_cfg(const aa_session_cfg_t *scfg) {
    g_mic_enabled   = scfg ? scfg->mic_enabled : 0;
    g_mic_card      = scfg ? scfg->audio_card : 0;
    g_mic_dev       = scfg ? scfg->mic_dev : 0;
    g_mic_voices    = (scfg && scfg->mic_voices > 0) ? scfg->mic_voices : 1;
    g_mic_voice_idx = scfg ? scfg->mic_voice_idx : 0;
    g_mic_on = 0;
    g_speech_want = 0;
    g_mic_unacked = 0;
}

static void mic_session_end(void) {
    g_mic_on = 0;
    g_mic_run = 0;
    g_speech_want = 0;
}

static int microphone_dispatch(aa_t *a, int id, const unsigned char *b, size_t n) {
    unsigned long open_req = 0, maxun = 2;
    int present = 0;
    pb_t r;
    g_mic_lg = a->lg;

    if (id == AV_ACK) {
        if (g_mic_unacked > 0) g_mic_unacked--;
        g_mic_acks++;
        return 0;
    }
    if (id != 0x8005) return 0;
    if (audio_uint(b, n, 1, &open_req, &present) || open_req > 1) return 1;
    if (!open_req) {
        a->lg("EVO mic close (sent=%lu acks=%lu)", g_mic_sent, g_mic_acks);
        g_mic_on = 0;
        g_mic_run = 0;
        return 0;
    }
    if (audio_uint(b, n, 4, &maxun, &present) || !present || !maxun || maxun > 16) maxun = 2;
    if (g_mic_enabled && !g_mic_run && !g_mic_alive) {
        pthread_t t;
        g_mic_run = 1;
        g_mic_alive = 1;
        if (pthread_create(&t, 0, evo_mic_thread, 0) == 0) pthread_detach(t);
        else { g_mic_run = 0; g_mic_alive = 0; }
    }
    memset(&r, 0, sizeof r);
    pb_u(&r, 1, 0u);
    pb_u(&r, 2, (g_mic_enabled && g_mic_run) ? 0u : 1u);
    if (g_mic_enabled && g_mic_run) {
        g_mic_r = g_mic_w;
        g_mic_unacked = 0;
        g_mic_maxun = (int)maxun;
        g_mic_sent = g_mic_acks = 0;
        g_mic_on = 1;
        a->lg("EVO mic open OK (max_unacked=%lu)", maxun);
    } else {
        a->lg("EVO mic open refused (enabled=%d run=%d)", g_mic_enabled, g_mic_run);
    }
    return send_msg(a, 7, 0, 0x8006, r.b, r.n) != 0;
}

static void mic_poll(aa_t *a) {
    int k;
    int voice = (g_aring && g_aring->active[1]) ? 1 : 0;
    g_speech_want = g_mic_on || voice;
    if (a->cfg && a->cfg->ipc) a->cfg->ipc->speech_want = (uint32_t)g_speech_want;

    for (k = 0; k < 8 && g_mic_on && g_mic_unacked < g_mic_maxun; ++k) {
        static unsigned char pkt[8 + EVO_MIC_CHUNK];
        unsigned long long ts;
        unsigned i, w = g_mic_w, r = g_mic_r;
        if (w - r > EVO_MIC_RING / 2u) r = w - EVO_MIC_KEEP;
        if (w - r < EVO_MIC_CHUNK) break;
        ts = mono_us();
        for (i = 0; i < 8; ++i) pkt[i] = (unsigned char)(ts >> (56 - 8 * i));
        for (i = 0; i < EVO_MIC_CHUNK; ++i) pkt[8 + i] = g_mic_ring[(r + i) & EVO_MIC_MASK];
        g_mic_r = r + EVO_MIC_CHUNK;
        if (send_msg(a, 7, 0, AV_MEDIA_TS, pkt, sizeof pkt) != 0) return;
        g_mic_unacked++;
        g_mic_sent++;
    }
}

#endif
#endif /* EVO_AA_MIC_H */
