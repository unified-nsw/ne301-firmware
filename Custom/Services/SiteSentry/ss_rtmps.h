/**
 * @file ss_rtmps.h
 * @brief SiteSentry fork (us-v4.3.1-6): rtmps:// for the camera's RTMP push, with the firmware's
 *        own mbedTLS and the webhook's certificate checks.
 *
 * librtmp (Custom/Common/Lib/rtmpdump) only knows TLS through PolarSSL, GnuTLS or OpenSSL, and is
 * built with NO_CRYPTO, so stock firmware refuses rtmps:// ("no SSL/TLS support"). The fork adds a
 * small hook to librtmp (RTMP_SetTLSOps in rtmp.h) and these functions fill it: after librtmp has
 * opened the TCP connection, ss_rtmps_connect() runs the TLS handshake on that socket with
 * MBEDTLS_SSL_VERIFY_REQUIRED, the built-in root bundle (webhook_service_clip_tls) and the URL's
 * host name for SNI and the name check, exactly as the webhook and the clip upload do. A
 * certificate that does not chain to a built-in root, or is for another name, is refused.
 *
 * Plain C over BSD style sockets and mbedTLS 3.6, so it is also built and run on the build
 * computer against real TLS servers (test/rtmps_test.c, with -DSS_HOST_TEST).
 */
#ifndef SS_RTMPS_H
#define SS_RTMPS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*ss_rtmps_rng_t)(void *ctx, unsigned char *buf, size_t len);

/**
 * The trust settings for every rtmps:// connection: the root certificates (PEM, len 0 for a NUL
 * terminated string), whether the chain and host name must verify (1, the fork's setting), and
 * the random number source. The strings must stay valid (the built-in bundle is static).
 */
void ss_rtmps_setup(const char *ca_pem, size_t ca_len, int verify, ss_rtmps_rng_t rng, void *rng_ctx);

/**
 * TLS handshake on a connected TCP socket. host is the server's name (SNI and certificate
 * check). Returns a session, or NULL (the reason is logged; ss_rtmps_last_error says which).
 * The socket's receive and send time-outs bound each wait.
 */
void *ss_rtmps_connect(int fd, const char *host, int timeout_s);
/** librtmp's read: bytes read, 0 when the server closed, -1 with errno EAGAIN on a time-out. */
int ss_rtmps_read(void *session, char *buf, int len);
/** librtmp's write: bytes written (all of them unless the link failed), -1 on failure. */
int ss_rtmps_write(void *session, const char *buf, int len);
/** Ends the session (close notify, then frees everything). The socket is closed by librtmp. */
void ss_rtmps_close(void *session);

#define SS_RTMPS_OK          0
#define SS_RTMPS_ERR_CERT    1    /* the server's certificate was refused */
#define SS_RTMPS_ERR_TLS     2    /* any other handshake failure */
#define SS_RTMPS_ERR_SETUP   3    /* no memory, no roots */
/** What the last ss_rtmps_connect ended with (SS_RTMPS_OK after a good handshake). */
int ss_rtmps_last_error(void);
/** Forgets the last result (before a new connection, so a failure before TLS is not read as one). */
void ss_rtmps_clear_error(void);
/** The mbedTLS verify flags of the last refused certificate (0x04 wrong name, 0x08 unknown root). */
uint32_t ss_rtmps_last_verify_flags(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_RTMPS_H */
