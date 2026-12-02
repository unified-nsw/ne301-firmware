/*
 * SiteSentry fork: instant wake (us-v4.3.1-8) end to end on the build computer.
 *
 * The camera's own code, built for the computer: CamThink's MQTT client (ms_mqtt_client.c,
 * mqtt_outbox.c), its TLS layer (ms_network.c) on mbedTLS built with the camera's configuration
 * (host_mbedtls/), the Paho packet code, and the fork's ss_wake_mqtt.c (the connection) and
 * ss_wake.c (states, back-off, coalescing). Only the RTOS calls (wake_shim/, pthreads) and the
 * check-in POST itself are stand-ins. Two threads play the camera's two tasks:
 *  - "glue", as ss_wake_glue.c: every 250 ms (or at once when the client reports), ss_wake_step()
 *    and ss_wake_mqtt_start/stop;
 *  - "sitesentry", as ss_service.c's task: waits on its queue (200 ms, woken at once by a wake),
 *    asks ss_wake_coalesce_due(), and "sends" a check-in: here it records the time and sleeps for
 *    the length of a check-in.
 * A third plays the portal: a plain MQTT connection to the broker's local listener (as the portal's
 * publish endpoint on the server), publishing to the camera's topic.
 *
 * Usage (wake_e2e.sh runs it against mosquitto with a test CA):
 *   wake_e2e connect <ca> <host> <port> <user> <pass> <topic> <expect>
 *       connects and waits for "connected" or a failure; expect is "connected" or the start of
 *       the expected wake_reason. Prints the memory held while connected.
 *   wake_e2e wakes <ca> <host> <port> <user> <pass> <topic> <portal port> <portal user> <portal pass>
 *       timing from the portal's publish to the check-in, bursts, a wake during a check-in,
 *       payloads, another camera's topic, memory and a clean stop.
 *   wake_e2e lost <ca> <host> <port> <user> <pass> <topic>
 *       connected, the broker stopped ($WAKE_BROKER_STOP), failed "lost" with a notice, the broker
 *       started again ($WAKE_BROKER_START), connected again after the 5 s back-off.
 *   wake_e2e stall <ca> <silent|trickle>
 *       us-v4.3.1-14: a server that accepts and then says nothing, or sends one byte every 4 s: the
 *       wake fails within the handshake's limit and a stop returns within SS_WAKE_STOP_MS.
 * Not part of the firmware.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <unistd.h>
#include <malloc.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include "FreeRTOS.h"
#include "ss_wake.h"
#include "ss_wake_mqtt.h"
#include "ms_network.h"     /* MS_NETWORK_HANDSHAKE_MAX_MS */
#include "MQTTPacket.h"
#include "gen_ca.h"   /* WEBHOOK_CA_BUNDLE, the camera's built-in roots, from webhook_service.c */

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); } else printf("  ok    "); \
                              printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

static uint64_t mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static uint64_t now_ms(void) { return xTaskGetTickCount(); }

/* ---------- the camera ---------- */

static char *g_ca;
static ss_wake_cfg_t g_cfg;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static volatile uint32_t g_gen, g_seq;
static volatile bool g_enabled, g_run = true;
static ss_wake_t g_w;
static sem_t g_glue_sem, g_task_sem;
static volatile int g_notices;
static volatile uint32_t g_checkin_ms = 300;   /* how long a check-in takes */

#define MAX_POSTS 256
static uint64_t g_posts_us[MAX_POSTS];
static volatile int g_nposts;

static void heard(void *arg)
{
    (void)arg;
    __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    sem_post(&g_task_sem);   /* as ss_service_wake_heard(): a marker on the SiteSentry task's queue */
}

