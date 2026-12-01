/**
 * @file ss_wake.c
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake, the pure part. See ss_wake.h.
 */
#include "ss_wake.h"
#include "ss_tls_why.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

static void copy_str(char *dst, size_t size, const char *src)
{
    if (!dst || size == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool fail_with(char *reason, size_t len, const char *text)
{
    copy_str(reason, len, text);
    return false;
}

void ss_wake_wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    if (!p) return;
    while (n--) *v++ = 0;
}

/* ---------- the command ---------- */

static bool lower_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool ss_wake_host_ok(const char *host)
{
    if (!host) return false;
    size_t n = strlen(host);
    if (n == 0 || n > SS_WAKE_HOST_MAX) return false;
    const char *p = host;
    bool last_all_digits = false;
    for (;;) {
        /* one label: 1 to 63 of a-z, 0-9 and "-", not starting or ending with "-" */
        const char *start = p;
        bool all_digits = true;
        while (lower_alnum(*p) || *p == '-') {
            if (!(*p >= '0' && *p <= '9')) all_digits = false;
            p++;
        }
        size_t len = (size_t)(p - start);
        if (len == 0 || len > 63 || start[0] == '-' || p[-1] == '-') return false;
        last_all_digits = all_digits;
        if (*p == '\0') break;
        if (*p != '.') return false;   /* upper case, "_", ":", "/", a space, ... */
        p++;
    }
    /* DECISION: an IP address is refused: the server's certificate is checked against a name */
    return !last_all_digits;
}

bool ss_wake_text_ok(const char *s, size_t max)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n == 0 || n > max) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21 || c > 0x7e) return false;   /* printable ASCII, no space */
    }
    return true;
}

bool ss_wake_topic_ok(const char *topic)
{
    if (!ss_wake_text_ok(topic, SS_WAKE_TOPIC_MAX)) return false;
    return strchr(topic, '+') == NULL && strchr(topic, '#') == NULL;
}

bool ss_wake_pass_ok(const char *pass)
{
    if (!pass) return false;
    size_t n = strlen(pass);
    if (n < SS_WAKE_PASS_MIN || n > SS_WAKE_PASS_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = pass[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == '.' || c == '~';
        if (!ok) return false;
    }
    return true;
}

static const char *str_of(const cJSON *obj, const char *name)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

bool ss_parse_wake(const cJSON *obj, bool saved, ss_wake_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_wake_wipe(out, sizeof(*out));
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, SS_WAKE_BAD_ENABLED);
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(obj, "enabled");
    if (!cJSON_IsBool(en)) return fail_with(reason, rlen, SS_WAKE_BAD_ENABLED);
    if (!cJSON_IsTrue(en)) return true;   /* off: nothing else is read */

    const char *host = str_of(obj, "host");
    if (!ss_wake_host_ok(host)) return fail_with(reason, rlen, SS_WAKE_BAD_HOST);

    const cJSON *port = cJSON_GetObjectItemCaseSensitive(obj, "port");
    double pv = cJSON_IsNumber(port) ? port->valuedouble : -1;
    if (!cJSON_IsNumber(port) || !isfinite(pv) || pv != floor(pv) || pv < 1 || pv > 65535)
        return fail_with(reason, rlen, SS_WAKE_BAD_PORT);

    const char *user = str_of(obj, "username");
    if (!ss_wake_text_ok(user, SS_WAKE_USER_MAX)) return fail_with(reason, rlen, SS_WAKE_BAD_USER);

    const char *pass = str_of(obj, "password");
    if (!saved && !ss_wake_pass_ok(pass)) return fail_with(reason, rlen, SS_WAKE_BAD_PASS);

    const char *topic = str_of(obj, "topic");
    if (!ss_wake_topic_ok(topic)) return fail_with(reason, rlen, SS_WAKE_BAD_TOPIC);

    out->enabled = true;
    out->port = (uint16_t)pv;
    copy_str(out->host, sizeof(out->host), host);
    copy_str(out->username, sizeof(out->username), user);
    copy_str(out->topic, sizeof(out->topic), topic);
    /* the saved copy never holds the password; a password in it is ignored */
    if (!saved) copy_str(out->password, sizeof(out->password), pass);
    return true;
}

cJSON *ss_wake_to_json(const ss_wake_cfg_t *c)
{
    cJSON *o = cJSON_CreateObject();
    if (!o || !c) return o;
    cJSON_AddBoolToObject(o, "enabled", c->enabled);
    if (!c->enabled) return o;
    cJSON_AddStringToObject(o, "host", c->host);
    cJSON_AddNumberToObject(o, "port", c->port);
    cJSON_AddStringToObject(o, "username", c->username);
    cJSON_AddStringToObject(o, "topic", c->topic);
    return o;
}

