/* Platform display & touch/key input abstraction for nbtevo_aa_display.
 *   - QNX 6.5.0 (NBT EVO): QNX Screen (libscreen.so.1) + GENIVI ILM (libilmClient.gpp.so.1)
 *   - Linux host: headless / optional PPM frame dump backend for tests
 */
#ifndef EVO_SCREEN_H
#define EVO_SCREEN_H

#include <stdint.h>
#include "evo_decoder.h"
#include "evo_ipc.h"

typedef struct {
    int sx, sy, sw, sh; /* crop inside decoded video stream */
    int dx, dy, dw, dh; /* destination rectangle on CID display */
} evo_geom_t;

typedef struct {
    uint32_t screen_id;  /* CID = 0 (confirmed via nbt-evo-toolkit/docs/toolchain.md) */
    uint32_t layer_id;   /* dedicated ILM layer ID (default 0xAA00 = 43520) */
    uint32_t surface_id; /* dedicated ILM surface ID (default 0xAA01 = 43521) */
    uint32_t disp_w;     /* detected or fallback display width (default 1280) */
    uint32_t disp_h;     /* detected or fallback display height (default 480) */
    evo_dec_log_fn lg;
} evo_screen_cfg_t;

typedef struct evo_screen evo_screen_t;

evo_screen_t *evo_screen_open(const evo_screen_cfg_t *cfg);
void          evo_screen_get_size(evo_screen_t *s, uint32_t *w, uint32_t *h);
void          evo_screen_set_visible(evo_screen_t *s, int visible);
int           evo_screen_present(evo_screen_t *s, const evo_frame_t *frame, const evo_geom_t *geom);
/* Non-blocking poll for QNX Screen touch/keyboard events; maps touch into stream coords -> ipc->disp_in. */
void          evo_screen_poll_input(evo_screen_t *s, evo_ipc_t *ipc, const evo_geom_t *geom);
void          evo_screen_close(evo_screen_t *s);

#endif /* EVO_SCREEN_H */
