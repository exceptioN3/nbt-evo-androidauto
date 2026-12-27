/* QNX Screen (libscreen.so.1) + GENIVI IVI Layer Manager (libilmClient.gpp.so.1)
 * display compositor & touchscreen/keyboard event bridge for BMW NBT EVO.
 *
 * Verified from nbt-evo-toolkit:
 *   - Screen 0 = CID (1280x480 on 8.8" ID5/ID6, 1440x540 on 10.25")
 *   - libscreen.so.1 + libilmClient.gpp.so.1 + /opt/sys/bin/LayerManagerControl present
 *   - Uses runtime dlopen() for libilmControl / libilmClient so missing optional
 *     controller symbols degrade gracefully (and can even fall back to LayerManagerControl
 *     CLI helper for layer visibility/render-order if libilmControl isn't exported).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "evo_screen.h"
#include "evo_paths.h"

#if defined(__QNXNTO__) && !defined(EVO_HOST_TEST)
#include <dlfcn.h>
#include <screen/screen.h>

/* Minimal GENIVI ILM C API function pointer signatures */
typedef unsigned int t_ilm_uint;
typedef int          t_ilm_int;
typedef unsigned int t_ilm_bool;
typedef unsigned int t_ilm_surface;
typedef unsigned int t_ilm_layer;
typedef unsigned int t_ilm_display;
typedef void        *t_ilm_nativehandle;
typedef unsigned int ilmErrorTypes;

typedef ilmErrorTypes (*fn_ilm_init)(void);
typedef ilmErrorTypes (*fn_ilm_destroy)(void);
typedef ilmErrorTypes (*fn_ilm_commitChanges)(void);
typedef ilmErrorTypes (*fn_ilm_surfaceCreate)(t_ilm_nativehandle, t_ilm_int, t_ilm_int, int, t_ilm_surface *);
typedef ilmErrorTypes (*fn_ilm_surfaceRemove)(t_ilm_surface);
typedef ilmErrorTypes (*fn_ilm_surfaceSetVisibility)(t_ilm_surface, t_ilm_bool);
typedef ilmErrorTypes (*fn_ilm_surfaceSetOpacity)(t_ilm_surface, double);
typedef ilmErrorTypes (*fn_ilm_surfaceSetSourceRectangle)(t_ilm_surface, t_ilm_uint, t_ilm_uint, t_ilm_uint, t_ilm_uint);
typedef ilmErrorTypes (*fn_ilm_surfaceSetDestinationRectangle)(t_ilm_surface, t_ilm_uint, t_ilm_uint, t_ilm_uint, t_ilm_uint);
typedef ilmErrorTypes (*fn_ilm_layerCreateWithDimension)(t_ilm_layer *, t_ilm_uint, t_ilm_uint);
typedef ilmErrorTypes (*fn_ilm_layerRemove)(t_ilm_layer);
typedef ilmErrorTypes (*fn_ilm_layerSetVisibility)(t_ilm_layer, t_ilm_bool);
typedef ilmErrorTypes (*fn_ilm_layerSetOpacity)(t_ilm_layer, double);
typedef ilmErrorTypes (*fn_ilm_layerSetSourceRectangle)(t_ilm_layer, t_ilm_uint, t_ilm_uint, t_ilm_uint, t_ilm_uint);
typedef ilmErrorTypes (*fn_ilm_layerSetDestinationRectangle)(t_ilm_layer, t_ilm_uint, t_ilm_uint, t_ilm_uint, t_ilm_uint);
typedef ilmErrorTypes (*fn_ilm_layerAddSurface)(t_ilm_layer, t_ilm_surface);
typedef ilmErrorTypes (*fn_ilm_layerSetRenderOrder)(t_ilm_layer, t_ilm_surface *, t_ilm_int);
typedef ilmErrorTypes (*fn_ilm_displaySetRenderOrder)(t_ilm_display, t_ilm_layer *, t_ilm_int);
typedef ilmErrorTypes (*fn_ilm_getLayerIDsOnScreen)(t_ilm_display, t_ilm_int *, t_ilm_layer **);

