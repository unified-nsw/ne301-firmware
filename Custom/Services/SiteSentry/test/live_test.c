/*
 * SiteSentry fork: host-side tests for live_stream (us-v4.3.1-6), the pure part (ss_live.c):
 * reading the command, the URL and key checks, masking, the power gate, and the state machine
 * (the timer, replacing a running stream, stop, failures). Not part of the firmware.
 */
#include <stdio.h>
#include <string.h>
#include "ss_live.h"
#include "ss_proto.h"

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); printf(__VA_ARGS__); printf("  (line %d)\n", __LINE__); } } while (0)

static bool parse(const char *json, ss_live_stream_cmd_t *out, char *reason)
{
    cJSON *o = cJSON_Parse(json);
    reason[0] = '\0';
    bool ok = ss_parse_live_stream(o, out, reason, 64);
    cJSON_Delete(o);
    return ok;
}

static void test_parse(void)
{
    printf("== live_stream: reading the command ==\n");
    ss_live_stream_cmd_t c;
    char why[64];

    CHECK(parse("{\"type\":\"live_stream\",\"url\":\"rtmps://video.unifiedsec.com.au:1936/live\","
                "\"key\":\"cam-7f3a?user=cam&pass=0123456789abcdef\",\"duration_s\":120}", &c, why), "brief example: %s", why);
    CHECK(!c.stop && c.tls && c.duration_s == 120, "brief example fields");
    CHECK(strcmp(c.url, "rtmps://video.unifiedsec.com.au:1936/live") == 0, "url kept");
    CHECK(strcmp(c.key, "cam-7f3a?user=cam&pass=0123456789abcdef") == 0, "key kept");

    CHECK(parse("{\"url\":\"rtmp://video.unifiedsec.com.au/live\",\"key\":\"cam1\"}", &c, why) && !c.tls, "rtmp:// without a port");
    CHECK(c.duration_s == SS_STREAM_DURATION_DEFAULT_S, "duration left out: 120");
    CHECK(parse("{\"url\":\"rtmp://10.0.0.5:1935/live/\",\"key\":\"cam1\",\"duration_s\":null}", &c, why), "trailing slash, IP address, duration null");
    CHECK(parse("{\"stop\":true}", &c, why) && c.stop, "stop");
    CHECK(parse("{\"stop\":true,\"url\":\"bad\"}", &c, why) && c.stop, "stop ignores url and key");
    CHECK(!parse("{\"stop\":false}", &c, why), "stop false with no url is a start without a url");
    CHECK(strcmp(why, "url must be rtmp:// or rtmps://, host and app only") == 0, "reason: %s", why);
    CHECK(!parse("{\"stop\":\"yes\"}", &c, why) && strcmp(why, "stop must be true or false") == 0, "stop not a bool: %s", why);
    CHECK(!parse("[]", &c, why), "not an object");

    /* durations */
    const char *dur_ok[] = { "30", "31", "599", "600", "120.0" };
    const char *dur_bad[] = { "29", "0", "601", "30.5", "-1", "\"60\"", "true", "1e9" };
    char buf[256];
    for (size_t i = 0; i < sizeof(dur_ok) / sizeof(dur_ok[0]); i++) {
        snprintf(buf, sizeof(buf), "{\"url\":\"rtmp://h/live\",\"key\":\"k\",\"duration_s\":%s}", dur_ok[i]);
        CHECK(parse(buf, &c, why), "duration %s accepted", dur_ok[i]);
    }
    for (size_t i = 0; i < sizeof(dur_bad) / sizeof(dur_bad[0]); i++) {
        snprintf(buf, sizeof(buf), "{\"url\":\"rtmp://h/live\",\"key\":\"k\",\"duration_s\":%s}", dur_bad[i]);
        CHECK(!parse(buf, &c, why) && strcmp(why, "duration_s must be 30 to 600") == 0, "duration %s refused: %s", dur_bad[i], why);
    }

    /* URLs */
    const char *url_ok[] = {
        "rtmps://video.unifiedsec.com.au:1936/live", "rtmp://video.unifiedsec.com.au/live",
        "rtmp://a/b", "rtmps://h:1/live_2-x.y", "rtmps://h:65535/live/", "rtmp://192.168.1.10:1935/live",
    };
    const char *url_bad[] = {
        "", "video.unifiedsec.com.au/live", "http://h/live", "RTMP://h/live", "rtmpt://h/live", "rtmp://",
        "rtmp:///live", "rtmp://h", "rtmp://h/", "rtmp://h:/live", "rtmp://h:0/live", "rtmp://h:65536/live",
        "rtmp://h:123456/live", "rtmp://h:1a/live", "rtmp://h/live/cam", "rtmp://h/live?x=1", "rtmp://u:p@h/live",
        "rtmp://-h/live", "rtmp://.h/live", "rtmp://h/li ve", "rtmp://h/live#x", "rtmp://h_x/live", " rtmp://h/live",
    };
    for (size_t i = 0; i < sizeof(url_ok) / sizeof(url_ok[0]); i++) CHECK(ss_live_url_ok(url_ok[i], NULL), "url ok: %s", url_ok[i]);
    for (size_t i = 0; i < sizeof(url_bad) / sizeof(url_bad[0]); i++) CHECK(!ss_live_url_ok(url_bad[i], NULL), "url refused: '%s'", url_bad[i]);
    bool tls = false;
    CHECK(ss_live_url_ok("rtmps://h/live", &tls) && tls, "rtmps sets tls");
    CHECK(ss_live_url_ok("rtmp://h/live", &tls) && !tls, "rtmp clears tls");
    /* length: 200 bytes accepted, 201 refused */
    char longu[260];
    strcpy(longu, "rtmp://");
    size_t n = strlen(longu);
    while (n < 200 - 5) longu[n++] = 'a';
    memcpy(longu + n, "/live", 6);
    CHECK(strlen(longu) == 200 && ss_live_url_ok(longu, NULL), "200 byte url accepted");
    memmove(longu + 1, longu, strlen(longu) + 1);
    memcpy(longu, "rtmp://a", 8);
    CHECK(strlen(longu) == 201 && !ss_live_url_ok(longu, NULL), "201 byte url refused");
    snprintf(buf, sizeof(buf), "{\"url\":\"ftp://h/live\",\"key\":\"k\"}");
    CHECK(!parse(buf, &c, why) && strcmp(why, "url must be rtmp:// or rtmps://, host and app only") == 0, "bad url reason");
    CHECK(!parse("{\"url\":5,\"key\":\"k\"}", &c, why), "url not text");

    /* keys */
    char key[300];
    memset(key, 'k', 255); key[255] = '\0';
    CHECK(ss_live_key_ok(key), "255 byte key accepted");
    memset(key, 'k', 256); key[256] = '\0';
    CHECK(!ss_live_key_ok(key), "256 byte key refused");
    CHECK(!ss_live_key_ok(""), "empty key refused");
    CHECK(!ss_live_key_ok("cam 1"), "space refused");
    CHECK(!ss_live_key_ok("cam/1"), "slash refused");
    CHECK(!ss_live_key_ok("cam\t1"), "tab refused");
    CHECK(!ss_live_key_ok("cam\x7f"), "DEL refused");
    CHECK(!ss_live_key_ok("caf\xc3\xa9"), "non-ASCII refused");
    CHECK(ss_live_key_ok("cam-7f3a?user=cam&pass=AbC_-.~!$'()*+,;=:@%20"), "URL-safe punctuation accepted");
    CHECK(!parse("{\"url\":\"rtmp://h/live\",\"key\":\"a b\"}", &c, why) &&
          strcmp(why, "key must be 1 to 255 printable characters, no space or /") == 0, "bad key reason: %s", why);
    CHECK(!parse("{\"url\":\"rtmp://h/live\"}", &c, why), "key left out");
    CHECK(!parse("{\"url\":\"rtmp://h/live\",\"key\":null}", &c, why), "key null");
    printf("  reason lengths: every reason fits 63 characters\n");
    const char *reasons[] = { SS_LIVE_WHY_BATTERY, SS_LIVE_WHY_LOW_POWER, SS_LIVE_WHY_INSTALLER, SS_LIVE_WHY_UNREACHED,
        SS_LIVE_WHY_CERT, SS_LIVE_WHY_REFUSED, SS_LIVE_WHY_LOST, SS_LIVE_WHY_MEMORY, SS_LIVE_WHY_VIDEO,
        SS_LIVE_WHY_STOPPED, SS_LIVE_WHY_FAILED, "url must be rtmp:// or rtmps://, host and app only",
        "key must be 1 to 255 printable characters, no space or /" };
    for (size_t i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++)
        CHECK(strlen(reasons[i]) < SS_LIVE_REASON_LEN && strlen(reasons[i]) < SS_REASON_LEN, "reason fits: %s", reasons[i]);
}

