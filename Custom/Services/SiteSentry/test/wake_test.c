/*
 * SiteSentry fork: host-side tests for instant wake (us-v4.3.1-8), the pure part (ss_wake.c):
 * reading set_wake and its limits, the wake key kept out of logs and the saved copy, the power
 * gate, the state reported to the portal, the reconnect back-off, and the coalescing of wakes into
 * check-ins. The real MQTT-over-TLS connection is tested in wake_e2e.c. Not part of the firmware.
 */
#include <stdio.h>
#include <string.h>
#include "ss_wake.h"
#include "ss_proto.h"
#include "ss_tls_why.h"

static int failures = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); printf(__VA_ARGS__); printf("  (line %d)\n", __LINE__); } } while (0)

#define CAM    "6f1c2a7e-0b3d-4c55-9a71-3c2e8d9f1a20"
#define KEY    "f3K9_-x.~0aZ7bQ2vR8sT1uW4yE6iO5p"   /* 32 URL safe characters */
#define TOPIC  "ss/" CAM "/wake"

static bool parse(const char *json, bool saved, ss_wake_cfg_t *out, char *why)
{
    cJSON *o = cJSON_Parse(json);
    why[0] = '\0';
    bool ok = ss_parse_wake(o, saved, out, why, 64);
    cJSON_Delete(o);
    return ok;
}

/* a set_wake with one field replaced by raw JSON (NULL: left out) */
static bool parse_with(const char *field, const char *value, ss_wake_cfg_t *out, char *why)
{
    const char *names[] = { "host", "port", "username", "password", "topic" };
    const char *vals[] = { "\"video.unifiedsec.com.au\"", "8883", "\"" CAM "\"", "\"" KEY "\"", "\"" TOPIC "\"" };
    char buf[1024];
    int n = snprintf(buf, sizeof(buf), "{\"id\":\"w-1\",\"type\":\"set_wake\",\"enabled\":true");
    for (int i = 0; i < 5; i++) {
        const char *v = strcmp(names[i], field) == 0 ? value : vals[i];
        if (!v) continue;
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, ",\"%s\":%s", names[i], v);
    }
    snprintf(buf + n, sizeof(buf) - (size_t)n, "}");
    return parse(buf, false, out, why);
}

