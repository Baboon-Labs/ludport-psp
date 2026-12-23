/* Ludport (see LICENSE): raw jitterentropy noise recorder for the SP 800-90B assessment. See entropy_record.c. */
#ifndef LUDPORT_ENTROPY_RECORD_H
#define LUDPORT_ENTROPY_RECORD_H

#include <stdio.h>

typedef void (*ludport_record_progress)(unsigned long done, unsigned long total, void *user);

typedef struct {
    int init_result;              /* jent_entropy_init_ex: 0 passed its power-up tests, else its error number */
    unsigned int health_failure;  /* health test failures seen while recording (0: none) */
    unsigned long samples;
    unsigned long zero_deltas;    /* samples where the timer did not move */
    unsigned long long gcd;       /* timer step the deltas were divided by */
} ludport_record_result;

/* Writes `rounds` raw time deltas to out, one per line. Returns 0 on success. */
int ludport_entropy_record(FILE *out, unsigned long rounds, unsigned int osr, ludport_record_progress progress,
                           void *user, ludport_record_result *result);

/* SP 800-90B restart test data: `restarts` rows of `per_restart` deltas (normally 1000 x 1000), each row from a
 * freshly allocated collector, written in row order, one delta per line. Returns 0 on success. */
int ludport_entropy_record_restarts(FILE *out, unsigned long restarts, unsigned long per_restart, unsigned int osr,
                                    ludport_record_progress progress, void *user, ludport_record_result *result);

#endif
