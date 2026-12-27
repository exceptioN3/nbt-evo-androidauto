/* nbtevo_aa_ctl — CLI diagnostics & input-injection utility for NBT EVO Android Auto.
 *
 * Works over SSH on the NBT EVO head unit (or on Linux host during testing):
 *   nbtevo_aa_ctl status                  # print live IPC + video/audio ring telemetry
 *   nbtevo_aa_ctl show | hide | disconnect | stop
 *   nbtevo_aa_ctl key <android_keycode>   # press & release Android key (e.g. 23=CENTER, 4=BACK, 84=SEARCH)
 *   nbtevo_aa_ctl rotary <steps>          # iDrive rotary (+1 CW, -1 CCW)
 *   nbtevo_aa_ctl touch <x> <y>           # tap at AA stream coords (x, y)
 *   nbtevo_aa_ctl gps <lat_deg> <lon_deg> # inject GPS coordinate (decimal degrees)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include "evo_paths.h"
#include "evo_ipc.h"
#include "evo_vring.h"
#include "evo_aring.h"

static const char *state_name(uint32_t st) {
    switch (st) {
    case EVO_STATE_IDLE:       return "IDLE";
    case EVO_STATE_STARTING:   return "STARTING";
    case EVO_STATE_WAIT_PHONE: return "WAIT_PHONE";
    case EVO_STATE_HANDSHAKE:  return "HANDSHAKE";
    case EVO_STATE_ACTIVE:     return "ACTIVE";
    case EVO_STATE_VIDEO_ON:   return "VIDEO_ON";
    case EVO_STATE_STOPPING:   return "STOPPING";
    case EVO_STATE_ERROR:      return "ERROR";
    default:                   return "UNKNOWN";
    }
}

static evo_ipc_t *open_ipc(void) {
    int fd = shm_open(EVO_IPC_SHM_NAME, O_RDWR, 0666);
    void *m;
    if (fd < 0) {
        fprintf(stderr, "Cannot open SHM %s (is nbtevo_aa / AAPlugin running?)\n", EVO_IPC_SHM_NAME);
        return 0;
    }
    m = mmap(0, sizeof(evo_ipc_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return 0;
    if (((evo_ipc_t *)m)->magic != EVO_IPC_MAGIC) {
        fprintf(stderr, "Invalid IPC magic 0x%08x\n", (unsigned)((evo_ipc_t *)m)->magic);
        return 0;
    }
    return (evo_ipc_t *)m;
}

static void print_status(evo_ipc_t *ipc) {
    printf("NBT EVO Android Auto (%s)\n", EVO_AA_VERSION);
    printf("  state       : %s (stage %u/7)\n", state_name(ipc->state), (unsigned)ipc->aa_stage);
    printf("  pids        : daemon=%u display=%u audio=%u\n",
           (unsigned)ipc->daemon_pid, (unsigned)ipc->display_pid, (unsigned)ipc->audio_pid);
    printf("  transport   : %s\n", ipc->transport_name[0] ? ipc->transport_name : "-");
    printf("  decoder     : %s\n", ipc->decoder_name[0] ? ipc->decoder_name : "-");
    printf("  display     : visible=%u want=%u projected=%u mode=%u\n",
           (unsigned)ipc->display_visible, (unsigned)ipc->want_display,
           (unsigned)ipc->projected, (unsigned)ipc->screen_mode);
    printf("  video       : %ux%u frames=%u drops=%u\n",
           (unsigned)ipc->video_width, (unsigned)ipc->video_height,
           (unsigned)ipc->video_frames, (unsigned)ipc->video_drops);
    printf("  audio       : usb_audio=%u speech_want=%u\n",
           (unsigned)ipc->usb_audio, (unsigned)ipc->speech_want);
    printf("  status      : %s\n", ipc->status_text);
    printf("  last_result : %s\n", ipc->result_text);

    {
        int vfd = shm_open(EVO_VRING_NAME, O_RDONLY, 0);
        if (vfd >= 0) {
            evo_vring_hdr_t *vr = (evo_vring_hdr_t *)mmap(0, sizeof *vr, PROT_READ, MAP_SHARED, vfd, 0);
            close(vfd);
            if (vr != MAP_FAILED && vr->magic == EVO_VRING_MAGIC) {
                printf("  vring       : %ux%u margins=%ux%u fps=%u sps=%u pps=%u reader=%u w=%u r=%u\n",
                       (unsigned)vr->width, (unsigned)vr->height,
                       (unsigned)vr->margin_w, (unsigned)vr->margin_h,
                       (unsigned)vr->fps, (unsigned)vr->sps_len, (unsigned)vr->pps_len,
                       (unsigned)vr->reader_pid, (unsigned)vr->wpos, (unsigned)vr->rpos);
                munmap(vr, sizeof *vr);
            }
        }
    }
}

int main(int argc, char **argv) {
    evo_ipc_t *ipc;
    if (argc < 2) {
        fprintf(stderr,
                "Usage: %s status | show | hide | disconnect | stop |\n"
                "          key <android_keycode> | rotary <steps> |\n"
                "          touch <x> <y> | gps <lat_deg> <lon_deg>\n", argv[0]);
        return 1;
    }
    ipc = open_ipc();
    if (!ipc) return 2;

    if (strcmp(argv[1], "status") == 0) {
        print_status(ipc);
    } else if (strcmp(argv[1], "show") == 0) {
        ipc->want_display = 1u;
        evo_ipc_send_cmd(ipc, EVO_CMD_SHOW_DISPLAY);
        printf("Sent SHOW_DISPLAY\n");
    } else if (strcmp(argv[1], "hide") == 0) {
        ipc->want_display = 0u;
        evo_ipc_send_cmd(ipc, EVO_CMD_HIDE_DISPLAY);
        printf("Sent HIDE_DISPLAY\n");
    } else if (strcmp(argv[1], "disconnect") == 0) {
        ipc->want_display = 0u;
        evo_ipc_send_cmd(ipc, EVO_CMD_DISCONNECT);
        printf("Sent DISCONNECT (ByeBye)\n");
    } else if (strcmp(argv[1], "stop") == 0) {
        ipc->want_display = 0u;
        evo_ipc_send_cmd(ipc, EVO_CMD_STOP_DAEMON);
        printf("Sent STOP_DAEMON\n");
    } else if (strcmp(argv[1], "key") == 0 && argc >= 3) {
        int kc = atoi(argv[2]);
        evo_ipc_push_plugin_input(ipc, EVO_IN_KEY, kc, 1);
        usleep(40000);
        evo_ipc_push_plugin_input(ipc, EVO_IN_KEY, kc, 0);
        printf("Injected key %d (down+up)\n", kc);
    } else if (strcmp(argv[1], "rotary") == 0 && argc >= 3) {
        int steps = atoi(argv[2]);
        evo_ipc_push_plugin_input(ipc, EVO_IN_REL, 65536, steps);
        printf("Injected rotary steps=%d\n", steps);
    } else if (strcmp(argv[1], "touch") == 0 && argc >= 4) {
        int x = atoi(argv[2]), y = atoi(argv[3]);
        evo_ipc_push_disp_input(ipc, EVO_IN_TOUCH, EVO_TOUCH_PACK_XY(x, y), EVO_TOUCH_PACK_ACT(EVO_TOUCH_DOWN, 0));
        usleep(40000);
        evo_ipc_push_disp_input(ipc, EVO_IN_TOUCH, EVO_TOUCH_PACK_XY(x, y), EVO_TOUCH_PACK_ACT(EVO_TOUCH_UP, 0));
        printf("Injected touch tap (%d, %d)\n", x, y);
    } else if (strcmp(argv[1], "gps") == 0 && argc >= 4) {
        double lat = atof(argv[2]), lon = atof(argv[3]);
        int32_t lat_raw = (int32_t)(lat * (2147483648.0 / 180.0));
        int32_t lon_raw = (int32_t)(lon * (2147483648.0 / 180.0));
        ipc->gps_lat_raw = lat_raw;
        ipc->gps_lon_raw = lon_raw;
        evo_mem_barrier();
        ipc->gps_seq = ipc->gps_seq + 1u;
        printf("Injected GPS %.6f, %.6f (raw %d, %d)\n", lat, lon, (int)lat_raw, (int)lon_raw);
    } else {
        fprintf(stderr, "Unknown command: %s\n", argv[1]);
        return 1;
    }
    return 0;
}