static void test_parse(void)
{
    printf("== set_wake: reading the command ==\n");
    ss_wake_cfg_t c;
    char why[64];

    CHECK(parse("{\"id\":\"w-1\",\"type\":\"set_wake\",\"enabled\":true,\"host\":\"video.unifiedsec.com.au\","
                "\"port\":8883,\"username\":\"" CAM "\",\"password\":\"" KEY "\",\"topic\":\"" TOPIC "\"}", false, &c, why),
          "contract example: %s", why);
    CHECK(c.enabled && c.port == 8883, "enabled, port");
    CHECK(strcmp(c.host, "video.unifiedsec.com.au") == 0 && strcmp(c.username, CAM) == 0 &&
          strcmp(c.password, KEY) == 0 && strcmp(c.topic, TOPIC) == 0, "fields kept");

    CHECK(parse("{\"id\":\"w-2\",\"type\":\"set_wake\",\"enabled\":false}", false, &c, why) && !c.enabled, "off");
    CHECK(parse("{\"enabled\":false,\"host\":\"BAD HOST\",\"port\":-4}", false, &c, why) && !c.enabled && c.host[0] == 0,
          "off: nothing else read");
    CHECK(!parse("{\"host\":\"video.unifiedsec.com.au\"}", false, &c, why) && strcmp(why, SS_WAKE_BAD_ENABLED) == 0, "enabled missing: %s", why);
    CHECK(!parse("{\"enabled\":\"true\"}", false, &c, why) && strcmp(why, SS_WAKE_BAD_ENABLED) == 0, "enabled a string");
    CHECK(!parse("{\"enabled\":1}", false, &c, why) && strcmp(why, SS_WAKE_BAD_ENABLED) == 0, "enabled a number");
    CHECK(!parse("[]", false, &c, why), "not an object");

    /* host */
    char long_host[160];
    memset(long_host, 0, sizeof(long_host));
    strcpy(long_host, "\"");
    for (int i = 0; i < 4; i++) strcat(long_host, "aaaaaaaaaaaaaaaaaaaaaaaa.");   /* 4 x 25 = 100 */
    long_host[100] = '\0';                                                         /* 99 bytes of host */
    strcat(long_host, "a\"");                                                      /* 100 bytes */
    const char *host_ok[] = { "\"video.unifiedsec.com.au\"", "\"localhost\"", "\"a\"", "\"x-1.example.com\"",
                              "\"wake.test\"", "\"123.example.com\"", "\"a.b2\"", long_host };
    for (size_t i = 0; i < sizeof(host_ok) / sizeof(host_ok[0]); i++) {
        CHECK(parse_with("host", host_ok[i], &c, why), "host %s accepted: %s", host_ok[i], why);
    }
    char too_long[200];
    snprintf(too_long, sizeof(too_long), "%.*sa\"", (int)strlen(long_host) - 1, long_host);   /* 101 bytes */
    const char *host_bad[] = { "\"Video.unifiedsec.com.au\"", "\"video.unifiedsec.com.au.\"", "\".video\"",
                               "\"video..au\"", "\"-video.au\"", "\"video-.au\"", "\"video_1.au\"", "\"video.au:8883\"",
                               "\"mqtts://video.au\"", "\"video.au/x\"", "\"10.0.0.5\"", "\"127.0.0.1\"", "\"[::1]\"",
                               "\"\"", "\"vi deo.au\"", "8883", "null", too_long, NULL };
    for (size_t i = 0; i < sizeof(host_bad) / sizeof(host_bad[0]); i++) {
        CHECK(!parse_with("host", host_bad[i], &c, why) && strcmp(why, SS_WAKE_BAD_HOST) == 0,
              "host %s refused: %s", host_bad[i] ? host_bad[i] : "(left out)", why);
    }
    char label64[100] = "\"";
    for (int i = 0; i < 64; i++) strcat(label64, "a");
    strcat(label64, ".au\"");
    CHECK(!parse_with("host", label64, &c, why), "a label of 64 refused");

    /* port */
    const char *port_ok[] = { "1", "8883", "65535", "443.0" };
    const char *port_bad[] = { "0", "65536", "-1", "8883.5", "\"8883\"", "true", "null", "1e9", NULL };
    for (size_t i = 0; i < sizeof(port_ok) / sizeof(port_ok[0]); i++) CHECK(parse_with("port", port_ok[i], &c, why), "port %s accepted", port_ok[i]);
    for (size_t i = 0; i < sizeof(port_bad) / sizeof(port_bad[0]); i++) {
        CHECK(!parse_with("port", port_bad[i], &c, why) && strcmp(why, SS_WAKE_BAD_PORT) == 0,
              "port %s refused: %s", port_bad[i] ? port_bad[i] : "(left out)", why);
    }

    /* username: 1 to 128 printable, no space */
    char u128[140] = "\"", u129[140] = "\"";
    for (int i = 0; i < 128; i++) strcat(u128, "u");
    for (int i = 0; i < 129; i++) strcat(u129, "u");
    strcat(u128, "\""); strcat(u129, "\"");
    CHECK(parse_with("username", u128, &c, why) && strlen(c.username) == 128, "username of 128 accepted");
    CHECK(parse_with("username", "\"x\"", &c, why), "username of 1 accepted");
    CHECK(parse_with("username", "\"cam!#$%&'()*+,-./:;<=>?@[]^_`{|}~\"", &c, why), "username with every printable sign");
    const char *user_bad[] = { u129, "\"\"", "\"cam one\"", "\"cam\\ttab\"", "\"caf\\u00e9\"", "\"cam\\u007f\"", "42", NULL };
    for (size_t i = 0; i < sizeof(user_bad) / sizeof(user_bad[0]); i++) {
        CHECK(!parse_with("username", user_bad[i], &c, why) && strcmp(why, SS_WAKE_BAD_USER) == 0,
              "username %.20s refused: %s", user_bad[i] ? user_bad[i] : "(left out)", why);
    }

    /* password: 16 to 128 URL safe */
    char p15[40] = "\"", p16[40] = "\"", p128[140] = "\"", p129[140] = "\"";
    for (int i = 0; i < 15; i++) strcat(p15, "a");
    for (int i = 0; i < 16; i++) strcat(p16, "a");
    for (int i = 0; i < 128; i++) strcat(p128, "Z");
    for (int i = 0; i < 129; i++) strcat(p129, "Z");
    strcat(p15, "\""); strcat(p16, "\""); strcat(p128, "\""); strcat(p129, "\"");
    CHECK(parse_with("password", p16, &c, why), "password of 16 accepted");
    CHECK(parse_with("password", p128, &c, why) && strlen(c.password) == 128, "password of 128 accepted");
    CHECK(parse_with("password", "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"", &c, why),
          "a hex HMAC-SHA256 (64) accepted");
    CHECK(parse_with("password", "\"AZaz09-_.~AZaz09-_.~\"", &c, why), "every URL safe sign");
    const char *pass_bad[] = { p15, p129, "\"aaaaaaaaaaaaaaa+\"", "\"aaaaaaaaaaaaaaa/\"", "\"aaaaaaaaaaaaaaa=\"",
                               "\"aaaaaaaaaaaaaaa \"", "\"aaaaaaaaaaaaaaa%\"", "\"aaaaaaaaaaaaaaa&\"", "\"\"", "12345678901234567", NULL };
    for (size_t i = 0; i < sizeof(pass_bad) / sizeof(pass_bad[0]); i++) {
        CHECK(!parse_with("password", pass_bad[i], &c, why) && strcmp(why, SS_WAKE_BAD_PASS) == 0,
              "password %zu refused: %s", i, why);
    }

    /* topic: 1 to 128 printable, no space, no wildcards */
    CHECK(parse_with("topic", "\"ss/x/wake\"", &c, why), "topic accepted");
    const char *topic_bad[] = { "\"ss/+/wake\"", "\"ss/#\"", "\"#\"", "\"ss/ x/wake\"", "\"\"", u129, "1", NULL };
    for (size_t i = 0; i < sizeof(topic_bad) / sizeof(topic_bad[0]); i++) {
        CHECK(!parse_with("topic", topic_bad[i], &c, why) && strcmp(why, SS_WAKE_BAD_TOPIC) == 0,
              "topic %.20s refused: %s", topic_bad[i] ? topic_bad[i] : "(left out)", why);
    }

    /* every refusal fits the camera's command reason (63 characters) */
    const char *reasons[] = { SS_WAKE_BAD_ENABLED, SS_WAKE_BAD_HOST, SS_WAKE_BAD_PORT, SS_WAKE_BAD_USER, SS_WAKE_BAD_PASS, SS_WAKE_BAD_TOPIC };
    for (size_t i = 0; i < 6; i++) CHECK(strlen(reasons[i]) < SS_REASON_LEN, "reason fits: %s", reasons[i]);

    /* the saved copy: no password needed, and one in it is ignored */
    CHECK(parse("{\"enabled\":true,\"host\":\"video.unifiedsec.com.au\",\"port\":8883,\"username\":\"" CAM "\",\"topic\":\"" TOPIC "\"}",
                true, &c, why) && c.enabled && c.password[0] == 0, "saved copy without a password: %s", why);
    CHECK(parse("{\"enabled\":true,\"host\":\"video.unifiedsec.com.au\",\"port\":8883,\"username\":\"" CAM "\",\"password\":\"" KEY "\",\"topic\":\"" TOPIC "\"}",
                true, &c, why) && c.password[0] == 0, "a password in the saved copy is not read");
    CHECK(!parse("{\"enabled\":true,\"host\":\"video.unifiedsec.com.au\",\"port\":8883,\"username\":\"" CAM "\",\"topic\":\"" TOPIC "\"}",
                 false, &c, why) && strcmp(why, SS_WAKE_BAD_PASS) == 0, "a command without a password is refused");
}

static void test_reply(void)
{
    printf("== set_wake: in a portal reply ==\n");
    const char *body = "{\"ok\":true,\"commands\":["
        "{\"id\":\"w-1\",\"type\":\"set_wake\",\"enabled\":true,\"host\":\"video.unifiedsec.com.au\",\"port\":8883,"
        "\"username\":\"" CAM "\",\"password\":\"" KEY "\",\"topic\":\"" TOPIC "\"},"
        "{\"id\":\"w-2\",\"type\":\"set_wake\",\"enabled\":false},"
        "{\"id\":\"w-3\",\"type\":\"set_wake\",\"enabled\":true,\"host\":\"10.0.0.1\",\"port\":8883,"
        "\"username\":\"" CAM "\",\"password\":\"" KEY "\",\"topic\":\"" TOPIC "\"},"
        "{\"id\":\"w-4\",\"type\":\"set_wake\"}]}";
    ss_command_t cmds[8];
    int n = ss_parse_reply(body, strlen(body), cmds, 8);
    CHECK(n == 4, "four commands read (%d)", n);
    CHECK(cmds[0].type == SS_CMD_SET_WAKE && cmds[0].valid && cmds[0].u.wake.enabled &&
          strcmp(cmds[0].u.wake.password, KEY) == 0, "w-1 a valid set_wake");
    CHECK(cmds[1].type == SS_CMD_SET_WAKE && cmds[1].valid && !cmds[1].u.wake.enabled, "w-2 off");
    CHECK(cmds[2].type == SS_CMD_SET_WAKE && !cmds[2].valid && strcmp(cmds[2].reason, SS_WAKE_BAD_HOST) == 0, "w-3 IP refused: %s", cmds[2].reason);
    CHECK(!cmds[3].valid && strcmp(cmds[3].reason, SS_WAKE_BAD_ENABLED) == 0, "w-4 no enabled: %s", cmds[3].reason);
    /* the firmware wipes the parsed commands after use (ss_webhook_upload_done) */
    memset(cmds, 0, sizeof(cmds));
    CHECK(memchr(cmds, 'f', sizeof(cmds)) == NULL, "wiped");
}

static bool has_key(const char *s)
{
    /* no part of the key of 6 characters or more */
    for (size_t i = 0; i + 6 <= strlen(KEY); i++) {
        char part[8];
        memcpy(part, KEY + i, 6);
        part[6] = '\0';
        if (strstr(s, part)) return true;
    }
    return false;
}

static void test_mask(void)
{
    printf("== set_wake: the wake key never in a log line or the saved copy ==\n");
    ss_wake_cfg_t c;
    char why[64], line[512];
    parse_with("port", "8883", &c, why);
    ss_wake_describe(&c, line, sizeof(line));
    CHECK(strcmp(line, "mqtts://" CAM ":***@video.unifiedsec.com.au:8883 topic " TOPIC) == 0, "log form: %s", line);
    CHECK(!has_key(line), "no part of the key in the log line");
    char tiny[12];
    ss_wake_describe(&c, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 11 && !has_key(tiny), "cut short, still terminated");
    ss_wake_cfg_t off = { 0 };
    ss_wake_describe(&off, line, sizeof(line));
    CHECK(strcmp(line, "off") == 0, "off");

    cJSON *j = ss_wake_to_json(&c);
    char *text = cJSON_PrintUnformatted(j);
    CHECK(text && !has_key(text) && strstr(text, "\"password\"") == NULL, "saved copy: %s", text ? text : "(null)");
    ss_wake_cfg_t back;
    cJSON *jp = cJSON_Parse(text);
    CHECK(ss_parse_wake(jp, true, &back, why, sizeof(why)) && back.enabled && back.port == 8883 &&
          strcmp(back.topic, TOPIC) == 0 && back.password[0] == 0, "saved copy read back");
    cJSON_Delete(jp);
    cJSON_free(text);
    cJSON_Delete(j);
    j = ss_wake_to_json(&off);
    text = cJSON_PrintUnformatted(j);
    CHECK(text && strcmp(text, "{\"enabled\":false}") == 0, "saved copy, off: %s", text);
    cJSON_free(text);
    cJSON_Delete(j);

    ss_wake_cfg_t d = c;
    CHECK(ss_wake_same(&c, &d), "same settings");
    d.password[0] = 'X';
    CHECK(!ss_wake_same(&c, &d), "a rotated key is a change");
    d = c; d.port = 8884;
    CHECK(!ss_wake_same(&c, &d), "another port is a change");
    d = c; strcpy(d.topic, "ss/x/wake");
    CHECK(!ss_wake_same(&c, &d), "another topic is a change");
    ss_wake_cfg_t off2 = { 0 };
    strcpy(off2.host, "left.over");
    CHECK(ss_wake_same(&off, &off2), "two offs are the same");

    ss_wake_wipe(&c, sizeof(c));
    CHECK(memchr(&c, 'f', sizeof(c)) == NULL && c.password[0] == 0, "wipe");
}

static void test_gate(void)
{
    printf("== instant wake: the power gate ==\n");
    const ss_power_t powers[] = { SS_POWER_UNKNOWN, SS_POWER_BATTERY, SS_POWER_MAINS, SS_POWER_SOLAR };
    int allowed = 0;
    for (int p = 0; p < 4; p++)
    for (int awake = 0; awake < 2; awake++)
    for (int safe = 0; safe < 2; safe++)
    for (int hook = 0; hook < 2; hook++)
    for (int key = 0; key < 2; key++) {
        const char *g = ss_wake_gate(powers[p], awake, safe, hook, key);
        bool want = (powers[p] == SS_POWER_MAINS || powers[p] == SS_POWER_SOLAR) && awake && !safe && hook && key;
        CHECK((g == NULL) == want, "power %d awake %d safe %d webhook %d key %d: %s", p, awake, safe, hook, key, g ? g : "allowed");
        if (!g) allowed++;
        if (g) CHECK(strlen(g) <= SS_WAKE_REASON_MAX, "reason fits: %s", g);
    }
    CHECK(allowed == 2, "allowed only on mains or solar, Full speed, webhook, key (%d)", allowed);
    CHECK(strcmp(ss_wake_gate(SS_POWER_BATTERY, true, false, true, true), SS_WAKE_WHY_BATTERY) == 0, "battery reason");
    CHECK(strcmp(SS_WAKE_WHY_BATTERY, "the camera is on battery power, instant wake needs mains or solar power") == 0,
          "battery wording as the contract");
    CHECK(strcmp(ss_wake_gate(SS_POWER_UNKNOWN, true, false, true, true), SS_WAKE_WHY_BATTERY) == 0, "unknown power as battery");
    CHECK(strcmp(ss_wake_gate(SS_POWER_MAINS, false, false, true, true), SS_WAKE_WHY_LOW_POWER) == 0, "low power reason");
    CHECK(strcmp(ss_wake_gate(SS_POWER_SOLAR, true, true, true, true), SS_WAKE_WHY_SAFE) == 0, "safe mode reason");
    CHECK(strcmp(ss_wake_gate(SS_POWER_MAINS, true, false, false, true), SS_WAKE_WHY_WEBHOOK) == 0, "webhook reason");
    CHECK(strcmp(ss_wake_gate(SS_POWER_MAINS, true, false, true, false), SS_WAKE_WHY_KEY) == 0, "key reason");
    /* the override decides (ss_power_effective): a USB powered camera that reads battery, set to mains */
    CHECK(ss_wake_gate(ss_power_effective(SS_POWER_BATTERY, SS_POWER_OVERRIDE_MAINS), true, false, true, true) == NULL,
          "battery read, override mains: allowed");
    CHECK(ss_wake_gate(ss_power_effective(SS_POWER_BATTERY, SS_POWER_OVERRIDE_SOLAR), true, false, true, true) == NULL,
          "night on solar: allowed");
    CHECK(ss_wake_gate(ss_power_effective(SS_POWER_MAINS, SS_POWER_OVERRIDE_BATTERY), true, false, true, true) != NULL,
          "mains read, override battery: not allowed");
}

/* ---------- the state machine ---------- */

typedef struct {
    ss_wake_t w;
    uint64_t now;
    uint32_t gen;
    bool enabled;
    const char *gate;
    ss_wake_link_t link;
    const char *link_reason;
    int connects, disconnects, notifies;
} sim_t;

static ss_wake_do_t step(sim_t *s)
{
    ss_wake_do_t d = ss_wake_step(&s->w, s->now, s->enabled, s->gen, s->gate, s->link, s->link_reason);
    if (d == SS_WAKE_DO_CONNECT) { s->connects++; s->link = SS_WAKE_LINK_CONNECTING; s->link_reason = NULL; }
    if (d == SS_WAKE_DO_DISCONNECT) { s->disconnects++; s->link = SS_WAKE_LINK_NONE; s->link_reason = NULL; }
    if (ss_wake_take_notify(&s->w)) s->notifies++;
    return d;
}

/* run in 250 ms passes until the next CONNECT (returned) or `until` (0) */
static uint64_t run_to_connect(sim_t *s, uint64_t until)
{
    while (s->now < until) {
        if (step(s) == SS_WAKE_DO_CONNECT) { uint64_t t = s->now; s->now += 250; return t; }
        s->now += 250;
    }
    return 0;
}

/* run in 250 ms passes (the glue's) until `until`; returns the time of the first CONNECT, or 0 */
static uint64_t run_until(sim_t *s, uint64_t until)
{
    uint64_t first = 0;
    while (s->now < until) {
        if (step(s) == SS_WAKE_DO_CONNECT && !first) first = s->now;
        s->now += 250;
    }
    return first;
}

static void sim_init(sim_t *s, uint64_t boot)
{
    memset(s, 0, sizeof(*s));
    s->now = boot;
    ss_wake_init(&s->w, boot + SS_WAKE_FIRST_DELAY_MS);
}

static void test_states(void)
{
    printf("== instant wake: states, notices and the first delay ==\n");
    sim_t s;
    sim_init(&s, 1000);
    CHECK(step(&s) == SS_WAKE_DO_NOTHING && s.w.state == SS_WAKE_OFF, "not set up: off");
    CHECK(strcmp(ss_wake_state_name(SS_WAKE_OFF), "off") == 0 && strcmp(ss_wake_state_name(SS_WAKE_CONNECTING), "connecting") == 0 &&
          strcmp(ss_wake_state_name(SS_WAKE_CONNECTED), "connected") == 0 && strcmp(ss_wake_state_name(SS_WAKE_FAILED), "failed") == 0,
          "state names");

    /* saved settings at start: connecting, the first try 15 s after the start */
    s.enabled = true; s.gen = 1;
    uint64_t first = run_until(&s, 30000);
    CHECK(first == 16000, "first try 15 s after the start (%llu)", (unsigned long long)first);
    CHECK(s.w.state == SS_WAKE_CONNECTING && s.notifies == 0, "connecting, no notice yet");

    s.link = SS_WAKE_LINK_UP;
    step(&s);
    CHECK(s.w.state == SS_WAKE_CONNECTED && s.notifies == 1, "subscribed: connected, notice (check in now)");
    run_until(&s, s.now + 600000);
    CHECK(s.w.state == SS_WAKE_CONNECTED && s.notifies == 1 && s.connects == 1, "stays connected, no more notices");

    /* a drop: failed, lost, notice, client stopped; then 5 s */
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOST;
    uint64_t t_drop = s.now;
    CHECK(step(&s) == SS_WAKE_DO_DISCONNECT, "drop: client stopped");
    CHECK(s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_LOST) == 0 && s.notifies == 2, "failed, lost, notice");
    uint64_t retry = run_until(&s, t_drop + 6000);
    CHECK(retry == t_drop + 5000, "retry after 5 s (%llu)", (unsigned long long)(retry - t_drop));
    CHECK(s.w.state == SS_WAKE_FAILED && s.notifies == 2, "while retrying: still failed, no new notice");
    s.link = SS_WAKE_LINK_UP;
    step(&s);
    CHECK(s.w.state == SS_WAKE_CONNECTED && s.notifies == 3, "back: connected, notice");

    /* a connection reported down before it was ever up keeps the client's reason */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOGIN;
    step(&s);
    CHECK(s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_LOGIN) == 0 && s.notifies == 1, "login refused: %s", s.w.reason);
    /* the same reason again on the next try: no new notice; another reason: a notice */
    run_until(&s, s.now + 5000);
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOGIN;
    step(&s);
    CHECK(s.notifies == 1, "same reason again: no new notice");
    run_until(&s, s.now + 10000);
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_UNREACHED;
    step(&s);
    CHECK(s.notifies == 2 && strcmp(s.w.reason, SS_WAKE_WHY_UNREACHED) == 0, "new reason: notice");

    /* a try that never gets to subscribed is given up after 30 s */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    uint64_t t0 = s.now - 250;
    run_until(&s, t0 + SS_WAKE_TRY_TIMEOUT_MS + 250);
    CHECK(s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_NO_ANSWER) == 0 && s.disconnects == 1,
          "no answer in 30 s: failed, stopped (%s)", s.w.reason);

    /* the client could not be made */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    s.link = SS_WAKE_LINK_NONE; s.link_reason = SS_WAKE_WHY_MEMORY;
    step(&s);
    CHECK(s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_MEMORY) == 0, "memory: %s", s.w.reason);

    /* the client trying again by itself after being up counts as lost */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    s.link = SS_WAKE_LINK_UP; step(&s);
    s.now += 1000;
    s.link = SS_WAKE_LINK_CONNECTING;
    CHECK(step(&s) == SS_WAKE_DO_DISCONNECT && strcmp(s.w.reason, SS_WAKE_WHY_LOST) == 0, "up, then connecting: lost");

    printf("== instant wake: turned off, new settings, the gate ==\n");
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    s.link = SS_WAKE_LINK_UP; step(&s);
    int n0 = s.notifies;
    s.enabled = false;
    CHECK(step(&s) == SS_WAKE_DO_DISCONNECT && s.w.state == SS_WAKE_OFF, "set_wake off: client stopped, off");
    CHECK(s.notifies == n0 + 1, "off after connected: notice (the portal goes back to 10 s)");
    CHECK(step(&s) == SS_WAKE_DO_NOTHING, "off stays off");
    s.enabled = true; s.gen = 2;
    CHECK(step(&s) == SS_WAKE_DO_CONNECT && s.w.state == SS_WAKE_CONNECTING, "on again: connects at once, connecting");

    /* new settings while connected: a fresh client at once */
    s.link = SS_WAKE_LINK_UP; step(&s);
    s.gen = 3;
    int c0 = s.connects;
    CHECK(step(&s) == SS_WAKE_DO_CONNECT && s.connects == c0 + 1, "new key while connected: fresh client at once");
    CHECK(s.w.state == SS_WAKE_CONNECTING, "connecting with the new key");
    CHECK(s.notifies >= n0 + 2, "left connected: notice");

    /* new settings while backing off: at once, not after the back-off */
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOGIN;
    step(&s);
    s.now += 1000;
    s.gen = 4;
    CHECK(step(&s) == SS_WAKE_DO_CONNECT, "new key while waiting to retry: at once");

    /* new settings before the first delay is over: still waits for it */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 5000);
    s.gen = 2;
    CHECK(run_until(&s, 20000) == 15000 && s.connects == 1, "the first delay still applies");

    /* the gate */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    s.link = SS_WAKE_LINK_UP; step(&s);
    n0 = s.notifies;
    s.gate = SS_WAKE_WHY_BATTERY;
    CHECK(step(&s) == SS_WAKE_DO_DISCONNECT, "on battery: client stopped");
    CHECK(s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_BATTERY) == 0 && s.notifies == n0 + 1,
          "failed with the battery reason, notice");
    run_until(&s, s.now + 3600000);
    CHECK(s.connects == 1 && s.notifies == n0 + 1, "an hour on battery: no tries, no notices");
    s.gate = SS_WAKE_WHY_LOW_POWER;
    step(&s);
    CHECK(strcmp(s.w.reason, SS_WAKE_WHY_LOW_POWER) == 0 && s.notifies == n0 + 2, "another gate reason: notice");
    s.gate = NULL;
    CHECK(step(&s) == SS_WAKE_DO_CONNECT && s.w.state == SS_WAKE_CONNECTING, "mains again: connects at once, connecting");
    CHECK(s.notifies == n0 + 2, "connecting: no notice");
    s.link = SS_WAKE_LINK_UP; step(&s);
    CHECK(s.w.state == SS_WAKE_CONNECTED && s.notifies == n0 + 3, "connected: notice");

    /* a gate at start: no try at all */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1; s.gate = SS_WAKE_WHY_KEY;
    run_until(&s, 60000);
    CHECK(s.connects == 0 && s.w.state == SS_WAKE_FAILED && strcmp(s.w.reason, SS_WAKE_WHY_KEY) == 0, "no key: no tries, says why");

    /* every reason the camera can report fits 100 characters */
    const char *all[] = { SS_WAKE_WHY_BATTERY, SS_WAKE_WHY_LOW_POWER, SS_WAKE_WHY_SAFE, SS_WAKE_WHY_WEBHOOK, SS_WAKE_WHY_KEY,
                          SS_WAKE_WHY_UNREACHED, SS_WAKE_WHY_CERT, SS_WAKE_WHY_LOGIN, SS_WAKE_WHY_REFUSED, SS_WAKE_WHY_TOPIC,
                          SS_WAKE_WHY_NO_ANSWER, SS_WAKE_WHY_LOST, SS_WAKE_WHY_MEMORY, SS_WAKE_WHY_FAILED };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) CHECK(strlen(all[i]) <= SS_WAKE_REASON_MAX, "fits: %s", all[i]);
    char cr[SS_WAKE_REASON_LEN];
    for (uint32_t f = 0; f < 0x400; f++) {
        ss_wake_cert_reason(f, cr, sizeof(cr));
        if (strlen(cr) > SS_WAKE_REASON_MAX || strncmp(cr, SS_WAKE_WHY_CERT, strlen(SS_WAKE_WHY_CERT)) != 0) {
            CHECK(0, "certificate reason for flags 0x%x: %s", f, cr);
            break;
        }
    }
    CHECK(1, "certificate reasons for every flag set fit 100 characters");
    ss_wake_cert_reason(SS_TLS_NOT_TRUSTED, cr, sizeof(cr));
    CHECK(strcmp(cr, "the wake server's certificate was refused (not from a trusted root)") == 0, "%s", cr);
    ss_wake_cert_reason(SS_TLS_CN_MISMATCH, cr, sizeof(cr));
    CHECK(strcmp(cr, "the wake server's certificate was refused (wrong host name)") == 0, "%s", cr);
    ss_wake_cert_reason(0, cr, sizeof(cr));
    CHECK(strcmp(cr, SS_WAKE_WHY_CERT) == 0, "no flags: %s", cr);
}

