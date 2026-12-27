/* Lock-free audio shared-memory rings: nbtevo_aa -> nbtevo_aa_audio.
 *
 * Ported from bmw-cic-mmi/aa/src/libcicaa/aa_aring.h:
 *   ch 0 = AA media  (ch 4): 48 kHz stereo S16LE PCM (default on NBT EVO USB audio)
 *                            or raw AAC-LC frames [u16 LE len][AU] if codec0 == 2
 *   ch 1 = AA speech (ch 5): 16 kHz mono S16LE PCM (navigation & Google Assistant)
 *   ch 2 = AA system (ch 6): 16 kHz mono S16LE PCM (beeps / notifications)
 *
 * Producer never blocks: wpos is a monotonic byte counter and simply overwrites
 * old unread data. Consumer maintains its own monotonic rpos.
 */
#ifndef EVO_ARING_H
#define EVO_ARING_H

#include <stdint.h>

#ifdef EVO_HOST_TEST
#define EVO_ARING_NAME "/nbtevo_aa_audio_test"
#else
#define EVO_ARING_NAME "/nbtevo_aa_audio"
#endif

#define EVO_ARING_MAGIC 0x45564131u /* 'EVA1' */
#define EVO_ARING_CH    (256u * 1024u) /* bytes per channel ring (power of two) */

enum {
    EVO_ACODEC_PCM = 1u,
    EVO_ACODEC_AAC = 2u
};

typedef struct {
    uint32_t magic;
    uint32_t chsize;
    volatile uint32_t wpos[3];    /* monotonic bytes written */
    volatile uint32_t active[3];  /* 1 while AA AV_START active */
    volatile uint32_t gen[3];     /* bumped on each AV_START */
    volatile uint32_t reader_pid; /* nbtevo_aa_audio PID */
    volatile uint32_t codec0;     /* EVO_ACODEC_PCM (1) or EVO_ACODEC_AAC (2) */
    uint32_t pad[5];
} evo_aring_hdr_t;

#define EVO_ARING_BYTES (sizeof(evo_aring_hdr_t) + 3u * EVO_ARING_CH)

static inline uint8_t *evo_aring_data(evo_aring_hdr_t *h, int c) {
    return (uint8_t *)(h + 1) + (uint32_t)c * EVO_ARING_CH;
}

#endif /* EVO_ARING_H */
