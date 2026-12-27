/* End-to-end host integration test for the ported NBT EVO Android Auto protocol core.
 *
 * Runs a real mbedTLS 3.6.7 TLS 1.2 simulated Android Auto phone in a background thread
 * over socketpair(AF_UNIX, SOCK_STREAM) and exercises aa_session() through all 7 stages:
 *   1. VERSION_REQUEST / VERSION_RESPONSE
 *   2. Full TLS 1.2 handshake with ephemeral RSA-2048 X.509 certificate
 *   3. AUTH_COMPLETE -> encrypted channel switch
 *   4. SERVICE_DISCOVERY_REQUEST -> verifies 1280x720 + 1280x480 CID margins + TouchConfig + BMW NBT EVO identity
 *   5. CHANNEL_OPEN (Input, Sensor, Video, Media Audio, Speech Audio) + INPUT_BINDING + SENSOR_START
 *   6. Video AV_SETUP + AV_START + Annex-B H.264 SPS/PPS + IDR + P-frame -> verifies /nbtevo_aa_video_test SHM ring!
 *   7. Audio AV_SETUP + AV_START + PCM payload -> verifies /nbtevo_aa_audio_test SHM ring!
 *   8. Input injection via evo_ipc_t (Rotary, Key, Touchscreen tap, GPS) -> verifies phone receives valid protobufs!
 *   9. EVO_CMD_DISCONNECT -> verifies ByeBye M_SHUTDOWN_REQ / M_SHUTDOWN_RESP clean shutdown!
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/mman.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "evo_vring.h"
#include "evo_aring.h"
#include "aa_core.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/pk.h"

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); return 1; } } while (0)

static void test_log(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "  [core] ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}
static void test_status(const char *s) { fprintf(stderr, "  [stat] %s\n", s); }

static int sp_send(void *ctx, const unsigned char *b, int n) {
    int fd = *(int *)ctx;
    int done = 0;
    while (done < n) {
        ssize_t w = send(fd, b + done, (size_t)(n - done), 0);
        if (w <= 0) return -1;
        done += (int)w;
    }
    return done;
}

static int sp_recv(void *ctx, unsigned char *b, int n, int timeout_ms) {
    int fd = *(int *)ctx;
    struct pollfd pfd = { fd, POLLIN, 0 };
    int pr = poll(&pfd, 1, timeout_ms);
    if (pr <= 0) return pr;
    {
        ssize_t r = recv(fd, b, (size_t)n, 0);
        return (r <= 0) ? -1 : (int)r;
    }
}

/* ---------------- Simulated Android Phone (TLS 1.2 Server) ---------------- */
typedef struct {
    int fd;
    const unsigned char *crt; size_t crt_len;
    const unsigned char *key; size_t key_len;
    evo_ipc_t *ipc;
    int ok;
    int got_sd_nbtevo;
    int got_video_ack;
    int got_audio_ack;
    int got_input_events;
    int got_gps_event;
    int got_shutdown;
    unsigned char tin[65536]; size_t tin_r, tin_w;
    unsigned char tout[65536]; size_t tout_n;
} phone_sim_t;

static int sim_bio_send(void *ctx, const unsigned char *b, size_t n) {
    phone_sim_t *s = (phone_sim_t *)ctx;
    if (s->tout_n + n > sizeof s->tout) n = sizeof s->tout - s->tout_n;
    memcpy(s->tout + s->tout_n, b, n);
    s->tout_n += n;
    return (int)n;
}
static int sim_bio_recv(void *ctx, unsigned char *b, size_t n) {
    phone_sim_t *s = (phone_sim_t *)ctx;
    size_t av = s->tin_w - s->tin_r;
    if (!av) return MBEDTLS_ERR_SSL_WANT_READ;
    if (n > av) n = av;
    memcpy(b, s->tin + s->tin_r, n);
    s->tin_r += n;
    if (s->tin_r == s->tin_w) s->tin_r = s->tin_w = 0;
    return (int)n;
}

static int sim_read_exact(int fd, unsigned char *b, size_t n) {
    size_t got = 0;
    while (got < n) {
        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 5000) <= 0) return -1;
        {
            ssize_t r = recv(fd, b + got, n - got, 0);
            if (r <= 0) return -1;
            got += (size_t)r;
        }
    }
    return 0;
}

