/*
 * SiteSentry fork: host-side certificate chain tests (us-v4.3.1-7). Not part of the firmware.
 *
 * Built with the camera's own mbedTLS configuration (host_mbedtls/ss_host_mbedtls_config.h) and
 * the camera's ECDSA and ECDH dispatch (port/ecdsa_alt.c, port/ecdh_alt.c), so a curve, hash or
 * key the camera cannot check fails here too. Background: 9006 refused the video server's Let's
 * Encrypt ECDSA certificate because the camera's mbedtls_ecdsa_verify() took P-256 only, and
 * Let's Encrypt's E and YE intermediates and roots X2 and YE are P-384.
 *
 *   chain_test unit <public dir>
 *       the verify flag values, the plain words (ss_tls_why), the live video reason, and the
 *       real public intermediates and cross-signs (Let's Encrypt E7, R11, YR2, YE2, Root YR by
 *       X1, Root YE by X2, X2 by X1) against the camera's real built-in roots, with their real
 *       signatures; the bundle's size in flash and in memory.
 *   chain_test verify <name> <served chain.pem> <roots.pem> <host> <expect>
 *       the chain as a server sends it (leaf first), checked offline against roots for host.
 *   chain_test tls <name> <port> <roots.pem> <host> <expect>
 *       a TLS handshake with the camera's live video TLS code (ss_rtmps.c) to openssl s_server
 *       on 127.0.0.1:<port>, which serves the chain.
 * expect is "ok", or the verify flags that must be set (for example 0x8). Every check prints
 * "  ok    ..." or "  FAIL  ...". Exit 0 when all passed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <malloc.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "mbedtls/x509_crt.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "ss_rtmps.h"
#include "ss_tls_why.h"
#include "ss_live.h"
#include "gen_ca.h"   /* WEBHOOK_CA_* and WEBHOOK_CA_BUNDLE, extracted from webhook_service.c */

extern unsigned long ss_host_pka_calls;   /* host_mbedtls/host_pka_p256.c */

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (cond) { printf("  ok    "); } else { printf("  FAIL  "); failures++; } \
                              printf(__VA_ARGS__); printf("\n"); } while (0)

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

static int parse(mbedtls_x509_crt *c, const char *pem)
{
    mbedtls_x509_crt_init(c);
    return pem ? mbedtls_x509_crt_parse(c, (const unsigned char *)pem, strlen(pem) + 1) : -1;
}

/* the expected result: "ok" -> 0, else the flags that must be set */
static int expect_ok(const char *e) { return strcmp(e, "ok") == 0; }

static int result_matches(int ret, uint32_t flags, const char *expect)
{
    if (expect_ok(expect)) return ret == 0 && flags == 0;
    uint32_t want = (uint32_t)strtoul(expect, NULL, 16);
    return ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && (flags & want) == want;
}

/* offline: the served chain (leaf first) against roots, as mbedtls_ssl does in the handshake */
static int verify_chain(const char *chain_pem, const char *roots_pem, const char *host, uint32_t *flags)
{
    mbedtls_x509_crt chain, roots;
    int ret = parse(&chain, chain_pem);
    if (ret == 0) ret = parse(&roots, roots_pem); else mbedtls_x509_crt_init(&roots);
    *flags = 0;
    if (ret == 0) ret = mbedtls_x509_crt_verify(&chain, &roots, NULL, host, flags, NULL, NULL);
    mbedtls_x509_crt_free(&chain);
    mbedtls_x509_crt_free(&roots);
    return ret;
}

/* ---------- unit ---------- */

