/* Video NAL validator + SHM ring writer for NBT EVO Android Auto.
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_video.{h,c} and aa_video_native.c.
 */
#ifndef EVO_AA_VIDEO_H
#define EVO_AA_VIDEO_H

#include <stddef.h>
#include <stdint.h>
#include "aa_core.h"

int  evo_video_open(aa_log_fn log, unsigned width, unsigned height,
                    unsigned margin_w, unsigned margin_h, int topleft, unsigned fps);
int  evo_video_push(int id, const unsigned char *data, size_t size);
void evo_video_close(void);
int  evo_video_failed(void);
int  evo_video_want_idr(void);
void evo_video_stats(uint32_t *frames_in, uint32_t *frames_drop);

#endif /* EVO_AA_VIDEO_H */
