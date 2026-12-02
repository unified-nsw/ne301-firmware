/**
 * @file ss_play.c
 * @brief SiteSentry fork (us-v4.3.1-18): play_recording, the pure part. See ss_play.h.
 */
#include "ss_play.h"
#include "ss_recindex.h"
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

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

/* ---------- the commands ---------- */

static bool whole_in(const cJSON *v, double lo, double hi, double *out)
{
    if (!cJSON_IsNumber(v)) return false;
    double d = v->valuedouble;
    if (!isfinite(d) || d != floor(d) || d < lo || d > hi) return false;
    *out = d;
    return true;
}

bool ss_parse_play_recording(const cJSON *obj, ss_play_cmd_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->duration_s = SS_PLAY_DURATION_DEFAULT_S;
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "playback settings are not an object");

    /* the recording first: a refusal still says which one it was for */
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(obj, "recording_id");
    ss_reckey_t k;
    if (!cJSON_IsString(id) || strlen(id->valuestring) >= sizeof(out->recording_id))
        return fail_with(reason, rlen, "recording_id must be a recording id");
    copy_str(out->recording_id, sizeof(out->recording_id), id->valuestring);
    if (!ss_reckey_parse(id->valuestring, &k)) return fail_with(reason, rlen, "recording_id must be a recording id");

    double v;
    const cJSON *off = cJSON_GetObjectItemCaseSensitive(obj, "offset_ms");
    if (off && !cJSON_IsNull(off)) {
        if (!whole_in(off, 0, SS_PLAY_OFFSET_MAX_MS, &v)) return fail_with(reason, rlen, "offset_ms must be a whole number of ms, 0 or more");
        out->offset_ms = (uint32_t)v;
    }
    const cJSON *speed = cJSON_GetObjectItemCaseSensitive(obj, "speed");
    if (speed && !cJSON_IsNull(speed)) {
        if (!cJSON_IsNumber(speed) || speed->valuedouble != 1.0) return fail_with(reason, rlen, SS_PLAY_WHY_SPEED);
    }
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(obj, "url");
    if (!cJSON_IsString(url) || !ss_live_url_ok(url->valuestring, &out->tls))
        return fail_with(reason, rlen, "url must be rtmp:// or rtmps://, host and app only");
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(obj, "key");
    if (!cJSON_IsString(key) || !ss_live_key_ok(key->valuestring))
        return fail_with(reason, rlen, "key must be 1 to 255 printable characters, no space or /");
    const cJSON *d = cJSON_GetObjectItemCaseSensitive(obj, "duration_s");
    if (d && !cJSON_IsNull(d)) {
        if (!whole_in(d, SS_PLAY_DURATION_MIN_S, SS_PLAY_DURATION_MAX_S, &v)) return fail_with(reason, rlen, "duration_s must be 30 to 600");
        out->duration_s = (uint16_t)v;
    }
    copy_str(out->url, sizeof(out->url), url->valuestring);
    copy_str(out->key, sizeof(out->key), key->valuestring);
    return true;
}

void ss_parse_stop_playback(ss_play_cmd_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->stop = true;
}

/* ---------- the state machine ---------- */

const char *ss_play_state_name(ss_play_state_t s)
{
    switch (s) {
    case SS_PLAY_STARTING: return "starting";
    case SS_PLAY_PLAYING:  return "playing";
    case SS_PLAY_ENDED:    return "ended";
    case SS_PLAY_FAILED:   return "failed";
    default:               return "off";
    }
}

void ss_play_init(ss_play_t *p)
{
    if (!p) return;
    wipe(p, sizeof(*p));
    p->state = SS_PLAY_OFF;
}

static void forget_address(ss_play_t *p)
{
    wipe(p->url, sizeof(p->url));
    wipe(p->key, sizeof(p->key));
}

static void finish(ss_play_t *p, ss_play_state_t st, const char *reason)
{
    p->want = false;
    p->state = st;
    copy_str(p->reason, sizeof(p->reason), reason);
    forget_address(p);
    p->notify = true;
}