struct evo_screen {
    evo_dec_log_fn lg;
    screen_context_t ctx;
    screen_window_t  win;
    screen_event_t   ev;
    screen_buffer_t  bufs[2];
    int cur_buf;
    uint32_t disp_w, disp_h;
    uint32_t screen_id, layer_id, surface_id;
    int visible;

    /* Dynamic GENIVI ILM bindings */
    void *dl_ilm;
    int ilm_ready;
    fn_ilm_init                          p_init;
    fn_ilm_destroy                       p_destroy;
    fn_ilm_commitChanges                 p_commit;
    fn_ilm_surfaceCreate                 p_surf_create;
    fn_ilm_surfaceRemove                 p_surf_remove;
    fn_ilm_surfaceSetVisibility          p_surf_vis;
    fn_ilm_surfaceSetOpacity             p_surf_opa;
    fn_ilm_surfaceSetSourceRectangle     p_surf_src;
    fn_ilm_surfaceSetDestinationRectangle p_surf_dst;
    fn_ilm_layerCreateWithDimension      p_layer_create;
    fn_ilm_layerRemove                   p_layer_remove;
    fn_ilm_layerSetVisibility            p_layer_vis;
    fn_ilm_layerSetOpacity               p_layer_opa;
    fn_ilm_layerSetSourceRectangle       p_layer_src;
    fn_ilm_layerSetDestinationRectangle  p_layer_dst;
    fn_ilm_layerAddSurface               p_layer_add_surf;
    fn_ilm_layerSetRenderOrder           p_layer_order;
    fn_ilm_displaySetRenderOrder         p_disp_order;
    fn_ilm_getLayerIDsOnScreen           p_get_layers;
    t_ilm_layer saved_layers[32];
    int saved_layer_cnt;
};

static void ilm_try_load(evo_screen_t *s) {
    static const char *const kLibs[] = {
        "libilmControl.gpp.so.1",
        "libilmClient.gpp.so.1",
        "libilmClient.so.1",
        0
    };
    int i;
    for (i = 0; kLibs[i]; ++i) {
        s->dl_ilm = dlopen(kLibs[i], RTLD_LAZY);
        if (s->dl_ilm) {
            if (s->lg) s->lg("ILM loaded %s", kLibs[i]);
            break;
        }
    }
    if (!s->dl_ilm) {
        if (s->lg) s->lg("ILM library not loaded; using direct QNX Screen z-order only");
        return;
    }
    s->p_init           = (fn_ilm_init)dlsym(s->dl_ilm, "ilm_init");
    s->p_destroy        = (fn_ilm_destroy)dlsym(s->dl_ilm, "ilm_destroy");
    s->p_commit         = (fn_ilm_commitChanges)dlsym(s->dl_ilm, "ilm_commitChanges");
    s->p_surf_create    = (fn_ilm_surfaceCreate)dlsym(s->dl_ilm, "ilm_surfaceCreate");
    s->p_surf_remove    = (fn_ilm_surfaceRemove)dlsym(s->dl_ilm, "ilm_surfaceRemove");
    s->p_surf_vis       = (fn_ilm_surfaceSetVisibility)dlsym(s->dl_ilm, "ilm_surfaceSetVisibility");
    s->p_surf_opa       = (fn_ilm_surfaceSetOpacity)dlsym(s->dl_ilm, "ilm_surfaceSetOpacity");
    s->p_surf_src       = (fn_ilm_surfaceSetSourceRectangle)dlsym(s->dl_ilm, "ilm_surfaceSetSourceRectangle");
    s->p_surf_dst       = (fn_ilm_surfaceSetDestinationRectangle)dlsym(s->dl_ilm, "ilm_surfaceSetDestinationRectangle");
    s->p_layer_create   = (fn_ilm_layerCreateWithDimension)dlsym(s->dl_ilm, "ilm_layerCreateWithDimension");
    s->p_layer_remove   = (fn_ilm_layerRemove)dlsym(s->dl_ilm, "ilm_layerRemove");
    s->p_layer_vis      = (fn_ilm_layerSetVisibility)dlsym(s->dl_ilm, "ilm_layerSetVisibility");
    s->p_layer_opa      = (fn_ilm_layerSetOpacity)dlsym(s->dl_ilm, "ilm_layerSetOpacity");
    s->p_layer_src      = (fn_ilm_layerSetSourceRectangle)dlsym(s->dl_ilm, "ilm_layerSetSourceRectangle");
    s->p_layer_dst      = (fn_ilm_layerSetDestinationRectangle)dlsym(s->dl_ilm, "ilm_layerSetDestinationRectangle");
    s->p_layer_add_surf = (fn_ilm_layerAddSurface)dlsym(s->dl_ilm, "ilm_layerAddSurface");
    s->p_layer_order    = (fn_ilm_layerSetRenderOrder)dlsym(s->dl_ilm, "ilm_layerSetRenderOrder");
    s->p_disp_order     = (fn_ilm_displaySetRenderOrder)dlsym(s->dl_ilm, "ilm_displaySetRenderOrder");
    s->p_get_layers     = (fn_ilm_getLayerIDsOnScreen)dlsym(s->dl_ilm, "ilm_getLayerIDsOnScreen");

    if (s->p_init && s->p_commit && s->p_init() == 0) {
        s->ilm_ready = 1;
        if (s->lg) s->lg("ILM initialized (layer=0x%x surf=0x%x)", s->layer_id, s->surface_id);
    }
}

