/* NBT EVO Android Auto — shared paths, presets, config files, and input event kinds.
 *
 * Deployment layout on hu-omap (see nbt-evo-toolkit/docs/staging-files-over-ssh.md):
 *   Plugin dir (read-only /fs/sda0): /fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin/
 *   Writable runtime / config dir:   /var/nbtevo_aa/ (persistent across HMI restarts;
 *                                    fallback /tmp/nbtevo_aa if /var is read-only)
 *   Ephemeral RAM logs / markers:    /tmp/nbtevo_aa/
 *   Shared memory objects:           /nbtevo_aa_ctl, /nbtevo_aa_video, /nbtevo_aa_audio
 */
#ifndef EVO_PATHS_H
#define EVO_PATHS_H

#define EVO_AA_VERSION "0.1.0-nbtevo"

#ifdef EVO_HOST_TEST
#define EVO_PLUGIN_DIR  "./out/host_plugin"
#define EVO_DATA_DIR    "/tmp/nbtevo_aa_test"
#define EVO_RUN_DIR     "/tmp/nbtevo_aa_test/run"
#else
/* Read-only plugin install dir on /fs/sda0 (LMPC-safe: loose files, no stock files touched). */
#define EVO_PLUGIN_DIR  "/fs/sda0/opt/hmi/ID5/data/ro/Plugins/AAPlugin"
/* Writable state/config/certs directory (override with NBTEVO_AA_DIR env var). */
#define EVO_DATA_DIR    "/var/nbtevo_aa"
/* RAM scratch for logs, PID files, and diagnostics (wiped on appreset/reboot). */
#define EVO_RUN_DIR     "/tmp/nbtevo_aa"
#endif

/* Binaries installed alongside libAAPlugin.so inside EVO_PLUGIN_DIR */
#define EVO_DAEMON_BIN  EVO_PLUGIN_DIR "/nbtevo_aa"
#define EVO_DISPLAY_BIN EVO_PLUGIN_DIR "/nbtevo_aa_display"
#define EVO_AUDIO_BIN   EVO_PLUGIN_DIR "/nbtevo_aa_audio"

/* Head-unit certificate & key (user supplies their own PEM files — never bundled) */
#define EVO_CERT_FILE   "hu.crt"
#define EVO_KEY_FILE    "hu.key"

/* Feature switches (relative to data_dir) */
#define EVO_SW_LOGS_ON      "logs.on"        /* enable verbose logging to EVO_RUN_DIR/logs/ */
#define EVO_SW_AAUDIO_ON    "aaaudio.on"     /* exist = USB AA media audio; absent = BT A2DP (default) */
#define EVO_SW_AUTO_ON      "autoconnect.on" /* auto-start AA session on boot/phone plug */
#define EVO_SW_TOUCH_ON     "touch.on"       /* announce touchscreen_config in AA Service Discovery */

/* Optional user configuration files (relative to data_dir) */
#define EVO_CFG_VIDEO       "video.txt"      /* "res_enum fps margin_w margin_h dpi [topleft]" */
#define EVO_CFG_GEOM        "geom.txt"       /* "sx sy sw sh dx dy dw dh" */
#define EVO_CFG_SCREEN_MODE "screen_mode.txt"/* integer 0..EVO_SCREEN_MODE_COUNT-1 */
#define EVO_CFG_USB_PATH    "usb_path.txt"   /* e.g. "/dev/io-usb/io-usb" or "/net/hu-jacinto/dev/io-usb/io-usb" */
#define EVO_CFG_TRANSPORT   "transport.txt"  /* "usb" (default), "tcp:host:port", or "tcp-listen:5277" */
#define EVO_CFG_AUDIO       "audio.txt"      /* "card media_dev voice_dev mic_dev mic_voices mic_voice [snd_prefix]" */
#define EVO_CFG_DRIVER      "driver.txt"     /* "left" (default) or "right" (RHD rail position) */
#define EVO_CFG_GPS         "gps.txt"        /* "off" disables forwarding vehicle.location */
#define EVO_CFG_KEYMAP      "keymap.txt"     /* lines: "evo_key android_keycode" */
#define EVO_CFG_ILM         "ilm.txt"        /* "screen_id layer_id surface_id" overrides */
#define EVO_CFG_DECODER     "decoder.txt"    /* "auto", "dce", "openh264", "null" */
#define EVO_SEED_FILE       "/dev/shmem/nbtevo_aa.seed"