static void *glue_main(void *arg)
{
    (void)arg;
    while (g_run) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 250 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        sem_timedwait(&g_glue_sem, &ts);
        if (!g_run) break;
        char why[SS_WAKE_REASON_LEN];
        ss_wake_link_t link = ss_wake_mqtt_link(why, sizeof(why));
        pthread_mutex_lock(&g_mx);
        ss_wake_do_t todo = ss_wake_step(&g_w, now_ms(), g_enabled, g_gen, NULL, link, why);
        bool notice = ss_wake_take_notify(&g_w);
        ss_wake_cfg_t cfg = g_cfg;
        pthread_mutex_unlock(&g_mx);
        if (notice) {
            g_notices++;
            printf("        camera: wake %s%s%s (a check-in now)\n", ss_wake_state_name(g_w.state),
                   g_w.reason[0] ? ": " : "", g_w.reason);
            fflush(stdout);
        }
        if (todo == SS_WAKE_DO_CONNECT) {
            char line[400];
            ss_wake_describe(&cfg, line, sizeof(line));
            printf("        camera: wake connecting to %s\n", line);
            fflush(stdout);
            char r[SS_WAKE_REASON_LEN];
            if (!ss_wake_mqtt_start(&cfg, g_ca, true, heard, NULL, r, sizeof(r))) printf("        camera: %s\n", r);
        } else if (todo == SS_WAKE_DO_DISCONNECT) {
            ss_wake_mqtt_stop();
        }
        ss_wake_wipe(&cfg, sizeof(cfg));
    }
    ss_wake_mqtt_stop();
    return NULL;
}

static void *task_main(void *arg)
{
    (void)arg;
    ss_wake_coalesce_t co;
    ss_wake_coalesce_init(&co, g_seq);
    while (g_run) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 200 * 1000000L;   /* the SiteSentry task's queue wait */
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        sem_timedwait(&g_task_sem, &ts);
        uint32_t seq = __atomic_load_n(&g_seq, __ATOMIC_SEQ_CST);
        if (!ss_wake_coalesce_due(&co, now_ms(), seq)) continue;
        ss_wake_coalesce_started(&co, now_ms(), seq);
        int n = g_nposts;
        if (n < MAX_POSTS) g_posts_us[n] = mono_us();
        g_nposts = n + 1;
        usleep(g_checkin_ms * 1000u);   /* the check-in POST */
    }
    return NULL;
}

static pthread_t g_glue, g_task;

static void camera_start(const char *ca_path, const char *host, int port, const char *user, const char *pass, const char *topic)
{
    FILE *f = fopen(ca_path, "rb");
    if (!f) { perror(ca_path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    /* the camera's own eight built-in roots (what it parses for every connection), then the test CA
     * that stands in for Let's Encrypt here */
    size_t b = strlen(WEBHOOK_CA_BUNDLE);
    g_ca = calloc(1, b + (size_t)n + 1);
    memcpy(g_ca, WEBHOOK_CA_BUNDLE, b);
    if (fread(g_ca + b, 1, (size_t)n, f) != (size_t)n) { perror("read ca"); exit(2); }
    fclose(f);
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.enabled = true;
    g_cfg.port = (uint16_t)port;
    snprintf(g_cfg.host, sizeof(g_cfg.host), "%s", host);
    snprintf(g_cfg.username, sizeof(g_cfg.username), "%s", user);
    snprintf(g_cfg.password, sizeof(g_cfg.password), "%s", pass);
    snprintf(g_cfg.topic, sizeof(g_cfg.topic), "%s", topic);
    sem_init(&g_glue_sem, 0, 0);
    sem_init(&g_task_sem, 0, 0);
    ss_wake_init(&g_w, now_ms());   /* no first delay here: the broker is already up */
    g_gen = 1;
    g_enabled = true;
    pthread_create(&g_glue, NULL, glue_main, NULL);
    pthread_create(&g_task, NULL, task_main, NULL);
}

static void camera_stop(void)
{
    g_run = false;
    sem_post(&g_glue_sem);
    sem_post(&g_task_sem);
    pthread_join(g_glue, NULL);
    pthread_join(g_task, NULL);
}

static ss_wake_state_t state_now(char *reason, size_t n)
{
    pthread_mutex_lock(&g_mx);
    ss_wake_state_t s = g_w.state;
    if (reason) snprintf(reason, n, "%s", g_w.reason);
    pthread_mutex_unlock(&g_mx);
    return s;
}

/* waits up to ms for connected or failed */
static ss_wake_state_t wait_settled(int ms, char *reason, size_t n)
{
    for (int i = 0; i < ms / 50; i++) {
        ss_wake_state_t s = state_now(reason, n);
        if (s == SS_WAKE_CONNECTED || s == SS_WAKE_FAILED) return s;
        usleep(50000);
    }
    return state_now(reason, n);
}

static size_t held_bytes(void)
{
    struct mallinfo2 m = mallinfo2();
    return m.uordblks;
}

/* ---------- the portal's publisher (plain MQTT on the broker's local listener) ---------- */

static int g_pub = -1;

static int portal_connect(int port, const char *user, const char *pass)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) { perror("portal connect"); return -1; }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    MQTTPacket_connectData d = MQTTPacket_connectData_initializer;
    d.MQTTVersion = 4;
    d.clientID.cstring = "portal-test";
    d.keepAliveInterval = 120;
    d.cleansession = 1;
    d.username.cstring = (char *)user;
    d.password.cstring = (char *)pass;
    unsigned char buf[256];
    int len = MQTTSerialize_connect(buf, sizeof(buf), &d);
    if (write(s, buf, (size_t)len) != len) return -1;
    if (read(s, buf, 4) != 4 || buf[0] != 0x20 || buf[3] != 0) { fprintf(stderr, "portal: CONNACK refused\n"); return -1; }
    g_pub = s;
    return 0;
}