void ss_play_request(ss_play_t *p, const ss_play_cmd_t *c, uint64_t now_ms)
{
    if (!p || !c) return;
    if (c->stop) {
        p->want = false;
        p->state = SS_PLAY_OFF;
        p->reason[0] = '\0';
        p->fgen++;   /* the reader lets go of the recording */
        forget_address(p);
        return;
    }
    bool same = p->want && strcmp(p->url, c->url) == 0 && strcmp(p->key, c->key) == 0;
    p->until_ms = now_ms + (uint64_t)c->duration_s * 1000u;
    p->reason[0] = '\0';
    copy_str(p->recording_id, sizeof(p->recording_id), c->recording_id);
    p->offset_ms = c->offset_ms;
    p->position_ms = c->offset_ms;
    memset(&p->info, 0, sizeof(p->info));
    p->fgen++;
    if (p->fgen == 0) p->fgen = 1;
    p->want = true;
    p->state = SS_PLAY_STARTING;
    p->notify = true;
    if (same) return;   /* DECISION: the same address keeps the connection, only the recording changes */
    p->tls = c->tls;
    copy_str(p->url, sizeof(p->url), c->url);
    copy_str(p->key, sizeof(p->key), c->key);
    p->gen++;
    if (p->gen == 0) p->gen = 1;
}

void ss_play_refuse(ss_play_t *p, const char *recording_id, const char *reason)
{
    if (!p) return;
    copy_str(p->recording_id, sizeof(p->recording_id), recording_id);
    memset(&p->info, 0, sizeof(p->info));
    p->position_ms = 0;
    p->fgen++;
    if (p->fgen == 0) p->fgen = 1;
    finish(p, SS_PLAY_FAILED, reason && reason[0] ? reason : "the recording could not be played");
}

void ss_play_preempt(ss_play_t *p, const char *reason)
{
    if (!p || !p->want) return;
    p->fgen++;
    if (p->fgen == 0) p->fgen = 1;
    finish(p, SS_PLAY_ENDED, reason);
}

ss_play_do_t ss_play_step(ss_play_t *p, uint64_t now_ms, const char *gate, ss_live_link_t link, ss_play_job_t *job)
{
    if (!p) return SS_PLAY_DO_NOTHING;
    bool running = link != SS_LIVE_LINK_NONE;
    if (!p->want) return running ? SS_PLAY_DO_DISCONNECT : SS_PLAY_DO_NOTHING;
    if (gate) {
        p->fgen++;
        finish(p, SS_PLAY_FAILED, gate);
        return running ? SS_PLAY_DO_DISCONNECT : SS_PLAY_DO_NOTHING;
    }
    if (now_ms >= p->until_ms) {
        p->fgen++;
        finish(p, SS_PLAY_ENDED, SS_PLAY_WHY_TIME);
        return running ? SS_PLAY_DO_DISCONNECT : SS_PLAY_DO_NOTHING;
    }
    if (p->sent_gen != p->gen) {
        if (job) {
            job->gen = p->gen;
            job->tls = p->tls;
            copy_str(job->url, sizeof(job->url), p->url);
            copy_str(job->key, sizeof(job->key), p->key);
        }
        p->sent_gen = p->gen;
        p->state = SS_PLAY_STARTING;
        return SS_PLAY_DO_CONNECT;
    }
    switch (link) {
    case SS_LIVE_LINK_UP:
    case SS_LIVE_LINK_CONNECTING:
        break;   /* playing or starting is the reader's to say */
    case SS_LIVE_LINK_LOST:
        p->fgen++;
        finish(p, SS_PLAY_FAILED, SS_LIVE_WHY_LOST);
        return SS_PLAY_DO_DISCONNECT;
    case SS_LIVE_LINK_NONE:
    default:
        /* connected for this gen, now gone: stopped on the camera's own web page */
        p->fgen++;
        finish(p, SS_PLAY_FAILED, SS_PLAY_WHY_STOPPED);
        break;
    }
    return SS_PLAY_DO_NOTHING;
}

void ss_play_connected(ss_play_t *p, uint32_t gen, bool ok, const char *reason)
{
    if (!p || !p->want || gen != p->gen) return;
    if (ok) return;   /* playing once the reader sends the first frame */
    p->fgen++;
    finish(p, SS_PLAY_FAILED, reason && reason[0] ? reason : SS_LIVE_WHY_FAILED);
}

bool ss_play_take_file(ss_play_t *p, uint32_t *have, char *recording_id, size_t idn, uint32_t *offset_ms)
{
    if (!p || !have || !p->want || *have == p->fgen) return false;
    *have = p->fgen;
    copy_str(recording_id, idn, p->recording_id);
    if (offset_ms) *offset_ms = p->offset_ms;
    return true;
}

void ss_play_loaded(ss_play_t *p, uint32_t fgen, bool ok, const ss_play_info_t *info, const char *reason)
{
    if (!p || !p->want || fgen != p->fgen) return;
    if (!ok) {
        finish(p, SS_PLAY_FAILED, reason && reason[0] ? reason : SS_PLAY_WHY_READ);
        return;
    }
    if (info) p->info = *info;
    p->position_ms = p->info.start_ms;
    p->state = SS_PLAY_PLAYING;
    p->notify = true;
}

