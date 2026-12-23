/*
 * Ludport (see LICENSE): builds Mbed TLS's entropy module (TF-PSA-Crypto drivers/builtin/src/entropy.c, unchanged) with
 * MBEDTLS_ENTROPY_MAX_GATHER at 32 bytes instead of 128.
 *
 * Why: the entropy module asks the platform source for MAX_GATHER bytes of full entropy on every poll, and seeding
 * the random generator polls twice (seed and nonce). Every 32 bytes cost jitterentropy a fresh collection of
 * (256 + 65) x oversampling timing samples, so 128-byte polls made the PSP collect 1,024 bytes' worth of samples
 * where 48 bytes (32 + 16) are used. With 32-byte polls and a SHA-256 accumulator (MBEDTLS_PSA_CRYPTO_RNG_HASH in
 * ludport_crypto_config.h) each poll meets the module's 32-byte threshold at once: two collections in all, each still
 * full entropy, and the generator still gets 256 bits of seed plus a 128-bit nonce.
 *
 * The header defines MAX_GATHER without #ifndef, so it is included first (its include guard then skips it inside
 * entropy.c) and the value replaced before the module's source is compiled here. Makefile.secure builds this file in
 * place of entropy.c.
 */
#include "tf_psa_crypto_common.h"
#include "mbedtls/private/entropy.h"

#undef MBEDTLS_ENTROPY_MAX_GATHER
#define MBEDTLS_ENTROPY_MAX_GATHER 32

#include "entropy.c"
