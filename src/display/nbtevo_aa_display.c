/* nbtevo_aa_display — standalone H.264 decoder & QNX Screen/ILM display process
 * for BMW NBT EVO Android Auto.
 *
 * Replaces CIC's cicaalive + dspload + DM642 DSP patches with a clean, isolated
 * OMAP5432 QNX Screen + GENIVI IVI Layer Manager compositor:
 *   1. Maps /nbtevo_aa_video (evo_vring_hdr_t) and /nbtevo_aa_ctl (evo_ipc_t).
 *   2. Registers reader_pid and requests a fresh IDR (want_idr = 1).
 *   3. Selects H.264 decoder backend ("auto": dce -> openh264 -> null, or decoder.txt).
 *   4. Decodes Annex-B frames from the lock-free SHM ring and composites them onto
 *      CID Screen 0 according to screen_mode / geom.txt.
 *   5. Polls QNX Screen touch events and pushes EVO_IN_TOUCH into ipc->disp_in.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "evo_vring.h"
#include "evo_decoder.h"
#include "evo_screen.h"

static volatile sig_atomic_t g_stop = 0;
static int g_log_on = 0;
static char g_log_path[256] = "";
static double g_t0 = 0.0;

static void on_sig(int s) { (void)s; g_stop = 1; }

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void dlog(const char *fmt, ...) {
    char line[384];
    int p;
    va_list ap;
    p = snprintf(line, sizeof line, "[%7.2f] [disp] ", now_s() - g_t0);
    va_start(ap, fmt);
    vsnprintf(line + p, sizeof line - (size_t)p, fmt, ap);
    va_end(ap);
    if (g_log_on && g_log_path[0]) {
        int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd >= 0) {
            ssize_t w1 = write(fd, line, strlen(line));
            ssize_t w2 = write(fd, "\n", 1);
            (void)w1; (void)w2;
            close(fd);
        }
    }
    fprintf(stderr, "%s\n", line);
}

static int read_small_file(const char *dir, const char *name, char *buf, size_t cap) {
    char path[256];
    int fd;
    ssize_t n;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
    return (int)n;
}

static void compute_geom(const char *data_dir, const evo_vring_hdr_t *vr,
                         uint32_t disp_w, uint32_t disp_h, uint32_t screen_mode,
                         evo_geom_t *g) {
    char b[128];
    int sw = (int)(vr->width  ? vr->width  : 1280u);
    int sh = (int)(vr->height ? vr->height : 720u);
    int mw = (int)vr->margin_w;
    int mh = (int)vr->margin_h;

    if (read_small_file(data_dir, EVO_CFG_GEOM, b, sizeof b) > 0) {
        int a[8];
        if (sscanf(b, "%d %d %d %d %d %d %d %d",
                   &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7]) == 8 &&
            a[2] > 0 && a[3] > 0 && a[6] > 0 && a[7] > 0) {
            g->sx = a[0]; g->sy = a[1]; g->sw = a[2]; g->sh = a[3];
            g->dx = a[4]; g->dy = a[5]; g->dw = a[6]; g->dh = a[7];
            return;
        }
    }

    /* Active UI region inside the AA stream */
    g->sw = sw - mw;
    g->sh = sh - mh;
    if (g->sw <= 0) g->sw = sw;
    if (g->sh <= 0) g->sh = sh;
    g->sx = vr->topleft ? 0 : (mw / 2);
    g->sy = vr->topleft ? 0 : (mh / 2);

    if (screen_mode == EVO_MODE_SPLIT_800x480 && disp_w >= 800u && disp_h >= 480u) {
        g->dw = 800;
        g->dh = 480;
        g->dx = (int)(disp_w - 800u);
        g->dy = (int)((disp_h - 480u) / 2u);
    } else {
        /* Fullscreen CID (1280x480 or 1440x540) */
        g->dx = 0;
        g->dy = 0;
        g->dw = (int)disp_w;
        g->dh = (int)disp_h;
    }
}

