/*
 * Ludport (see LICENSE): host program that records jitterentropy's raw noise for SP 800-90B.
 *   ./build/entropy_samples out.txt [samples=1000000] [osr=3] [restarts]
 * With restarts (normally 1000), writes that many rows of samples/restarts deltas from fresh collectors instead.
 * Prints the start-up verdict, the timer step and how many deltas were zero.
 */
#include <stdio.h>
#include <stdlib.h>

#include "entropy_record.h"

int main(int argc, char **argv) {
    ludport_record_result r;
    unsigned long rounds = argc > 2 ? strtoul(argv[2], NULL, 10) : 1000000UL;
    unsigned int osr = argc > 3 ? (unsigned int)atoi(argv[3]) : 3;
    unsigned long restarts = argc > 4 ? strtoul(argv[4], NULL, 10) : 0;
    int failed;
    FILE *out;
    if (argc < 2) {
        fprintf(stderr, "usage: %s out.txt [samples] [osr]\n", argv[0]);
        return 2;
    }
    out = fopen(argv[1], "w");
    if (!out) {
        fprintf(stderr, "cannot write %s\n", argv[1]);
        return 1;
    }
    failed = restarts ? ludport_entropy_record_restarts(out, restarts, rounds / restarts, osr, NULL, NULL, &r)
                      : ludport_entropy_record(out, rounds, osr, NULL, NULL, &r);
    if (failed) {
        fprintf(stderr, "recording failed\n");
        return 1;
    }
    fclose(out);
    printf("init_result=%d health_failure=0x%x samples=%lu zero_deltas=%lu gcd=%llu osr=%u\n", r.init_result,
           r.health_failure, r.samples, r.zero_deltas, r.gcd, osr);
    return 0;
}
