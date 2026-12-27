/* Entropy source for mbedTLS on QNX 6.5.0 (NBT EVO) and Linux host.
 * Tries /dev/urandom and /dev/random first; falls back to ClockCycles() / CLOCK_MONOTONIC
 * scheduler jitter mixed with SHA-256 and chained via /dev/shmem/nbtevo_aa.seed
 * (ported from bmw-cic-mmi/aa/src/libcicaa/cic_entropy.h).
 */
#ifndef EVO_AA_ENTROPY_H
#define EVO_AA_ENTROPY_H

#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sched.h>
#include "evo_paths.h"
#include "mbedtls/sha256.h"

#if defined(__QNXNTO__) && !defined(EVO_HOST_TEST)
#include <sys/neutrino.h>
#define EVO_CYCLES() ((unsigned long long)ClockCycles())
#else
static unsigned long long evo_cycles_fallback(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000000000ULL + (unsigned long long)t.tv_nsec;
}
#define EVO_CYCLES() evo_cycles_fallback()
#endif

static int evo_jitter_entropy(const char *seedfile, unsigned char *out, size_t len, size_t *olen) {
    unsigned char pool[32], seed[32];
    mbedtls_sha256_context h;
    size_t done = 0;
    int i, fd;
    unsigned long long prev = EVO_CYCLES();

    memset(seed, 0, sizeof seed);
    if (seedfile && (fd = open(seedfile, O_RDONLY)) >= 0) {
        ssize_t r = read(fd, seed, sizeof seed);
        (void)r;
        close(fd);
    }
    while (done < len) {
        mbedtls_sha256_init(&h);
        mbedtls_sha256_starts(&h, 0);
        mbedtls_sha256_update(&h, seed, sizeof seed);
        for (i = 0; i < 256; ++i) {
            unsigned long long now, d;
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 1000L * (i & 7);
            if (i & 1) sched_yield();
            else nanosleep(&ts, 0);
            now = EVO_CYCLES();
            d = now - prev;
            prev = now;
            mbedtls_sha256_update(&h, (const unsigned char *)&d, sizeof d);
        }
        {
            long t = (long)time(0);
            int pid = (int)getpid();
            mbedtls_sha256_update(&h, (const unsigned char *)&t, sizeof t);
            mbedtls_sha256_update(&h, (const unsigned char *)&pid, sizeof pid);
        }
        mbedtls_sha256_finish(&h, pool);
        mbedtls_sha256_free(&h);
        {
            size_t n = (len - done < 32) ? (len - done) : 32;
            memcpy(out + done, pool, n);
            done += n;
        }
        memcpy(seed, pool, 32);
        seed[0] ^= 0x5a;
    }
    if (seedfile && (fd = open(seedfile, O_WRONLY | O_CREAT | O_TRUNC, 0600)) >= 0) {
        mbedtls_sha256(pool, 32, seed, 0);
        {
            ssize_t w = write(fd, seed, 32);
            (void)w;
        }
        close(fd);
    }
    *olen = len;
    return 0;
}

static int evo_aa_entropy(void *d, unsigned char *o, size_t n, size_t *olen) {
    int fd;
    ssize_t r;
    (void)d;
    *olen = 0;
    fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) fd = open("/dev/random", O_RDONLY);
    if (fd < 0) return evo_jitter_entropy(EVO_SEED_FILE, o, n, olen);
    r = read(fd, o, n);
    close(fd);
    if (r <= 0) return evo_jitter_entropy(EVO_SEED_FILE, o, n, olen);
    *olen = (size_t)r;
    return 0;
}

#endif /* EVO_AA_ENTROPY_H */
