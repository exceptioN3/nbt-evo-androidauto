/* nbtevo_aa_audio — standalone QNX io-audio (libasound.so.2) playback process
 * for BMW NBT EVO Android Auto.
 *
 * Reads lock-free PCM rings from /nbtevo_aa_audio (evo_aring_hdr_t):
 *   - ch 0: Media (48 kHz stereo S16LE PCM, only active when aaaudio.on is set;
 *           default mode uses BMW's native Bluetooth A2DP so media needs no PCM route)
 *   - ch 1: Speech / Navigation guidance (16 kHz mono S16LE PCM)
 *   - ch 2: System chimes (16 kHz mono S16LE PCM)
 *
 * Device selection via audio.txt ("card media_dev voice_dev [mic_dev mic_voices mic_idx]").
 * On NBT EVO, AudioProcess runs on the Jacinto node; use scripts/probe_hu.sh to inspect
 * /dev/snd and /net/hu-jacinto/dev/snd and set QNX_SND_PREFIX / audio.txt if needed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "evo_aring.h"

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }

#if defined(__QNXNTO__) && defined(EVO_HAVE_ASOUND) && !defined(EVO_HOST_TEST)
#include <sys/asoundlib.h>

typedef struct {
    evo_aring_hdr_t *ar;
    int ch;
    int card;
    int dev;
    int rate;
    int voices;
} aplay_arg_t;

static void *aplay_thread(void *u) {
    aplay_arg_t *a = (aplay_arg_t *)u;
    snd_pcm_t *pcm = 0;
    snd_pcm_channel_params_t pp;
    snd_pcm_channel_setup_t su;
    unsigned char buf[8192];
    uint32_t rpos = a->ar->wpos[a->ch];
    int frag = 2048;

    while (!g_stop) {
        if (!a->ar->active[a->ch] && a->ar->wpos[a->ch] == rpos) {
            if (pcm) {
                snd_pcm_plugin_playback_drain(pcm);
                snd_pcm_close(pcm);
                pcm = 0;
            }
            usleep(20000);
            continue;
        }
        if (a->ch == 0 && a->ar->codec0 != EVO_ACODEC_PCM) {
            /* AAC media mode would require FAAD2; NBT EVO defaults to PCM */
            rpos = a->ar->wpos[a->ch];
            usleep(50000);
            continue;
        }
        if (!pcm) {
            if (snd_pcm_open(&pcm, a->card, a->dev, SND_PCM_OPEN_PLAYBACK) < 0) {
                rpos = a->ar->wpos[a->ch];
                usleep(200000);
                continue;
            }
            snd_pcm_plugin_set_disable(pcm, PLUGIN_DISABLE_MMAP);
            memset(&pp, 0, sizeof pp);
            pp.channel = SND_PCM_CHANNEL_PLAYBACK;
            pp.mode = SND_PCM_MODE_BLOCK;
            pp.format.interleave = 1;
            pp.format.format = SND_PCM_SFMT_S16_LE;
            pp.format.rate = a->rate;
            pp.format.voices = a->voices;
            pp.start_mode = SND_PCM_START_DATA;
            pp.stop_mode = SND_PCM_STOP_STOP;
            pp.buf.block.frag_size = (a->ch == 0) ? 4096 : 1024;
            pp.buf.block.frags_min = 1;
            pp.buf.block.frags_max = 12;
            if (snd_pcm_plugin_params(pcm, &pp) < 0 ||
                snd_pcm_plugin_prepare(pcm, SND_PCM_CHANNEL_PLAYBACK) < 0) {
                snd_pcm_close(pcm);
                pcm = 0;
                rpos = a->ar->wpos[a->ch];
                usleep(200000);
                continue;
            }
            memset(&su, 0, sizeof su);
            su.channel = SND_PCM_CHANNEL_PLAYBACK;
            snd_pcm_plugin_setup(pcm, &su);
            frag = su.buf.block.frag_size;
            if (frag <= 0 || frag > (int)sizeof buf) frag = 2048;
            frag -= frag % (a->voices * 2);
        }

        {
            uint32_t w = a->ar->wpos[a->ch];
            const uint8_t *d = evo_aring_data(a->ar, a->ch);
            uint32_t avail, i;
            if (w - rpos > EVO_ARING_CH) rpos = w - EVO_ARING_CH / 2u;
            avail = w - rpos;
            if (avail < (uint32_t)frag) {
                if (avail > 0 && !a->ar->active[a->ch]) {
                    for (i = 0; i < (uint32_t)frag; ++i)
                        buf[i] = (i < avail) ? d[(rpos + i) & (EVO_ARING_CH - 1u)] : 0;
                    rpos = w;
                    snd_pcm_plugin_write(pcm, buf, frag);
                } else {
                    usleep(10000);
                }
                continue;
            }
            for (i = 0; i < (uint32_t)frag; ++i)
                buf[i] = d[(rpos + i) & (EVO_ARING_CH - 1u)];
            rpos += (uint32_t)frag;
            if (snd_pcm_plugin_write(pcm, buf, frag) < frag) {
                snd_pcm_plugin_prepare(pcm, SND_PCM_CHANNEL_PLAYBACK);
                snd_pcm_plugin_write(pcm, buf, frag);
            }
        }
    }

    if (pcm) {
        snd_pcm_plugin_playback_drain(pcm);
        snd_pcm_close(pcm);
    }
    return 0;
}

