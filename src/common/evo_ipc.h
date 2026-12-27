/* Shared-memory IPC control block between:
 *   - libAAPlugin.so   (in-process HMI plugin inside HmiMain3D — UI thread ONLY)
 *   - nbtevo_aa        (isolated Android Auto protocol & transport daemon)
 *   - nbtevo_aa_display(isolated H.264 decode + QNX Screen / GENIVI ILM compositor)
 *   - nbtevo_aa_ctl    (CLI helper over SSH for debugging / input injection)
 *
 * Design invariant (nbt-evo-toolkit safety rule):
 *   NO cross-process mutexes! Every field uses monotonic counters or ring indices
 *   (power-of-two capacity, bitwise mask — no `%` / `__umodsi3` in plugin code!).
 *   If any worker process crashes, HmiMain3D can never block or deadlock.
 */
#ifndef EVO_IPC_H
#define EVO_IPC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef EVO_HOST_TEST
#define EVO_IPC_SHM_NAME "/nbtevo_aa_ctl_test"
#else
#define EVO_IPC_SHM_NAME "/nbtevo_aa_ctl"
#endif

#define EVO_IPC_MAGIC    0x45564F31u /* 'EVO1' */
#define EVO_IPC_VERSION  1u
#define EVO_INQ_CAP      64u         /* MUST be power of two (mask = 63) */
#define EVO_INQ_MASK     (EVO_INQ_CAP - 1u)

/* Session state reported by nbtevo_aa daemon */
enum {
    EVO_STATE_IDLE       = 0,
    EVO_STATE_STARTING   = 1,
    EVO_STATE_WAIT_PHONE = 2,
    EVO_STATE_HANDSHAKE  = 3,
    EVO_STATE_ACTIVE     = 4,
    EVO_STATE_VIDEO_ON   = 5,
    EVO_STATE_STOPPING   = 6,
    EVO_STATE_ERROR      = 7
};

/* Commands written by plugin/CLI to daemon (bump cmd_seq after writing cmd) */
enum {
    EVO_CMD_NONE         = 0,
    EVO_CMD_DISCONNECT   = 1, /* send ByeByeRequest and stop session */
    EVO_CMD_STOP_DAEMON  = 2, /* terminate daemon cleanly */
    EVO_CMD_SHOW_DISPLAY = 3, /* bring AA layer to front & request PROJECTED */
    EVO_CMD_HIDE_DISPLAY = 4, /* hide AA layer (keep AA session alive in background) */
    EVO_CMD_RELOAD_CFG   = 5  /* re-read screen mode / audio / logging flags */
};

typedef struct {
    int32_t kind;
    int32_t code;
    int32_t value;
    uint32_t seq;
} evo_input_evt_t;

typedef struct {
    uint32_t magic;
    uint32_t version;

    /* Daemon lifecycle & telemetry (written by nbtevo_aa, read by plugin/CLI) */
    volatile uint32_t daemon_pid;
    volatile uint32_t display_pid;
    volatile uint32_t audio_pid;
    volatile uint32_t state;           /* EVO_STATE_* */
    volatile uint32_t aa_stage;        /* 0..7 */
    volatile uint32_t projected;       /* 1 = phone wants projected, 0 = user exited to car */
    volatile uint32_t display_visible; /* 1 = Screen/ILM layer currently visible */
    volatile uint32_t speech_want;     /* 1 = mic or AA speech output active */
    volatile uint32_t video_frames;
    volatile uint32_t video_drops;
    volatile uint32_t video_width;
    volatile uint32_t video_height;
    volatile uint32_t heartbeat_ms;    /* monotonic ms updated by daemon */
    volatile uint32_t status_seq;      /* bumped whenever status/result strings update */
    char status_text[128];
    char result_text[192];
    char decoder_name[32];             /* active decoder backend ("dce", "openh264", "null") */
    char transport_name[64];           /* active transport ("usb:/dev/io-usb/io-usb", "tcp:...") */

    /* Control commands (written by plugin/CLI, consumed by nbtevo_aa) */
    volatile uint32_t cmd;
    volatile uint32_t cmd_seq;
    volatile uint32_t cmd_ack_seq;
    volatile uint32_t want_display;    /* 1 = plugin/user wants AA video visible, 0 = hidden */
    volatile uint32_t screen_mode;     /* EVO_MODE_* */
    volatile uint32_t usb_audio;       /* 0 = BT Audio, 1 = USB AA Audio */
    volatile uint32_t logs_enabled;    /* 0/1 */

    /* Lock-free input ring: plugin / display / CLI -> nbtevo_aa.
     * Multiple writers (plugin + display touch) can use simple CAS or dedicated lanes;
     * we provide TWO separate SPSC rings so there is ZERO contention between plugin & display! */
    volatile uint32_t plugin_in_w;
    volatile uint32_t plugin_in_r;
    evo_input_evt_t   plugin_in[EVO_INQ_CAP];

    volatile uint32_t disp_in_w;
    volatile uint32_t disp_in_r;
    evo_input_evt_t   disp_in[EVO_INQ_CAP];

    /* Latest vehicle GPS position (plugin -> daemon, monotonic seq) */
    volatile uint32_t gps_seq;
    volatile int32_t  gps_lat_raw;     /* BMW 2^32 = 360 deg units */
    volatile int32_t  gps_lon_raw;

    uint32_t reserved[16];
} evo_ipc_t;

