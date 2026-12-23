/* Ludport (see LICENSE): self-test and CPU benchmark of the secure connection's crypto. See bench.c. */
#ifndef LUDPORT_SECURE_BENCH_H
#define LUDPORT_SECURE_BENCH_H

typedef struct {
    char name[8];       /* Let's Encrypt intermediate: E7, R12, YE1, YR1 */
    char root[16];      /* the built-in root it chains to */
    int ok;             /* its signature verified against the built-in roots (dates aside) */
    unsigned int flags; /* Mbed TLS verification flags (EXPIRED alone still counts as ok) */
    unsigned long us;   /* time to verify it */
} ludport_bench_chain;

typedef struct {
    ludport_bench_chain chain[4];
    unsigned long x25519_us;       /* make a key pair and agree on a secret: the client's share of the key exchange */
    unsigned long p256_sign_us;    /* ECDSA P-256 sign (for comparison; the client never signs) */
    unsigned long p256_verify_us;  /* ECDSA P-256 verify: the server's CertificateVerify on our servers */
    unsigned long chacha_1k_us;    /* encrypt 1 KB with ChaCha20-Poly1305 */
    unsigned long roots_parse_us;  /* parse the built-in roots */
    int ok;                        /* everything above succeeded */
} ludport_bench;

extern const char ludport_test_intermediates[];

/* Runs the self-test and timings. Starts the secure library first (randomness). Returns 0 when all passed. */
int ludport_secure_bench(ludport_bench *b);

#endif
