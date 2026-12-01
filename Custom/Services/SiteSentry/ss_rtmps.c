/**
 * @file ss_rtmps.c
 * @brief SiteSentry fork (us-v4.3.1-6): rtmps:// with the firmware's mbedTLS. See ss_rtmps.h.
 */
#include "ss_rtmps.h"
#include "ss_tls_why.h"
#include <string.h>
#include <errno.h>
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/net_sockets.h"   /* the MBEDTLS_ERR_NET_* codes only */

#ifdef SS_HOST_TEST
#include <stdio.h>
#include <sys/socket.h>
#define RTMPS_LOG(...) do { printf("    [rtmps] " __VA_ARGS__); printf("\n"); } while (0)
#else
#include "lwip/sockets.h"
#include "debug.h"
#define RTMPS_LOG(...) LOG_DRV_ERROR(__VA_ARGS__)
#endif

/* WANT_READ / WANT_WRITE in a row before a handshake or a write gives up. Each one follows a
 * full socket time-out (librtmp sets them to its link time-out), so this bounds the wait. */
#define RTMPS_MAX_WAITS 2

typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    int fd;
} rtmps_t;

static struct {
    const char *ca;
    size_t ca_len;
    int verify;
    ss_rtmps_rng_t rng;
    void *rng_ctx;
} g_cfg;

static volatile int g_last_error;
static volatile uint32_t g_last_flags;

void ss_rtmps_setup(const char *ca_pem, size_t ca_len, int verify, ss_rtmps_rng_t rng, void *rng_ctx)
{
    g_cfg.ca = ca_pem;
    g_cfg.ca_len = ca_len;
    g_cfg.verify = verify;
    g_cfg.rng = rng;
    g_cfg.rng_ctx = rng_ctx;
}

int ss_rtmps_last_error(void) { return g_last_error; }
uint32_t ss_rtmps_last_verify_flags(void) { return g_last_flags; }
void ss_rtmps_clear_error(void) { g_last_error = SS_RTMPS_OK; g_last_flags = 0; }

/* ---------- the socket under mbedTLS ---------- */

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    rtmps_t *t = (rtmps_t *)ctx;
    int n = (int)send(t->fd, (const char *)buf, len, 0);
    if (n >= 0) return n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    rtmps_t *t = (rtmps_t *)ctx;
    int n = (int)recv(t->fd, (char *)buf, len, 0);
    if (n > 0) return n;
    if (n == 0) return MBEDTLS_ERR_NET_CONN_RESET;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

static void session_free(rtmps_t *t)
{
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    mbedtls_x509_crt_free(&t->ca);
    mbedtls_platform_zeroize(t, sizeof(*t));
    mbedtls_free(t);
}

void *ss_rtmps_connect(int fd, const char *host, int timeout_s)
{
    (void)timeout_s;   /* the socket's own time-outs bound each wait (see RTMPS_MAX_WAITS) */
    g_last_flags = 0;
    if (fd < 0 || !host || !host[0] || !g_cfg.ca || !g_cfg.rng) {
        g_last_error = SS_RTMPS_ERR_SETUP;
        RTMPS_LOG("RTMPS: not set up");
        return NULL;
    }
    rtmps_t *t = (rtmps_t *)mbedtls_calloc(1, sizeof(*t));
    if (!t) {
        g_last_error = SS_RTMPS_ERR_SETUP;
        RTMPS_LOG("RTMPS: no memory for the TLS session");
        return NULL;
    }
    t->fd = fd;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    mbedtls_x509_crt_init(&t->ca);

    int ret = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                          MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret == 0) {
        /* the same checks as the webhook (patch 3): VERIFY_REQUIRED is the trusted chain AND the
         * certificate issued for this host name (set below) */
        mbedtls_ssl_conf_authmode(&t->conf, g_cfg.verify ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_OPTIONAL);
        mbedtls_ssl_conf_rng(&t->conf, g_cfg.rng, g_cfg.rng_ctx);
#ifdef SS_HOST_TEST
        /* the camera's mbedTLS configuration is TLS 1.2 only; the host's default also has 1.3 */
        mbedtls_ssl_conf_max_tls_version(&t->conf, MBEDTLS_SSL_VERSION_TLS1_2);
#endif
        size_t len = g_cfg.ca_len ? g_cfg.ca_len : strlen(g_cfg.ca) + 1;
        ret = mbedtls_x509_crt_parse(&t->ca, (const unsigned char *)g_cfg.ca, len);
        if (ret != 0) RTMPS_LOG("RTMPS: root certificates unreadable (-0x%x)", (unsigned int)-ret);
    }
    if (ret == 0) {
        mbedtls_ssl_conf_ca_chain(&t->conf, &t->ca, NULL);
        ret = mbedtls_ssl_setup(&t->ssl, &t->conf);
    }
    if (ret == 0) ret = mbedtls_ssl_set_hostname(&t->ssl, host);
    if (ret != 0) {
        g_last_error = SS_RTMPS_ERR_SETUP;
        session_free(t);
        return NULL;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, NULL);

    int waits = 0;
    while ((ret = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if ((ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) && ++waits <= RTMPS_MAX_WAITS) continue;
        if (ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            g_last_error = SS_RTMPS_ERR_CERT;
            g_last_flags = mbedtls_ssl_get_verify_result(&t->ssl);
            /* as the webhook's log line, in words (us-v4.3.1-7) and as flags */
            char why[SS_TLS_WHY_MAX + 1];
            ss_tls_why(g_last_flags, 0, why, sizeof(why));
            RTMPS_LOG("RTMPS: server certificate refused for %s: %s (verify flags 0x%x)", host,
                      why[0] ? why : "no reason given", (unsigned int)g_last_flags);
        } else {
            g_last_error = SS_RTMPS_ERR_TLS;
            RTMPS_LOG("RTMPS: TLS handshake with %s failed (-0x%x)", host, (unsigned int)-ret);
        }
        session_free(t);
        return NULL;
    }
    g_last_error = SS_RTMPS_OK;
    return t;
}

int ss_rtmps_read(void *session, char *buf, int len)
{
    rtmps_t *t = (rtmps_t *)session;
    if (!t || !buf || len <= 0) { errno = EINVAL; return -1; }
    int ret = mbedtls_ssl_read(&t->ssl, (unsigned char *)buf, (size_t)len);
    if (ret > 0) return ret;
    if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE ||
        ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
        errno = EAGAIN;   /* librtmp counts it as a time-out, as a plain recv() would */
        return -1;
    }
    errno = ECONNRESET;
    return -1;
}

int ss_rtmps_write(void *session, const char *buf, int len)
{
    rtmps_t *t = (rtmps_t *)session;
    if (!t || !buf || len < 0) { errno = EINVAL; return -1; }
    int done = 0, waits = 0;
    while (done < len) {
        int ret = mbedtls_ssl_write(&t->ssl, (const unsigned char *)buf + done, (size_t)(len - done));
        if (ret > 0) { done += ret; waits = 0; continue; }
        if ((ret == MBEDTLS_ERR_SSL_WANT_WRITE || ret == MBEDTLS_ERR_SSL_WANT_READ) && ++waits <= RTMPS_MAX_WAITS) continue;
        errno = (ret == MBEDTLS_ERR_SSL_WANT_WRITE) ? EAGAIN : ECONNRESET;
        return done > 0 ? done : -1;
    }
    return done;
}

void ss_rtmps_close(void *session)
{
    rtmps_t *t = (rtmps_t *)session;
    if (!t) return;
    (void)mbedtls_ssl_close_notify(&t->ssl);
    session_free(t);
}