void ss_play_position(ss_play_t *p, uint32_t fgen, uint32_t position_ms)
{
    if (!p || fgen != p->fgen) return;
    p->position_ms = position_ms;
}

void ss_play_finished(ss_play_t *p, uint32_t fgen, bool failed, const char *reason)
{
    if (!p || !p->want || fgen != p->fgen) return;
    finish(p, failed ? SS_PLAY_FAILED : SS_PLAY_ENDED, reason && reason[0] ? reason : (failed ? SS_PLAY_WHY_READ : SS_PLAY_WHY_END));
}

bool ss_play_take_notify(ss_play_t *p)
{
    if (!p || !p->notify) return false;
    p->notify = false;
    return true;
}

void ss_play_status_json(const ss_play_t *p, cJSON *st)
{
    if (!p || !st) return;
    if (p->state == SS_PLAY_OFF && !p->recording_id[0]) {
        cJSON *o = cJSON_AddObjectToObject(st, "playback");
        if (o) cJSON_AddStringToObject(o, "state", "off");
        return;
    }
    cJSON *o = cJSON_AddObjectToObject(st, "playback");
    if (!o) return;
    cJSON_AddStringToObject(o, "state", ss_play_state_name(p->state));
    if (p->recording_id[0]) cJSON_AddStringToObject(o, "recording_id", p->recording_id);
    else cJSON_AddNullToObject(o, "recording_id");
    cJSON_AddNumberToObject(o, "position_ms", p->position_ms);
    if (p->info.duration_ms) {
        cJSON_AddNumberToObject(o, "duration_ms", p->info.duration_ms);
        cJSON_AddNumberToObject(o, "width", p->info.width);
        cJSON_AddNumberToObject(o, "height", p->info.height);
        cJSON_AddNumberToObject(o, "fps", p->info.fps);
        if (p->info.open) cJSON_AddBoolToObject(o, "still_recording", true);
    } else {
        cJSON_AddNullToObject(o, "duration_ms");
    }
    if (p->state == SS_PLAY_ENDED || p->state == SS_PLAY_FAILED)
        cJSON_AddStringToObject(o, "reason", p->reason[0] ? p->reason : (p->state == SS_PLAY_ENDED ? SS_PLAY_WHY_END : SS_LIVE_WHY_FAILED));
}

/* ---------- the recording's frames ---------- */

static uint32_t sample_size(const ss_rectrack_t *t, uint32_t i) { return t->sample[i] & 0x7fffffffu; }
static bool sample_key(const ss_rectrack_t *t, uint32_t i) { return (t->sample[i] >> 31) != 0; }

uint32_t ss_play_seek(const ss_rectrack_t *t, uint32_t offset_ms)
{
    if (!t || t->count == 0) return t ? t->count : 0;
    uint32_t best = t->count, first = t->count;
    for (uint32_t i = 0; i < t->count; i++) {
        if (!sample_key(t, i)) continue;
        if (first == t->count) first = i;
        if (t->ts[i] <= offset_ms) best = i;
        else break;
    }
    return best != t->count ? best : first;
}

uint8_t ss_play_fps(const ss_rectrack_t *t)
{
    if (!t || t->count < 2) return 0;
    uint32_t span = t->ts[t->count - 1] - t->ts[0];
    if (span == 0) return 0;
    uint32_t f = (uint32_t)(((uint64_t)(t->count - 1) * 1000u + span / 2u) / span);
    return (uint8_t)(f > 255 ? 255 : f);
}

uint64_t ss_play_offset_of(const ss_rectrack_t *t, uint32_t i)
{
    uint64_t off = SS_RECMP4_HEAD_BYTES;
    if (!t) return off;
    if (i > t->count) i = t->count;
    for (uint32_t k = 0; k < i; k++) off += sample_size(t, k);
    return off;
}

uint32_t ss_play_max_frame(const ss_rectrack_t *t)
{
    uint32_t m = 0;
    if (!t) return 0;
    for (uint32_t i = 0; i < t->count; i++) if (sample_size(t, i) > m) m = sample_size(t, i);
    return m;
}

int ss_play_to_annexb(uint8_t *buf, uint32_t len)
{
    if (!buf || len < 5) return -1;
    uint32_t p = 0;
    while (p < len) {
        if (len - p < 5) return -1;
        uint32_t n = ((uint32_t)buf[p] << 24) | ((uint32_t)buf[p + 1] << 16) | ((uint32_t)buf[p + 2] << 8) | buf[p + 3];
        if (n == 0 || n > len - p - 4) return -1;
        buf[p] = 0; buf[p + 1] = 0; buf[p + 2] = 0; buf[p + 3] = 1;
        p += 4 + n;
    }
    return 0;
}

