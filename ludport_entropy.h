/* Ludport C client (see LICENSE): internal; the secure connection's randomness source. See ludport_entropy.c. */
#ifndef LUDPORT_ENTROPY_H
#define LUDPORT_ENTROPY_H

#ifdef __cplusplus
extern "C" {
#endif

/* Starts jitterentropy (power-up health tests included). 0 on success, else jitterentropy's error number. */
/* Where the keys' randomness comes from on this device. */
enum {
    LUDPORT_ENTROPY_JITTER = 0,        /* jitterentropy (a real PSP, or a computer) */
    LUDPORT_ENTROPY_EMULATOR_HOST = 1, /* PPSSPP with GET_RANDOM: the host computer's secure random generator */
    LUDPORT_ENTROPY_NONE = -1          /* an emulator without GET_RANDOM: no usable source */
};
int ludport_entropy_source(void);

int ludport_entropy_init(void);
/* Last result of ludport_entropy_init: 0 ok, 1 not tried, other: jitterentropy error (ECOARSETIME = 2, ...). */
int ludport_entropy_init_status(void);
/* How many entropy requests failed a health test since start. */
unsigned int ludport_entropy_failures(void);

#ifdef __cplusplus
}
#endif

#endif
