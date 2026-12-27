/* Linux host display backend for testing the full video pipeline off-car.
 * Blits decoded frames into an in-memory BGRA8888 canvas and optionally dumps
 * frames as binary PPM (set EVO_DUMP_PPM=/tmp/out.ppm).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "evo_screen.h"

#if !defined(__QNXNTO__) || defined(EVO_HOST_TEST)

struct evo_screen {
    evo_dec_log_fn lg;
    uint32_t disp_w, disp_h;
    uint8_t *fb;
    int visible;
    unsigned presented;
    const char *dump_ppm;
};

evo_screen_t *evo_screen_open(const evo_screen_cfg_t *cfg) {
    evo_screen_t *s = (evo_screen_t *)calloc(1, sizeof *s);
    if (!s) return 0;
    s->lg = cfg ? cfg->lg : 0;
    s->disp_w = (cfg && cfg->disp_w) ? cfg->disp_w : 1280u;
    s->disp_h = (cfg && cfg->disp_h) ? cfg->disp_h : 480u;
    s->fb = (uint8_t *)calloc((size_t)s->disp_w * (size_t)s->disp_h, 4u);
    if (!s->fb) { free(s); return 0; }
    s->dump_ppm = getenv("EVO_DUMP_PPM");
    if (s->lg) s->lg("Host display backend initialized (%ux%u)", s->disp_w, s->disp_h);
    return s;
}

void evo_screen_get_size(evo_screen_t *s, uint32_t *w, uint32_t *h) {
    if (w) *w = s ? s->disp_w : 1280u;
    if (h) *h = s ? s->disp_h : 480u;
}

void evo_screen_set_visible(evo_screen_t *s, int visible) {
    if (!s) return;
    s->visible = visible ? 1 : 0;
}

int evo_screen_present(evo_screen_t *s, const evo_frame_t *frame, const evo_geom_t *geom) {
    if (!s || !frame || !geom) return -1;
    evo_frame_blit_bgra(frame,
                        geom->sx, geom->sy, geom->sw, geom->sh,
                        s->fb, s->disp_w * 4u,
                        geom->dx, geom->dy, geom->dw, geom->dh,
                        (int)s->disp_w, (int)s->disp_h);
    s->presented++;

    if (s->dump_ppm && s->dump_ppm[0] && s->presented == 1u) {
        FILE *f = fopen(s->dump_ppm, "wb");
        if (f) {
            uint32_t i, n = s->disp_w * s->disp_h;
            fprintf(f, "P6\n%u %u\n255\n", s->disp_w, s->disp_h);
            for (i = 0; i < n; ++i) {
                uint8_t rgb[3] = { s->fb[i * 4u + 2u], s->fb[i * 4u + 1u], s->fb[i * 4u + 0u] };
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
            if (s->lg) s->lg("Host display dumped PPM -> %s", s->dump_ppm);
        }
    }
    return 0;
}

void evo_screen_poll_input(evo_screen_t *s, evo_ipc_t *ipc, const evo_geom_t *geom) {
    (void)s; (void)ipc; (void)geom;
}

void evo_screen_close(evo_screen_t *s) {
    if (!s) return;
    free(s->fb);
    free(s);
}

#endif /* !__QNXNTO__ || EVO_HOST_TEST */