/* publishes; returns the time just before it was sent */
static uint64_t portal_publish(const char *topic, const char *payload)
{
    unsigned char buf[512];
    MQTTString t = MQTTString_initializer;
    t.cstring = (char *)topic;
    int len = MQTTSerialize_publish(buf, sizeof(buf), 0, 0, 0, 0, t, (unsigned char *)payload, (int)strlen(payload));
    uint64_t at = mono_us();
    if (write(g_pub, buf, (size_t)len) != len) perror("publish");
    return at;
}

static int posts_since(int from) { return g_nposts - from; }

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* ---------- scenarios ---------- */

static int run_connect(char **av)
{
    const char *expect = av[7];
    size_t before = held_bytes();
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], av[6]);
    char reason[SS_WAKE_REASON_LEN];
    uint64_t t0 = mono_us();
    ss_wake_state_t s = wait_settled(25000, reason, sizeof(reason));
    uint64_t took = (mono_us() - t0) / 1000u;
    if (strcmp(expect, "connected") == 0) {
        CHECK(s == SS_WAKE_CONNECTED, "connected and subscribed in %llu ms (state %s %s)", (unsigned long long)took,
              ss_wake_state_name(s), reason);
        CHECK(g_notices == 1, "one notice (the check-in that tells the portal)");
        usleep(500000);
        size_t during = held_bytes();
        printf("        memory held while connected: %zu bytes (heap, the client, TLS and the parsed roots)\n", during - before);
    } else {
        CHECK(s == SS_WAKE_FAILED && strncmp(reason, expect, strlen(expect)) == 0, "failed: \"%s\" (%llu ms)", reason,
              (unsigned long long)took);
        CHECK(strlen(reason) <= SS_WAKE_REASON_MAX, "reason at most 100 characters");
        CHECK(g_notices == 1, "one notice");
        /* no try again before 5 s */
        int c0 = g_notices;
        usleep(3000000);
        CHECK(state_now(NULL, 0) == SS_WAKE_FAILED && g_notices == c0, "still failed, no new notice while waiting to retry");
    }
    camera_stop();
    return 0;
}