#endif

int main(int argc, char **argv) {
    const char *data_dir = getenv("NBTEVO_AA_DIR");
    int card = 0, media_dev = 0, voice_dev = 1;
    int afd = -1, cfd = -1, i;
    evo_aring_hdr_t *ar = 0;
    evo_ipc_t *ipc = 0;

    if (!data_dir || !data_dir[0]) data_dir = EVO_DATA_DIR;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) data_dir = argv[++i];
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    {
        char path[256], b[128];
        int fd;
        snprintf(path, sizeof path, "%s/%s", data_dir, EVO_CFG_AUDIO);
        fd = open(path, O_RDONLY);
        if (fd >= 0) {
            ssize_t n = read(fd, b, sizeof b - 1);
            close(fd);
            if (n > 0) {
                b[n] = 0;
                sscanf(b, "%d %d %d", &card, &media_dev, &voice_dev);
            }
        }
    }

    afd = shm_open(EVO_ARING_NAME, O_RDWR | O_CREAT, 0666);
    if (afd < 0) return 1;
    if (ftruncate(afd, (off_t)EVO_ARING_BYTES) != 0) { close(afd); return 1; }
    ar = (evo_aring_hdr_t *)mmap(0, EVO_ARING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, afd, 0);
    close(afd);
    if (ar == MAP_FAILED) return 1;
    if (ar->magic != EVO_ARING_MAGIC) {
        memset(ar, 0, sizeof *ar);
        ar->chsize = EVO_ARING_CH;
        ar->magic  = EVO_ARING_MAGIC;
    }

    cfd = shm_open(EVO_IPC_SHM_NAME, O_RDWR, 0666);
    if (cfd >= 0) {
        void *m = mmap(0, sizeof(evo_ipc_t), PROT_READ | PROT_WRITE, MAP_SHARED, cfd, 0);
        close(cfd);
        if (m != MAP_FAILED && ((evo_ipc_t *)m)->magic == EVO_IPC_MAGIC) ipc = (evo_ipc_t *)m;
    }

    ar->reader_pid = (uint32_t)getpid();
    if (ipc) ipc->audio_pid = (uint32_t)getpid();

#if defined(__QNXNTO__) && defined(EVO_HAVE_ASOUND) && !defined(EVO_HOST_TEST)
    {
        pthread_t t_media, t_voice;
        aplay_arg_t am = { ar, 0, card, media_dev, 48000, 2 };
        aplay_arg_t av = { ar, 1, card, voice_dev, 16000, 1 };
        pthread_create(&t_media, 0, aplay_thread, &am);
        pthread_create(&t_voice, 0, aplay_thread, &av);
        while (!g_stop) usleep(100000);
        pthread_join(t_media, 0);
        pthread_join(t_voice, 0);
    }
#else
    /* Host / no-asound build: drain loop */
    (void)card; (void)media_dev; (void)voice_dev;
    while (!g_stop) usleep(100000);
#endif

    ar->reader_pid = 0;
    if (ipc && ipc->audio_pid == (uint32_t)getpid()) ipc->audio_pid = 0;
    return 0;
}