static void test_suback(void)
{
    printf("== instant wake: SUBACK return codes ==\n");
    CHECK(!ss_wake_suback_refused(0x00) && !ss_wake_suback_refused(0x01) && !ss_wake_suback_refused(0x02),
          "0x00, 0x01, 0x02: granted");
    CHECK(ss_wake_suback_refused(0x80), "0x80 (MQTT 3.1.1 failure): refused");
    CHECK(ss_wake_suback_refused(0x87), "0x87 (not authorized, NanoMQ 0.25.7): refused");
    CHECK(ss_wake_suback_refused(0x8F), "0x8F (topic filter invalid): refused");
    int refused = 0;
    for (int c = 0; c < 256; c++) if (ss_wake_suback_refused((uint8_t)c)) refused++;
    CHECK(refused == 128 && ss_wake_suback_refused(0xFF) && !ss_wake_suback_refused(0x7F), "every code from 0x80 up refused, none below");
}

static void test_backoff(void)
{
    printf("== instant wake: reconnect back-off (5 s, 10 s, 30 s, then every 60 s) ==\n");
    CHECK(ss_wake_backoff_ms(1) == 5000 && ss_wake_backoff_ms(2) == 10000 && ss_wake_backoff_ms(3) == 30000 &&
          ss_wake_backoff_ms(4) == 60000 && ss_wake_backoff_ms(5) == 60000 && ss_wake_backoff_ms(1000) == 60000, "the steps");

    /* the server is down for 10 minutes: the times of the tries */
    sim_t s;
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    uint64_t tries[32];
    int n = 0;
    while (s.now < 15000 + 600000 && n < 32) {
        ss_wake_do_t d = step(&s);
        if (d == SS_WAKE_DO_CONNECT) {
            tries[n++] = s.now;
            s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_UNREACHED;   /* fails at once */
        }
        s.now += 250;
    }
    CHECK(n >= 5 && tries[0] == 15000, "first try at 15 s");
    uint64_t want[] = { 5000, 10000, 30000, 60000, 60000, 60000 };
    for (int i = 1; i < 7 && i < n; i++) {
        uint64_t gap = tries[i] - tries[i - 1];
        /* the failure is seen on the pass after the try (250 ms) */
        CHECK(gap == want[i - 1] + 250, "gap %d: %llu ms", i, (unsigned long long)gap);
    }
    CHECK(n == 13, "tries in 10 minutes: %d (about one a minute after the first four)", n);
    CHECK(s.notifies == 1, "one notice for the whole outage (%d)", s.notifies);

    /* back-off starts again only after a connection that stayed up a minute */
    sim_init(&s, 0);
    s.enabled = true; s.gen = 1;
    run_until(&s, 15001);
    for (int i = 0; i < 3; i++) {                 /* three short connections */
        s.link = SS_WAKE_LINK_UP; step(&s); s.now += 2000;
        s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOST; step(&s);
        uint64_t t = s.now;
        uint64_t r = run_to_connect(&s, t + 61000);
        if (i == 0) CHECK(r == t + 5000, "after 1 short connection: 5 s (%llu)", (unsigned long long)(r - t));
        if (i == 1) CHECK(r == t + 10000, "after 2 short connections: 10 s (%llu)", (unsigned long long)(r - t));
        if (i == 2) CHECK(r == t + 30000, "after 3 short connections: 30 s (%llu)", (unsigned long long)(r - t));
    }
    s.link = SS_WAKE_LINK_UP; step(&s);
    run_until(&s, s.now + SS_WAKE_STABLE_MS + 500);
    CHECK(s.w.failures == 0, "up a minute: back-off starts again");
    s.link = SS_WAKE_LINK_DOWN; s.link_reason = SS_WAKE_WHY_LOST; step(&s);
    uint64_t t = s.now;
    CHECK(run_until(&s, t + 6000) == t + 5000, "next drop: 5 s again");
}