static int run_wakes(char **av)
{
    const char *topic = av[6];
    size_t before = held_bytes();
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], topic);
    char reason[SS_WAKE_REASON_LEN];
    ss_wake_state_t s = wait_settled(25000, reason, sizeof(reason));
    CHECK(s == SS_WAKE_CONNECTED, "camera connected (%s %s)", ss_wake_state_name(s), reason);
    if (s != SS_WAKE_CONNECTED) { camera_stop(); return 1; }
    if (portal_connect(atoi(av[7]), av[8], av[9]) != 0) { CHECK(0, "portal publisher connected"); camera_stop(); return 1; }
    usleep(1500000);
    size_t during = held_bytes();

    /* 1. timing: 20 wakes, 2.5 s apart (more than the 2 s gap) */
    printf("== wake to check-in: 20 wakes, the portal's publish to the start of the check-in ==\n");
    g_checkin_ms = 300;
    uint64_t lat[20];
    int ok_each = 0;
    for (int i = 0; i < 20; i++) {
        int from = g_nposts;
        uint64_t at = portal_publish(topic, "{\"v\":1}");
        for (int k = 0; k < 200 && posts_since(from) == 0; k++) usleep(5000);
        if (posts_since(from) == 1) { lat[ok_each++] = g_posts_us[from] - at; }
        usleep(2500000 - 5000);
        if (posts_since(from) != 1) printf("        wake %d: %d check-ins\n", i + 1, posts_since(from));
    }
    CHECK(ok_each == 20, "every wake gave exactly one check-in (%d of 20)", ok_each);
    if (ok_each) {
        qsort(lat, (size_t)ok_each, sizeof(lat[0]), cmp_u64);
        uint64_t sum = 0;
        for (int i = 0; i < ok_each; i++) sum += lat[i];
        printf("        wake to check-in: median %.1f ms, mean %.1f ms, fastest %.1f ms, slowest %.1f ms\n",
               lat[ok_each / 2] / 1000.0, (double)sum / ok_each / 1000.0, lat[0] / 1000.0, lat[ok_each - 1] / 1000.0);
        CHECK(lat[ok_each - 1] < 1000000u, "every one within 1 second (slowest %.1f ms)", lat[ok_each - 1] / 1000.0);
    }

    /* 2. a burst of 5 wakes sent together: one check-in (and one after, if any arrived during it) */
    printf("== bursts and a wake during a check-in ==\n");
    int from = g_nposts;
    uint64_t at = 0;
    for (int i = 0; i < 5; i++) { uint64_t t = portal_publish(topic, "{\"v\":1}"); if (!at) at = t; }
    usleep(4000000);
    int n = posts_since(from);
    CHECK(n >= 1 && n <= 2, "5 wakes at once: %d check-in(s), at most one plus one after it", n);
    if (n == 2) CHECK(g_posts_us[from + 1] - g_posts_us[from] >= 2000000u, "the one after came 2 s after the first");

    /* 3. a wake during a check-in (a slow 1.5 s check-in): exactly one more, 2 s after the first started */
    g_checkin_ms = 1500;
    usleep(2500000);
    from = g_nposts;
    portal_publish(topic, "{\"v\":1}");
    for (int k = 0; k < 200 && posts_since(from) == 0; k++) usleep(5000);
    usleep(500000);                                  /* half way through the check-in */
    portal_publish(topic, "{\"v\":1}");
    usleep(100000);
    portal_publish(topic, "{\"v\":1}");              /* and another, same check-in */
    usleep(5000000);
    n = posts_since(from);
    CHECK(n == 2, "wakes during a check-in: one more after it (%d check-ins)", n);
    if (n == 2) {
        uint64_t gap = g_posts_us[from + 1] - g_posts_us[from];
        CHECK(gap >= 2000000u && gap < 2400000u, "the second 2 s after the first started (%.0f ms)", gap / 1000.0);
    }
    g_checkin_ms = 300;

    /* 4. payloads: the content is never read */
    printf("== payloads and topics ==\n");
    const char *payloads[] = { "", "{\"v\":1}", "{\"type\":\"reboot\",\"id\":\"x\"}", "not json at all" };
    for (int i = 0; i < 4; i++) {
        usleep(2500000);
        from = g_nposts;
        portal_publish(topic, payloads[i]);
        usleep(1500000);
        CHECK(posts_since(from) == 1, "payload \"%s\": one check-in, nothing else", payloads[i]);
    }
    /* another camera's topic: this camera is not subscribed, nothing happens */
    usleep(2500000);
    from = g_nposts;
    portal_publish("ss/00000000-0000-0000-0000-000000000000/wake", "{\"v\":1}");
    usleep(1500000);
    CHECK(posts_since(from) == 0, "a wake for another camera: no check-in here");
    CHECK(ss_wake_mqtt_heard_count() >= 30, "messages heard on the topic: %u", ss_wake_mqtt_heard_count());
    char r2[SS_WAKE_REASON_LEN];
    CHECK(state_now(r2, sizeof(r2)) == SS_WAKE_CONNECTED && g_notices == 1, "still connected after %d wakes, one notice in all",
          (int)ss_wake_mqtt_heard_count());

    /* 5. memory, and a clean stop */
    printf("== memory ==\n");
    printf("        held while connected: %zu bytes\n", during - before);
    pthread_mutex_lock(&g_mx);
    g_enabled = false;   /* set_wake enabled false */
    pthread_mutex_unlock(&g_mx);
    sem_post(&g_glue_sem);
    usleep(1500000);
    CHECK(state_now(NULL, 0) == SS_WAKE_OFF && ss_wake_mqtt_link(NULL, 0) == SS_WAKE_LINK_NONE, "set_wake off: disconnected, off");
    CHECK(g_notices == 2, "a notice when it left connected");
    size_t off1 = held_bytes();
    /* 5 more rounds of set_wake on (a new generation) and off: nothing kept from each */
    for (int i = 0; i < 5; i++) {
        pthread_mutex_lock(&g_mx); g_gen++; g_enabled = true; pthread_mutex_unlock(&g_mx);
        sem_post(&g_glue_sem);
        wait_settled(15000, NULL, 0);
        pthread_mutex_lock(&g_mx); g_enabled = false; pthread_mutex_unlock(&g_mx);
        sem_post(&g_glue_sem);
        for (int k = 0; k < 40 && state_now(NULL, 0) != SS_WAKE_OFF; k++) usleep(50000);
        usleep(300000);
    }
    size_t off6 = held_bytes();
    /* glibc keeps a little per thread it has seen (each try is a new task); leaks are checked
     * under valgrind instead (wake_e2e.sh, "rounds") */
    printf("        heap in use after 1 round: %zu bytes, after 6 rounds: %zu bytes (glibc's own per-thread\n"
           "        bookkeeping; valgrind finds nothing lost, see \"rounds\")\n", off1 - before, off6 - before);
    camera_stop();
    size_t after = held_bytes();
    printf("        held after stopping: %zd bytes (the test's own: the roots read from file and the threads)\n",
           (ssize_t)(after - before));
    close(g_pub);
    return 0;
}