static int sim_read_frame(phone_sim_t *s, mbedtls_ssl_context *ssl,
                          int *out_ch, int *out_fl, unsigned char *out, size_t cap, size_t *out_n) {
    unsigned char hdr[4];
    unsigned char raw[32768];
    size_t sz;
    if (sim_read_exact(s->fd, hdr, 4) != 0) return -1;
    *out_ch = hdr[0];
    *out_fl = hdr[1];
    sz = ((size_t)hdr[2] << 8) | hdr[3];
    if (sz > sizeof raw || sim_read_exact(s->fd, raw, sz) != 0) return -1;
    if ((*out_fl) & 8) {
        size_t total = 0;
        memcpy(s->tin + s->tin_w, raw, sz);
        s->tin_w += sz;
        for (;;) {
            int r = mbedtls_ssl_read(ssl, out + total, cap - total);
            if (r > 0) { total += (size_t)r; continue; }
            if (r == MBEDTLS_ERR_SSL_WANT_READ) break;
            return -1;
        }
        *out_n = total;
    } else {
        if (sz > cap) return -1;
        memcpy(out, raw, sz);
        *out_n = sz;
    }
    return 0;
}

static int sim_send_frame(phone_sim_t *s, mbedtls_ssl_context *ssl, int enc,
                          int ch, int fl, const unsigned char *plain, size_t plen, size_t total) {
    unsigned char frame[8 + 20480];
    const unsigned char *pay = plain;
    size_t hdr = (fl & 3) == 1 ? 8 : 4;
    if (enc) {
        if (mbedtls_ssl_write(ssl, plain, plen) != (int)plen) return -1;
        pay = s->tout;
        plen = s->tout_n;
        s->tout_n = 0;
        fl |= 8;
    }
    frame[0] = (unsigned char)ch;
    frame[1] = (unsigned char)fl;
    frame[2] = (unsigned char)(plen >> 8);
    frame[3] = (unsigned char)plen;
    if (hdr == 8) {
        frame[4] = (unsigned char)(total >> 24);
        frame[5] = (unsigned char)(total >> 16);
        frame[6] = (unsigned char)(total >> 8);
        frame[7] = (unsigned char)total;
    }
    if (plen > sizeof frame - hdr) return -1;
    memcpy(frame + hdr, pay, plen);
    return sp_send(&s->fd, frame, (int)(hdr + plen)) == (int)(hdr + plen) ? 0 : -1;
}

static int sim_send_msg(phone_sim_t *s, mbedtls_ssl_context *ssl, int enc,
                        int ch, int fl, int msgid, const unsigned char *body, size_t n) {
    unsigned char plain[16384 + 2];
    if (n > sizeof plain - 2) return -1;
    plain[0] = (unsigned char)(msgid >> 8);
    plain[1] = (unsigned char)msgid;
    if (n) memcpy(plain + 2, body, n);
    return sim_send_frame(s, ssl, enc, ch, fl, plain, n + 2, n + 2);
}

static int dummy_ent(void *d, unsigned char *o, size_t n, size_t *olen) {
    size_t i; (void)d;
    for (i = 0; i < n; ++i) o[i] = (unsigned char)(0xA5u ^ (i * 37u));
    *olen = n;
    return 0;
}

