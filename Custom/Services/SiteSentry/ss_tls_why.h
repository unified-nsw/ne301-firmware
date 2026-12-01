/**
 * @file ss_tls_why.h
 * @brief SiteSentry fork (us-v4.3.1-7): why a server's certificate was refused, in plain words.
 *
 * mbedTLS reports a refused certificate as a set of verify flags (mbedtls_ssl_get_verify_result).
 * The webhook, the clip upload (ms_network.c) and live video (ss_rtmps.c) log them with these
 * words, and live video puts the first two in live_stream_reason, for example
 * "the video server's certificate was refused (not from a trusted root)".
 * Plain C with the flag values written out (checked against mbedTLS's in test/chain_test.c), so it
 * needs no mbedTLS header.
 */
#ifndef SS_TLS_WHY_H
#define SS_TLS_WHY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* mbedTLS 3.6 MBEDTLS_X509_BADCERT_* values */
#define SS_TLS_EXPIRED        0x01u
#define SS_TLS_REVOKED        0x02u
#define SS_TLS_CN_MISMATCH    0x04u
#define SS_TLS_NOT_TRUSTED    0x08u
#define SS_TLS_MISSING        0x40u
#define SS_TLS_SKIP_VERIFY    0x80u
#define SS_TLS_OTHER          0x0100u
#define SS_TLS_FUTURE         0x0200u
#define SS_TLS_KEY_USAGE      0x0800u
#define SS_TLS_EXT_KEY_USAGE  0x1000u
#define SS_TLS_NS_CERT_TYPE   0x2000u
#define SS_TLS_BAD_MD         0x4000u
#define SS_TLS_BAD_PK         0x8000u
#define SS_TLS_BAD_KEY        0x10000u

/**
 * Writes the reasons for flags into out, most useful first, separated by ", ":
 * "not from a trusted root", "wrong host name", "expired or not yet valid",
 * "unsupported signature or key", "not for a server", "revoked", "no certificate sent",
 * "other problem" (any flag not listed). At most max_items reasons (0 for all). out is always
 * NUL terminated (cut short if n is too small). Returns the number of reasons written.
 */
unsigned ss_tls_why(uint32_t flags, unsigned max_items, char *out, size_t n);

/** Longest text ss_tls_why can write with max_items 0, without the NUL. */
#define SS_TLS_WHY_MAX 140

#ifdef __cplusplus
}
#endif

#endif /* SS_TLS_WHY_H */
