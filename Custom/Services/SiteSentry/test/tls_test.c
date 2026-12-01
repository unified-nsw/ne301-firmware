/*
 * SiteSentry fork: host-side test for patch 3 (TLS host name check). Not part of the firmware.
 *
 * It checks two things with the firmware's own copy of mbedTLS (3.6.4):
 *  1. The webhook's built-in CA bundle (WEBHOOK_CA_BUNDLE, copied out of webhook_service.c by
 *     the Makefile) parses with no errors. ms_network_init() gives up on TLS entirely when
 *     mbedtls_x509_crt_parse() returns anything but 0, so one bad certificate would stop every
 *     HTTPS upload.
 *  2. A client set up exactly as ms_network_init() and ms_network_connect() set it up (authmode
 *     from is_verify_hostname, the CA chain, then mbedtls_ssl_set_hostname(host) before the
 *     handshake) refuses a certificate issued for another host or by an unknown CA when
 *     is_verify_hostname = 1 (the fork), and accepts both when it is 0 (stock firmware).
 *     The server is `openssl s_server` on 127.0.0.1 with test certificates made by the Makefile.
 *
 * From us-v4.3.1-7 the host build uses the camera's own mbedTLS configuration (see
 * host_mbedtls/ss_host_mbedtls_config.h): the same modules, hashes, curves and ECDSA/ECDH
 * dispatch, with only the STM32 hardware parts done in software. Until 9006 it used mbedTLS's
 * default configuration, which is why a P-384 gap on the camera did not show here.
 * Certificate chains like the real public ones are tested in chain_test.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/sha256.h"
#include "gen_ca.h"   /* WEBHOOK_CA_BUNDLE, extracted from webhook_service.c */