static void test_reply(void)
{
    printf("== live_stream: in a portal reply ==\n");
    const char *body = "{\"ok\":true,\"commands\":["
        "{\"id\":\"l-1\",\"type\":\"live_stream\",\"url\":\"rtmps://video.unifiedsec.com.au:1936/live\","
        "\"key\":\"cam-7f3a?user=cam&pass=tok\",\"duration_s\":300},"
        "{\"id\":\"l-2\",\"type\":\"live_stream\",\"stop\":true},"
        "{\"id\":\"l-3\",\"type\":\"live_stream\",\"url\":\"rtmps://video.unifiedsec.com.au:1936/live\",\"key\":\"a/b\"},"
        "{\"id\":\"l-4\",\"type\":\"live_stream\"}]}";
    ss_command_t cmds[8];
    int n = ss_parse_reply(body, strlen(body), cmds, 8);
    CHECK(n == 4, "four commands read (%d)", n);
    CHECK(cmds[0].type == SS_CMD_LIVE_STREAM && cmds[0].valid && cmds[0].u.live_stream.duration_s == 300 &&
          cmds[0].u.live_stream.tls, "start read");
    CHECK(cmds[1].type == SS_CMD_LIVE_STREAM && cmds[1].valid && cmds[1].u.live_stream.stop, "stop read");
    CHECK(cmds[2].type == SS_CMD_LIVE_STREAM && !cmds[2].valid, "bad key refused with a reason: %s", cmds[2].reason);
    CHECK(!cmds[3].valid && strcmp(cmds[3].reason, "url must be rtmp:// or rtmps://, host and app only") == 0, "no url: %s", cmds[3].reason);
    printf("  sizeof(ss_command_t) = %zu bytes (8 per reply, from the heap)\n", sizeof(ss_command_t));
    CHECK(sizeof(ss_command_t) <= 1024, "a command stays under 1 KB");
}