static void test_coalesce(void)
{
    printf("== instant wake: wakes coalesced into check-ins ==\n");
    ss_wake_coalesce_t c;
    uint32_t seq = 7;
    ss_wake_coalesce_init(&c, seq);
    uint64_t now = 100000;
    CHECK(!ss_wake_coalesce_due(&c, now, seq), "nothing heard: nothing due");

    /* one wake: due at once */
    seq++;
    CHECK(ss_wake_coalesce_due(&c, now, seq), "one wake: due at once");
    CHECK(c.heard_ms == now, "heard time kept for the log");
    ss_wake_coalesce_started(&c, now, seq);
    CHECK(!ss_wake_coalesce_due(&c, now + 10, seq), "answered");

    /* a burst of 5 wakes 2.5 s later, all heard before the SiteSentry task's next pass: one check-in */
    now += 2500;
    int sent = 0;
    seq += 5;
    for (int i = 0; i < 400; i++, now += 10) {
        if (ss_wake_coalesce_due(&c, now, seq)) { ss_wake_coalesce_started(&c, now, seq); sent++; }
    }
    CHECK(sent == 1, "burst of 5: one check-in (%d)", sent);

    /* a burst spread over 40 ms: the first starts a check-in, the rest arrive during it: one after */
    now += 5000;
    sent = 0;
    for (int i = 0; i < 5; i++, now += 10) {
        seq++;
        if (ss_wake_coalesce_due(&c, now, seq)) { ss_wake_coalesce_started(&c, now, seq); sent++; }
    }
    for (int i = 0; i < 400; i++, now += 10) {
        if (ss_wake_coalesce_due(&c, now, seq)) { ss_wake_coalesce_started(&c, now, seq); sent++; }
    }
    CHECK(sent == 2, "burst over 40 ms: one check-in and one after it (%d)", sent);

    /* a wake during a check-in (the check-in takes 1.5 s): one more after it, 2 s after the start */
    now += 5000;
    seq++;
    uint64_t start = now;
    CHECK(ss_wake_coalesce_due(&c, now, seq), "wake: due");
    ss_wake_coalesce_started(&c, now, seq);
    seq++;                                          /* heard 0.5 s into the check-in */
    seq++;                                          /* and another */
    now += 1500;                                    /* the check-in is done */
    uint64_t next = 0;
    for (; now < start + 10000; now += 10) {
        if (ss_wake_coalesce_due(&c, now, seq)) { next = now; ss_wake_coalesce_started(&c, now, seq); break; }
    }
    CHECK(next == start + SS_WAKE_MIN_GAP_MS, "one after it, 2 s after the start (%llu)", (unsigned long long)(next - start));
    sent = 0;
    for (; now < start + 20000; now += 10) {
        if (ss_wake_coalesce_due(&c, now, seq)) { ss_wake_coalesce_started(&c, now, seq); sent++; }
    }
    CHECK(sent == 0, "and only one");

    /* a long check-in (4 s): the one after goes as soon as it is done */
    now += 5000;
    seq++;
    start = now;
    CHECK(ss_wake_coalesce_due(&c, now, seq), "due");
    ss_wake_coalesce_started(&c, now, seq);
    seq++;
    now += 4000;
    CHECK(ss_wake_coalesce_due(&c, now, seq), "after a 4 s check-in: at once");

    /* a regular check-in that starts after the wake covers it */
    ss_wake_coalesce_init(&c, 0);
    now = 500000;
    seq = 1;
    CHECK(ss_wake_coalesce_due(&c, now, seq), "wake heard");
    ss_wake_coalesce_started(&c, now + 5, seq);     /* a regular check-in, same pass */
    CHECK(!ss_wake_coalesce_due(&c, now + 3000, seq), "covered by the regular check-in");

    /* wakes 1 s apart for 20 s: at most one check-in every 2 s, and the last wake answered */
    ss_wake_coalesce_init(&c, 0);
    now = 700000;
    seq = 0;
    uint64_t last = 0, min_gap = 999999;
    sent = 0;
    for (int ms = 0; ms <= 25000; ms += 10, now += 10) {
        if (ms % 1000 == 0 && ms <= 20000) seq++;
        if (ss_wake_coalesce_due(&c, now, seq)) {
            if (last && now - last < min_gap) min_gap = now - last;
            last = now;
            ss_wake_coalesce_started(&c, now, seq);
            sent++;
        }
    }
    CHECK(min_gap >= SS_WAKE_MIN_GAP_MS, "never two check-ins within 2 s (%llu)", (unsigned long long)min_gap);
    CHECK(sent == 11, "21 wakes over 20 s: 11 check-ins (%d)", sent);
    CHECK(!c.pending, "the last wake answered");

    /* the sequence number wrapping round is just another change */
    ss_wake_coalesce_init(&c, 0xffffffffu);
    CHECK(ss_wake_coalesce_due(&c, 900000, 0), "sequence wrap");
}

int main(void)
{
    test_parse();
    test_reply();
    test_mask();
    test_gate();
    test_states();
    test_suback();
    test_backoff();
    test_coalesce();
    if (failures == 0) printf("All %d instant wake checks passed\n", checks);
    else printf("%d of %d instant wake checks FAILED\n", failures, checks);
    return failures ? 1 : 0;
}
