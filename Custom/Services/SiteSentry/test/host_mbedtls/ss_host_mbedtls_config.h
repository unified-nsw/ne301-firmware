/*
 * SiteSentry fork, host tests only (us-v4.3.1-7): the camera's own mbedTLS configuration.
 *
 * The camera builds mbedTLS with MBEDTLS_CONFIG_FILE="config-ccm-psk-tls1_2.h" plus the
 * -DMBEDTLS_* flags in Appli/Makefile (the test Makefile copies those flags from there), and
 * that file includes Morse's mm_mbedtls_config.h. This file includes the very same file, so the
 * host tests have the camera's modules, curves, hashes, TLS versions and key exchanges, and
 * mbedTLS's check_config.h checks the combination as it does for the camera.
 *
 * The only things changed are the parts that drive STM32N6 hardware, which a computer does not
 * have. Each is replaced by mbedTLS's own software for the same algorithm, so results are the
 * same, only slower:
 *  - AES, GCM, SHA-1, SHA-256 and RSA (the CRYP, HASH and PKA units): mbedTLS's software;
 *  - the PKA's P-256 point arithmetic (MBEDTLS_ECP_INTERNAL_ALT and friends): software;
 *  - THREADING_ALT (ThreadX mutexes): pthreads;
 *  - MBEDTLS_NO_PLATFORM_ENTROPY (the camera feeds its hardware RNG): the computer's /dev/urandom.
 * Kept exactly as on the camera: MBEDTLS_ECDSA_SIGN_ALT, MBEDTLS_ECDSA_VERIFY_ALT,
 * MBEDTLS_ECDH_GEN_PUBLIC_ALT and MBEDTLS_ECDH_COMPUTE_SHARED_ALT. The camera's own
 * port/ecdsa_alt.c and port/ecdh_alt.c are compiled unchanged, so which curves go to the PKA
 * and which are refused or done in software is decided by the camera's code. Their P-256 PKA
 * calls are answered by host_pka_p256.c, a software stand-in that, like pka_p256_alt.c, takes
 * P-256 only. This is the layer the 9006 bench failure was in.
 * Added for the computer only: MBEDTLS_NET_C (sockets for the test client; no crypto).
 */
#ifndef SS_HOST_MBEDTLS_CONFIG_H
#define SS_HOST_MBEDTLS_CONFIG_H

#include "config-ccm-psk-tls1_2.h"

/* STM32 CRYP, HASH and PKA units: mbedTLS's software instead */
#undef MBEDTLS_AES_ALT
#undef MBEDTLS_HAL_AES_ALT
#undef MBEDTLS_GCM_ALT
#undef MBEDTLS_HAL_GCM_ALT
#undef MBEDTLS_SHA1_ALT
#undef MBEDTLS_HAL_SHA1_ALT
#undef MBEDTLS_SHA256_ALT
#undef MBEDTLS_HAL_SHA256_ALT
#undef MBEDTLS_RSA_ALT
#undef MBEDTLS_HAL_RSA_ALT
#undef MBEDTLS_ECP_INTERNAL_ALT
#undef MBEDTLS_ECP_NORMALIZE_JAC_ALT
#undef MBEDTLS_ECP_DOUBLE_JAC_ALT
#undef MBEDTLS_ECP_ADD_MIXED_ALT

/* ThreadX mutexes: pthreads */
#undef MBEDTLS_THREADING_ALT
#define MBEDTLS_THREADING_PTHREAD

/* the camera's hardware RNG: the computer's */
#undef MBEDTLS_NO_PLATFORM_ENTROPY

/* sockets for the test client */
#define MBEDTLS_NET_C

/* the camera's ECDSA and ECDH dispatch must stay as on the camera */
#if !defined(MBEDTLS_ECDSA_VERIFY_ALT) || !defined(MBEDTLS_ECDH_COMPUTE_SHARED_ALT)
#error "the camera's configuration no longer offloads ECDSA and ECDH: review host_mbedtls/"
#endif

#endif
