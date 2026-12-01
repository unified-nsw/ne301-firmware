/**
 * @file ss_live.c
 * @brief SiteSentry fork (us-v4.3.1-6): live_stream, the pure part. See ss_live.h.
 */
#include "ss_live.h"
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

/* wipes a secret so it does not linger in memory (volatile: not optimised away) */
static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static bool is_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool ss_live_url_ok(const char *url, bool *tls)
{
    if (!url) return false;
    size_t n = strlen(url);
    if (n == 0 || n > SS_LIVE_URL_MAX) return false;
    const char *p;
    bool secure;
    if (strncmp(url, "rtmps://", 8) == 0) { p = url + 8; secure = true; }
    else if (strncmp(url, "rtmp://", 7) == 0) { p = url + 7; secure = false; }
    else return false;

    /* host: letters, digits, dots and hyphens, starting with a letter or digit */
    const char *h = p;
    while (is_alnum(*p) || *p == '.' || *p == '-') p++;
    size_t hl = (size_t)(p - h);
    if (hl == 0 || hl > 253 || !is_alnum(h[0])) return false;

    /* optional port 1 to 65535 */
    if (*p == ':') {
        p++;
        long port = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            port = port * 10 + (*p - '0');
            p++;
            if (++digits > 5) return false;
        }
        if (digits == 0 || port < 1 || port > 65535) return false;
    }

    /* one application name, an optional trailing "/", and nothing else (the key follows it) */
    if (*p != '/') return false;
    p++;
    const char *a = p;
    while (is_alnum(*p) || *p == '.' || *p == '_' || *p == '-') p++;
    if (p == a || (size_t)(p - a) > 64) return false;
    if (*p == '/') p++;
    if (*p != '\0') return false;
    if (tls) *tls = secure;
    return true;
}

bool ss_live_key_ok(const char *key)
{
    if (!key) return false;
    size_t n = strlen(key);
    if (n == 0 || n > SS_LIVE_KEY_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)key[i];
        /* DECISION: no space (not printable in a URL) and no "/" (librtmp would read the part
         * before it as more of the application name) */
        if (c < 0x21 || c > 0x7e || c == '/') return false;
    }
    return true;
}

bool ss_parse_live_stream(const cJSON *obj, ss_live_stream_cmd_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->duration_s = SS_STREAM_DURATION_DEFAULT_S;
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "live stream settings are not an object");

    const cJSON *stop = cJSON_GetObjectItemCaseSensitive(obj, "stop");
    if (stop && !cJSON_IsNull(stop) && !cJSON_IsBool(stop)) return fail_with(reason, rlen, "stop must be true or false");
    if (cJSON_IsTrue(stop)) {
        out->stop = true;
        return true;
    }

    const cJSON *url = cJSON_GetObjectItemCaseSensitive(obj, "url");
    if (!cJSON_IsString(url) || !ss_live_url_ok(url->valuestring, &out->tls))
        return fail_with(reason, rlen, "url must be rtmp:// or rtmps://, host and app only");
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(obj, "key");
    if (!cJSON_IsString(key) || !ss_live_key_ok(key->valuestring))
        return fail_with(reason, rlen, "key must be 1 to 255 printable characters, no space or /");

    const cJSON *d = cJSON_GetObjectItemCaseSensitive(obj, "duration_s");
    if (d && !cJSON_IsNull(d)) {
        double v = cJSON_IsNumber(d) ? d->valuedouble : -1;
        if (!cJSON_IsNumber(d) || !isfinite(v) || v != floor(v) || v < SS_STREAM_DURATION_MIN_S || v > SS_STREAM_DURATION_MAX_S)
            return fail_with(reason, rlen, "duration_s must be 30 to 600");
        out->duration_s = (uint16_t)v;
    }
    copy_str(out->url, sizeof(out->url), url->valuestring);
    copy_str(out->key, sizeof(out->key), key->valuestring);
    return true;
}

/* ---------- masking ---------- */

typedef struct { char *p; size_t left; } sink_t;

static void put(sink_t *s, const char *t, size_t n)
{
    while (n-- && s->left > 1) { *s->p++ = *t++; s->left--; }
    *s->p = '\0';
}

void ss_live_mask(const char *url, const char *key, char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    sink_t s = { out, out_len };
    out[0] = '\0';
    if (!url) url = "";
    if (!key) key = "";
    size_t ul = strlen(url);
    put(&s, url, ul);
    if (!key[0]) return;
    if (ul == 0 || url[ul - 1] != '/') put(&s, "/", 1);

    const char *q = strchr(key, '?');
    if (!q) {
        /* a stock style stream key is itself the secret */
        put(&s, "***", 3);
        return;
    }
    put(&s, key, (size_t)(q - key) + 1);   /* the stream name (the camera id) and the "?" */
    const char *p = q + 1;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq) {
            put(&s, p, (size_t)(eq - p) + 1);   /* "name=" */
            if ((size_t)(eq - p) == 4 && strncmp(p, "user", 4) == 0) put(&s, eq + 1, (size_t)(end - eq - 1));
            else put(&s, "***", 3);
        } else if (end > p) {
            put(&s, "***", 3);                  /* a bare value may be a token */
        }
        if (!amp) break;
        put(&s, "&", 1);
        p = amp + 1;
    }
}

/* ---------- the power gate ---------- */