static bool has(const char *s, const char *t) { return strstr(s, t) != NULL; }

static void test_mask(void)
{
    printf("== live_stream: the address in the log, secrets hidden ==\n");
    char out[SS_LIVE_FULL_MAX];
    ss_live_mask("rtmps://video.unifiedsec.com.au:1936/live", "cam-7f3a?user=cam&pass=s3cr3tT0k3n", out, sizeof(out));
    CHECK(strcmp(out, "rtmps://video.unifiedsec.com.au:1936/live/cam-7f3a?user=cam&pass=***") == 0, "portal style: %s", out);
    CHECK(!has(out, "s3cr3t"), "token not in the log line");
    ss_live_mask("rtmp://h/live/", "cam?pass=x&user=bob&token=abc&flag", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live/cam?pass=***&user=bob&token=***&***") == 0, "every value but user hidden: %s", out);
    ss_live_mask("rtmp://h/live", "plainSecretKey", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live/***") == 0, "a stock stream key is hidden whole: %s", out);
    ss_live_mask("rtmp://h/live", "", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live") == 0, "no key: %s", out);
    ss_live_mask("rtmp://h/live", "cam?", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live/cam?") == 0, "empty query: %s", out);
    ss_live_mask("rtmp://h/live", "cam?pass=", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live/cam?pass=***") == 0, "empty pass: %s", out);
    ss_live_mask("rtmp://h/live", "cam?username=a", out, sizeof(out));
    CHECK(strcmp(out, "rtmp://h/live/cam?username=***") == 0, "only user exactly is shown: %s", out);
    ss_live_mask(NULL, NULL, out, sizeof(out));
    CHECK(out[0] == '\0', "NULLs give an empty line");
    char small[20];
    ss_live_mask("rtmps://video.unifiedsec.com.au:1936/live", "cam?user=cam&pass=tok", small, sizeof(small));
    CHECK(strlen(small) == 19 && !has(small, "tok"), "cut to the buffer: %s", small);
    /* the worst case fits the buffer the camera uses */
    char key[SS_LIVE_KEY_MAX + 1], url[SS_LIVE_URL_MAX + 1];
    memset(key, 'p', SS_LIVE_KEY_MAX); key[SS_LIVE_KEY_MAX] = '\0'; key[0] = '?';
    memset(url, 'u', SS_LIVE_URL_MAX); url[SS_LIVE_URL_MAX] = '\0';
    ss_live_mask(url, key, out, sizeof(out));
    CHECK(strlen(out) < sizeof(out) && !has(out, "ppp"), "longest address masked and terminated");
    /* every printable key: no character of a secret value survives */
    for (int ch = 0x21; ch <= 0x7e; ch++) {
        if (ch == '&' || ch == '=' || ch == '?' || ch == '/') continue;
        char k[64];
        snprintf(k, sizeof(k), "cam?user=cam&pass=%c%c%cZZ", ch, ch, ch);
        ss_live_mask("rtmp://h/live", k, out, sizeof(out));
        CHECK(!has(out, "ZZ"), "pass hidden with '%c'", ch);
    }
}

static void test_gate(void)
{
    printf("== live_stream: the power gate (as detect mode) ==\n");
    CHECK(ss_live_gate(SS_POWER_MAINS, true) == NULL, "mains, Full speed: allowed");
    CHECK(ss_live_gate(SS_POWER_SOLAR, true) == NULL, "solar, Full speed: allowed");
    CHECK(ss_live_gate(SS_POWER_BATTERY, true) && strcmp(ss_live_gate(SS_POWER_BATTERY, true), SS_LIVE_WHY_BATTERY) == 0, "battery refused");
    CHECK(ss_live_gate(SS_POWER_UNKNOWN, true) && strcmp(ss_live_gate(SS_POWER_UNKNOWN, true), SS_LIVE_WHY_BATTERY) == 0, "unknown refused");
    CHECK(ss_live_gate(SS_POWER_MAINS, false) && strcmp(ss_live_gate(SS_POWER_MAINS, false), SS_LIVE_WHY_LOW_POWER) == 0, "low power mode refused");
    CHECK(ss_live_gate(SS_POWER_BATTERY, false) && strcmp(ss_live_gate(SS_POWER_BATTERY, false), SS_LIVE_WHY_BATTERY) == 0, "battery said first");
    /* every override against every hardware reading, as detect mode */
    ss_power_t hw[] = { SS_POWER_UNKNOWN, SS_POWER_BATTERY, SS_POWER_MAINS };
    ss_power_override_t ov[] = { SS_POWER_OVERRIDE_AUTO, SS_POWER_OVERRIDE_MAINS, SS_POWER_OVERRIDE_BATTERY, SS_POWER_OVERRIDE_SOLAR };
    for (size_t i = 0; i < 3; i++) for (size_t j = 0; j < 4; j++) {
        ss_power_t e = ss_power_effective(hw[i], ov[j]);
        CHECK((ss_live_gate(e, true) == NULL) == ss_power_allows_detect(e), "gate equals detect mode's (hw %d, override %d)", (int)hw[i], (int)ov[j]);
    }
}

static ss_live_stream_cmd_t start_cmd(const char *url, const char *key, uint16_t d)
{
    ss_live_stream_cmd_t c;
    memset(&c, 0, sizeof(c));
    strcpy(c.url, url);
    strcpy(c.key, key);
    c.tls = strncmp(url, "rtmps", 5) == 0;
    c.duration_s = d;
    return c;
}

static bool zero(const char *p, size_t n) { for (size_t i = 0; i < n; i++) if (p[i]) return false; return true; }

static void test_states(void)
{
    printf("== live_stream: timer, replace, stop and failures ==\n");
    ss_live_t l;
    ss_live_job_t job;
    ss_live_init(&l);
    CHECK(l.state == SS_LIVE_OFF && strcmp(ss_live_state_name(l.state), "off") == 0, "starts off");
    CHECK(ss_live_step(&l, 1000, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING, "nothing to do when off");

    /* start, connect, on */
    ss_live_stream_cmd_t a = start_cmd("rtmps://v/live", "cam?user=cam&pass=A", 60);
    ss_live_request(&l, &a, 10000);
    CHECK(l.state == SS_LIVE_STARTING && strcmp(ss_live_state_name(l.state), "starting") == 0, "starting");
    CHECK(l.until_ms == 70000, "timer: 60 s from the command");
    CHECK(ss_live_step(&l, 10100, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_CONNECT, "connect");
    CHECK(strcmp(job.url, "rtmps://v/live") == 0 && strcmp(job.key, "cam?user=cam&pass=A") == 0 && job.tls, "job has the address");
    CHECK(!ss_live_take_notify(&l), "no check-in for starting");
    ss_live_result(&l, job.gen, true, NULL);
    CHECK(l.state == SS_LIVE_ON && strcmp(ss_live_state_name(l.state), "on") == 0, "on");
    CHECK(ss_live_take_notify(&l), "check-in when on");
    CHECK(!ss_live_take_notify(&l), "only once");
    CHECK(ss_live_step(&l, 20000, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING && l.state == SS_LIVE_ON, "streaming");

    /* a drop and a reconnect by the RTMP service */
    CHECK(ss_live_step(&l, 21000, NULL, SS_LIVE_LINK_CONNECTING, &job) == SS_LIVE_DO_NOTHING && l.state == SS_LIVE_STARTING, "reconnecting reads starting");
    CHECK(ss_live_step(&l, 22000, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING && l.state == SS_LIVE_ON, "back on");
    CHECK(!ss_live_take_notify(&l), "no check-in for a reconnect");

    /* the timer runs out */
    CHECK(ss_live_step(&l, 69999, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING, "1 ms before the end");
    CHECK(ss_live_step(&l, 70000, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "stops at the end");
    CHECK(l.state == SS_LIVE_OFF && l.reason[0] == '\0', "off, not failed");
    CHECK(zero(l.url, sizeof(l.url)) && zero(l.key, sizeof(l.key)), "address forgotten");
    CHECK(ss_live_step(&l, 70250, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING, "then nothing");
    CHECK(!ss_live_take_notify(&l), "no check-in at the end (the portal knows the duration)");

    /* replace while running: new address, timer restarted, reconnect */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    (void)ss_live_take_notify(&l);
    uint32_t g1 = l.gen;
    ss_live_stream_cmd_t b = start_cmd("rtmps://v/live", "cam?user=cam&pass=B", 600);
    ss_live_request(&l, &b, 50000);
    CHECK(l.gen == g1 + 1 && l.until_ms == 650000 && l.state == SS_LIVE_STARTING, "replace: new start, timer 600 s from now");
    CHECK(ss_live_step(&l, 50100, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_CONNECT && strcmp(job.key, "cam?user=cam&pass=B") == 0, "reconnects with the new key");
    ss_live_result(&l, job.gen, true, NULL);
    CHECK(l.state == SS_LIVE_ON && ss_live_take_notify(&l), "on again, check-in");
    CHECK(ss_live_step(&l, 649999, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING, "runs to the new end");
    CHECK(ss_live_step(&l, 650000, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "stops at the new end");

    /* the same address again only restarts the timer */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    uint32_t g2 = l.gen;
    ss_live_request(&l, &a, 40000);
    CHECK(l.gen == g2 && l.until_ms == 100000 && l.state == SS_LIVE_ON, "same address: timer only, still on");
    CHECK(ss_live_step(&l, 40100, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING, "no reconnect");
    CHECK(ss_live_step(&l, 99999, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING, "past the first end");
    CHECK(ss_live_step(&l, 100000, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "stops at the restarted end");

    /* a replace that arrives while the worker connects: the old result is ignored */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    uint32_t old = job.gen;
    ss_live_request(&l, &b, 500);
    ss_live_result(&l, old, true, NULL);
    CHECK(l.state == SS_LIVE_STARTING && !ss_live_take_notify(&l), "stale result ignored");
    CHECK(ss_live_step(&l, 600, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_CONNECT && strcmp(job.key, "cam?user=cam&pass=B") == 0, "connects again with the newer key");
    ss_live_result(&l, old, false, SS_LIVE_WHY_UNREACHED);
    CHECK(l.state == SS_LIVE_STARTING, "a stale failure is ignored too");

    /* stop */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    ss_live_stream_cmd_t stop;
    memset(&stop, 0, sizeof(stop));
    stop.stop = true;
    ss_live_request(&l, &stop, 5000);
    CHECK(l.state == SS_LIVE_OFF && zero(l.key, sizeof(l.key)), "stop: off, key wiped");
    CHECK(ss_live_step(&l, 5100, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "stop disconnects");
    CHECK(ss_live_step(&l, 5350, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING, "then nothing");
    ss_live_request(&l, &stop, 6000);
    CHECK(l.state == SS_LIVE_OFF, "stop when off: still off");

    /* stop while the worker connects */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_request(&l, &stop, 200);
    ss_live_result(&l, job.gen, true, NULL);
    CHECK(l.state == SS_LIVE_OFF && !ss_live_take_notify(&l), "a connect that ends after stop leaves it off");
    CHECK(ss_live_step(&l, 300, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "and disconnects it");

    /* connect fails */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, false, SS_LIVE_WHY_CERT);
    CHECK(l.state == SS_LIVE_FAILED && strcmp(l.reason, SS_LIVE_WHY_CERT) == 0, "failed with the reason");
    CHECK(strcmp(ss_live_state_name(l.state), "failed") == 0, "failed named");
    CHECK(ss_live_take_notify(&l), "check-in when failed");
    CHECK(zero(l.key, sizeof(l.key)), "key wiped after a failure");
    CHECK(ss_live_step(&l, 200, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING && l.state == SS_LIVE_FAILED, "stays failed");
    ss_live_result(&l, job.gen, false, NULL);
    CHECK(l.state == SS_LIVE_FAILED && !ss_live_take_notify(&l), "a late result changes nothing");
    ss_live_request(&l, &a, 1000);
    CHECK(l.state == SS_LIVE_STARTING && l.reason[0] == '\0', "a new start clears the failure");
    CHECK(ss_live_step(&l, 1100, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_CONNECT, "and connects (same address as the failed one)");
    ss_live_result(&l, job.gen, false, NULL);
    CHECK(l.state == SS_LIVE_FAILED && strcmp(l.reason, SS_LIVE_WHY_FAILED) == 0, "a failure without a reason gets one");

    /* the gate closes while streaming (battery), and before connecting */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    (void)ss_live_take_notify(&l);
    CHECK(ss_live_step(&l, 5000, SS_LIVE_WHY_BATTERY, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT, "battery: disconnect");
    CHECK(l.state == SS_LIVE_FAILED && strcmp(l.reason, SS_LIVE_WHY_BATTERY) == 0 && ss_live_take_notify(&l), "failed: battery, check-in");
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    CHECK(ss_live_step(&l, 100, SS_LIVE_WHY_LOW_POWER, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING &&
          l.state == SS_LIVE_FAILED && strcmp(l.reason, SS_LIVE_WHY_LOW_POWER) == 0, "low power before connecting: failed, nothing to stop");

    /* the RTMP service gives up after its reconnects, or the stream is stopped on the web page */
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    (void)ss_live_take_notify(&l);
    CHECK(ss_live_step(&l, 9000, NULL, SS_LIVE_LINK_LOST, &job) == SS_LIVE_DO_DISCONNECT && l.state == SS_LIVE_FAILED &&
          strcmp(l.reason, SS_LIVE_WHY_LOST) == 0 && ss_live_take_notify(&l), "lost: failed, cleaned up, check-in");
    ss_live_init(&l);
    ss_live_request(&l, &a, 0);
    ss_live_step(&l, 100, NULL, SS_LIVE_LINK_NONE, &job);
    ss_live_result(&l, job.gen, true, NULL);
    CHECK(ss_live_step(&l, 9000, NULL, SS_LIVE_LINK_NONE, &job) == SS_LIVE_DO_NOTHING && l.state == SS_LIVE_FAILED &&
          strcmp(l.reason, SS_LIVE_WHY_STOPPED) == 0, "stopped on the camera: failed with that reason");

    /* every duration: stops exactly duration_s after the command */
    for (int d = SS_STREAM_DURATION_MIN_S; d <= SS_STREAM_DURATION_MAX_S; d += 30) {
        ss_live_init(&l);
        ss_live_stream_cmd_t c = start_cmd("rtmp://v/live", "cam?pass=x", (uint16_t)d);
        ss_live_request(&l, &c, 1000);
        ss_live_step(&l, 1000, NULL, SS_LIVE_LINK_NONE, &job);
        ss_live_result(&l, job.gen, true, NULL);
        uint64_t end = 1000 + (uint64_t)d * 1000;
        bool ok = ss_live_step(&l, end - 1, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_NOTHING &&
                  ss_live_step(&l, end, NULL, SS_LIVE_LINK_UP, &job) == SS_LIVE_DO_DISCONNECT;
        CHECK(ok, "duration %d s ends on time", d);
    }
}

int main(void)
{
    test_parse();
    test_reply();
    test_mask();
    test_gate();
    test_states();
    if (failures == 0) printf("All %d live stream checks passed\n", checks);
    else printf("%d of %d live stream checks FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