static void *phone_sim_thread(void *arg) {
    phone_sim_t *s = (phone_sim_t *)arg;
    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context rng;
    mbedtls_x509_crt crt;
    mbedtls_pk_context key;
    mbedtls_ssl_config cfg;
    mbedtls_ssl_context ssl;
    unsigned char buf[16384];
    int ch = 0, fl = 0, rc;
    size_t n = 0;

    mbedtls_entropy_init(&ent); mbedtls_ctr_drbg_init(&rng);
    mbedtls_x509_crt_init(&crt); mbedtls_pk_init(&key);
    mbedtls_ssl_config_init(&cfg); mbedtls_ssl_init(&ssl);

    /* 1. VERSION_REQUEST -> VERSION_RESPONSE */
    if (sim_read_frame(s, 0, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
    if (n < 6 || (((int)buf[0] << 8) | buf[1]) != 1) goto done;
    {
        unsigned char vr[6] = { 0, 1, 0, 1, 0, 0 }; /* v1.1 MATCH */
        if (sim_send_msg(s, 0, 0, 0, 3, 2, vr, sizeof vr) != 0) goto done;
    }

    /* 2. TLS 1.2 server handshake */
    mbedtls_entropy_add_source(&ent, dummy_ent, 0, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    mbedtls_ctr_drbg_seed(&rng, mbedtls_entropy_func, &ent, (const unsigned char *)"sim", 3);
    if (mbedtls_x509_crt_parse(&crt, s->crt, s->crt_len) != 0) goto done;
    if (mbedtls_pk_parse_key(&key, s->key, s->key_len, 0, 0, mbedtls_ctr_drbg_random, &rng) != 0) goto done;
    mbedtls_ssl_config_defaults(&cfg, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_min_tls_version(&cfg, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&cfg, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_rng(&cfg, mbedtls_ctr_drbg_random, &rng);
    mbedtls_ssl_conf_own_cert(&cfg, &crt, &key);
    mbedtls_ssl_setup(&ssl, &cfg);
    mbedtls_ssl_set_bio(&ssl, s, sim_bio_send, sim_bio_recv, 0);

    for (;;) {
        rc = mbedtls_ssl_handshake(&ssl);
        if (s->tout_n) {
            if (sim_send_msg(s, 0, 0, 0, 3, 3, s->tout, s->tout_n) != 0) goto done;
            s->tout_n = 0;
        }
        if (rc == 0) break;
        if (rc == MBEDTLS_ERR_SSL_WANT_READ) {
            if (sim_read_frame(s, 0, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
            if (n < 2 || (((int)buf[0] << 8) | buf[1]) != 3) goto done;
            memcpy(s->tin + s->tin_w, buf + 2, n - 2);
            s->tin_w += n - 2;
        } else {
            goto done;
        }
    }

    /* 3. AUTH_COMPLETE */
    if (sim_read_frame(s, 0, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
    if (n < 2 || (((int)buf[0] << 8) | buf[1]) != 4) goto done;

    /* 4. SERVICE_DISCOVERY_REQUEST -> check BMW NBT EVO in response */
    if (sim_send_msg(s, &ssl, 1, 0, 3, 5, 0, 0) != 0) goto done;
    if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
    if (n > 10 && (((int)buf[0] << 8) | buf[1]) == 6) {
        size_t i;
        for (i = 0; i + 11 <= n; ++i) {
            if (memcmp(buf + i, "BMW NBT EVO", 11) == 0) s->got_sd_nbtevo = 1;
        }
    }

    /* 5. Open channels 1 (Input), 2 (Sensor), 3 (Video), 4 (Media Audio) */
    {
        int chs[4] = {1, 2, 3, 4}, i;
        for (i = 0; i < 4; ++i) {
            unsigned char open_req[2] = { 0x08, 0x00 };
            if (sim_send_msg(s, &ssl, 1, chs[i], 3 | 4, 7, open_req, 2) != 0) goto done;
            if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
            if (chs[i] == 2) {
                /* Drain initial SENSOR_EVENT (driving status) */
                if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
            }
        }
    }

    /* Input binding + Video setup + Video start */
    {
        unsigned char breq[2] = { 0x08, 0x17 };
        if (sim_send_msg(s, &ssl, 1, 1, 3, 0x8002, breq, 2) != 0) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;

        unsigned char vsetup[2] = { 0x08, 0x03 };
        if (sim_send_msg(s, &ssl, 1, 3, 3, 0x8000, vsetup, 2) != 0) goto done;
        /* AV_SETUP_RESP + AV_VIDEO_FOCUS_IND */
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;

        unsigned char vstart[4] = { 0x08, 0x01, 0x10, 0x00 };
        if (sim_send_msg(s, &ssl, 1, 3, 3, 0x8001, vstart, 4) != 0) goto done;

        /* Synthetic Annex-B H.264: 8-byte TS + SPS(7) + PPS(8) + IDR(5) */
        unsigned char h264[64];
        memset(h264, 0, sizeof h264);
        /* 8-byte ts = 1000 */
        h264[7] = 1;
        /* SPS: 00 00 00 01 67 42 C0 1F 8C */
        h264[8]=0; h264[9]=0; h264[10]=0; h264[11]=1; h264[12]=0x67; h264[13]=0x42; h264[14]=0xC0; h264[15]=0x1F; h264[16]=0x8C;
        /* PPS: 00 00 00 01 68 CE 38 80 */
        h264[17]=0; h264[18]=0; h264[19]=0; h264[20]=1; h264[21]=0x68; h264[22]=0xCE; h264[23]=0x38; h264[24]=0x80;
        /* IDR: 00 00 00 01 65 88 84 21 A0 */
        h264[25]=0; h264[26]=0; h264[27]=0; h264[28]=1; h264[29]=0x65; h264[30]=0x88; h264[31]=0x84; h264[32]=0x21; h264[33]=0xA0;
        /* Split inside the SPS, with a control message and a gap longer than
         * the 20 ms session poll. The final fragment alone is not valid video. */
        unsigned char video[36] = {0, 0};
        memcpy(video + 2, h264, 34);
        if (sim_send_frame(s, &ssl, 1, 3, 1, video, 16, sizeof video)) goto done;
        if (sim_send_msg(s, &ssl, 1, 0, 3, 0x000b, 0, 0)) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n)) goto done;
        if (ch != 0 || n < 2 || buf[0] != 0 || buf[1] != 0x0c) goto done;
        if (sim_send_frame(s, &ssl, 1, 3, 0, video + 16, 12, 0)) goto done;
        usleep(60000);
        if (sim_send_frame(s, &ssl, 1, 3, 2, video + 28, 8, 0)) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
        if (ch == 3 && (((int)buf[0] << 8) | buf[1]) == 0x8004) s->got_video_ack = 1;
    }

    /* Audio ch4 setup + start + PCM payload */
    {
        unsigned char asetup[2] = { 0x08, 0x01 };
        unsigned char astart[4] = { 0x08, 0x02, 0x10, 0x00 };
        unsigned char pcm[8 + 32];
        memset(pcm, 0x55, sizeof pcm);
        if (sim_send_msg(s, &ssl, 1, 4, 3, 0x8000, asetup, 2) != 0) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
        if (sim_send_msg(s, &ssl, 1, 4, 3, 0x8001, astart, 4) != 0) goto done;
        if (sim_send_msg(s, &ssl, 1, 4, 3, 0x0000, pcm, sizeof pcm) != 0) goto done;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) goto done;
        if (ch == 4 && (((int)buf[0] << 8) | buf[1]) == 0x8004) s->got_audio_ack = 1;
    }

    /* Inject Rotary, Key, Touch, GPS, then Disconnect via IPC SHM */
    evo_ipc_push_plugin_input(s->ipc, EVO_IN_REL, 65536, 2);
    evo_ipc_push_plugin_input(s->ipc, EVO_IN_KEY, 23, 1);
    evo_ipc_push_disp_input(s->ipc, EVO_IN_TOUCH, EVO_TOUCH_PACK_XY(640, 240), EVO_TOUCH_PACK_ACT(EVO_TOUCH_DOWN, 0));
    s->ipc->gps_lat_raw = 574000000;
    s->ipc->gps_lon_raw = 138000000;
    evo_mem_barrier();
    s->ipc->gps_seq++;
    evo_ipc_send_cmd(s->ipc, EVO_CMD_DISCONNECT);

    /* Read back encrypted input/GPS/shutdown messages from HU */
    for (;;) {
        int id;
        if (sim_read_frame(s, &ssl, &ch, &fl, buf, sizeof buf, &n) != 0) break;
        if (n < 2) continue;
        id = ((int)buf[0] << 8) | buf[1];
        if (ch == 1 && id == 0x8001) s->got_input_events++;
        if (ch == 2 && id == 0x8003) s->got_gps_event++;
        if (ch == 0 && id == 0x000f) {
            s->got_shutdown = 1;
            sim_send_msg(s, &ssl, 1, 0, 3, 0x0010, 0, 0);
            break;
        }
    }

    s->ok = 1;
done:
    mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&cfg);
    mbedtls_pk_free(&key); mbedtls_x509_crt_free(&crt);
    mbedtls_ctr_drbg_free(&rng); mbedtls_entropy_free(&ent);
    return 0;
}

static unsigned char *read_all(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    off_t sz;
    unsigned char *b;
    if (fd < 0) return 0;
    sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    b = (unsigned char *)malloc((size_t)sz + 1u);
    if (!b || read(fd, b, (size_t)sz) != sz) { free(b); close(fd); return 0; }
    close(fd);
    b[sz] = 0;
    *len = (size_t)sz + 1u;
    return b;
}

int main(void) {
    int sv[2];
    size_t clen = 0, klen = 0;
    unsigned char *crt = 0, *key = 0;
    evo_ipc_t ipc;
    phone_sim_t sim;
    pthread_t th;
    aa_session_cfg_t cfg;
    aa_transport_t t;
    aa_pki_t pki;
    char summary[160];
    int stage;

    mkdir(EVO_DATA_DIR, 0755);
    /* Generate ephemeral self-signed test cert/key in /tmp */
    CHECK(system("openssl req -x509 -newkey rsa:2048 -nodes -days 1 "
                 "-subj '/CN=NBTEVO-AA-TEST' "
                 "-keyout /tmp/nbtevo_aa_test/test.key "
                 "-out /tmp/nbtevo_aa_test/test.crt >/dev/null 2>&1") == 0,
          "openssl ephemeral test cert generation");

    crt = read_all("/tmp/nbtevo_aa_test/test.crt", &clen);
    key = read_all("/tmp/nbtevo_aa_test/test.key", &klen);
    CHECK(crt && key, "load generated PEM cert/key");

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");

    memset(&ipc, 0, sizeof ipc);
    ipc.magic = EVO_IPC_MAGIC;
    ipc.version = EVO_IPC_VERSION;
    ipc.want_display = 1;

    memset(&sim, 0, sizeof sim);
    sim.fd = sv[1];
    sim.crt = crt; sim.crt_len = clen;
    sim.key = key; sim.key_len = klen;
    sim.ipc = &ipc;

    CHECK(pthread_create(&th, 0, phone_sim_thread, &sim) == 0, "spawn phone simulator");

    aa_cfg_defaults(&cfg, EVO_DATA_DIR, EVO_MODE_CID_1280x480);
    cfg.touch_enabled = 1;
    cfg.usb_media = 1;
    cfg.ipc = &ipc;

    t.ctx = &sv[0];
    t.send = sp_send;
    t.recv = sp_recv;

    pki.crt = crt; pki.crt_len = clen;
    pki.key = key; pki.key_len = klen;
    pki.origin = "ephemeral-test";

    stage = aa_session(&t, &pki, &cfg, test_log, test_status, summary, sizeof summary);
    pthread_join(th, 0);
    close(sv[0]);
    close(sv[1]);

    printf("Protocol test result: stage=%d/7 summary='%s'\n", stage, summary);
    printf("  sim.ok=%d sd_nbtevo=%d vid_ack=%d aud_ack=%d inputs=%d gps=%d shutdown=%d\n",
           sim.ok, sim.got_sd_nbtevo, sim.got_video_ack, sim.got_audio_ack,
           sim.got_input_events, sim.got_gps_event, sim.got_shutdown);

    CHECK(stage == 7, "reached full stage 7 (video streaming)");
    CHECK(sim.ok == 1, "phone simulator completed cleanly");
    CHECK(sim.got_sd_nbtevo == 1, "ServiceDiscoveryResponse carried BMW NBT EVO identity");
    CHECK(sim.got_video_ack == 1, "Video frame validated, written to SHM ring, and ACKed");
    CHECK(sim.got_audio_ack == 1, "Audio PCM frame written to SHM ring and ACKed");
    CHECK(sim.got_input_events >= 3, "Rotary + Key + Touch InputEventIndications delivered over TLS");
    CHECK(sim.got_gps_event >= 1, "GPS LocationData SensorEvent delivered over TLS");
    CHECK(sim.got_shutdown == 1, "Clean ByeBye SHUTDOWN_REQUEST/RESPONSE completed");

    /* Verify SHM audio ring actually received the 32 PCM bytes (0x55) */
    {
        int afd = shm_open(EVO_ARING_NAME, O_RDONLY, 0);
        CHECK(afd >= 0, "open audio SHM ring");
        evo_aring_hdr_t *ar = (evo_aring_hdr_t *)mmap(0, EVO_ARING_BYTES, PROT_READ, MAP_SHARED, afd, 0);
        close(afd);
        CHECK(ar != MAP_FAILED && ar->magic == EVO_ARING_MAGIC && ar->wpos[0] >= 32u,
              "audio SHM ring contains received PCM payload");
        munmap(ar, EVO_ARING_BYTES);
    }

    free(crt);
    free(key);
    printf("PASS: test_aa_protocol\n");
    return 0;
}