bool ss_wake_same(const ss_wake_cfg_t *a, const ss_wake_cfg_t *b)
{
    if (!a || !b) return false;
    if (a->enabled != b->enabled) return false;
    if (!a->enabled) return true;
    return a->port == b->port && strcmp(a->host, b->host) == 0 && strcmp(a->username, b->username) == 0 &&
           strcmp(a->password, b->password) == 0 && strcmp(a->topic, b->topic) == 0;
}

void ss_wake_describe(const ss_wake_cfg_t *c, char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    out[0] = '\0';
    if (!c || !c->enabled) {
        copy_str(out, out_len, "off");
        return;
    }
    snprintf(out, out_len, "mqtts://%s:***@%s:%u topic %s", c->username, c->host, (unsigned)c->port, c->topic);
}

/* ---------- the power gate ---------- */

const char *ss_wake_gate(ss_power_t effective, bool stays_awake, bool safe_mode, bool webhook_on, bool have_key)
{
    if (!have_key) return SS_WAKE_WHY_KEY;
    /* the same power rule as detect mode, alarm clips and live video: mains or solar */
    if (!ss_power_allows_detect(effective)) return SS_WAKE_WHY_BATTERY;
    if (!stays_awake) return SS_WAKE_WHY_LOW_POWER;
    if (safe_mode) return SS_WAKE_WHY_SAFE;
    if (!webhook_on) return SS_WAKE_WHY_WEBHOOK;
    return NULL;
}

bool ss_wake_suback_refused(uint8_t code)
{
    return code >= 0x80;
}

/* ---------- the state machine ---------- */

const char *ss_wake_state_name(ss_wake_state_t s)
{
    switch (s) {
    case SS_WAKE_CONNECTING: return "connecting";
    case SS_WAKE_CONNECTED:  return "connected";
    case SS_WAKE_FAILED:     return "failed";
    default:                 return "off";
    }
}

uint32_t ss_wake_backoff_ms(uint32_t failures)
{
    switch (failures) {
    case 0:
    case 1:  return SS_WAKE_BACKOFF_1_MS;
    case 2:  return SS_WAKE_BACKOFF_2_MS;
    case 3:  return SS_WAKE_BACKOFF_3_MS;
    default: return SS_WAKE_BACKOFF_MAX_MS;
    }
}

void ss_wake_init(ss_wake_t *w, uint64_t not_before_ms)
{
    if (!w) return;
    memset(w, 0, sizeof(*w));
    w->state = SS_WAKE_OFF;
    w->not_before_ms = not_before_ms;
    w->next_try_ms = not_before_ms;
}

/* a new state and reason; notify on the changes the portal should hear at once */
static void set_state(ss_wake_t *w, ss_wake_state_t s, const char *reason)
{
    char r[SS_WAKE_REASON_LEN];
    copy_str(r, sizeof(r), (s == SS_WAKE_FAILED) ? (reason && reason[0] ? reason : SS_WAKE_WHY_FAILED) : "");
    bool changed = (s != w->state) || strcmp(r, w->reason) != 0;
    if (!changed) return;
    if (s == SS_WAKE_CONNECTED || s == SS_WAKE_FAILED || w->state == SS_WAKE_CONNECTED) w->notify = true;
    w->state = s;
    memcpy(w->reason, r, sizeof(r));
}

static ss_wake_do_t stop_client(ss_wake_t *w)
{
    bool was = w->active;
    w->active = false;
    w->try_started_ms = 0;
    w->up_since_ms = 0;
    return was ? SS_WAKE_DO_DISCONNECT : SS_WAKE_DO_NOTHING;
}

/* this try is over without a lasting connection: failed, and the next try after the back-off */
static ss_wake_do_t try_failed(ss_wake_t *w, uint64_t now, const char *reason)
{
    if (w->failures < 1000) w->failures++;
    w->next_try_ms = now + ss_wake_backoff_ms(w->failures);
    set_state(w, SS_WAKE_FAILED, reason);
    return stop_client(w);
}

/* the earliest a try may start now: at once, but never before the first delay after a start */
static uint64_t soonest(const ss_wake_t *w, uint64_t now)
{
    return now > w->not_before_ms ? now : w->not_before_ms;
}

