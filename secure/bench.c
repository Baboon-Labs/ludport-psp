/*
 * Ludport (see LICENSE): checks that the built-in roots verify real Let's Encrypt intermediates (RSA-4096 and P-384
 * signatures) and times the CPU-heavy steps of a TLS 1.3 handshake on this device. Used by test_secure (host) and
 * the PSP test program (psp/securetest). Times are this device's CPU only, without the network.
 */
#include "bench.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ludport_roots.h"
#include "ludport_secure.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#ifdef __PSP__
#include <pspthreadman.h>
static unsigned long now_us(void) { return (unsigned long)sceKernelGetSystemTimeWide(); }
#else
static unsigned long now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000000UL + (unsigned long)(ts.tv_nsec / 1000);
}
#endif

static const char *const NAMES[4][2] = {{"E7", "ISRG Root X2"}, {"R12", "ISRG Root X1"}, {"YE1", "Root YE"}, {"YR1", "Root YR"}};

int ludport_secure_bench(ludport_bench *b) {
    mbedtls_x509_crt roots, ints, *crt;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key = PSA_KEY_ID_NULL, peer = PSA_KEY_ID_NULL;
    uint8_t pub[100], secret[32], hash[32] = {1}, sig[80], msg[1024], out[1024 + 16], nonce[12] = {0};
    size_t pub_len, n, sig_len, out_len;
    unsigned long t;
    int i, ok = 1;
    unsigned int time_flags = MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE;

    memset(b, 0, sizeof(*b));
    if (ludport_secure_init() != LUDPORT_SECURE_OK) return -1;

    mbedtls_x509_crt_init(&roots);
    mbedtls_x509_crt_init(&ints);
    t = now_us();
    if (mbedtls_x509_crt_parse(&roots, (const unsigned char *)ludport_roots_game, strlen(ludport_roots_game) + 1) != 0) ok = 0;
    b->roots_parse_us = now_us() - t;
    if (mbedtls_x509_crt_parse(&ints, (const unsigned char *)ludport_test_intermediates,
                               strlen(ludport_test_intermediates) + 1) != 0)
        ok = 0;
    /* Each intermediate on its own, against the roots: verifying it checks its signature with the root's key. */
    for (i = 0, crt = &ints; i < 4 && crt && crt->raw.len; i++, crt = crt->next) {
        mbedtls_x509_crt one;
        uint32_t flags = 0;
        mbedtls_x509_crt_init(&one);
        snprintf(b->chain[i].name, sizeof(b->chain[i].name), "%s", NAMES[i][0]);
        snprintf(b->chain[i].root, sizeof(b->chain[i].root), "%s", NAMES[i][1]);
        if (mbedtls_x509_crt_parse_der(&one, crt->raw.p, crt->raw.len) == 0) {
            t = now_us();
            mbedtls_x509_crt_verify(&one, &roots, NULL, NULL, &flags, NULL, NULL);
            b->chain[i].us = now_us() - t;
            b->chain[i].flags = flags;
            b->chain[i].ok = (flags & ~time_flags) == 0;
        }
        if (!b->chain[i].ok) ok = 0;
        mbedtls_x509_crt_free(&one);
    }
    mbedtls_x509_crt_free(&ints);
    mbedtls_x509_crt_free(&roots);

    /* X25519: our key pair plus the shared secret with a peer's public key. */
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
    psa_set_key_bits(&attr, 255);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    if (psa_generate_key(&attr, &peer) != PSA_SUCCESS || psa_export_public_key(peer, pub, sizeof(pub), &pub_len) != PSA_SUCCESS) ok = 0;
    t = now_us();
    if (psa_generate_key(&attr, &key) != PSA_SUCCESS ||
        psa_raw_key_agreement(PSA_ALG_ECDH, key, pub, pub_len, secret, sizeof(secret), &n) != PSA_SUCCESS)
        ok = 0;
    b->x25519_us = now_us() - t;
    psa_destroy_key(key);
    psa_destroy_key(peer);
    psa_reset_key_attributes(&attr);

    /* ECDSA P-256. */
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH | PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    key = PSA_KEY_ID_NULL;
    if (psa_generate_key(&attr, &key) != PSA_SUCCESS) ok = 0;
    t = now_us();
    if (psa_sign_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), hash, sizeof(hash), sig, sizeof(sig), &sig_len) != PSA_SUCCESS) ok = 0;
    b->p256_sign_us = now_us() - t;
    t = now_us();
    if (psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), hash, sizeof(hash), sig, sig_len) != PSA_SUCCESS) ok = 0;
    b->p256_verify_us = now_us() - t;
    psa_destroy_key(key);
    psa_reset_key_attributes(&attr);

    /* ChaCha20-Poly1305 over 1 KB, a burst of game messages. */
    psa_set_key_type(&attr, PSA_KEY_TYPE_CHACHA20);
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_CHACHA20_POLY1305);
    key = PSA_KEY_ID_NULL;
    memset(msg, 'x', sizeof(msg));
    if (psa_generate_key(&attr, &key) != PSA_SUCCESS) ok = 0;
    t = now_us();
    if (psa_aead_encrypt(key, PSA_ALG_CHACHA20_POLY1305, nonce, sizeof(nonce), NULL, 0, msg, sizeof(msg), out, sizeof(out),
                         &out_len) != PSA_SUCCESS)
        ok = 0;
    b->chacha_1k_us = now_us() - t;
    psa_destroy_key(key);

    b->ok = ok;
    return ok ? 0 : -1;
}
