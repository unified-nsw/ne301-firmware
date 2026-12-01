/*
 * SiteSentry fork: host-side test for rtmps:// (us-v4.3.1-6). Not part of the firmware.
 *
 * Built from the camera's own code: librtmp with the fork's TLS hook (rtmp.c), CamThink's RTMP
 * publisher (rtmp_publisher.c, the code rtmp_service uses), the fork's TLS layer (ss_rtmps.c)
 * and the firmware's copy of mbedTLS 3.6. Only the memory and tick functions are the C
 * library's (host_shim/). From us-v4.3.1-7 mbedTLS is built with the camera's own configuration
 * (host_mbedtls/), only the STM32 hardware parts in software.
 *
 *   rtmps_test certs <ca.pem> <other_ca.pem> <port>
 *       TLS checks against `openssl s_server` on 127.0.0.1:<port> (certificate for "localhost"):
 *       the right name and root are accepted; a wrong name, an unknown root are refused with
 *       the verify flags in the log; with checks off (stock behaviour) both are accepted.
 *   rtmps_test publish <url> <key> <ca.pem> <stream.h264> <seconds>
 *       publishes an Annex B H.264 stream through the publisher, as the camera does (SPS and
 *       PPS first, then every frame with its time), at real time. Exit 0 when every frame was
 *       sent, 2 when the connection failed (the reason is printed), 3 when sending failed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "ss_rtmps.h"
#include "rtmp_publisher.h"
#include "librtmp/rtmp.h"
#include "cmsis_os2.h"

static mbedtls_ctr_drbg_context drbg;
static mbedtls_entropy_context ent;

static const RTMP_TLSOps ops = { ss_rtmps_connect, ss_rtmps_read, ss_rtmps_write, ss_rtmps_close };

static char *read_file(const char *path, long *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = calloc(1, (size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (len) *len = n;
    return b;
}

static void setup(const char *ca, int verify)
{
    ss_rtmps_setup(ca, 0, verify, mbedtls_ctr_drbg_random, &drbg);
    RTMP_SetTLSOps(&ops);
}

/* ---------- certs ---------- */

static int failures = 0;
#define CHECK(cond, msg) do { if (cond) printf("  ok    %s\n", msg); else { printf("  FAIL  %s\n", msg); failures++; } } while (0)

static int tcp(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    for (int i = 0; i < 50; i++) {
        if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) return fd;
        usleep(100000);
    }
    close(fd);
    return -1;
}

/* one handshake; returns 1 accepted, 0 refused */
static int try_tls(int port, const char *host)
{
    int fd = tcp(port);
    if (fd < 0) { printf("  (no server on %d)\n", port); return -1; }
    ss_rtmps_clear_error();
    void *s = ss_rtmps_connect(fd, host, 5);
    int ok = s != NULL;
    if (s) {
        const char hello[] = "SiteSentry\n";
        ok = ss_rtmps_write(s, hello, (int)sizeof(hello) - 1) == (int)sizeof(hello) - 1;
        ss_rtmps_close(s);
    }
    close(fd);
    return ok;
}

static int certs(const char *ca_path, const char *other_path, int port)
{
    printf("== RTMPS: certificate checks (the webhook's, on the RTMP socket) ==\n");
    char *ca = read_file(ca_path, NULL), *other = read_file(other_path, NULL);
    if (!ca || !other) { printf("  cannot read the test certificates\n"); return 1; }

    setup(ca, 1);
    CHECK(try_tls(port, "localhost") == 1 && ss_rtmps_last_error() == SS_RTMPS_OK,
          "right name, trusted root: accepted, data sent");
    CHECK(try_tls(port, "wrong.test") == 0 && ss_rtmps_last_error() == SS_RTMPS_ERR_CERT &&
          (ss_rtmps_last_verify_flags() & 0x04), "wrong host name: refused (verify flags 0x04)");
    CHECK(try_tls(port, "127.0.0.1") == 0 && ss_rtmps_last_error() == SS_RTMPS_ERR_CERT,
          "an IP address instead of the name: refused");
    setup(other, 1);
    CHECK(try_tls(port, "localhost") == 0 && ss_rtmps_last_error() == SS_RTMPS_ERR_CERT &&
          (ss_rtmps_last_verify_flags() & 0x08), "unknown root: refused (verify flags 0x08)");
    setup(other, 0);
    CHECK(try_tls(port, "wrong.test") == 1, "checks off (stock VERIFY_OPTIONAL): accepted, so the checks are what refuse");
    setup("not a certificate", 1);
    CHECK(try_tls(port, "localhost") == 0 && ss_rtmps_last_error() == SS_RTMPS_ERR_SETUP, "unreadable roots: refused");
    setup(ca, 1);
    CHECK(ss_rtmps_connect(-1, "localhost", 5) == NULL && ss_rtmps_last_error() == SS_RTMPS_ERR_SETUP, "no socket: refused");
    free(ca);
    free(other);
    if (failures == 0) printf("All RTMPS certificate checks passed\n");
    return failures ? 1 : 0;
}

/* ---------- publish ---------- */

typedef struct { const uint8_t *p; uint32_t n; int key; } frame_t;

/* the first NAL of each picture starts a frame: a slice with first_mb_in_slice 0 (the first bit
 * of the slice header, 1 in Exp-Golomb) after any SPS, PPS or SEI, as the camera's encoder hands
 * a frame to the video hub */
