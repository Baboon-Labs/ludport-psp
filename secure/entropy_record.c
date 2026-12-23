/*
 * Ludport (see LICENSE): records jitterentropy's raw noise (time deltas before any conditioning) for the NIST SP 800-90B
 * entropy assessment, the same way jitterentropy's own recording tool does
 * (third_party/jitterentropy/tests/raw-entropy/recording_userspace/jitterentropy-hashtime.c, default mode).
 * One delta per line, in timer ticks. Analyse the file with jitterentropy's validation-runtime/processdata.sh and
 * NIST's ea_non_iid (SECURE.md, "Randomness evidence").
 *
 * This file includes jitterentropy's sources directly to reach its internal measurement function, so it must be
 * compiled on its own, without optimisation (-O0), and never into the library. Its SHA-3 is the library's own
 * object (jitterentropy-sha3.o, -O2), so the recorded noise is the noise the library measures.
 */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jitterentropy-base.c"
#include "jitterentropy-gcd.c"
#include "jitterentropy-health.c"
#include "jitterentropy-noise.c"
/* jitterentropy-sha3.c comes from the library (built with -O2 there, as here). */
#include "jitterentropy-status.c"
#include "jitterentropy-timer.c"

#include "entropy_record.h"

static struct rand_data *new_collector(unsigned int osr, ludport_record_result *result) {
    struct rand_data *ec = jent_entropy_collector_alloc_internal(osr, JENT_FORCE_FIPS);
    uint64_t gcd = 1;
    if (!ec) return NULL;
#ifdef __PSP__
    gcd = 1000; /* the PSP timer counts microseconds; jent_get_nstime scales them to nanoseconds */
#else
    if (jent_gcd_get(&gcd) != 0 || gcd == 0) gcd = 1;
#endif
    ec->jent_common_timer_gcd = gcd;
    ec->fips_enabled = 1;
    result->gcd = gcd;
    jent_measure_jitter(ec, 0, NULL); /* prime the previous time stamp */
    return ec;
}

/* Records `count` deltas from ec. Returns 0, or -1 if the file could not be written. */
static int record_from(struct rand_data *ec, FILE *out, unsigned long count, unsigned long done, unsigned long total,
                       ludport_record_progress progress, void *user, ludport_record_result *result) {
    unsigned long i;
    uint64_t delta = 0;
    for (i = 0; i < count; i++) {
        jent_measure_jitter(ec, 0, &delta);
        if (fprintf(out, "%" PRIu64 "\n", delta) < 0) return -1;
        if (delta == 0) result->zero_deltas++;
        if (progress && ((done + i) % 10000) == 0) progress(done + i, total, user);
    }
    result->health_failure |= jent_health_failure(ec);
    result->samples += count;
    return 0;
}

int ludport_entropy_record(FILE *out, unsigned long rounds, unsigned int osr, ludport_record_progress progress,
                           void *user, ludport_record_result *result) {
    struct rand_data *ec;
    int ret;
    memset(result, 0, sizeof(*result));
    /* The normal start-up (power-up health tests, timer checks) first: its verdict is part of the evidence. */
    result->init_result = jent_entropy_init_ex(osr, JENT_FORCE_FIPS);
    /* Then raw recording, whatever the verdict: a failing timer is exactly what the assessment must show. */
    jent_entropy_init_common_pre();
    ec = new_collector(osr, result);
    if (!ec) return -1;
    ret = record_from(ec, out, rounds, 0, rounds, progress, user, result);
    jent_entropy_collector_free(ec);
    return ret;
}

int ludport_entropy_record_restarts(FILE *out, unsigned long restarts, unsigned long per_restart, unsigned int osr,
                                    ludport_record_progress progress, void *user, ludport_record_result *result) {
    unsigned long r;
    memset(result, 0, sizeof(*result));
    result->init_result = jent_entropy_init_ex(osr, JENT_FORCE_FIPS);
    jent_entropy_init_common_pre();
    for (r = 0; r < restarts; r++) {
        /* A fresh collector (new memory block, new state) for every restart, like a new launch of the game. */
        struct rand_data *ec = new_collector(osr, result);
        int ret;
        if (!ec) return -1;
        ret = record_from(ec, out, per_restart, r * per_restart, restarts * per_restart, progress, user, result);
        jent_entropy_collector_free(ec);
        if (ret != 0) return -1;
    }
    return 0;
}