static inline void evo_mem_barrier(void) {
#if defined(__GNUC__)
    __asm__ __volatile__("" ::: "memory");
#endif
}

/* Enqueue an input event into the plugin->daemon SPSC ring (returns 0 on success, -1 if full). */
static inline int evo_ipc_push_plugin_input(evo_ipc_t *ipc, int32_t kind, int32_t code, int32_t value) {
    uint32_t w, r, idx;
    if (!ipc || ipc->magic != EVO_IPC_MAGIC) return -1;
    w = ipc->plugin_in_w;
    r = ipc->plugin_in_r;
    if (w - r >= EVO_INQ_CAP) return -1;
    idx = w & EVO_INQ_MASK;
    ipc->plugin_in[idx].kind  = kind;
    ipc->plugin_in[idx].code  = code;
    ipc->plugin_in[idx].value = value;
    ipc->plugin_in[idx].seq   = w + 1u;
    evo_mem_barrier();
    ipc->plugin_in_w = w + 1u;
    return 0;
}

/* Enqueue an input event into the display->daemon SPSC ring (e.g. touch/key from QNX Screen). */
static inline int evo_ipc_push_disp_input(evo_ipc_t *ipc, int32_t kind, int32_t code, int32_t value) {
    uint32_t w, r, idx;
    if (!ipc || ipc->magic != EVO_IPC_MAGIC) return -1;
    w = ipc->disp_in_w;
    r = ipc->disp_in_r;
    if (w - r >= EVO_INQ_CAP) return -1;
    idx = w & EVO_INQ_MASK;
    ipc->disp_in[idx].kind  = kind;
    ipc->disp_in[idx].code  = code;
    ipc->disp_in[idx].value = value;
    ipc->disp_in[idx].seq   = w + 1u;
    evo_mem_barrier();
    ipc->disp_in_w = w + 1u;
    return 0;
}

/* Pop next input event from either SPSC ring (daemon side). Returns 1 if popped, 0 if empty. */
static inline int evo_ipc_pop_input(evo_ipc_t *ipc, evo_input_evt_t *out) {
    uint32_t r, w, idx;
    if (!ipc || ipc->magic != EVO_IPC_MAGIC || !out) return 0;
    r = ipc->plugin_in_r;
    w = ipc->plugin_in_w;
    if (r != w) {
        idx = r & EVO_INQ_MASK;
        *out = ipc->plugin_in[idx];
        evo_mem_barrier();
        ipc->plugin_in_r = r + 1u;
        return 1;
    }
    r = ipc->disp_in_r;
    w = ipc->disp_in_w;
    if (r != w) {
        idx = r & EVO_INQ_MASK;
        *out = ipc->disp_in[idx];
        evo_mem_barrier();
        ipc->disp_in_r = r + 1u;
        return 1;
    }
    return 0;
}

/* Issue a control command (plugin/CLI -> daemon). */
static inline void evo_ipc_send_cmd(evo_ipc_t *ipc, uint32_t cmd) {
    if (!ipc || ipc->magic != EVO_IPC_MAGIC) return;
    ipc->cmd = cmd;
    evo_mem_barrier();
    ipc->cmd_seq = ipc->cmd_seq + 1u;
}

#endif /* EVO_IPC_H */