static int split(const uint8_t *s, uint32_t len, frame_t *out, int max)
{
    int n = 0;
    uint32_t i = 0, start = 0;
    int have = 0, seen_slice = 0, key = 0;
    while (i + 3 < len) {
        uint32_t sc = 0;
        if (s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1) sc = 3;
        else if (i + 4 < len && s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 0 && s[i + 3] == 1) sc = 4;
        if (!sc) { i++; continue; }
        uint8_t t = s[i + sc] & 0x1f;
        int first_mb0 = (t == 1 || t == 5) && (s[i + sc + 1] & 0x80);
        int boundary = (seen_slice && (first_mb0 || t == 7 || t == 9 || t == 6));
        if (boundary && have) {
            if (n < max) { out[n].p = s + start; out[n].n = i - start; out[n].key = key; n++; }
            start = i; seen_slice = 0; key = 0;
        }
        if (!have) { start = i; have = 1; }
        if (t == 1 || t == 5) seen_slice = 1;
        if (t == 5) key = 1;
        i += sc + 1;
    }
    if (have && n < max) { out[n].p = s + start; out[n].n = len - start; out[n].key = key; n++; }
    return n;
}

/* the first SPS (7) and PPS (8) without start codes */
static int params(const uint8_t *s, uint32_t len, const uint8_t **sps, uint32_t *sl, const uint8_t **pps, uint32_t *pl)
{
    *sps = *pps = NULL;
    for (uint32_t i = 0; i + 4 < len && (!*sps || !*pps); i++) {
        if (!(s[i] == 0 && s[i + 1] == 0 && s[i + 2] == 1)) continue;
        uint32_t b = i + 3, e = b;
        while (e + 3 < len && !(s[e] == 0 && s[e + 1] == 0 && (s[e + 2] == 1 || (s[e + 2] == 0 && s[e + 3] == 1)))) e++;
        uint8_t t = s[b] & 0x1f;
        if (t == 7 && !*sps) { *sps = s + b; *sl = e - b; }
        if (t == 8 && !*pps) { *pps = s + b; *pl = e - b; }
    }
    return *sps && *pps;
}

static int publish(const char *url, const char *key, const char *ca_path, const char *h264, int seconds)
{
    char *ca = read_file(ca_path, NULL);
    long len = 0;
    uint8_t *stream = (uint8_t *)read_file(h264, &len);
    if (!ca || !stream) { printf("  cannot read %s or %s\n", ca_path, h264); return 1; }
    setup(ca, 1);

    static frame_t frames[20000];
    int nf = split(stream, (uint32_t)len, frames, 20000);
    const uint8_t *sps, *pps;
    uint32_t sl = 0, pl = 0;
    if (nf <= 0 || !params(stream, (uint32_t)len, &sps, &sl, &pps, &pl)) { printf("  no H.264 frames\n"); return 1; }
    int want = seconds * 30 < nf ? seconds * 30 : nf;

    rtmp_pub_config_t cfg;
    rtmp_publisher_get_default_config(&cfg);
    cfg.width = 1280; cfg.height = 720; cfg.fps = 30;
    /* the address exactly as rtmp_service_start_portal_stream builds it */
    snprintf(cfg.url, sizeof(cfg.url), "%s/%s", url, key);
    rtmp_publisher_t *pub = rtmp_publisher_create(&cfg);
    if (!pub) { printf("  publisher not created\n"); return 1; }
    ss_rtmps_clear_error();
    uint32_t t0 = osKernelGetTickCount();
    int r = rtmp_publisher_connect(pub);
    if (r != RTMP_PUB_OK) {
        printf("  connect failed (%d)%s\n", r, ss_rtmps_last_error() == SS_RTMPS_ERR_CERT ? ": certificate refused" : "");
        rtmp_publisher_destroy(pub);
        return 2;
    }
    printf("  connected in %u ms\n", (unsigned)(osKernelGetTickCount() - t0));
    rtmp_publisher_set_chunk_size(pub, 60000);   /* as rtmp_service */
    if (rtmp_publisher_send_sps_pps(pub, sps, sl, pps, pl) != RTMP_PUB_OK) { printf("  SPS/PPS not sent\n"); return 3; }
    uint32_t start = osKernelGetTickCount();
    int keys = 0;
    for (int i = 0; i < want; i++) {
        keys += frames[i].key;
        uint32_t due = start + (uint32_t)i * 1000u / 30u;
        while ((int32_t)(osKernelGetTickCount() - due) < 0) osDelay(2);
        if (rtmp_publisher_send_video_frame(pub, frames[i].p, frames[i].n, frames[i].key, osKernelGetTickCount() - start) != RTMP_PUB_OK) {
            printf("  frame %d not sent\n", i);
            rtmp_publisher_destroy(pub);
            return 3;
        }
    }
    printf("  %d frames sent, %d of them key frames\n", want, keys);
    rtmp_publisher_disconnect(pub);
    rtmp_publisher_destroy(pub);
    free(ca);
    free(stream);
    return 0;
}

int main(int argc, char **argv)
{
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&ent);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, NULL, 0) != 0) return 1;
    if (argc == 5 && strcmp(argv[1], "certs") == 0) return certs(argv[2], argv[3], atoi(argv[4]));
    if (argc == 7 && strcmp(argv[1], "publish") == 0) return publish(argv[2], argv[3], argv[4], argv[5], atoi(argv[6]));
    fprintf(stderr, "usage: rtmps_test certs <ca> <other_ca> <port> | publish <url> <key> <ca> <h264> <seconds>\n");
    return 1;
}