static int run_lost(char **av)
{
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], av[6]);
    char reason[SS_WAKE_REASON_LEN];
    CHECK(wait_settled(25000, reason, sizeof(reason)) == SS_WAKE_CONNECTED, "connected");
    const char *stop = getenv("WAKE_BROKER_STOP"), *start = getenv("WAKE_BROKER_START");
    if (!stop || !start || system(stop) != 0) { CHECK(0, "broker stopped"); camera_stop(); return 1; }
    uint64_t t0 = mono_us();
    ss_wake_state_t s = SS_WAKE_CONNECTED;
    for (int i = 0; i < 200 && s == SS_WAKE_CONNECTED; i++) { usleep(50000); s = state_now(reason, sizeof(reason)); }
    CHECK(s == SS_WAKE_FAILED && strcmp(reason, SS_WAKE_WHY_LOST) == 0, "broker stopped: failed \"%s\" in %.0f ms", reason,
          (mono_us() - t0) / 1000.0);
    CHECK(g_notices == 2, "a notice (the portal goes back to 10 s check-ins)");
    usleep(1000000);
    if (system(start) != 0) { CHECK(0, "broker started"); camera_stop(); return 1; }
    uint64_t t1 = mono_us();
    s = SS_WAKE_FAILED;
    for (int i = 0; i < 400 && s != SS_WAKE_CONNECTED; i++) { usleep(50000); s = state_now(reason, sizeof(reason)); }
    double back = (mono_us() - t0) / 1000.0;
    CHECK(s == SS_WAKE_CONNECTED, "connected again %.1f s after the drop (the 5 s back-off; broker back after %.1f s)",
          back / 1000.0, (t1 - t0) / 1e6);
    CHECK(back >= 5000 && back < 9000, "retried after the 5 s step");
    CHECK(g_notices == 3, "a notice when connected again");
    camera_stop();
    return 0;
}

/* someone else logs in with the camera's client id and a wrong key ($WAKE_INTRUDER). Some brokers
 * (NanoMQ 0.25.7) drop the camera's own connection for it; either way the camera must be connected
 * again after its back-off */
