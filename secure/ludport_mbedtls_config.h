/*
 * Ludport secure connection (see LICENSE): Mbed TLS 4.1 settings, TLS part. A TLS 1.3 client only, nothing else.
 * Crypto settings are in ludport_crypto_config.h. Built with -DMBEDTLS_CONFIG_FILE='"ludport_mbedtls_config.h"'.
 */
#ifndef LUDPORT_MBEDTLS_CONFIG_H
#define LUDPORT_MBEDTLS_CONFIG_H

#define MBEDTLS_CONFIG_VERSION 0x04000000

/* TLS 1.3 client with an ephemeral (EC)DHE key exchange; no TLS 1.2, no server, no PSK-only modes. */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
/* Resuming a session on reconnect skips the certificate checks and most of the handshake cost. */
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE

/* Certificates: parse and verify X.509 chains. */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT
#define MBEDTLS_X509_MAX_INTERMEDIATE_CA 4

/* Error texts for the test programs and logs. */
#define MBEDTLS_ERROR_C

/* Records: the server may send full 16 KB records, so incoming must hold one. Outgoing records are split. */
#define MBEDTLS_SSL_IN_CONTENT_LEN 16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 4096

/* Cipher suites. ChaCha20 first: the PSP's CPU has no AES instructions, and software GCM is slow. AES-256-GCM is
 * left out on purpose: OpenSSL servers (Node.js on our game servers) pick their own order, which starts with
 * AES-256-GCM, so offering only these two makes them choose ChaCha20. Every TLS 1.3 server must support AES-128-GCM. */
#define MBEDTLS_SSL_CIPHERSUITES                     \
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,         \
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256

#endif