ss_wake_do_t ss_wake_step(ss_wake_t *w, uint64_t now, bool enabled, uint32_t gen, const char *gate,
                          ss_wake_link_t link, const char *link_reason)
{
    if (!w) return SS_WAKE_DO_NOTHING;

    if (!enabled) {
        w->failures = 0;
        w->next_try_ms = soonest(w, now);   /* a new set_wake tries at once */
        set_state(w, SS_WAKE_OFF, NULL);
        return stop_client(w);
    }
    if (gate) {
        /* not allowed now: say why, and try at once when it is allowed again */
        w->failures = 0;
        w->next_try_ms = soonest(w, now);
        set_state(w, SS_WAKE_FAILED, gate);
        return stop_client(w);
    }
    if (gen != w->used_gen) {
        /* new settings (set up, a rotated key, another server): start again with them at once;
         * DO_CONNECT stops a running client first */
        w->used_gen = gen;
        w->failures = 0;
        w->next_try_ms = soonest(w, now);
        w->active = false;
        set_state(w, SS_WAKE_CONNECTING, NULL);
    }

    if (!w->active) {
        if (w->state == SS_WAKE_OFF || (w->state == SS_WAKE_FAILED && w->failures == 0)) {
            /* a fresh start (the camera started, the gate opened): connecting, not failed */
            set_state(w, SS_WAKE_CONNECTING, NULL);
        }
        if (now < w->next_try_ms) return SS_WAKE_DO_NOTHING;
        w->active = true;
        w->try_started_ms = now ? now : 1;
        w->up_since_ms = 0;
        return SS_WAKE_DO_CONNECT;
    }

    switch (link) {
    case SS_WAKE_LINK_UP:
        if (w->up_since_ms == 0) w->up_since_ms = now ? now : 1;
        set_state(w, SS_WAKE_CONNECTED, NULL);
        if (w->failures && now - w->up_since_ms >= SS_WAKE_STABLE_MS) w->failures = 0;
        return SS_WAKE_DO_NOTHING;
    case SS_WAKE_LINK_CONNECTING:
        if (w->up_since_ms) return try_failed(w, now, SS_WAKE_WHY_LOST);   /* was up, now trying again */
        if (now - w->try_started_ms >= SS_WAKE_TRY_TIMEOUT_MS) return try_failed(w, now, SS_WAKE_WHY_NO_ANSWER);
        return SS_WAKE_DO_NOTHING;
    case SS_WAKE_LINK_DOWN:
        return try_failed(w, now, w->up_since_ms ? SS_WAKE_WHY_LOST : link_reason);
    case SS_WAKE_LINK_NONE:
    default:
        /* the client is gone without being stopped (it could not be made: memory) */
        return try_failed(w, now, link_reason && link_reason[0] ? link_reason : SS_WAKE_WHY_FAILED);
    }
}

bool ss_wake_take_notify(ss_wake_t *w)
{
    if (!w || !w->notify) return false;
    w->notify = false;
    return true;
}

void ss_wake_cert_reason(uint32_t verify_flags, char *out, size_t n)
{
    char why[SS_TLS_WHY_MAX + 1];
    char full[sizeof(SS_WAKE_WHY_CERT) + SS_TLS_WHY_MAX + 8];
    if (!out || n == 0) return;
    if (ss_tls_why(verify_flags, 2, why, sizeof(why)) == 0) snprintf(full, sizeof(full), "%s", SS_WAKE_WHY_CERT);
    else snprintf(full, sizeof(full), "%s (%s)", SS_WAKE_WHY_CERT, why);
    if (strlen(full) > SS_WAKE_REASON_MAX) {
        /* keep the first hint only (both together would pass 100 characters) */
        ss_tls_why(verify_flags, 1, why, sizeof(why));
        snprintf(full, sizeof(full), "%s (%s)", SS_WAKE_WHY_CERT, why);
        full[SS_WAKE_REASON_MAX] = '\0';
    }
    copy_str(out, n, full);
}

/* ---------- coalescing ---------- */

void ss_wake_coalesce_init(ss_wake_coalesce_t *c, uint32_t seq)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->seen_seq = seq;
}

bool ss_wake_coalesce_due(ss_wake_coalesce_t *c, uint64_t now, uint32_t seq)
{
    if (!c) return false;
    if (seq != c->seen_seq) {
        if (!c->pending) c->heard_ms = now;
        c->pending = true;
        c->seen_seq = seq;
    }
    if (!c->pending) return false;
    if (c->have_last && now < c->last_start_ms + SS_WAKE_MIN_GAP_MS) return false;
    return true;
}

void ss_wake_coalesce_started(ss_wake_coalesce_t *c, uint64_t now, uint32_t seq)
{
    if (!c) return;
    c->have_last = true;
    c->last_start_ms = now;
    /* this check-in covers every wake counted up to seq; a later one waits for the next */
    c->seen_seq = seq;
    c->pending = false;
}