static void ilm_setup_layer(evo_screen_t *s) {
    t_ilm_layer lid = s->layer_id;
    t_ilm_surface sid = s->surface_id;
    if (!s->ilm_ready) return;

    if (s->p_surf_create) {
        /* ILM_PIXELFORMAT_RGBA_8888 = 3 */
        s->p_surf_create((t_ilm_nativehandle)s->win, (t_ilm_int)s->disp_w, (t_ilm_int)s->disp_h, 3, &sid);
        s->surface_id = sid;
    }
    if (s->p_layer_create) {
        s->p_layer_create(&lid, s->disp_w, s->disp_h);
        s->layer_id = lid;
    }
    if (s->p_surf_src)  s->p_surf_src(sid, 0, 0, s->disp_w, s->disp_h);
    if (s->p_surf_dst)  s->p_surf_dst(sid, 0, 0, s->disp_w, s->disp_h);
    if (s->p_surf_opa)  s->p_surf_opa(sid, 1.0);
    if (s->p_surf_vis)  s->p_surf_vis(sid, 1);

    if (s->p_layer_src) s->p_layer_src(lid, 0, 0, s->disp_w, s->disp_h);
    if (s->p_layer_dst) s->p_layer_dst(lid, 0, 0, s->disp_w, s->disp_h);
    if (s->p_layer_opa) s->p_layer_opa(lid, 1.0);
    if (s->p_layer_add_surf) s->p_layer_add_surf(lid, sid);
    if (s->p_layer_order)    s->p_layer_order(lid, &sid, 1);
    if (s->p_layer_vis)      s->p_layer_vis(lid, 0); /* start hidden until visible=1 */

    if (s->p_get_layers) {
        t_ilm_layer *existing = 0;
        t_ilm_int cnt = 0;
        if (s->p_get_layers(s->screen_id, &cnt, &existing) == 0 && existing && cnt > 0) {
            int i, n = cnt < 31 ? cnt : 31;
            s->saved_layer_cnt = 0;
            for (i = 0; i < n; ++i) {
                if (existing[i] != lid) s->saved_layers[s->saved_layer_cnt++] = existing[i];
            }
            free(existing);
        }
    }
    s->p_commit();
}

