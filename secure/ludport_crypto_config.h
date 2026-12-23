/*
 * Ludport secure connection (see LICENSE): TF-PSA-Crypto settings for Mbed TLS 4.1. Only what a TLS 1.3 client needs to
 * reach Ludport's game servers (Let's Encrypt certificates, ECDSA or RSA keys) and Cloudflare's edge, plus HMAC for
 * the player proof. Built with -DTF_PSA_CRYPTO_CONFIG_FILE='"ludport_crypto_config.h"'.
 */
#ifndef LUDPORT_CRYPTO_CONFIG_H
#define LUDPORT_CRYPTO_CONFIG_H

#define TF_PSA_CRYPTO_CONFIG_VERSION 0x01000000

/* Key exchange: X25519 first, then P-256 and P-384. */
#define PSA_WANT_ALG_ECDH 1
#define PSA_WANT_ECC_MONTGOMERY_255 1
#define PSA_WANT_ECC_SECP_R1_256 1
#define PSA_WANT_ECC_SECP_R1_384 1
#define PSA_WANT_KEY_TYPE_ECC_PUBLIC_KEY 1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_BASIC 1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_IMPORT 1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_EXPORT 1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_GENERATE 1

/* Signatures in certificate chains and the server's CertificateVerify: ECDSA and RSA (PKCS#1 v1.5 and PSS). */
#define PSA_WANT_ALG_ECDSA 1
#define PSA_WANT_ALG_RSA_PKCS1V15_SIGN 1
#define PSA_WANT_ALG_RSA_PSS 1
#define PSA_WANT_KEY_TYPE_RSA_PUBLIC_KEY 1
/* Mbed TLS 4.1's X.509 code only knows the RSA signature identifiers when this is set (library/x509_oid.c). */
#define PSA_WANT_KEY_TYPE_RSA_KEY_PAIR_BASIC 1

/* Hashes and key derivation for TLS 1.3, plus HMAC-SHA256 for the player proof. */
#define PSA_WANT_ALG_SHA_256 1
#define PSA_WANT_ALG_SHA_384 1
#define PSA_WANT_ALG_SHA_512 1
#define PSA_WANT_ALG_HMAC 1
#define PSA_WANT_KEY_TYPE_HMAC 1
#define PSA_WANT_ALG_HKDF_EXTRACT 1
#define PSA_WANT_ALG_HKDF_EXPAND 1
#define PSA_WANT_KEY_TYPE_DERIVE 1
#define PSA_WANT_KEY_TYPE_RAW_DATA 1

/* Record encryption. */
#define PSA_WANT_ALG_CHACHA20_POLY1305 1
#define PSA_WANT_KEY_TYPE_CHACHA20 1
#define PSA_WANT_ALG_GCM 1
#define PSA_WANT_KEY_TYPE_AES 1
/* The CTR_DRBG random generator runs AES in ECB mode internally. */
#define PSA_WANT_ALG_ECB_NO_PADDING 1

#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PLATFORM_C
/* ludport_secure.c counts heap use (ludport_secure_info.heap_peak) through mbedtls_platform_set_calloc_free. */
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
/* ludport_secure.c sets the clock: UTC from the PSP's RTC (time() there follows the local time setting). */
#define MBEDTLS_PLATFORM_TIME_ALT
#ifdef __PSP__
/* Milliseconds for session ticket ages; ludport_secure.c reads the PSP's system clock. */
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#endif

/* Randomness: jitterentropy only (ludport_entropy.c provides mbedtls_platform_get_entropy). The operating system's
 * source is never used, so the host test build runs the same path as the PSP. */
#define MBEDTLS_PSA_DRIVER_GET_ENTROPY
#define MBEDTLS_CTR_DRBG_C
/* A 32-byte entropy accumulator: with 32-byte polls (secure/ludport_entropy_gather.c) seeding needs two jitterentropy
 * collections instead of eight. 256 bits still match the generator's AES-256 strength. */
#define MBEDTLS_PSA_CRYPTO_RNG_HASH PSA_ALG_SHA_256

#define MBEDTLS_MD_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C

/* Size and speed trade-offs for a 333 MHz MIPS CPU with 24 MB for games. */
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_AES_FEWER_TABLES
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECP_WINDOW_SIZE 4
#define MBEDTLS_ECP_FIXED_POINT_OPTIM 0
#define MBEDTLS_MPI_MAX_SIZE 512 /* RSA-4096 roots */
#define MBEDTLS_MPI_WINDOW_SIZE 2

#endif
