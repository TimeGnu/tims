/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* The cryptography for tls_config.h, and what it gets from TIMS */
#define TF_PSA_CRYPTO_CONFIG_VERSION 0x01000000

#include <stddef.h>
#include <stdint.h>

/* Ciphers */
#define PSA_WANT_KEY_TYPE_AES			1
#define PSA_WANT_ALG_GCM			1
#define PSA_WANT_KEY_TYPE_CHACHA20		1
#define PSA_WANT_ALG_CHACHA20_POLY1305		1

/*
 * Digests. SHA-1 is only for reading a few old certificates in SYSTEM.TRUST
 * that have signed themselves with it. Nothing else that is signed with it
 * is accepted: see mbedtls_x509_crt_profile_default and tests/tls.py.
 */
#define PSA_WANT_ALG_SHA_1			1
#define PSA_WANT_ALG_SHA_256			1
#define PSA_WANT_ALG_SHA_384			1
#define PSA_WANT_ALG_SHA_512			1
#define PSA_WANT_ALG_HMAC			1
#define PSA_WANT_ALG_HKDF_EXTRACT		1
#define PSA_WANT_ALG_HKDF_EXPAND		1
#define PSA_WANT_ALG_TLS12_PRF			1
#define PSA_WANT_KEY_TYPE_HMAC			1
#define PSA_WANT_KEY_TYPE_DERIVE		1
#define PSA_WANT_KEY_TYPE_RAW_DATA		1

/* To agree on keys */
#define PSA_WANT_ALG_ECDH			1
#define PSA_WANT_ECC_MONTGOMERY_255		1
#define PSA_WANT_ECC_SECP_R1_256		1
#define PSA_WANT_ECC_SECP_R1_384		1
#define PSA_WANT_ECC_SECP_R1_521		1
#define PSA_WANT_KEY_TYPE_ECC_PUBLIC_KEY	1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_BASIC	1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_IMPORT	1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_EXPORT	1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_GENERATE	1

/* To check signatures */
#define PSA_WANT_ALG_ECDSA			1
#define PSA_WANT_ALG_RSA_PKCS1V15_SIGN		1
#define PSA_WANT_ALG_RSA_PSS			1
#define PSA_WANT_KEY_TYPE_RSA_PUBLIC_KEY	1
/* Without this, Mbed TLS 4.1 knows no RSA signature in a certificate. */
#define PSA_WANT_KEY_TYPE_RSA_KEY_PAIR_BASIC	1

#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_MD_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_HAVE_ASM
/* We do not have the compiler's library, which does 128-bit division. */
#define MBEDTLS_NO_UDBL_DIVISION

/* lib/channel.c has these. */
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_MEMORY_BUFFER_ALLOC_C
#define MBEDTLS_PLATFORM_NO_STD_FUNCTIONS
#define MBEDTLS_PLATFORM_SNPRINTF_ALT
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
#define MBEDTLS_PLATFORM_TIME_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_PLATFORM_GMTIME_R_ALT