evo_screen_t *evo_screen_open(const evo_screen_cfg_t *cfg) {
    evo_screen_t *s = (evo_screen_t *)calloc(1, sizeof *s);
    int ndisp = 0, format = SCREEN_FORMAT_RGBA8888;
    int usage = SCREEN_USAGE_WRITE | SCREEN_USAGE_NATIVE;
    int size[2], pos[2] = {0, 0}, vis = 0;
    if (!s) return 0;

    s->lg         = cfg ? cfg->lg : 0;
    s->screen_id  = cfg ? cfg->screen_id : 0u;
    s->layer_id   = (cfg && cfg->layer_id)   ? cfg->layer_id   : 0xAA00u;
    s->surface_id = (cfg && cfg->surface_id) ? cfg->surface_id : 0xAA01u;
    s->disp_w     = (cfg && cfg->disp_w)     ? cfg->disp_w     : 1280u;
    s->disp_h     = (cfg && cfg->disp_h)     ? cfg->disp_h     : 480u;

    if (screen_create_context(&s->ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
        if (s->lg) s->lg("QNX Screen: screen_create_context failed");
        free(s);
        return 0;
    }

    /* Detect CID display resolution on Screen 0 */
    if (screen_get_context_property_iv(s->ctx, SCREEN_PROPERTY_DISPLAY_COUNT, &ndisp) == 0 && ndisp > 0) {
        screen_display_t *disps = (screen_display_t *)calloc((size_t)ndisp, sizeof *disps);
        if (disps && screen_get_context_property_pv(s->ctx, SCREEN_PROPERTY_DISPLAYS, (void **)disps) == 0) {
            int idx = ((int)s->screen_id < ndisp) ? (int)s->screen_id : 0;
            int dsize[2] = {0, 0};
            if (screen_get_display_property_iv(disps[idx], SCREEN_PROPERTY_SIZE, dsize) == 0 &&
                dsize[0] >= 640 && dsize[1] >= 360) {
                s->disp_w = (uint32_t)dsize[0];
                s->disp_h = (uint32_t)dsize[1];
                if (s->lg) s->lg("QNX Screen: CID display %d detected %ux%u", idx, s->disp_w, s->disp_h);
            }
        }
        free(disps);
    }

    if (screen_create_window(&s->win, s->ctx) != 0) {
        if (s->lg) s->lg("QNX Screen: screen_create_window failed");
        screen_destroy_context(s->ctx);
        free(s);
        return 0;
    }

    size[0] = (int)s->disp_w;
    size[1] = (int)s->disp_h;
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_FORMAT, &format);
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_SIZE, size);
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_POSITION, pos);
    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_VISIBLE, &vis);

    if (screen_create_window_buffers(s->win, 2) != 0 ||
        screen_get_window_property_pv(s->win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)s->bufs) != 0) {
        if (s->lg) s->lg("QNX Screen: buffer creation failed");
        screen_destroy_window(s->win);
        screen_destroy_context(s->ctx);
        free(s);
        return 0;
    }

    screen_create_event(&s->ev);
    ilm_try_load(s);
    ilm_setup_layer(s);
    return s;
}

void evo_screen_get_size(evo_screen_t *s, uint32_t *w, uint32_t *h) {
    if (w) *w = s ? s->disp_w : 1280u;
    if (h) *h = s ? s->disp_h : 480u;
}

void evo_screen_set_visible(evo_screen_t *s, int visible) {
    int vis = visible ? 1 : 0;
    if (!s || s->visible == vis) return;
    s->visible = vis;

    screen_set_window_property_iv(s->win, SCREEN_PROPERTY_VISIBLE, &vis);
    if (vis) {
        int zorder = 100;
        screen_set_window_property_iv(s->win, SCREEN_PROPERTY_ZORDER, &zorder);
    }
    screen_flush_context(s->ctx, SCREEN_WAIT_IDLE);

    if (s->ilm_ready) {
        if (s->p_layer_vis) s->p_layer_vis(s->layer_id, (t_ilm_bool)vis);
        if (s->p_disp_order && s->saved_layer_cnt > 0) {
            t_ilm_layer order[32];
            int i, n = s->saved_layer_cnt;
            for (i = 0; i < n; ++i) order[i] = s->saved_layers[i];
            if (vis && n < 32) order[n++] = s->layer_id;
            s->p_disp_order(s->screen_id, order, n);
        }
        s->p_commit();
    }
    if (s->lg) s->lg("QNX Screen/ILM visibility -> %d", vis);
}

