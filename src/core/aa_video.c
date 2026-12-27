/* Video Annex-B H.264 parser + lock-free shared-memory ring producer (/nbtevo_aa_video).
 *
 * Upgraded from bmw-cic-mmi/aa/src/libcicaa/aa_video.c + aa_video_native.c:
 *   - Supports up to 1920x1080 frames (max packet 1 MiB)
 *   - Validates every Annex-B NAL unit (SPS/PPS/VCL/IDR) before writing
 *   - Caches raw SPS, raw PPS, and ISO avcC in evo_vring_hdr_t
 *   - Writes clean Annex-B frames (00 00 00 01 prefixed) directly to /nbtevo_aa_video,
 *     automatically prepending SPS+PPS to every IDR frame so TI libdce.so.1 (IVA-HD),
 *     OpenH264, and FFmpeg can decode immediately after attaching
 *   - Producer never blocks: drops frames on ring full and waits for the next IDR
 */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include "aa_video.h"
#include "evo_vring.h"
#include "evo_ipc.h"

#define EV_MAX_PACKET (1024u * 1024u)

static struct {
    aa_log_fn log;
    evo_vring_hdr_t *ring;
    int opened;
    int failed;
    int need_idr;
    uint32_t logged_drop;
    uint8_t sps[EVO_VRING_SPSMAX];
    uint8_t pps[EVO_VRING_PPSMAX];
    size_t nsps;
    size_t npps;
} g_v;

static uint64_t evo_v_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000ULL + (uint64_t)t.tv_nsec / 1000ULL;
}

static size_t find_startcode(const unsigned char *p, size_t n, size_t i, size_t *prefix) {
    for (; i + 2 < n; ++i) {
        if (p[i] == 0 && p[i + 1] == 0) {
            if (p[i + 2] == 1) { *prefix = 3; return i; }
            if (i + 3 < n && p[i + 2] == 0 && p[i + 3] == 1) { *prefix = 4; return i; }
        }
    }
    *prefix = 0;
    return n;
}

static void publish_params(const uint8_t *sps, size_t sn, const uint8_t *pps, size_t pn) {
    evo_vring_hdr_t *r = g_v.ring;
    size_t avcc_len;
    if (!r || !sn || !pn) return;
    if (sn > EVO_VRING_SPSMAX || pn > EVO_VRING_PPSMAX) return;
    memcpy(r->sps, sps, sn);
    memcpy(r->pps, pps, pn);
    r->sps_len = (uint32_t)sn;
    r->pps_len = (uint32_t)pn;

    avcc_len = 11u + sn + pn;
    if (avcc_len <= EVO_VRING_CFGMAX) {
        r->avcc[0] = 1;
        memcpy(r->avcc + 1, sps + 1, 3);
        r->avcc[4] = 0xff;
        r->avcc[5] = 0xe1;
        r->avcc[6] = (uint8_t)(sn >> 8);
        r->avcc[7] = (uint8_t)sn;
        memcpy(r->avcc + 8, sps, sn);
        r->avcc[8 + sn] = 1;
        r->avcc[9 + sn] = (uint8_t)(pn >> 8);
        r->avcc[10 + sn] = (uint8_t)pn;
        memcpy(r->avcc + 11 + sn, pps, pn);
        r->cfg_len = (uint32_t)avcc_len;
    }
    evo_mem_barrier();
    r->cfg_gen++;
    if (g_v.log) {
        g_v.log("EVO video ring: SPS=%u PPS=%u avcC=%u gen=%u",
                (unsigned)sn, (unsigned)pn, (unsigned)r->cfg_len, (unsigned)r->cfg_gen);
    }
}

/* Write one Annex-B frame record into the circular SHM buffer.
 * Returns 0 on success, 1 if dropped (no reader or ring full). */
static int vring_put(const uint8_t *payload, size_t len, int idr, int has_params, uint64_t pts_us) {
    evo_vring_hdr_t *r = g_v.ring;
    evo_vring_rec_t rec;
    uint32_t need, w, rd;
    uint8_t *data;

    if (!r) return 1;
#ifndef EVO_HOST_TEST
    if (!r->reader_pid) return 1;
#endif
    need = (uint32_t)((sizeof rec + len + 3u) & ~3u);
    if (need > r->size / 2u) return 1;

    w = r->wpos;
    rd = r->rpos;
    data = (uint8_t *)(r + 1);

    if (w >= rd) {
        if (need + (rd == 0 ? 4u : 0u) <= r->size - w) {
            /* fits before end of buffer */
        } else if (need + 4u <= rd) {
            uint32_t wrap_marker = EVO_VREC_WRAP;
            memcpy(data + w, &wrap_marker, 4u);
            w = 0;
        } else {
            return 1;
        }
    } else if (need + 4u > rd - w) {
        return 1;
    }

    memset(&rec, 0, sizeof rec);
    rec.kind   = EVO_VREC_FRAME;
    rec.len    = (uint32_t)len;
    rec.idr    = idr ? 1u : 0u;
    rec.flags  = has_params ? 1u : 0u;
    rec.pts_us = pts_us ? pts_us : evo_v_now_us();

    memcpy(data + w, &rec, sizeof rec);
    memcpy(data + w + sizeof rec, payload, len);
    evo_mem_barrier();
    r->wpos = (w + need) % r->size;
    return 0;
}

