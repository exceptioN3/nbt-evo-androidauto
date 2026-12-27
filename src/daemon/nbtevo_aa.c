/* nbtevo_aa — standalone isolated Android Auto daemon for BMW NBT EVO.
 *
 * Spawned out-of-process by libAAPlugin.so via posix_spawn() (following nbt-evo-toolkit's
 * process-isolation safety rule so USB/TLS/video faults can never crash HmiMain3D), or
 * run directly from an SSH root shell for bring-up and debugging:
 *
 *   nbtevo_aa [--data-dir /var/nbtevo_aa] [--transport usb|tcp:IP:PORT|tcp-listen:5277]
 *             [--screen-mode 0..3] [--no-display] [--no-audio] [--wait 30]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/mman.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "aa_core.h"
#include "aa_transport.h"

extern char **environ;

static volatile int g_stop = 0;
static evo_ipc_t *g_ipc = 0;
static int g_log_on = 0;
static char g_log_path[256] = "";
static double g_t0 = 0.0;

static void on_sig(int s) { (void)s; g_stop = 1; }

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void lg(const char *fmt, ...) {
    char line[384];
    int p;
    va_list ap;
    p = snprintf(line, sizeof line, "[%7.2f] [aa] ", now_s() - g_t0);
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

static void st(const char *s) {
    lg("STATUS %s", s);
    if (g_ipc && g_ipc->magic == EVO_IPC_MAGIC) {
        snprintf(g_ipc->status_text, sizeof g_ipc->status_text, "%s", s ? s : "");
        evo_mem_barrier();
        g_ipc->status_seq++;
    }
}

static void set_result(const char *s) {
    lg("RESULT %s", s);
    if (g_ipc && g_ipc->magic == EVO_IPC_MAGIC) {
        snprintf(g_ipc->result_text, sizeof g_ipc->result_text, "%s", s ? s : "");
        evo_mem_barrier();
        g_ipc->status_seq++;
    }
}

static unsigned char *slurp_file(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    off_t sz;
    unsigned char *b;
    if (fd < 0) return 0;
    sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (sz <= 0 || sz > 65536) { close(fd); return 0; }
    b = (unsigned char *)malloc((size_t)sz + 1u);
    if (!b) { close(fd); return 0; }
    if (read(fd, b, (size_t)sz) != sz) { free(b); close(fd); return 0; }
    close(fd);
    b[sz] = 0;
    *out_len = (size_t)sz + 1u;
    return b;
}

static unsigned char *load_pki_file(const char *data_dir, const char *name, size_t *len, char *used, size_t cap) {
    char p[256];
    unsigned char *d;
    snprintf(p, sizeof p, "%s/%s", data_dir, name);
    d = slurp_file(p, len);
    if (d) { snprintf(used, cap, "%s", p); return d; }
    snprintf(p, sizeof p, "%s/%s", EVO_PLUGIN_DIR, name);
    d = slurp_file(p, len);
    if (d) { snprintf(used, cap, "%s", p); return d; }
    return 0;
}

static evo_ipc_t *ipc_open_or_create(void) {
    int fd = shm_open(EVO_IPC_SHM_NAME, O_RDWR | O_CREAT, 0666);
    void *m;
    evo_ipc_t *ipc;
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)sizeof(evo_ipc_t)) != 0) { close(fd); return 0; }
    m = mmap(0, sizeof(evo_ipc_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return 0;
    ipc = (evo_ipc_t *)m;
    if (ipc->magic != EVO_IPC_MAGIC || ipc->version != EVO_IPC_VERSION) {
        memset(ipc, 0, sizeof *ipc);
        ipc->version = EVO_IPC_VERSION;
        ipc->want_display = 1u;
        evo_mem_barrier();
        ipc->magic = EVO_IPC_MAGIC;
    }
    return ipc;
}

static pid_t spawn_helper(const char *bin, const char *data_dir) {
    posix_spawn_file_actions_t fa;
    pid_t pid = 0;
    char *argv[4];
    if (!bin || access(bin, X_OK) != 0) return 0;
    argv[0] = (char *)bin;
    argv[1] = (char *)"--data-dir";
    argv[2] = (char *)data_dir;
    argv[3] = 0;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (posix_spawn(&pid, bin, &fa, 0, argv, environ) != 0) pid = 0;
    posix_spawn_file_actions_destroy(&fa);
    return pid;
}

static void stop_helper(pid_t *pid) {
    int st_code = 0, i;
    if (!pid || *pid <= 0) return;
    kill(*pid, SIGTERM);
    for (i = 0; i < 20; ++i) {
        if (waitpid(*pid, &st_code, WNOHANG) == *pid) { *pid = 0; return; }
        usleep(50000);
    }
    kill(*pid, SIGKILL);
    waitpid(*pid, &st_code, 0);
    *pid = 0;
}

static int read_first_line(const char *dir, const char *name, char *buf, size_t cap) {
    char p[256];
    int fd;
    ssize_t n;
    size_t i;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    fd = open(p, O_RDONLY);
    if (fd < 0) return 0;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    for (i = 0; buf[i]; ++i) {
        if (buf[i] == '\r' || buf[i] == '\n') { buf[i] = 0; break; }
    }
    return buf[0] != 0;
}

int main(int argc, char **argv) {
    const char *data_dir = getenv("NBTEVO_AA_DIR");
    const char *transport_arg = 0;
    const char *display_bin = EVO_DISPLAY_BIN;
    const char *audio_bin   = EVO_AUDIO_BIN;
    int no_display = 0, no_audio = 0, wait_s = 30, mode_override = -1;
    int i, tr_rc = -1, stage = 0;
    unsigned char *crt = 0, *key = 0;
    size_t crt_len = 0, key_len = 0;
    char crt_used[256] = "", key_used[256] = "";
    char tr_spec[128] = "usb", usb_path[128] = "", tr_desc[64] = "";
    char summary[160] = "";
    aa_session_cfg_t cfg;
    aa_transport_t t;
    aa_pki_t pki;
    pid_t disp_pid = 0, aud_pid = 0;

    if (!data_dir || !data_dir[0]) data_dir = EVO_DATA_DIR;
    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) data_dir = argv[++i];
        else if (strcmp(argv[i], "--transport") == 0 && i + 1 < argc) transport_arg = argv[++i];
        else if (strcmp(argv[i], "--screen-mode") == 0 && i + 1 < argc) mode_override = atoi(argv[++i]);
        else if (strcmp(argv[i], "--display-bin") == 0 && i + 1 < argc) display_bin = argv[++i];
        else if (strcmp(argv[i], "--audio-bin") == 0 && i + 1 < argc) audio_bin = argv[++i];
        else if (strcmp(argv[i], "--wait") == 0 && i + 1 < argc) wait_s = atoi(argv[++i]);
        else if (strcmp(argv[i], "--no-display") == 0) no_display = 1;
        else if (strcmp(argv[i], "--no-audio") == 0) no_audio = 1;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);
    g_t0 = now_s();

    mkdir(data_dir, 0755);
    mkdir(EVO_RUN_DIR, 0755);
    {
        char sw[256];
        snprintf(sw, sizeof sw, "%s/%s", data_dir, EVO_SW_LOGS_ON);
        g_log_on = (access(sw, F_OK) == 0);
        if (g_log_on) snprintf(g_log_path, sizeof g_log_path, "%s/nbtevo_aa.log", EVO_RUN_DIR);
    }

    g_ipc = ipc_open_or_create();
    if (g_ipc) {
        g_ipc->daemon_pid = (uint32_t)getpid();
        g_ipc->state = EVO_STATE_STARTING;
        g_ipc->aa_stage = 0;
        g_ipc->video_frames = 0;
        g_ipc->video_drops = 0;
        g_ipc->result_text[0] = 0;
        g_ipc->want_display = 1u;
    }

    lg("=== nbtevo_aa %s (data_dir=%s) ===", EVO_AA_VERSION, data_dir);

    /* Load head-unit certificate & key */
    crt = load_pki_file(data_dir, EVO_CERT_FILE, &crt_len, crt_used, sizeof crt_used);
    key = load_pki_file(data_dir, EVO_KEY_FILE,  &key_len, key_used, sizeof key_used);
    if (!crt || !key) {
        free(crt); free(key);
        set_result("hu.crt/hu.key missing (copy AA head-unit cert+key to /var/nbtevo_aa/)");
        st("AA certificate missing");
        if (g_ipc) { g_ipc->state = EVO_STATE_ERROR; g_ipc->daemon_pid = 0; }
        return 2;
    }
    pki.crt = crt; pki.crt_len = crt_len;
    pki.key = key; pki.key_len = key_len;
    pki.origin = crt_used;

    /* Build AA session configuration */
    {
        unsigned smode = EVO_MODE_CID_1280x480;
        char mbuf[32];
        if (mode_override >= 0 && mode_override < EVO_SCREEN_MODE_COUNT) smode = (unsigned)mode_override;
        else if (g_ipc && g_ipc->screen_mode < EVO_SCREEN_MODE_COUNT) smode = g_ipc->screen_mode;
        else if (read_first_line(data_dir, EVO_CFG_SCREEN_MODE, mbuf, sizeof mbuf)) {
            int v = atoi(mbuf);
            if (v >= 0 && v < EVO_SCREEN_MODE_COUNT) smode = (unsigned)v;
        }
        aa_cfg_defaults(&cfg, data_dir, smode);
        aa_cfg_load_files(&cfg);
        cfg.ipc = g_ipc;
        cfg.stop_flag = &g_stop;
        if (g_ipc) {
            g_ipc->screen_mode = smode;
            g_ipc->usb_audio = cfg.usb_media ? 1u : 0u;
            g_ipc->logs_enabled = g_log_on ? 1u : 0u;
        }
    }

    /* Resolve transport */
    if (transport_arg) snprintf(tr_spec, sizeof tr_spec, "%s", transport_arg);
    else read_first_line(data_dir, EVO_CFG_TRANSPORT, tr_spec, sizeof tr_spec);
    read_first_line(data_dir, EVO_CFG_USB_PATH, usb_path, sizeof usb_path);

    if (g_ipc) g_ipc->state = EVO_STATE_WAIT_PHONE;
    st("Waiting for phone...");

    memset(&t, 0, sizeof t);
    if (strncmp(tr_spec, "tcp-listen:", 11) == 0) {
        int port = atoi(tr_spec + 11);
        tr_rc = evo_tcp_open(0, port > 0 ? port : 5277, lg, st, wait_s, &g_stop, &t, tr_desc, sizeof tr_desc);
    } else if (strncmp(tr_spec, "tcp:", 4) == 0) {
        char host[128] = "";
        const char *colon = strchr(tr_spec + 4, ':');
        int port = 5277;
        if (colon) {
            size_t hl = (size_t)(colon - (tr_spec + 4));
            if (hl >= sizeof host) hl = sizeof host - 1;
            memcpy(host, tr_spec + 4, hl);
            host[hl] = 0;
            port = atoi(colon + 1);
        } else {
            snprintf(host, sizeof host, "%s", tr_spec + 4);
        }
        tr_rc = evo_tcp_open(host, port, lg, st, wait_s, &g_stop, &t, tr_desc, sizeof tr_desc);
    } else {
        tr_rc = evo_usb_open(usb_path[0] ? usb_path : 0, lg, st, wait_s, &g_stop, &t, tr_desc, sizeof tr_desc);
    }

    if (g_ipc && tr_desc[0]) snprintf(g_ipc->transport_name, sizeof g_ipc->transport_name, "%s", tr_desc);

    if (tr_rc != 0) {
        set_result(g_stop ? "Stopped by user" : "no Android Auto phone detected");
        st(g_stop ? "Stopped" : "No phone");
    } else {
        if (!no_display) {
            disp_pid = spawn_helper(display_bin, data_dir);
            if (disp_pid > 0) lg("spawned display helper pid=%d", (int)disp_pid);
            else lg("display helper '%s' not spawned (missing or non-executable)", display_bin);
        }
        if (!no_audio) {
            aud_pid = spawn_helper(audio_bin, data_dir);
            if (aud_pid > 0) lg("spawned audio helper pid=%d", (int)aud_pid);
        }

        stage = aa_session(&t, &pki, &cfg, lg, st, summary, sizeof summary);
        {
            char res[192];
            snprintf(res, sizeof res, "stage %d/7: %s", stage, summary);
            set_result(res);
            st(stage >= 7 ? "Session ended" : "Session ended with error");
        }

        stop_helper(&disp_pid);
        stop_helper(&aud_pid);
    }

    if (strncmp(tr_spec, "tcp", 3) == 0) evo_tcp_close();
    else evo_usb_close();

    free(crt);
    free(key);

    if (g_ipc) {
        g_ipc->state = (tr_rc == 0 && stage >= 7) ? EVO_STATE_IDLE :
                       (g_stop ? EVO_STATE_IDLE : EVO_STATE_ERROR);
        g_ipc->display_visible = 0;
        if (g_ipc->daemon_pid == (uint32_t)getpid()) g_ipc->daemon_pid = 0;
    }
    return (tr_rc == 0 && stage >= 4) ? 0 : 1;
}
