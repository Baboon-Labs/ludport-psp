/*
 * Ludport (see LICENSE): jitterentropy's platform header for the PSP. Used instead of the library's own
 * jitterentropy-base-user.h when building for the PSP (Makefile.secure puts this folder first on the include path).
 *
 * The timer is the PSP's system clock, sceKernelGetSystemTimeWide(), which counts microseconds; jitterentropy
 * wants nanoseconds, so the value is scaled. Whether its jitter carries enough entropy is exactly what the hardware
 * test measures (SECURE.md, "Randomness on a PSP"): jitterentropy's own start-up and runtime health tests reject a
 * timer that is too coarse, and the library then refuses secure connections.
 *
 * jitterentropy's internal timer (a counting thread) is deliberately not used: PSP threads are not pre-emptive
 * between equal priorities and there is only one CPU for games, so a counting thread gives no real jitter.
 */
#ifndef _JITTERENTROPY_BASE_USER_H
#define _JITTERENTROPY_BASE_USER_H

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <pspthreadman.h>

static inline void jent_get_nstime(uint64_t *out) { *out = (uint64_t)sceKernelGetSystemTimeWide() * 1000u; }

static inline void jent_memset_secure(void *s, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)s;
    while (n--) *p++ = 0;
}

static inline void *jent_zalloc(size_t len) {
    void *tmp = malloc(len);
    if (tmp) jent_memset_secure(tmp, len);
    return tmp;
}

static inline void jent_zfree(void *ptr, size_t len) {
    if (!ptr) return;
    jent_memset_secure(ptr, len);
    free(ptr);
}

/* The caller passes JENT_FORCE_FIPS, so the health tests are enforced whatever this returns. */
static inline int jent_fips_enabled(void) { return 1; }

static inline long jent_ncpu(void) { return 1; }

/* The Allegrex has a 16 KB data cache; 0 lets jitterentropy use its default memory size. */
static inline uint32_t jent_cache_size_roundup(int all_caches) {
    (void)all_caches;
    return 0;
}

static inline void jent_yield(void) { sceKernelDelayThread(0); }

static inline uint64_t rol64(uint64_t x, int n) { return ((x << (n & (64 - 1))) | (x >> ((64 - n) & (64 - 1)))); }

#endif
