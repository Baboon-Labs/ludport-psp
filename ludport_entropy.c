/*
 * Ludport C client (see LICENSE): the only randomness source of the secure connection. Mbed TLS calls
 * mbedtls_platform_get_entropy() to seed its CTR_DRBG generator; the answer comes from jitterentropy, which turns
 * timing noise of the CPU executing memory and hash loops into conditioned, full-entropy output (SP 800-90B design,
 * the same code that seeds the Linux kernel's generator). Its start-up and continuous health tests (repetition
 * count and adaptive proportion) are enforced: any failure is returned as "insufficient entropy", which fails the
 * connection. There is no fallback to time(), rand() or pspsdk's getentropy() (a Mersenne Twister seeded with the
 * current second).
 *
 * Host builds use the same code with the host's nanosecond clock, so the tests run what the PSP runs.
 */
#include <stdint.h>
#include <string.h>

#include "jitterentropy.h"
#include "ludport_entropy.h"
#ifdef __PSP__
#include <pspiofilemgr.h>
#endif
#include "mbedtls/platform.h"
#include "psa/crypto.h"

/* Oversampling rate: jitterentropy takes LUDPORT_JENT_OSR times more samples than the minimum for each output bit.
 * 3 is jitterentropy's default; the PSP's microsecond timer gets more (see SECURE.md). */
#ifndef LUDPORT_JENT_OSR
#ifdef __PSP__
#define LUDPORT_JENT_OSR 8
#else
#define LUDPORT_JENT_OSR 3
#endif
#endif

#ifndef LUDPORT_JENT_FLAGS
#define LUDPORT_JENT_FLAGS 0
#endif

static struct rand_data *collector = NULL;
static int init_result = 1; /* 1: not tried yet */
static unsigned int failures = 0;
static int source = -2; /* -2: not checked yet; see ludport_entropy_source() */

/* ---------- emulators ----------
 * An emulator's PSP clock counts emulated CPU cycles, so jitterentropy's timing noise is predictable there.
 * PPSSPP answers the "kemulator:" device: IS_EMULATOR (3) writes 1, and versions with GET_RANDOM (0x40) fill the
 * buffer from the host's secure random generator and return its length. Older ones return 0 for an unknown request
 * without writing anything, so only a result equal to the length counts. A real PSP has no "kemulator:" device. */
#define EMULATOR_IS_EMULATOR 3
#define EMULATOR_GET_RANDOM 0x40

#ifdef __PSP__
static int emulator_random(unsigned char *out, size_t len) {
    while (len > 0) {
        size_t n = len > 256 ? 256 : len;
        memset(out, 0, n);
        if (sceIoDevctl("kemulator:", EMULATOR_GET_RANDOM, NULL, 0, out, (int)n) != (int)n) return -1;
        out += n;
        len -= n;
    }
    return 0;
}

/* The same checks Mbed TLS runs on a hardware source: not all zeros or ones, and two reads differ. */
static int emulator_random_works(void) {
    unsigned char a[32], b[32];
    size_t i;
    unsigned char all_and = 0xff, all_or = 0;
    if (emulator_random(a, sizeof(a)) != 0 || emulator_random(b, sizeof(b)) != 0) return 0;
    for (i = 0; i < sizeof(a); i++) {
        all_and &= a[i] & b[i];
        all_or |= a[i] | b[i];
    }
    return all_and != 0xff && all_or != 0 && memcmp(a, b, sizeof(a)) != 0;
}
#endif

int ludport_entropy_source(void) {
    if (source != -2) return source;
    source = LUDPORT_ENTROPY_JITTER;
#ifdef __PSP__
    {
        unsigned int is_emulator = 0;
        if (sceIoDevctl("kemulator:", EMULATOR_IS_EMULATOR, NULL, 0, &is_emulator, sizeof(is_emulator)) == 0 &&
            is_emulator == 1) {
            if (emulator_random_works()) source = LUDPORT_ENTROPY_EMULATOR_HOST;
#ifndef LUDPORT_TEST_ONLY_INSECURE_EMULATOR
            else source = LUDPORT_ENTROPY_NONE;
#endif
        }
    }
#endif
    return source;
}

int ludport_entropy_init(void) {
    if (init_result == 0) return 0;
    if (ludport_entropy_source() == LUDPORT_ENTROPY_NONE) return init_result = -1;
    if (ludport_entropy_source() == LUDPORT_ENTROPY_EMULATOR_HOST) return init_result = 0;
    init_result = jent_entropy_init_ex(LUDPORT_JENT_OSR, JENT_FORCE_FIPS | LUDPORT_JENT_FLAGS);
    if (init_result != 0) return init_result;
    collector = jent_entropy_collector_alloc(LUDPORT_JENT_OSR, JENT_FORCE_FIPS | LUDPORT_JENT_FLAGS);
    if (!collector) init_result = -1;
    return init_result;
}

int ludport_entropy_init_status(void) { return init_result; }
unsigned int ludport_entropy_failures(void) { return failures; }

int mbedtls_platform_get_entropy(psa_driver_get_entropy_flags_t flags, size_t *estimate_bits, unsigned char *output,
                                 size_t output_size) {
    ssize_t got;
    if (flags != 0) return PSA_ERROR_NOT_SUPPORTED;
    *estimate_bits = 0;
    if (ludport_entropy_init() != 0) return PSA_ERROR_INSUFFICIENT_ENTROPY;
#ifdef __PSP__
    if (source == LUDPORT_ENTROPY_EMULATOR_HOST) {
        if (emulator_random(output, output_size) != 0) {
            failures++;
            memset(output, 0, output_size);
            return PSA_ERROR_INSUFFICIENT_ENTROPY;
        }
        *estimate_bits = 8 * output_size;
        return 0;
    }
#endif
    /* jent_read_entropy_safe reallocates the collector with a higher oversampling rate after an intermittent
     * health failure and returns an error on a permanent one. Either way nothing weak is handed out. */
    got = jent_read_entropy_safe(&collector, (char *)output, output_size);
    if (got < 0 || (size_t)got != output_size) {
        failures++;
        memset(output, 0, output_size);
        return PSA_ERROR_INSUFFICIENT_ENTROPY;
    }
    *estimate_bits = 8 * output_size;
    return 0;
}
