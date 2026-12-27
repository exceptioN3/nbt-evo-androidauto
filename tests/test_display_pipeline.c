/* Host verification test for the NBT EVO video SHM ring -> decoder -> YUV/BGRA blitter -> Screen pipeline. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "evo_paths.h"
#include "evo_vring.h"
#include "aa_video.h"
#include "evo_decoder.h"
#include "evo_screen.h"

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); return 1; } } while (0)

static void lg(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "  [disp-test] ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}

int main(void) {
    evo_decoder_t dec;
    evo_screen_cfg_t scfg;
    evo_screen_t *scr;
    evo_frame_t frame;
    evo_geom_t geom = { 0, 0, 1280, 480, 0, 0, 1280, 480 };
    uint32_t w = 0, h = 0;

    /* 1. Produce an Annex-B H.264 IDR frame into /nbtevo_aa_video_test */
    CHECK(evo_video_open(lg, 1280, 720, 0, 240, 1, 30) == 0, "evo_video_open");
    {
        unsigned char pkt[34];
        memset(pkt, 0, sizeof pkt);
        pkt[7] = 1; /* 8-byte TS */
        /* SPS */
        pkt[8]=0; pkt[9]=0; pkt[10]=0; pkt[11]=1; pkt[12]=0x67; pkt[13]=0x42; pkt[14]=0xC0; pkt[15]=0x1F; pkt[16]=0x8C;
        /* PPS */
        pkt[17]=0; pkt[18]=0; pkt[19]=0; pkt[20]=1; pkt[21]=0x68; pkt[22]=0xCE; pkt[23]=0x38; pkt[24]=0x80;
        /* IDR */
        pkt[25]=0; pkt[26]=0; pkt[27]=0; pkt[28]=1; pkt[29]=0x65; pkt[30]=0x88; pkt[31]=0x84; pkt[32]=0x21; pkt[33]=0xA0;
        CHECK(evo_video_push(0, pkt, sizeof pkt) == 0, "evo_video_push IDR");
    }

    /* 2. Consume from SHM ring, verify SPS+PPS cached & prepended on IDR */
    {
        int fd = shm_open(EVO_VRING_NAME, O_RDWR, 0666);
        CHECK(fd >= 0, "shm_open video ring");
        evo_vring_hdr_t *vr = (evo_vring_hdr_t *)mmap(0, EVO_VRING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        CHECK(vr != MAP_FAILED && vr->magic == EVO_VRING_MAGIC, "valid video ring magic");
        CHECK(vr->sps_len == 5 && vr->pps_len == 4, "SPS/PPS cached in header");
        CHECK(vr->wpos > vr->rpos, "IDR record present in ring");

        evo_vring_rec_t rec;
        uint8_t *data = (uint8_t *)(vr + 1);
        memcpy(&rec, data + vr->rpos, sizeof rec);
        CHECK(rec.kind == EVO_VREC_FRAME && rec.idr == 1 && rec.flags == 1, "IDR record metadata");

        /* 3. Decode via dec_null and present on host screen + dump PPM */
        setenv("EVO_DUMP_PPM", "/tmp/nbtevo_test_frame.ppm", 1);
        evo_dec_init_null(&dec);
        CHECK(dec.open(&dec, vr->width, vr->height, lg) == 0, "dec_null open");
        CHECK(dec.decode(&dec, data + vr->rpos + sizeof rec, rec.len, rec.pts_us, &frame) == 1, "dec_null decode");
        CHECK(frame.fmt == EVO_PIX_BGRA8888 && frame.width == 1280 && frame.height == 720, "decoded BGRA dimensions");

        memset(&scfg, 0, sizeof scfg);
        scfg.disp_w = 1280; scfg.disp_h = 480; scfg.lg = lg;
        scr = evo_screen_open(&scfg);
        CHECK(scr != 0, "evo_screen_open");
        evo_screen_get_size(scr, &w, &h);
        CHECK(w == 1280 && h == 480, "CID display size 1280x480");
        evo_screen_set_visible(scr, 1);
        CHECK(evo_screen_present(scr, &frame, &geom) == 0, "evo_screen_present BGRA");

        /* 4. Also verify NV12 and I420 -> BGRA8888 conversion paths */
        {
            uint8_t y_plane[16 * 16];
            uint8_t uv_plane[16 * 8];
            uint8_t u_plane[8 * 8], v_plane[8 * 8];
            uint8_t out_bgra[16 * 16 * 4];
            evo_frame_t nf, pf;
            memset(y_plane, 235, sizeof y_plane);  /* white luma */
            memset(uv_plane, 128, sizeof uv_plane); /* neutral chroma */
            memset(u_plane, 128, sizeof u_plane);
            memset(v_plane, 128, sizeof v_plane);

            memset(&nf, 0, sizeof nf);
            nf.fmt = EVO_PIX_NV12; nf.width = 16; nf.height = 16;
            nf.plane[0] = y_plane; nf.plane[1] = uv_plane;
            nf.stride[0] = 16; nf.stride[1] = 16;
            evo_frame_blit_bgra(&nf, 0, 0, 16, 16, out_bgra, 16 * 4, 0, 0, 16, 16, 16, 16);
            CHECK(out_bgra[0] > 240 && out_bgra[1] > 240 && out_bgra[2] > 240 && out_bgra[3] == 255,
                  "NV12 white -> BGRA8888 conversion");

            memset(&pf, 0, sizeof pf);
            pf.fmt = EVO_PIX_I420; pf.width = 16; pf.height = 16;
            pf.plane[0] = y_plane; pf.plane[1] = u_plane; pf.plane[2] = v_plane;
            pf.stride[0] = 16; pf.stride[1] = 8; pf.stride[2] = 8;
            memset(out_bgra, 0, sizeof out_bgra);
            evo_frame_blit_bgra(&pf, 0, 0, 16, 16, out_bgra, 16 * 4, 0, 0, 16, 16, 16, 16);
            CHECK(out_bgra[0] > 240 && out_bgra[1] > 240 && out_bgra[2] > 240 && out_bgra[3] == 255,
                  "I420 white -> BGRA8888 conversion");
        }

        /* Verify PPM file was written */
        {
            struct stat st;
            CHECK(stat("/tmp/nbtevo_test_frame.ppm", &st) == 0 && st.st_size > 1280 * 480 * 3,
                  "PPM dump file size");
        }

        evo_screen_close(scr);
        dec.close(&dec);
        munmap(vr, EVO_VRING_BYTES);
    }

    evo_video_close();
    printf("PASS: test_display_pipeline\n");
    return 0;
}