static int run_takeover(char **av)
{
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], av[6]);
    char reason[SS_WAKE_REASON_LEN];
    CHECK(wait_settled(25000, reason, sizeof(reason)) == SS_WAKE_CONNECTED, "connected");
    const char *intruder = getenv("WAKE_INTRUDER");
    if (!intruder) { CHECK(0, "WAKE_INTRUDER set"); camera_stop(); return 1; }
    int n0 = g_notices;
    if (system(intruder) != 0) { /* the refused login itself fails, as it should */ }
    bool dropped = false;
    for (int i = 0; i < 40; i++) {
        usleep(50000);
        if (state_now(NULL, 0) != SS_WAKE_CONNECTED || g_notices != n0) { dropped = true; break; }
    }
    char r2[SS_WAKE_REASON_LEN];
    state_now(r2, sizeof(r2));
    printf("        a refused login with the camera's client id %s the camera's connection%s%s\n",
           dropped ? "dropped" : "did not drop", dropped ? ": " : "", dropped ? r2 : "");
    ss_wake_state_t s = SS_WAKE_FAILED;
    for (int i = 0; i < 300 && s != SS_WAKE_CONNECTED; i++) { usleep(50000); s = state_now(NULL, 0); }
    CHECK(s == SS_WAKE_CONNECTED, "connected again after the back-off (fails safe)");
    camera_stop();
    return 0;
}

/* for valgrind: connect, 3 wakes, 6 rounds of off and on, stop; everything must be freed */
static int run_rounds(char **av)
{
    const char *topic = av[6];
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], topic);
    char reason[SS_WAKE_REASON_LEN];
    CHECK(wait_settled(60000, reason, sizeof(reason)) == SS_WAKE_CONNECTED, "connected (%s)", reason);
    if (portal_connect(atoi(av[7]), av[8], av[9]) != 0) { CHECK(0, "portal publisher connected"); camera_stop(); return 1; }
    for (int i = 0; i < 3; i++) { portal_publish(topic, "{\"v\":1}"); usleep(2500000); }
    CHECK(g_nposts == 3, "3 wakes, 3 check-ins (%d)", g_nposts);
    int rounds = 0;
    for (int i = 0; i < 6; i++) {
        pthread_mutex_lock(&g_mx); g_enabled = false; pthread_mutex_unlock(&g_mx);
        sem_post(&g_glue_sem);
        for (int k = 0; k < 100 && state_now(NULL, 0) != SS_WAKE_OFF; k++) usleep(50000);
        pthread_mutex_lock(&g_mx); g_gen++; g_enabled = true; pthread_mutex_unlock(&g_mx);
        sem_post(&g_glue_sem);
        if (wait_settled(60000, NULL, 0) == SS_WAKE_CONNECTED) rounds++;
    }
    CHECK(rounds == 6, "6 rounds of set_wake off and on, connected each time (%d)", rounds);
    camera_stop();
    close(g_pub);
    free(g_ca);
    return 0;
}

/* connected with another camera's topic: the broker's access list delivers it nothing */
static int run_foreign(char **av)
{
    const char *topic = av[6];
    camera_start(av[1], av[2], atoi(av[3]), av[4], av[5], topic);
    char reason[SS_WAKE_REASON_LEN];
    ss_wake_state_t s = wait_settled(25000, reason, sizeof(reason));
    printf("        the broker answered the subscription to %s: %s\n", topic, ss_wake_state_name(s));
    if (portal_connect(atoi(av[7]), av[8], av[9]) != 0) { CHECK(0, "portal publisher connected"); camera_stop(); return 1; }
    usleep(500000);
    int from = g_nposts;
    for (int i = 0; i < 3; i++) { portal_publish(topic, "{\"v\":1}"); usleep(300000); }
    usleep(1500000);
    CHECK(posts_since(from) == 0 && ss_wake_mqtt_heard_count() == 0,
          "3 wakes for that camera: nothing delivered here, no check-in (the access list holds)");
    camera_stop();
    close(g_pub);
    return 0;
}

/* ---------- us-v4.3.1-14: a wake server that stalls (no broker needed) ---------- */

/* accepts one connection and then either says nothing ("silent") or starts a TLS record and sends
 * one byte of it every 4 s ("trickle"), each byte inside the 10 s read time-out */
static volatile int g_stall_port;
static volatile bool g_stall_run = true;
static const char *g_stall_kind;