/* ---------- pacing ---------- */

void ss_play_cur_start(ss_play_cur_t *c, const ss_rectrack_t *t, uint32_t first, uint64_t now_ms, uint32_t ts_base)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->t = t;
    c->first = c->next = first;
    c->next_off = ss_play_offset_of(t, first);
    c->t0_ms = now_ms;
    c->ts_base = ts_base;
}

void ss_play_cur_track(ss_play_cur_t *c, const ss_rectrack_t *t)
{
    if (c) c->t = t;
}

static uint32_t rel_ms(const ss_play_cur_t *c, uint32_t i)
{
    return c->t->ts[i] - c->t->ts[c->first];
}

ss_play_tick_t ss_play_cur_tick(ss_play_cur_t *c, uint64_t now_ms, bool burst, uint32_t *wait_ms)
{
    if (wait_ms) *wait_ms = 0;
    if (!c || !c->t) return SS_PLAY_TICK_END;
    if (burst) {
        /* DECISION (Lucas's brief): the alarm photos go first. Nothing goes out while a burst
         * runs and the recording's clock stops, so it carries on where it was */
        if (!c->holding) { c->holding = true; c->hold_since = now_ms; }
        return SS_PLAY_TICK_HOLD;
    }
    if (c->holding) {
        uint64_t held = now_ms > c->hold_since ? now_ms - c->hold_since : 0;
        c->t0_ms += held;
        c->held_ms += (uint32_t)held;
        c->holding = false;
    }
    if (c->next >= c->t->count) return SS_PLAY_TICK_END;
    uint64_t due = c->t0_ms + rel_ms(c, c->next);
    if (now_ms < due) {
        if (wait_ms) *wait_ms = (uint32_t)(due - now_ms);
        return SS_PLAY_TICK_WAIT;
    }
    if (now_ms - due > SS_PLAY_LATE_MS) c->t0_ms += now_ms - due;   /* behind (a slow card or link): no catching up */
    return SS_PLAY_TICK_SEND;
}

uint32_t ss_play_cur_ts(const ss_play_cur_t *c)
{
    if (!c || !c->t || c->next >= c->t->count) return c ? ss_play_cur_next_base(c) : 0;
    return c->ts_base + rel_ms(c, c->next);
}

uint32_t ss_play_cur_pos(const ss_play_cur_t *c)
{
    if (!c || !c->t || c->t->count == 0) return 0;
    uint32_t i = c->next < c->t->count ? c->next : c->t->count - 1;
    return c->t->ts[i] - c->t->ts[0];
}

void ss_play_cur_sent(ss_play_cur_t *c)
{
    if (!c || !c->t || c->next >= c->t->count) return;
    c->next_off += sample_size(c->t, c->next);
    c->next++;
    c->sent++;
}

uint32_t ss_play_cur_next_base(const ss_play_cur_t *c)
{
    if (!c || !c->t || c->next == c->first) return c ? c->ts_base : 0;
    uint32_t last = rel_ms(c, c->next - 1);
    uint32_t step = 33;
    if (c->next - c->first >= 2) {
        uint32_t d = last - rel_ms(c, c->next - 2);
        if (d > 0 && d < 1000) step = d;
    }
    return c->ts_base + last + step;
}

/* ---------- reading the card ---------- */

int ss_play_src_open(ss_play_src_t *s, const ss_recfs_ops_t *ops, const ss_reckey_t *key)
{
    if (!s || !ops || !key) return -1;
    memset(s, 0, sizeof(*s));
    char mp4[SS_REC_PATH_MAX];
    ss_reckey_paths(key, NULL, mp4, NULL, sizeof(mp4));
    s->ops = ops;
    s->fd = ops->open(ops->ctx, mp4, "r");
    return s->fd ? 0 : -1;
}

int ss_play_src_read(ss_play_src_t *s, uint64_t off, uint8_t *buf, uint32_t n)
{
    if (!s || !s->fd || !buf || off > 0xffffffffull) return -1;
    if (s->ops->seek(s->ops->ctx, s->fd, (uint32_t)off) != 0) return -1;
    uint32_t got = 0;
    while (got < n) {
        int r = s->ops->read(s->ops->ctx, s->fd, buf + got, n - got);
        if (r <= 0) return -1;
        got += (uint32_t)r;
    }
    return 0;
}

void ss_play_src_close(ss_play_src_t *s)
{
    if (!s) return;
    if (s->fd && s->ops) (void)s->ops->close(s->ops->ctx, s->fd);
    s->fd = NULL;
}