const char *ss_live_gate(ss_power_t effective, bool stays_awake)
{
    /* DECISION (brief): the same gate as detect mode: mains or solar, never battery */
    if (!ss_power_allows_detect(effective)) return SS_LIVE_WHY_BATTERY;
    /* DECISION: as live snapshots, only while the camera stays awake (Full speed); in Low power
     * mode it sleeps as soon as its wake-up task is done */
    if (!stays_awake) return SS_LIVE_WHY_LOW_POWER;
    return NULL;
}

/* ---------- the state machine ---------- */

const char *ss_live_state_name(ss_live_state_t s)
{
    switch (s) {
    case SS_LIVE_STARTING: return "starting";
    case SS_LIVE_ON:       return "on";
    case SS_LIVE_FAILED:   return "failed";
    default:               return "off";
    }
}

void ss_live_init(ss_live_t *l)
{
    if (!l) return;
    wipe(l, sizeof(*l));
    l->state = SS_LIVE_OFF;
}

static void forget_address(ss_live_t *l)
{
    wipe(l->url, sizeof(l->url));
    wipe(l->key, sizeof(l->key));
}

static void fail(ss_live_t *l, const char *reason)
{
    l->want = false;
    l->state = SS_LIVE_FAILED;
    copy_str(l->reason, sizeof(l->reason), reason && reason[0] ? reason : SS_LIVE_WHY_FAILED);
    forget_address(l);
    l->notify = true;
}

void ss_live_request(ss_live_t *l, const ss_live_stream_cmd_t *c, uint64_t now_ms)
{
    if (!l || !c) return;
    if (c->stop) {
        l->want = false;
        l->state = SS_LIVE_OFF;
        l->reason[0] = '\0';
        forget_address(l);
        return;
    }
    bool same = l->want && strcmp(l->url, c->url) == 0 && strcmp(l->key, c->key) == 0;
    l->until_ms = now_ms + (uint64_t)c->duration_s * 1000u;
    l->reason[0] = '\0';
    if (same) return;   /* DECISION: the same address only restarts the timer, no reconnect */
    l->want = true;
    l->tls = c->tls;
    copy_str(l->url, sizeof(l->url), c->url);
    copy_str(l->key, sizeof(l->key), c->key);
    l->gen++;
    if (l->gen == 0) l->gen = 1;   /* 0 means "none" in sent_gen */
    l->state = SS_LIVE_STARTING;
}

ss_live_do_t ss_live_step(ss_live_t *l, uint64_t now_ms, const char *gate, ss_live_link_t link, ss_live_job_t *job)
{
    if (!l) return SS_LIVE_DO_NOTHING;
    bool running = link != SS_LIVE_LINK_NONE;
    if (!l->want) return running ? SS_LIVE_DO_DISCONNECT : SS_LIVE_DO_NOTHING;

    if (gate) {
        fail(l, gate);
        return running ? SS_LIVE_DO_DISCONNECT : SS_LIVE_DO_NOTHING;
    }
    if (now_ms >= l->until_ms) {
        /* time is up: off, not failed (the portal knows the duration it asked for) */
        l->want = false;
        l->state = SS_LIVE_OFF;
        forget_address(l);
        return running ? SS_LIVE_DO_DISCONNECT : SS_LIVE_DO_NOTHING;
    }
    if (l->sent_gen != l->gen) {
        if (job) {
            job->gen = l->gen;
            job->tls = l->tls;
            copy_str(job->url, sizeof(job->url), l->url);
            copy_str(job->key, sizeof(job->key), l->key);
        }
        l->sent_gen = l->gen;
        l->state = SS_LIVE_STARTING;
        return SS_LIVE_DO_CONNECT;
    }

    /* connected for the latest start: follow the link */
    switch (link) {
    case SS_LIVE_LINK_UP:
        l->state = SS_LIVE_ON;   /* also back from a reconnect (no check-in for that) */
        break;
    case SS_LIVE_LINK_CONNECTING:
        if (l->state == SS_LIVE_ON) l->state = SS_LIVE_STARTING;   /* reconnecting after a drop */
        break;
    case SS_LIVE_LINK_LOST:
        fail(l, SS_LIVE_WHY_LOST);
        return SS_LIVE_DO_DISCONNECT;
    case SS_LIVE_LINK_NONE:
    default:
        /* the stream went away without the worker: stopped on the camera's own web page */
        fail(l, SS_LIVE_WHY_STOPPED);
        break;
    }
    return SS_LIVE_DO_NOTHING;
}

void ss_live_result(ss_live_t *l, uint32_t gen, bool ok, const char *reason)
{
    if (!l || !l->want || gen != l->gen) return;   /* replaced or stopped meanwhile */
    if (ok) {
        l->state = SS_LIVE_ON;
        l->notify = true;
    } else {
        fail(l, reason);
    }
}

bool ss_live_take_notify(ss_live_t *l)
{
    if (!l || !l->notify) return false;
    l->notify = false;
    return true;
}

/* SiteSentry fork (us-v4.3.1-7): the certificate reason says why, in a few words */
void ss_live_cert_reason(uint32_t verify_flags, char *out, size_t n)
{
    char why[SS_TLS_WHY_MAX + 1];
    if (!out || n == 0) return;
    if (ss_tls_why(verify_flags, 2, why, sizeof(why)) == 0) {
        snprintf(out, n, "%s", SS_LIVE_WHY_CERT);
        return;
    }
    snprintf(out, n, "%s (%s)", SS_LIVE_WHY_CERT, why);
}