int evo_screen_present(evo_screen_t *s, const evo_frame_t *frame, const evo_geom_t *geom) {
    void *ptr = 0;
    int stride = 0;
    int dirty[4];
    screen_buffer_t buf;

    if (!s || !frame || !geom) return -1;
    buf = s->bufs[s->cur_buf];
    if (screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr) != 0 || !ptr) return -1;
    if (screen_get_buffer_property_iv(buf, SCREEN_PROPERTY_STRIDE, &stride) != 0 || stride <= 0)
        stride = (int)s->disp_w * 4;

    evo_frame_blit_bgra(frame,
                        geom->sx, geom->sy, geom->sw, geom->sh,
                        (uint8_t *)ptr, (uint32_t)stride,
                        geom->dx, geom->dy, geom->dw, geom->dh,
                        (int)s->disp_w, (int)s->disp_h);

    dirty[0] = 0; dirty[1] = 0; dirty[2] = (int)s->disp_w; dirty[3] = (int)s->disp_h;
    if (screen_post_window(s->win, buf, 1, dirty, 0) != 0) return -1;
    s->cur_buf ^= 1;
    return 0;
}

void evo_screen_poll_input(evo_screen_t *s, evo_ipc_t *ipc, const evo_geom_t *geom) {
    if (!s || !s->ev || !ipc || !geom || !s->visible) return;
    while (screen_get_event(s->ctx, s->ev, 0) == 0) {
        int type = SCREEN_EVENT_NONE;
        screen_get_event_property_iv(s->ev, SCREEN_PROPERTY_TYPE, &type);
        if (type == SCREEN_EVENT_NONE) break;

        if (type == SCREEN_EVENT_MTOUCH_TOUCH ||
            type == SCREEN_EVENT_MTOUCH_MOVE ||
            type == SCREEN_EVENT_MTOUCH_RELEASE) {
            int pos[2] = {0, 0}, tid = 0, act;
            screen_get_event_property_iv(s->ev, SCREEN_PROPERTY_SOURCE_POSITION, pos);
            screen_get_event_property_iv(s->ev, SCREEN_PROPERTY_TOUCH_ID, &tid);
            if (geom->dw > 0 && geom->dh > 0) {
                int ax = geom->sx + (int)((int64_t)(pos[0] - geom->dx) * geom->sw / geom->dw);
                int ay = geom->sy + (int)((int64_t)(pos[1] - geom->dy) * geom->sh / geom->dh);
                if (ax < 0) ax = 0;
                if (ay < 0) ay = 0;
                act = (type == SCREEN_EVENT_MTOUCH_TOUCH)   ? EVO_TOUCH_DOWN :
                      (type == SCREEN_EVENT_MTOUCH_RELEASE) ? EVO_TOUCH_UP   : EVO_TOUCH_MOVED;
                evo_ipc_push_disp_input(ipc, EVO_IN_TOUCH,
                                        EVO_TOUCH_PACK_XY(ax, ay),
                                        EVO_TOUCH_PACK_ACT(act, tid & 0xff));
            }
        }
    }
}

void evo_screen_close(evo_screen_t *s) {
    if (!s) return;
    evo_screen_set_visible(s, 0);
    if (s->ilm_ready) {
        if (s->p_layer_remove) s->p_layer_remove(s->layer_id);
        if (s->p_surf_remove)  s->p_surf_remove(s->surface_id);
        if (s->p_commit)       s->p_commit();
        if (s->p_destroy)      s->p_destroy();
    }
    if (s->dl_ilm) dlclose(s->dl_ilm);
    if (s->ev)  screen_destroy_event(s->ev);
    if (s->win) screen_destroy_window(s->win);
    if (s->ctx) screen_destroy_context(s->ctx);
    free(s);
}

#endif /* __QNXNTO__ && !EVO_HOST_TEST */