static int failures = 0;
#define CHECK(cond, msg) do { if (cond) printf("  ok    %s\n", msg); else { printf("  FAIL  %s\n", msg); failures++; } } while (0)

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = calloc(1, (size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

/* Same steps as ms_network_init + ms_network_connect, against 127.0.0.1:port. */
static int handshake(const char *ca_pem, int verify, const char *host, const char *port, uint32_t *flags)
{
    mbedtls_ssl_context ssl; mbedtls_ssl_config conf; mbedtls_x509_crt ca;
    mbedtls_ctr_drbg_context drbg; mbedtls_entropy_context ent; mbedtls_net_context net;
    mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf); mbedtls_x509_crt_init(&ca);
    mbedtls_ctr_drbg_init(&drbg); mbedtls_entropy_init(&ent); mbedtls_net_init(&net);
    int ret = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, NULL, 0);
    if (!ret) ret = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (!ret) {
        mbedtls_ssl_conf_authmode(&conf, verify ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_OPTIONAL);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
        mbedtls_ssl_conf_max_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2); /* the camera's config is TLS 1.2 */
        ret = mbedtls_x509_crt_parse(&ca, (const unsigned char *)ca_pem, strlen(ca_pem) + 1);
    }
    if (!ret) { mbedtls_ssl_conf_ca_chain(&conf, &ca, NULL); ret = mbedtls_ssl_setup(&ssl, &conf); }
    if (!ret) ret = mbedtls_net_connect(&net, "127.0.0.1", port, MBEDTLS_NET_PROTO_TCP);
    if (!ret) {
        mbedtls_ssl_set_bio(&ssl, &net, mbedtls_net_send, mbedtls_net_recv, NULL);
        mbedtls_ssl_session_reset(&ssl);
        ret = mbedtls_ssl_set_hostname(&ssl, host);
    }
    if (!ret) {
        while ((ret = mbedtls_ssl_handshake(&ssl)) == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) { }
    }
    *flags = mbedtls_ssl_get_verify_result(&ssl);
    mbedtls_ssl_close_notify(&ssl);
    mbedtls_net_free(&net); mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf); mbedtls_x509_crt_free(&ca);
    mbedtls_ctr_drbg_free(&drbg); mbedtls_entropy_free(&ent);
    return ret;
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: tls_test <test-ca.pem> <other-ca.pem> <port>\n"); return 2; }
    const char *port = argv[3];

    printf("Built-in webhook CA bundle\n");
    {
        mbedtls_x509_crt crt; mbedtls_x509_crt_init(&crt);
        const char *bundle = WEBHOOK_CA_BUNDLE;
        int ret = mbedtls_x509_crt_parse(&crt, (const unsigned char *)bundle, strlen(bundle) + 1);
        CHECK(ret == 0, "every certificate in WEBHOOK_CA_BUNDLE parses (ms_network_init needs 0)");
        int n = 0; for (mbedtls_x509_crt *c = &crt; c && c->raw.len; c = c->next) n++;
        CHECK(n == 8, "the bundle holds 8 roots (ISRG X1, X2, YR, YE, GlobalSign R3, DigiCert G2, GTS R1, GTS R4)");
        /* each root is byte for byte the published certificate (SHA-256 fingerprints from
         * letsencrypt.org and ISRG's CP/CPS, GlobalSign, DigiCert and pki.goog). The stock ISRG Root X1 copy failed this. */
        static const char *want[8] = {
            "96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6", /* ISRG Root X1 */
            "69729b8e15a86efc177a57afb7171dfc64add28c2fca8cf1507e34453ccb1470", /* ISRG Root X2 */
            "e57b7e6f150c419102e8d5c055729ff967b9d1a829bf00cec89ca604ebf4a86f", /* ISRG Root YR (9007) */
            "e14ffcad5b0025731006caa43a121a22d8e9700f4fb9cf852f02a708aa5d5666", /* ISRG Root YE (9007) */
            "cbb522d7b7f127ad6a0113865bdf1cd4102e7d0759af635a7cf4720dc963c53b", /* GlobalSign R3 */
            "cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f", /* DigiCert G2 */
            "d947432abde7b7fa90fc2e6b59101b1280e0e1c7e4e40fa3c6887fff57a7f4cf", /* GTS Root R1 (clips) */
            "349dfa4058c5e263123b398ae795573c4e1313c83fe68f93556cd5e8031b3c7d", /* GTS Root R4 (clips) */
        };
        int i = 0, all = 1;
        for (mbedtls_x509_crt *c = &crt; c && c->raw.len && i < 8; c = c->next, i++) {
            unsigned char h[32]; char hex[65];
            mbedtls_sha256(c->raw.p, c->raw.len, h, 0);
            for (int k = 0; k < 32; k++) sprintf(hex + 2 * k, "%02x", h[k]);
            if (strcmp(hex, want[i]) != 0) { printf("        root %d fingerprint %s\n", i, hex); all = 0; }
        }
        CHECK(all && i == 8, "each root matches its published SHA-256 fingerprint");
        mbedtls_x509_crt_free(&crt);
    }

    char *ca = read_file(argv[1]), *other = read_file(argv[2]);
    if (!ca || !other) { fprintf(stderr, "cannot read CA files\n"); return 2; }
    uint32_t flags; int ret;

    printf("Fork (is_verify_hostname = 1, VERIFY_REQUIRED); server certificate is for good.test\n");
    ret = handshake(ca, 1, "good.test", port, &flags);
    CHECK(ret == 0, "right host, trusted CA: connects");
    ret = handshake(ca, 1, "evil.test", port, &flags);
    CHECK(ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH), "wrong host: refused (CN mismatch)");
    ret = handshake(other, 1, "good.test", port, &flags);
    CHECK(ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED), "unknown CA: refused (not trusted)");

    printf("Stock (is_verify_hostname = 0, VERIFY_OPTIONAL), to show what patch 3 closes\n");
    ret = handshake(ca, 0, "evil.test", port, &flags);
    CHECK(ret == 0 && (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH), "wrong host: stock firmware connects anyway");
    ret = handshake(other, 0, "good.test", port, &flags);
    CHECK(ret == 0 && (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED), "unknown CA: stock firmware connects anyway");

    free(ca); free(other);
    printf(failures ? "\n%d TLS test(s) FAILED\n" : "\nAll TLS tests passed\n", failures);
    return failures ? 1 : 0;
}