static void *stall_server(void *arg)
{
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(srv, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(srv, 4) != 0) { perror("stall server"); exit(2); }
    socklen_t al = sizeof(a);
    getsockname(srv, (struct sockaddr *)&a, &al);
    g_stall_port = ntohs(a.sin_port);
    while (g_stall_run) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) continue;
        if (strcmp(g_stall_kind, "trickle") == 0) {
            static const uint8_t head[] = { 0x16, 0x03, 0x03, 0x3f, 0xff, 0x02 };   /* a ServerHello record, 16 KB long */
            for (size_t i = 0; g_stall_run; i++) {
                uint8_t b = i < sizeof(head) ? head[i] : 0x00;
                if (send(c, &b, 1, MSG_NOSIGNAL) != 1) break;
                for (int k = 0; k < 40 && g_stall_run; k++) usleep(100000);   /* 4 s */
            }
        } else {
            char buf[256];
            while (g_stall_run && recv(c, buf, sizeof(buf), 0) > 0) { }
        }
        close(c);
    }
    close(srv);
    return NULL;
}

/* wake_e2e stall <ca> <silent|trickle> */
static int run_stall(char **av)
{
    g_stall_kind = av[2];
    pthread_t srv;
    pthread_create(&srv, NULL, stall_server, NULL);
    while (!g_stall_port) usleep(10000);
    uint64_t t0 = mono_us();
    camera_start(av[1], "localhost", g_stall_port, "6f1c2a7e-0b3d-4c55-9a71-3c2e8d9f1a20", "k", "ss/6f1c2a7e-0b3d-4c55-9a71-3c2e8d9f1a20/wake");
    char reason[SS_WAKE_REASON_LEN];
    ss_wake_state_t s = wait_settled(MS_NETWORK_HANDSHAKE_MAX_MS + 15000, reason, sizeof(reason));
    double took = (mono_us() - t0) / 1e6;
    CHECK(s == SS_WAKE_FAILED, "a %s server: failed \"%s\" after %.1f s (the handshake's limit is %d s)", av[2], reason, took,
          MS_NETWORK_HANDSHAKE_MAX_MS / 1000);
    CHECK(took <= MS_NETWORK_HANDSHAKE_MAX_MS / 1000.0 + 5.0, "within the handshake's limit");
    /* the next try is under way (the back-off is 5 s): stopping waits only for the step it is in */
    usleep(7000000);
    uint64_t t1 = mono_us();
    camera_stop();
    double stop = (mono_us() - t1) / 1e6;
    CHECK(stop <= SS_WAKE_STOP_MS / 1000.0 + 1.0, "stopping the wake during a stalled try took %.1f s (at most %d s)", stop,
          SS_WAKE_STOP_MS / 1000);
    CHECK(ss_wake_mqtt_abandoned() == 0, "no client had to be left to its task");
    g_stall_run = false;
    pthread_cancel(srv);
    pthread_join(srv, NULL);
    return 0;
}

int main(int ac, char **av)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* one heap for every thread, so mallinfo2() sees the MQTT client's task as well */
    mallopt(M_ARENA_MAX, 1);
    int r = 2;
    if (ac == 9 && strcmp(av[1], "connect") == 0) r = run_connect(av + 1);
    else if (ac == 11 && strcmp(av[1], "wakes") == 0) r = run_wakes(av + 1);
    else if (ac == 8 && strcmp(av[1], "lost") == 0) r = run_lost(av + 1);
    else if (ac == 11 && strcmp(av[1], "foreign") == 0) r = run_foreign(av + 1);
    else if (ac == 11 && strcmp(av[1], "rounds") == 0) r = run_rounds(av + 1);
    else if (ac == 8 && strcmp(av[1], "takeover") == 0) r = run_takeover(av + 1);
    else if (ac == 4 && strcmp(av[1], "stall") == 0) r = run_stall(av + 1);
    else {
        fprintf(stderr, "usage: see the top of wake_e2e.c\n");
        return 2;
    }
    if (r == 0 && failures == 0) printf("  (%d checks passed)\n", checks);
    else printf("  %d of %d checks FAILED\n", failures, checks);
    return failures ? 1 : r;
}