static void words(void)
{
    printf("Refused certificate reasons in plain words (ss_tls_why)\n");
    CHECK(SS_TLS_EXPIRED == MBEDTLS_X509_BADCERT_EXPIRED && SS_TLS_REVOKED == MBEDTLS_X509_BADCERT_REVOKED &&
          SS_TLS_CN_MISMATCH == MBEDTLS_X509_BADCERT_CN_MISMATCH && SS_TLS_NOT_TRUSTED == MBEDTLS_X509_BADCERT_NOT_TRUSTED &&
          SS_TLS_MISSING == MBEDTLS_X509_BADCERT_MISSING && SS_TLS_SKIP_VERIFY == MBEDTLS_X509_BADCERT_SKIP_VERIFY &&
          SS_TLS_OTHER == MBEDTLS_X509_BADCERT_OTHER && SS_TLS_FUTURE == MBEDTLS_X509_BADCERT_FUTURE &&
          SS_TLS_KEY_USAGE == MBEDTLS_X509_BADCERT_KEY_USAGE && SS_TLS_EXT_KEY_USAGE == MBEDTLS_X509_BADCERT_EXT_KEY_USAGE &&
          SS_TLS_NS_CERT_TYPE == MBEDTLS_X509_BADCERT_NS_CERT_TYPE && SS_TLS_BAD_MD == MBEDTLS_X509_BADCERT_BAD_MD &&
          SS_TLS_BAD_PK == MBEDTLS_X509_BADCERT_BAD_PK && SS_TLS_BAD_KEY == MBEDTLS_X509_BADCERT_BAD_KEY,
          "the flag values are mbedTLS 3.6's");
    static const struct { uint32_t f; const char *w; } cases[] = {
        { 0x08, "not from a trusted root" },
        { 0x04, "wrong host name" },
        { 0x01, "expired or not yet valid" },
        { 0x200, "expired or not yet valid" },
        { 0x4000, "unsupported signature or key" },
        { 0x8000, "unsupported signature or key" },
        { 0x10000, "unsupported signature or key" },
        { 0x800, "not for a server" },
        { 0x1000, "not for a server" },
        { 0x02, "revoked" },
        { 0x40, "no certificate sent" },
        { 0x100, "other problem" },
        { 0x80, "other problem" },
        { 0x0c, "not from a trusted root, wrong host name" },
        { 0x4008, "not from a trusted root, unsupported signature or key" },
        { 0, "" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char out[SS_TLS_WHY_MAX + 1];
        ss_tls_why(cases[i].f, 0, out, sizeof(out));
        CHECK(strcmp(out, cases[i].w) == 0, "flags 0x%x: \"%s\"", (unsigned)cases[i].f, out);
    }
    char all[SS_TLS_WHY_MAX + 1];
    unsigned n = ss_tls_why(0xffffffffu, 0, all, sizeof(all));
    CHECK(n == 8 && strlen(all) == SS_TLS_WHY_MAX, "every flag: 8 reasons, %zu characters (SS_TLS_WHY_MAX %d)", strlen(all), SS_TLS_WHY_MAX);
    char small[12];
    ss_tls_why(0x08, 0, small, sizeof(small));
    CHECK(strcmp(small, "not from a ") == 0, "a small buffer is cut short and ends with NUL");
    char two[SS_TLS_WHY_MAX + 1];
    CHECK(ss_tls_why(0xffffffffu, 2, two, sizeof(two)) == 2 && strcmp(two, "not from a trusted root, wrong host name") == 0,
          "at most two: the two most useful first");

    printf("live_stream_reason for a refused certificate\n");
    char r[SS_LIVE_REASON_LEN];
    ss_live_cert_reason(0x08, r, sizeof(r));
    CHECK(strcmp(r, "the video server's certificate was refused (not from a trusted root)") == 0, "\"%s\"", r);
    ss_live_cert_reason(0x04, r, sizeof(r));
    CHECK(strcmp(r, "the video server's certificate was refused (wrong host name)") == 0, "\"%s\"", r);
    ss_live_cert_reason(0, r, sizeof(r));
    CHECK(strcmp(r, SS_LIVE_WHY_CERT) == 0, "no flags: \"%s\"", r);
    size_t longest = 0;
    for (uint32_t f = 1; f; f <<= 1) {
        for (uint32_t g = 1; g; g <<= 1) {
            ss_live_cert_reason(f | g, r, sizeof(r));
            if (strlen(r) > longest) longest = strlen(r);
        }
    }
    ss_live_cert_reason(0xffffffffu, r, sizeof(r));
    if (strlen(r) > longest) longest = strlen(r);
    CHECK(longest < SS_LIVE_REASON_LEN && longest <= 200 && strncmp(r, SS_LIVE_WHY_CERT, strlen(SS_LIVE_WHY_CERT)) == 0,
          "longest certificate reason %zu characters: fits the camera (%d) and the portal (200), starts with the 9006 text",
          longest, SS_LIVE_REASON_LEN - 1);
}

typedef struct { const char *what; const char *chain; const char *roots_name; const char *roots; const char *expect; } real_case_t;

static void real_chains(const char *dir)
{
    printf("Real Let's Encrypt intermediates and cross-signs, real signatures, against the built-in roots\n");
    char path[512];
    const char *names[] = { "e7", "e7-cross", "r11", "int-yr2", "int-ye2", "root-yr-by-x1", "root-ye-by-x2", "root-x2-by-x1" };
    char *pem[8];
    for (int i = 0; i < 8; i++) {
        snprintf(path, sizeof(path), "%s/%s.pem", dir, names[i]);
        pem[i] = read_file(path);
        if (!pem[i]) { printf("  FAIL  cannot read %s\n", path); failures++; return; }
    }
    char buf[3][8192];
    snprintf(buf[0], sizeof(buf[0]), "%s%s", pem[3], pem[5]);             /* YR2, Root YR by X1 */
    snprintf(buf[1], sizeof(buf[1]), "%s%s%s", pem[4], pem[6], pem[7]);   /* YE2, Root YE by X2, X2 by X1 */
    snprintf(buf[2], sizeof(buf[2]), "%s%s", pem[4], pem[6]);             /* YE2, Root YE by X2 */
    const real_case_t cases[] = {
        { "E7 (P-384, ecdsa-with-SHA384) by ISRG Root X2: the 9006 failure", pem[0], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "E7 cross-signed by ISRG Root X1 (RSA 4096, SHA-256)", pem[1], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "R11 (RSA 2048) by ISRG Root X1 (RSA 4096)", pem[2], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "YR2 by Root YR (RSA 4096, SHA-256)", pem[3], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "YE2 by Root YE (P-384, SHA-384)", pem[4], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "Root YR cross-signed by ISRG Root X1", pem[5], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "Root YE cross-signed by ISRG Root X2 (P-384, SHA-384)", pem[6], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "ISRG Root X2 cross-signed by ISRG Root X1", pem[7], "the bundle", WEBHOOK_CA_BUNDLE, "ok" },
        { "YR2, Root YR by X1 (Let's Encrypt's default RSA chain)", buf[0], "X1 only (9006's roots)", WEBHOOK_CA_ISRG_X1, "ok" },
        { "YR2 alone (the short chain)", pem[3], "X1 and X2 only (9006's roots)", WEBHOOK_CA_ISRG_X1 WEBHOOK_CA_ISRG_X2, "0x8" },
        { "YR2 alone (the short chain)", pem[3], "the bundle (Root YR added in 9007)", WEBHOOK_CA_BUNDLE, "ok" },
        { "YE2, Root YE by X2, X2 by X1 (Let's Encrypt's default ECDSA chain)", buf[1], "X1 only", WEBHOOK_CA_ISRG_X1, "ok" },
        { "YE2, Root YE by X2", buf[2], "X2 only", WEBHOOK_CA_ISRG_X2, "ok" },
        { "YE2 alone (the short chain)", pem[4], "X1 and X2 only (9006's roots)", WEBHOOK_CA_ISRG_X1 WEBHOOK_CA_ISRG_X2, "0x8" },
        { "YE2 alone (the short chain)", pem[4], "the bundle (Root YE added in 9007)", WEBHOOK_CA_BUNDLE, "ok" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32_t flags = 0;
        int ret = verify_chain(cases[i].chain, cases[i].roots, NULL, &flags);
        char why[SS_TLS_WHY_MAX + 1];
        ss_tls_why(flags, 0, why, sizeof(why));
        CHECK(result_matches(ret, flags, cases[i].expect), "%s, roots %s: %s%s%s", cases[i].what, cases[i].roots_name,
              ret == 0 ? "verified" : "refused", flags ? ", " : "", why);
    }

    printf("Which path a signature takes on the camera (P-256 on the PKA, others in software)\n");
    unsigned long before = ss_host_pka_calls;
    uint32_t flags;
    int ret = verify_chain(pem[0], WEBHOOK_CA_BUNDLE, NULL, &flags);
    CHECK(ret == 0 && ss_host_pka_calls == before, "a real P-384 signature verified in software, never sent to the P-256 PKA code");
    for (int i = 0; i < 8; i++) free(pem[i]);
}

static void bundle_size(void)
{
    printf("The built-in roots: flash and memory\n");
    const char *old6 = WEBHOOK_CA_ISRG_X1 WEBHOOK_CA_ISRG_X2 WEBHOOK_CA_GLOBALSIGN_R3 WEBHOOK_CA_DIGICERT_G2
                       WEBHOOK_CA_GTS_R1 WEBHOOK_CA_GTS_R4;
    size_t flash_new = sizeof(WEBHOOK_CA_BUNDLE), flash_old = strlen(old6) + 1;
    struct mallinfo2 a = mallinfo2();
    mbedtls_x509_crt c6, c8;
    int r6 = parse(&c6, old6);
    struct mallinfo2 b = mallinfo2();
    int r8 = parse(&c8, WEBHOOK_CA_BUNDLE);
    struct mallinfo2 c = mallinfo2();
    size_t ram6 = b.uordblks - a.uordblks, ram8 = c.uordblks - b.uordblks;
    printf("        flash: %zu bytes of PEM text (9006: %zu, +%zu)\n", flash_new, flash_old, flash_new - flash_old);
    printf("        memory while a TLS connection is set up: %zu bytes parsed (9006: %zu, +%zu; 64-bit host,\n"
           "        the camera's 32-bit pointers make it a little less)\n", ram8, ram6, ram8 - ram6);
    CHECK(r6 == 0 && r8 == 0 && flash_new - flash_old < 4096 && ram8 - ram6 < 8192,
          "Root YR and YE add under 4 KB of flash and under 8 KB while connecting");
    mbedtls_x509_crt_free(&c6);
    mbedtls_x509_crt_free(&c8);
}

/* ---------- tls: a handshake with ss_rtmps.c ---------- */

static mbedtls_ctr_drbg_context drbg;
static mbedtls_entropy_context ent;

static int tcp(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct timeval tv = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    for (int i = 0; i < 50; i++) {
        if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) return fd;
        usleep(100000);
    }
    close(fd);
    return -1;
}

int main(int argc, char **argv)
{
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&ent);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, NULL, 0) != 0) return 1;

    if (argc == 3 && strcmp(argv[1], "unit") == 0) {
        words();
        real_chains(argv[2]);
        bundle_size();
    } else if (argc == 7 && strcmp(argv[1], "verify") == 0) {
        char *chain = read_file(argv[3]), *roots = read_file(argv[4]);
        uint32_t flags = 0;
        int ret = chain && roots ? verify_chain(chain, roots, argv[5], &flags) : -1;
        char why[SS_TLS_WHY_MAX + 1];
        ss_tls_why(flags, 0, why, sizeof(why));
        CHECK(result_matches(ret, flags, argv[6]), "%s: %s%s%s", argv[2], ret == 0 ? "verified" : "refused",
              flags ? ", " : "", why);
        free(chain); free(roots);
    } else if (argc == 7 && strcmp(argv[1], "tls") == 0) {
        char *roots = read_file(argv[4]);
        int fd = tcp(atoi(argv[3]));
        ss_rtmps_setup(roots, 0, 1, mbedtls_ctr_drbg_random, &drbg);
        ss_rtmps_clear_error();
        void *s = (fd >= 0 && roots) ? ss_rtmps_connect(fd, argv[5], 10) : NULL;
        int ok = s != NULL;
        if (s) {
            const char hello[] = "SiteSentry\n";
            ok = ss_rtmps_write(s, hello, (int)sizeof(hello) - 1) == (int)sizeof(hello) - 1;
            ss_rtmps_close(s);
        }
        if (fd >= 0) close(fd);
        uint32_t flags = ss_rtmps_last_verify_flags();
        int pass = expect_ok(argv[6]) ? ok
                 : (!ok && ss_rtmps_last_error() == SS_RTMPS_ERR_CERT &&
                    (flags & strtoul(argv[6], NULL, 16)) == strtoul(argv[6], NULL, 16));
        char why[SS_TLS_WHY_MAX + 1];
        ss_tls_why(flags, 0, why, sizeof(why));
        CHECK(pass, "%s: %s%s%s", argv[2], ok ? "connected, data sent" : "refused", flags ? ", " : "", why);
        free(roots);
    } else {
        fprintf(stderr, "usage: chain_test unit <dir> | verify <name> <chain> <roots> <host> <expect> | tls <name> <port> <roots> <host> <expect>\n");
        return 2;
    }
    return failures ? 1 : 0;
}