/* Screen mode presets for NBT EVO CID displays.
 *
 * Unlike CIC (DM642 720 px limit), NBT EVO has native 1280x480 (8.8" ID5/ID6)
 * or 1440x540 (10.25" ID5/ID6) displays and full-HD IVA-HD / Cortex-A15 decode.
 *
 * AA VideoConfiguration codec_resolution values:
 *   1 = 800x480  (universal baseline, lowest decode load)
 *   2 = 1280x720 (HD 720p; with height_margin=240 -> exact 1280x480 8:3 widescreen!)
 *   3 = 1920x1080 (Full HD; with width_margin=480, height_margin=540 -> exact 1440x540!)
 */
enum {
    EVO_RES_800x480   = 1,
    EVO_RES_1280x720  = 2,
    EVO_RES_1920x1080 = 3
};

enum {
    EVO_FPS_60 = 1,
    EVO_FPS_30 = 2
};

enum {
    EVO_MODE_CID_1280x480 = 0,  /* 1280x720 stream, 0x240 margins -> 1280x480 native 8.8" fullscreen */
    EVO_MODE_CID_1440x540 = 1,  /* 1280x720 stream, 0x240 margins -> scaled 1440x540 10.25" fullscreen */
    EVO_MODE_SPLIT_800x480 = 2, /* 800x480 stream, 0x0 margins -> right/centred 800x480 window */
    EVO_MODE_COMPAT_800x480 = 3,/* 800x480 stream, 0x180 margins -> 800x300 scaled 1280x480 (low CPU) */
    EVO_SCREEN_MODE_COUNT = 4
};

/* Default video request (native 1280x480 widescreen on 1280x720 stream @ 30 fps) */
#define EVO_DEF_RES_ENUM   EVO_RES_1280x720
#define EVO_DEF_FPS_ENUM   EVO_FPS_30
#define EVO_DEF_STREAM_W   1280u
#define EVO_DEF_STREAM_H   720u
#define EVO_DEF_MARGIN_W   0u
#define EVO_DEF_MARGIN_H   240u
#define EVO_DEF_DPI        160u

/* Input event kinds (plugin / display / CLI -> AA protocol core) */
enum {
    EVO_IN_NONE     = 0,
    EVO_IN_KEY      = 1, /* code = Android keycode, val = 1 down / 0 up */
    EVO_IN_REL      = 2, /* rotary: code = 65536 (KEYCODE_ROTARY_CONTROLLER), val = signed detents */
    EVO_IN_TOUCH    = 3, /* touchscreen: code = (x << 16) | (y & 0xffff), val = (action << 8) | pointer_id */
    EVO_IN_BYEBYE   = 7, /* clean AA ShutdownRequest (USER_SELECTION) */
    EVO_IN_LOCATION = 9, /* code = raw lat, val = raw lon (BMW 2^32 = 360 deg units) */
    EVO_IN_PROJECT  = 10 /* val = 1 PROJECTED (bring AA to screen), 0 NATIVE (background) */
};

/* Touch action constants matching Android Auto TouchAction enum */
enum {
    EVO_TOUCH_DOWN         = 0,
    EVO_TOUCH_UP           = 1,
    EVO_TOUCH_MOVED        = 2,
    EVO_TOUCH_POINTER_DOWN = 5,
    EVO_TOUCH_POINTER_UP   = 6
};

/* Pack/unpack helper for EVO_IN_TOUCH */
#define EVO_TOUCH_PACK_XY(x, y)       ((((int)(x) & 0xffff) << 16) | ((int)(y) & 0xffff))
#define EVO_TOUCH_UNPACK_X(code)      (((unsigned)(code) >> 16) & 0xffffu)
#define EVO_TOUCH_UNPACK_Y(code)      ((unsigned)(code) & 0xffffu)
#define EVO_TOUCH_PACK_ACT(act, pid)  ((((int)(act) & 0xff) << 8) | ((int)(pid) & 0xff))
#define EVO_TOUCH_UNPACK_ACT(val)     (((unsigned)(val) >> 8) & 0xffu)
#define EVO_TOUCH_UNPACK_PID(val)     ((unsigned)(val) & 0xffu)

#endif /* EVO_PATHS_H */