static int open_decoder(const char *wanted, uint32_t w, uint32_t h, evo_decoder_t *dec) {
    if (wanted && strcmp(wanted, "null") == 0) {
        evo_dec_init_null(dec);
        return dec->open(dec, w, h, dlog);
    }
    if (wanted && strcmp(wanted, "openh264") == 0) {
        evo_dec_init_openh264(dec);
        if (dec->open(dec, w, h, dlog) == 0) return 0;
        evo_dec_init_null(dec);
        return dec->open(dec, w, h, dlog);
    }
    if (wanted && strcmp(wanted, "dce") == 0) {
        evo_dec_init_dce(dec);
        if (dec->open(dec, w, h, dlog) == 0) return 0;
        evo_dec_init_null(dec);
        return dec->open(dec, w, h, dlog);
    }

    /* "auto": try TI OMAP5432 IVA-HD hardware decode -> OpenH264 SW -> null bring-up */
    evo_dec_init_dce(dec);
    if (dec->open(dec, w, h, dlog) == 0) return 0;
    evo_dec_init_openh264(dec);
    if (dec->open(dec, w, h, dlog) == 0) return 0;
    evo_dec_init_null(dec);
    return dec->open(dec, w, h, dlog);
}

int main(int argc, char **argv) {
    const char *data_dir = getenv("NBTEVO_AA_DIR");
    const char *dec_override = 0;
    int max_frames = 0; /* >0 for host smoke tests */
    int i, vfd = -1, cfd = -1;
    evo_vring_hdr_t *vr = 0;
    evo_ipc_t *ipc = 0;
    evo_screen_cfg_t scfg;
    evo_screen_t *scr = 0;
    evo_decoder_t dec;
    int dec_open = 0;
    uint32_t disp_w = 1280u, disp_h = 480u, last_gen = 0;
    uint8_t *frame_buf = 0;
    size_t frame_cap = 1024u * 1024u;
    char dec_pref[32] = "auto";
    char ilm_buf[64];
    int rendered = 0;

    if (!data_dir || !data_dir[0]) data_dir = EVO_DATA_DIR;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) data_dir = argv[++i];
        else if (strcmp(argv[i], "--decoder") == 0 && i + 1 < argc) dec_override = argv[++i];
        else if (strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) max_frames = atoi(argv[++i]);
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    g_t0 = now_s();

    {
        char sw[256];
        snprintf(sw, sizeof sw, "%s/%s", data_dir, EVO_SW_LOGS_ON);
        g_log_on = (access(sw, F_OK) == 0);
        if (g_log_on) {
            mkdir(EVO_RUN_DIR, 0755);
            snprintf(g_log_path, sizeof g_log_path, "%s/display.log", EVO_RUN_DIR);
        }
    }

    if (dec_override) {
        snprintf(dec_pref, sizeof dec_pref, "%s", dec_override);
    } else if (read_small_file(data_dir, EVO_CFG_DECODER, ilm_buf, sizeof ilm_buf) > 0) {
        sscanf(ilm_buf, "%31s", dec_pref);
    }

    vfd = shm_open(EVO_VRING_NAME, O_RDWR, 0666);
    if (vfd < 0) { dlog("shm_open(%s) failed", EVO_VRING_NAME); return 1; }
    vr = (evo_vring_hdr_t *)mmap(0, EVO_VRING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, vfd, 0);
    close(vfd);
    if (vr == MAP_FAILED || vr->magic != EVO_VRING_MAGIC) {
        dlog("invalid video ring magic");
        return 1;
    }

    cfd = shm_open(EVO_IPC_SHM_NAME, O_RDWR, 0666);
    if (cfd >= 0) {
        void *m = mmap(0, sizeof(evo_ipc_t), PROT_READ | PROT_WRITE, MAP_SHARED, cfd, 0);
        close(cfd);
        if (m != MAP_FAILED && ((evo_ipc_t *)m)->magic == EVO_IPC_MAGIC) ipc = (evo_ipc_t *)m;
    }

    memset(&scfg, 0, sizeof scfg);
    scfg.screen_id  = 0u;
    scfg.layer_id   = 0xAA00u;
    scfg.surface_id = 0xAA01u;
    scfg.disp_w     = 1280u;
    scfg.disp_h     = 480u;
    scfg.lg         = dlog;
    if (read_small_file(data_dir, EVO_CFG_ILM, ilm_buf, sizeof ilm_buf) > 0) {
        unsigned sid = 0, lid = 0, surf = 0;
        if (sscanf(ilm_buf, "%u %u %u", &sid, &lid, &surf) == 3) {
            scfg.screen_id = sid; scfg.layer_id = lid; scfg.surface_id = surf;
        }
    }

    scr = evo_screen_open(&scfg);
    if (!scr) { dlog("evo_screen_open failed"); return 2; }
    evo_screen_get_size(scr, &disp_w, &disp_h);

    frame_buf = (uint8_t *)malloc(frame_cap);
    if (!frame_buf) { evo_screen_close(scr); return 3; }

    vr->reader_pid = (uint32_t)getpid();
    vr->rpos = vr->wpos; /* start from live head */
    vr->want_idr = 1u;
    if (ipc) ipc->display_pid = (uint32_t)getpid();

    dlog("attached to %s (stream %ux%u, CID %ux%u, decoder=%s)",
         EVO_VRING_NAME, (unsigned)vr->width, (unsigned)vr->height,
         (unsigned)disp_w, (unsigned)disp_h, dec_pref);

    while (!g_stop) {
        uint32_t want_vis = ipc ? (ipc->want_display && ipc->projected) : 1u;
        evo_geom_t geom;
        uint32_t smode = ipc ? ipc->screen_mode : EVO_MODE_CID_1280x480;

        compute_geom(data_dir, vr, disp_w, disp_h, smode, &geom);
        evo_screen_set_visible(scr, (int)want_vis);
        if (ipc) ipc->display_visible = want_vis ? 1u : 0u;
        evo_screen_poll_input(scr, ipc, &geom);

        if (vr->cfg_gen != last_gen && vr->sps_len && vr->pps_len) {
            uint32_t sw = vr->width  ? vr->width  : 1280u;
            uint32_t sh = vr->height ? vr->height : 720u;
            last_gen = vr->cfg_gen;
            if (dec_open) { dec.close(&dec); dec_open = 0; }
            if (open_decoder(dec_pref, sw, sh, &dec) == 0) {
                dec_open = 1;
                if (ipc) snprintf(ipc->decoder_name, sizeof ipc->decoder_name, "%s", dec.name);
            }
        }

        if (vr->rpos == vr->wpos) {
            usleep(5000);
            continue;
        }

        /* Read next record from ring */
        {
            uint32_t r = vr->rpos;
            uint8_t *data = (uint8_t *)(vr + 1);
            uint32_t tag = 0;
            evo_vring_rec_t rec;
            uint32_t need;

            memcpy(&tag, data + r, 4u);
            if (tag == EVO_VREC_WRAP) {
                vr->rpos = 0;
                continue;
            }
            if (r + sizeof rec > vr->size) { vr->rpos = vr->wpos; continue; }
            memcpy(&rec, data + r, sizeof rec);
            if (rec.kind != EVO_VREC_FRAME || rec.len == 0 || rec.len > frame_cap ||
                r + sizeof rec + rec.len > vr->size) {
                vr->rpos = vr->wpos;
                vr->want_idr = 1u;
                continue;
            }
            memcpy(frame_buf, data + r + sizeof rec, rec.len);
            need = (uint32_t)((sizeof rec + rec.len + 3u) & ~3u);
            evo_mem_barrier();
            vr->rpos = (r + need) % vr->size;

            if (dec_open && want_vis) {
                evo_frame_t f;
                int got = dec.decode(&dec, frame_buf, rec.len, rec.pts_us, &f);
                if (got > 0) {
                    evo_screen_present(scr, &f, &geom);
                    rendered++;
                    if (max_frames > 0 && rendered >= max_frames) break;
                }
            }
        }
    }

    if (dec_open) dec.close(&dec);
    vr->reader_pid = 0;
    if (ipc) {
        ipc->display_visible = 0;
        if (ipc->display_pid == (uint32_t)getpid()) ipc->display_pid = 0;
    }
    evo_screen_close(scr);
    free(frame_buf);
    dlog("exited cleanly (rendered=%d)", rendered);
    return 0;
}