int evo_video_open(aa_log_fn log, unsigned width, unsigned height,
                   unsigned margin_w, unsigned margin_h, int topleft, unsigned fps) {
    int fd;
    void *m;

    if (g_v.opened || !width || !height || width > 4096 || height > 2160) return -1;
    g_v.log = log;
    g_v.failed = 0;
    g_v.nsps = 0;
    g_v.npps = 0;
    g_v.need_idr = 1;
    g_v.logged_drop = 0;

    if (!g_v.ring) {
        fd = shm_open(EVO_VRING_NAME, O_RDWR | O_CREAT, 0666);
        if (fd < 0) {
            if (log) log("EVO video shm_open(%s) failed", EVO_VRING_NAME);
            return -1;
        }
        if (ftruncate(fd, (off_t)EVO_VRING_BYTES) != 0) {
            if (log) log("EVO video ftruncate failed");
            close(fd);
            return -1;
        }
        m = mmap(0, EVO_VRING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (m == MAP_FAILED) {
            if (log) log("EVO video mmap failed");
            return -1;
        }
        g_v.ring = (evo_vring_hdr_t *)m;
        if (g_v.ring->magic != EVO_VRING_MAGIC || g_v.ring->size != EVO_VRING_DATA) {
            memset(g_v.ring, 0, sizeof *g_v.ring);
            g_v.ring->size = EVO_VRING_DATA;
            g_v.ring->magic = EVO_VRING_MAGIC;
        }
    }

    g_v.ring->width    = width;
    g_v.ring->height   = height;
    g_v.ring->margin_w = margin_w;
    g_v.ring->margin_h = margin_h;
    g_v.ring->topleft  = topleft ? 1u : 0u;
    g_v.ring->fps      = fps ? fps : 30u;
    g_v.ring->cfg_len  = 0;
    g_v.ring->sps_len  = 0;
    g_v.ring->pps_len  = 0;
    g_v.ring->frames_in   = 0;
    g_v.ring->frames_drop = 0;
    g_v.ring->wpos = g_v.ring->rpos;
    g_v.opened = 1;

    if (log) {
        log("EVO video ring %s ready: %ux%u (margins %ux%u, %ufps, reader_pid=%u)",
            EVO_VRING_NAME, width, height, margin_w, margin_h, g_v.ring->fps,
            (unsigned)g_v.ring->reader_pid);
    }
    return 0;
}

int evo_video_push(int id, const unsigned char *in, size_t n) {
    uint8_t tsps[EVO_VRING_SPSMAX], tpps[EVO_VRING_PPSMAX];
    size_t sn, pn, off, prefix, pos, next, np, len, vcl_bytes = 0;
    uint64_t pts = 0;
    int changed = 0, saw_params = 0, vcl = 0, idr = 0;

    if (!g_v.opened || g_v.failed || !in || (id != 0 && id != 1) || n > EV_MAX_PACKET)
        return -1;
    off = (id == 0) ? 8u : 0u;
    if (n <= off) return -1;
    if (id == 0) {
        size_t j;
        for (j = 0; j < 8; ++j) pts = (pts << 8) | in[j];
    }
    in += off;
    n  -= off;

    sn = g_v.nsps;
    pn = g_v.npps;
    if (sn) memcpy(tsps, g_v.sps, sn);
    if (pn) memcpy(tpps, g_v.pps, pn);

    pos = find_startcode(in, n, 0, &prefix);
    if (pos == n) return -1;
    {
        size_t j;
        for (j = 0; j < pos; ++j) if (in[j] != 0) return -1;
    }

    /* Pass 1: validate every NAL and extract SPS/PPS */
    while (pos < n) {
        size_t begin = pos + prefix;
        unsigned type;
        next = find_startcode(in, n, begin, &np);
        len = next - begin;
        while (len && in[begin + len - 1] == 0) --len;
        if (!len || (in[begin] & 0x80u)) return -1;
        type = in[begin] & 31u;
        if (!type || type > 23u) return -1;
        if (type == 7u || type == 8u) {
            saw_params = 1;
            if (type == 7u) {
                if (len < 4u || len > EVO_VRING_SPSMAX) return -1;
                if (sn != len || memcmp(tsps, in + begin, len) != 0) changed = 1;
                memcpy(tsps, in + begin, len);
                sn = len;
            } else {
                if (len < 2u || len > EVO_VRING_PPSMAX) return -1;
                if (pn != len || memcmp(tpps, in + begin, len) != 0) changed = 1;
                memcpy(tpps, in + begin, len);
                pn = len;
            }
        } else {
            if (len > EV_MAX_PACKET - 4u || vcl_bytes > EV_MAX_PACKET - 4u - len) return -1;
            vcl_bytes += 4u + len;
            if (type >= 1u && type <= 5u) vcl = 1;
            if (type == 5u) idr = 1;
        }
        pos = next;
        prefix = np;
    }

    if (!vcl && (vcl_bytes || !saw_params)) return -1;
    if (id == 1 && vcl) return -1;
    if (vcl && (!sn || !pn)) return -1;

    /* Commit updated SPS/PPS */
    if (changed && sn && pn) {
        memcpy(g_v.sps, tsps, sn);
        memcpy(g_v.pps, tpps, pn);
        g_v.nsps = sn;
        g_v.npps = pn;
        publish_params(tsps, sn, tpps, pn);
        g_v.need_idr = 1;
    }

    if (!vcl) return 0;

    g_v.ring->frames_in++;
    if (g_v.need_idr && !idr) {
        g_v.ring->frames_drop++;
        return 0; /* valid packet (still ACK to phone), wait for IDR */
    }

    /* Pass 2: assemble clean Annex-B buffer; prepend SPS+PPS on every IDR */
    {
        int prepend = idr && sn && pn;
        size_t out_len = vcl_bytes + (prepend ? (4u + sn + 4u + pn) : 0u);
        uint8_t *buf = (uint8_t *)malloc(out_len);
        size_t used = 0;
        if (!buf) return -1;

        if (prepend) {
            buf[used++] = 0; buf[used++] = 0; buf[used++] = 0; buf[used++] = 1;
            memcpy(buf + used, g_v.sps, sn); used += sn;
            buf[used++] = 0; buf[used++] = 0; buf[used++] = 0; buf[used++] = 1;
            memcpy(buf + used, g_v.pps, pn); used += pn;
        }
        pos = find_startcode(in, n, 0, &prefix);
        while (pos < n) {
            size_t begin = pos + prefix;
            unsigned type = in[begin] & 31u;
            next = find_startcode(in, n, begin, &np);
            len = next - begin;
            while (len && in[begin + len - 1] == 0) --len;
            if (type != 7u && type != 8u) {
                buf[used++] = 0; buf[used++] = 0; buf[used++] = 0; buf[used++] = 1;
                memcpy(buf + used, in + begin, len);
                used += len;
            }
            pos = next;
            prefix = np;
        }

        if (vring_put(buf, used, idr, prepend, pts) != 0) {
            g_v.ring->frames_drop++;
            g_v.need_idr = 1;
            if (g_v.log && g_v.ring->reader_pid &&
                g_v.ring->frames_drop - g_v.logged_drop >= 30u) {
                g_v.logged_drop = g_v.ring->frames_drop;
                g_v.log("EVO video ring: drops=%u (reader slow)", (unsigned)g_v.ring->frames_drop);
            }
        } else {
            g_v.need_idr = 0;
        }
        free(buf);
    }
    return 0;
}

void evo_video_close(void) {
    g_v.opened = 0;
    g_v.nsps = 0;
    g_v.npps = 0;
    if (g_v.ring) {
        g_v.ring->cfg_len = 0;
        g_v.ring->sps_len = 0;
        g_v.ring->pps_len = 0;
        evo_mem_barrier();
        g_v.ring->cfg_gen++;
    }
}

int evo_video_failed(void) {
    return g_v.opened && g_v.failed;
}

int evo_video_want_idr(void) {
    if (!g_v.ring || !g_v.ring->want_idr) return 0;
    g_v.ring->want_idr = 0;
    g_v.need_idr = 1;
    return 1;
}

void evo_video_stats(uint32_t *frames_in, uint32_t *frames_drop) {
    if (frames_in)   *frames_in   = g_v.ring ? g_v.ring->frames_in   : 0;
    if (frames_drop) *frames_drop = g_v.ring ? g_v.ring->frames_drop : 0;
}
