/**
 * @file ss_clip.c
 * @brief SiteSentry fork: alarm clips, the parts that decide things. Pure (cJSON and the C
 *        library only). See ss_clip.h and docs/SITESENTRY.md "Alarm clips".
 */
#include "ss_clip.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

#define CLOCK_VALID_FROM 1704067200LL   /* 2024-01-01: before that the clock was never set */
#define URL_MAX_USE_MS   (2u * 3600u * 1000u)
#define URL_MIN_USE_MS   60000u

static void copy_str(char *dst, size_t size, const char *src)
{
    if (!dst || size == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* 1 to 63 printable ASCII characters (as a command id) */
static bool usable_id(const char *s)
{
    if (!s) return false;
    size_t n = strlen(s);
    if (n == 0 || n >= SS_ID_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e) return false;
    }
    return true;
}

/* ====================================================================================== */
/* 1. the recorder                                                                         */
/* ====================================================================================== */

static inline uint16_t at(const ss_rec_t *r, uint32_t k)
{
    return (uint16_t)((r->first + k) % r->tab_cap);
}

/* a <= b on a 32-bit millisecond clock that may wrap */
static inline bool ts_le(uint32_t a, uint32_t b)
{
    return (int32_t)(b - a) >= 0;
}

void ss_rec_init(ss_rec_t *r, uint8_t *arena, uint32_t cap, ss_rec_entry_t *tab, uint16_t tab_cap)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->arena = arena;
    r->cap = cap;
    r->tab = tab;
    r->tab_cap = tab_cap;
}

void ss_rec_reset(ss_rec_t *r, bool standby, uint32_t pre_ms)
{
    if (!r) return;
    r->first = 0;
    r->count = 0;
    r->state = (standby && r->arena && r->tab) ? SS_REC_STANDBY : SS_REC_IDLE;
    r->pre_ms = pre_ms;
    r->post_ms = 0;
    r->end_set = false;
    r->ended = SS_REC_END_NONE;
    r->dropped_while_recording = 0;
}

static void drop_front(ss_rec_t *r)
{
    if (r->count == 0) return;
    r->first = at(r, 1);
    r->count--;
    if (r->count == 0) r->first = 0;
}

/* drop the oldest frame and everything up to the next key frame */
static void drop_gop(ss_rec_t *r)
{
    drop_front(r);
    while (r->count > 0 && !r->tab[r->first].key) drop_front(r);
}

/* the index (0 = oldest) of the first key frame after the oldest one, or -1 */
static int second_key(const ss_rec_t *r)
{
    for (uint32_t k = 1; k < r->count; k++) if (r->tab[at(r, k)].key) return (int)k;
    return -1;
}

/* keep from the latest key frame at or before limit_ms */
static void trim_to(ss_rec_t *r, uint32_t limit_ms)
{
    for (;;) {
        int k = second_key(r);
        if (k < 0 || !ts_le(r->tab[at(r, (uint32_t)k)].ts_ms, limit_ms)) return;
        drop_gop(r);
    }
}

/* where a frame of size bytes can go, or false */
static bool find_space(const ss_rec_t *r, uint32_t size, uint32_t *off)
{
    if (size > r->cap) return false;
    if (r->count == 0) { *off = 0; return true; }
    const ss_rec_entry_t *f = &r->tab[r->first];
    const ss_rec_entry_t *l = &r->tab[at(r, r->count - 1u)];
    uint32_t start = f->off, end = l->off + l->size;
    if (l->off >= start) {            /* in one piece: [start, end) */
        if (size <= r->cap - end) { *off = end; return true; }
        if (size <= start) { *off = 0; return true; }
        return false;
    }
    /* wrapped: [start, cap) then [0, end) */
    if (end + size <= start) { *off = end; return true; }
    return false;
}

bool ss_rec_trigger(ss_rec_t *r, uint32_t now_ms, uint32_t pre_ms, uint32_t post_ms)
{
    if (!r || !r->arena || !r->tab) return false;
    if (r->state == SS_REC_RECORDING || r->state == SS_REC_DONE) return false;
    r->pre_ms = pre_ms;
    r->post_ms = post_ms;
    r->trigger_ms = now_ms;
    r->ended = SS_REC_END_NONE;
    r->dropped_while_recording = 0;
    if (r->state == SS_REC_STANDBY && r->count > 0) {
        trim_to(r, now_ms - pre_ms);
        r->end_ms = now_ms + post_ms;
        r->end_set = true;
    } else {
        /* nothing held: the clip starts at the next key frame and lasts the whole duration */
        r->first = 0;
        r->count = 0;
        r->end_set = false;
    }
    r->state = SS_REC_RECORDING;
    return true;
}

static ss_rec_state_t finish(ss_rec_t *r, ss_rec_end_t why)
{
    r->state = SS_REC_DONE;
    r->ended = why;
    return r->state;
}

ss_rec_state_t ss_rec_push(ss_rec_t *r, const uint8_t *data, uint32_t size, uint32_t ts_ms, bool key)
{
    if (!r) return SS_REC_IDLE;
    if (r->state != SS_REC_STANDBY && r->state != SS_REC_RECORDING) return r->state;
    if (!data || size == 0) return r->state;
    bool recording = r->state == SS_REC_RECORDING;

    if (r->count == 0 && !key) return r->state;   /* a clip (and the rolling buffer) starts at a key frame */
    if (recording && !r->end_set) {
        r->end_ms = ts_ms + r->pre_ms + r->post_ms;
        r->end_set = true;
    }
    if (recording && ts_le(r->end_ms, ts_ms)) return finish(r, SS_REC_END_TIME);

    if (r->count >= r->tab_cap) {
        if (recording) return finish(r, SS_REC_END_FRAMES);
        drop_gop(r);
        if (r->count == 0 && !key) return r->state;
    }
    uint32_t off = 0;
    while (!find_space(r, size, &off)) {
        if (recording || r->count == 0) {
            if (recording) { r->dropped_while_recording++; return finish(r, SS_REC_END_BYTES); }
            return r->state;   /* a single frame bigger than the arena: never kept */
        }
        drop_gop(r);
        if (r->count == 0 && !key) return r->state;
    }
    memcpy(r->arena + off, data, size);
    ss_rec_entry_t *e = &r->tab[at(r, r->count)];
    e->off = off;
    e->size = size;
    e->ts_ms = ts_ms;
    e->key = key ? 1 : 0;
    r->count++;

    if (!recording) trim_to(r, ts_ms - r->pre_ms);
    return r->state;
}

uint32_t ss_rec_frames(const ss_rec_t *r, ss_mp4_frame_t *out, uint32_t max)
{
    if (!r || !out) return 0;
    uint32_t n = 0;
    for (uint32_t k = 0; k < r->count && n < max; k++, n++) {
        const ss_rec_entry_t *e = &r->tab[at(r, k)];
        out[n].data = r->arena + e->off;
        out[n].size = e->size;
        out[n].ts_ms = e->ts_ms;
        out[n].key = e->key != 0;
    }
    return n;
}

uint32_t ss_rec_bytes(const ss_rec_t *r)
{
    uint32_t b = 0;
    if (!r) return 0;
    for (uint32_t k = 0; k < r->count; k++) b += r->tab[at(r, k)].size;
    return b;
}

uint32_t ss_rec_span_ms(const ss_rec_t *r)
{
    if (!r || r->count < 2) return 0;
    return r->tab[at(r, r->count - 1u)].ts_ms - r->tab[r->first].ts_ms;
}

/* ====================================================================================== */
/* 2. the clip list                                                                        */
/* ====================================================================================== */

static bool written(ss_clip_state_t s)
{
    return s == SS_CLIP_READY || s == SS_CLIP_HAVE_URL || s == SS_CLIP_UPLOADED;
}

static void clear_url(ss_clip_t *c)
{
    c->url[0] = '\0';
    c->header_count = 0;
    memset(c->headers, 0, sizeof(c->headers));
    c->url_until_ms = 0;
}

void ss_clips_init(ss_clips_t *l)
{
    if (l) memset(l, 0, sizeof(*l));
}

int ss_clips_find(const ss_clips_t *l, const char *image_id)
{
    if (!l || !image_id || !image_id[0]) return -1;
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        if (l->c[i].state != SS_CLIP_FREE && strcmp(l->c[i].image_id, image_id) == 0) return i;
    }
    return -1;
}

int ss_clips_add_recording(ss_clips_t *l, const char *image_id, int64_t ts)
{
    if (!l) return -1;
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        if (l->c[i].state != SS_CLIP_FREE) continue;
        ss_clip_t *c = &l->c[i];
        memset(c, 0, sizeof(*c));
        c->state = SS_CLIP_RECORDING;
        c->seq = ++l->next_seq;
        copy_str(c->image_id, sizeof(c->image_id), image_id);
        c->ts = ts;
        return i;
    }
    return -1;
}

void ss_clips_free(ss_clips_t *l, int idx)
{
    if (!l || idx < 0 || idx >= SS_CLIP_MAX) return;
    memset(&l->c[idx], 0, sizeof(l->c[idx]));
}

void ss_clips_lose_id(ss_clips_t *l, const char *image_id, const char *reason)
{
    if (!l || !usable_id(image_id)) return;
    for (int i = 0; i < l->lost_count; i++) {
        if (strcmp(l->lost[i].image_id, image_id) == 0) {
            copy_str(l->lost[i].reason, sizeof(l->lost[i].reason), reason);
            return;
        }
    }
    if (l->lost_count >= SS_CLIP_LOST_MAX) {
        memmove(&l->lost[0], &l->lost[1], sizeof(l->lost[0]) * (SS_CLIP_LOST_MAX - 1));
        l->lost_count--;
    }
    ss_clip_lost_t *e = &l->lost[l->lost_count++];
    copy_str(e->image_id, sizeof(e->image_id), image_id);
    copy_str(e->reason, sizeof(e->reason), reason && reason[0] ? reason : "clip not available");
}

void ss_clips_lose(ss_clips_t *l, int idx, const char *reason)
{
    if (!l || idx < 0 || idx >= SS_CLIP_MAX || l->c[idx].state == SS_CLIP_FREE) return;
    ss_clips_lose_id(l, l->c[idx].image_id, reason);
    ss_clips_free(l, idx);
}

uint32_t ss_clips_count_on(const ss_clips_t *l, uint8_t fs, uint64_t *bytes)
{
    uint32_t n = 0;
    uint64_t b = 0;
    if (l) {
        for (int i = 0; i < SS_CLIP_MAX; i++) {
            if (written(l->c[i].state) && l->c[i].fs == fs) { n++; b += l->c[i].bytes; }
        }
    }
    if (bytes) *bytes = b;
    return n;
}

/* true when a was before b */
static bool older(const ss_clip_t *a, const ss_clip_t *b)
{
    if (a->ts != b->ts && a->ts > 0 && b->ts > 0) return a->ts < b->ts;
    return a->seq < b->seq;
}

int ss_clips_oldest_on(const ss_clips_t *l, uint8_t fs)
{
    int best = -1;
    if (!l) return -1;
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        if (!written(l->c[i].state) || l->c[i].fs != fs) continue;
        if (best < 0 || older(&l->c[i], &l->c[best])) best = i;
    }
    return best;
}

bool ss_clip_too_old(const ss_clip_t *c, int64_t now_unix)
{
    if (!c || !written(c->state) || now_unix < CLOCK_VALID_FROM || c->ts < CLOCK_VALID_FROM) return false;
    return now_unix - c->ts > (int64_t)SS_CLIP_MAX_AGE_S;
}

/* ---------- the portal's upload address ---------- */

static bool header_name_ok(const char *n)
{
    size_t len = strlen(n);
    if (len == 0 || len >= SS_CLIP_HEADER_NAME) return false;
    for (size_t i = 0; i < len; i++) {
        char ch = n[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-')) return false;
    }
    /* the camera sets these itself */
    static const char *const own[] = { "host", "content-length", "content-type", "connection", "transfer-encoding", "user-agent" };
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
        if (strlen(own[i]) != len) continue;
        size_t k = 0;
        for (; k < len; k++) {
            char a = n[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (a != own[i][k]) break;
        }
        if (k == len) return false;
    }
    return true;
}

static bool printable(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n >= max) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 0x21 || (unsigned char)s[i] > 0x7e) return false;
    return true;
}

static bool header_value_ok(const char *v)
{
    size_t n = strlen(v);
    if (n >= SS_CLIP_HEADER_VALUE) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)v[i] < 0x20 || (unsigned char)v[i] > 0x7e) return false;
    return true;
}

static bool parse_offer(const cJSON *j, ss_clip_offer_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!cJSON_IsObject(j)) return false;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(j, "id");
    const cJSON *img = cJSON_GetObjectItemCaseSensitive(j, "image_id");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(j, "url");
    if (!cJSON_IsString(id) || !usable_id(id->valuestring)) return false;
    if (!cJSON_IsString(img) || !usable_id(img->valuestring)) return false;
    /* DECISION: https only, and the URL is used exactly as given (it carries its own token) */
    if (!cJSON_IsString(url) || strncmp(url->valuestring, "https://", 8) != 0 || strlen(url->valuestring) <= 8 ||
        !printable(url->valuestring, SS_CLIP_URL_MAX)) return false;
    copy_str(o->id, sizeof(o->id), id->valuestring);
    copy_str(o->image_id, sizeof(o->image_id), img->valuestring);
    copy_str(o->url, sizeof(o->url), url->valuestring);

    const cJSON *h = cJSON_GetObjectItemCaseSensitive(j, "headers");
    if (h && !cJSON_IsNull(h)) {
        if (!cJSON_IsObject(h)) return false;
        const cJSON *e;
        cJSON_ArrayForEach(e, h) {
            if (o->header_count >= SS_CLIP_HEADERS_MAX) return false;
            if (!e->string || !header_name_ok(e->string) || !cJSON_IsString(e) || !header_value_ok(e->valuestring)) return false;
            copy_str(o->headers[o->header_count].name, SS_CLIP_HEADER_NAME, e->string);
            copy_str(o->headers[o->header_count].value, SS_CLIP_HEADER_VALUE, e->valuestring);
            o->header_count++;
        }
    }
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(j, "expires_at");
    if (cJSON_IsNumber(exp) && isfinite(exp->valuedouble) && exp->valuedouble > 0 && exp->valuedouble < 4102444800.0) {
        o->expires_at = (int64_t)exp->valuedouble;
    }
    const cJSON *mb = cJSON_GetObjectItemCaseSensitive(j, "max_bytes");
    if (cJSON_IsNumber(mb) && isfinite(mb->valuedouble) && mb->valuedouble >= 1 && mb->valuedouble <= 4294967295.0) {
        o->max_bytes = (uint32_t)mb->valuedouble;
    }
    return true;
}

int ss_clips_parse_offers(const char *body, size_t len, ss_clip_offer_t *out, int max)
{
    if (!body || len == 0 || !out || max <= 0) return 0;
    cJSON *root = cJSON_ParseWithLength(body, len);
    if (!root) return 0;
    int n = 0;
    const cJSON *f = cJSON_GetObjectItemCaseSensitive(root, "clip_upload");
    if (cJSON_IsObject(f)) {
        if (parse_offer(f, &out[0])) n = 1;
    } else if (cJSON_IsArray(f)) {
        const cJSON *e;
        cJSON_ArrayForEach(e, f) {
            if (n >= max) break;
            if (parse_offer(e, &out[n])) n++;
        }
    }
    cJSON_Delete(root);
    return n;
}

int ss_clips_offer_index(const ss_clips_t *l, const ss_clip_offer_t *o)
{
    return (l && o) ? ss_clips_find(l, o->image_id) : -1;
}

ss_offer_result_t ss_clips_apply_offer(ss_clips_t *l, const ss_clip_offer_t *o, uint64_t now_ms, int64_t now_unix)
{
    int idx = ss_clips_offer_index(l, o);
    if (idx < 0) return SS_OFFER_UNKNOWN;
    ss_clip_t *c = &l->c[idx];
    if (c->state == SS_CLIP_HAVE_URL && strcmp(c->upload_id, o->id) == 0 && strcmp(c->url, o->url) == 0) {
        return SS_OFFER_SAME;   /* a retried reply: keep the backoff as it is */
    }
    if (written(c->state) && o->max_bytes && c->bytes > o->max_bytes) return SS_OFFER_TOO_BIG;

    copy_str(c->upload_id, sizeof(c->upload_id), o->id);
    copy_str(c->url, sizeof(c->url), o->url);
    memcpy(c->headers, o->headers, sizeof(c->headers));
    c->header_count = o->header_count;
    c->max_bytes = o->max_bytes;
    uint64_t use_ms = SS_CLIP_URL_NO_CLOCK_MS;
    if (o->expires_at > 0 && now_unix >= CLOCK_VALID_FROM) {
        int64_t left_s = o->expires_at - now_unix - SS_CLIP_URL_MARGIN_S;
        /* DECISION: the camera's clock may be a little out, so a URL that looks expired is still
         * tried for a minute; the server decides. */
        int64_t ms = left_s * 1000;
        if (ms < (int64_t)URL_MIN_USE_MS) ms = URL_MIN_USE_MS;
        if (ms > (int64_t)URL_MAX_USE_MS) ms = URL_MAX_USE_MS;
        use_ms = (uint64_t)ms;
    }
    c->url_until_ms = now_ms + use_ms;
    if (c->state == SS_CLIP_RECORDING) {
        c->offered_while_recording = true;
    } else {
        c->state = SS_CLIP_HAVE_URL;
        c->next_try_ms = now_ms;
        c->net_failures = 0;
    }
    return SS_OFFER_TAKEN;
}

void ss_clips_written(ss_clips_t *l, int idx, uint64_t now_ms)
{
    if (!l || idx < 0 || idx >= SS_CLIP_MAX) return;
    ss_clip_t *c = &l->c[idx];
    if (c->url[0] && now_ms < c->url_until_ms) {
        c->state = SS_CLIP_HAVE_URL;
        c->next_try_ms = now_ms;
    } else {
        clear_url(c);
        c->state = SS_CLIP_READY;
    }
    c->offered_while_recording = false;
}

int ss_clips_next_put(ss_clips_t *l, uint64_t now_ms)
{
    int best = -1;
    if (!l) return -1;
    for (int i = 0; i < SS_CLIP_MAX; i++) {
        ss_clip_t *c = &l->c[i];
        if (c->state != SS_CLIP_HAVE_URL) continue;
        if (now_ms >= c->url_until_ms) {   /* the address ran out: ask for a new one */
            clear_url(c);
            c->state = SS_CLIP_READY;
            continue;
        }
        if (now_ms < c->next_try_ms) continue;
        /* DECISION: the newest clip first, so the latest alarm can be played soonest */
        if (best < 0 || older(&l->c[best], c)) best = i;
    }
    return best;
}

bool ss_clips_put_result(ss_clips_t *l, int idx, int status, uint64_t now_ms, char *reason, size_t rlen)
{
    if (reason && rlen) reason[0] = '\0';
    if (!l || idx < 0 || idx >= SS_CLIP_MAX) return false;
    ss_clip_t *c = &l->c[idx];
    if (c->state != SS_CLIP_HAVE_URL) return false;
    if (status >= 200 && status < 300) {
        clear_url(c);            /* one-time: never used again */
        c->state = SS_CLIP_UPLOADED;
        c->net_failures = 0;
        return false;
    }
    if (status <= 0) {
        /* no answer: try again with the same address, less and less often */
        if (c->net_failures < 16) c->net_failures++;
        uint64_t wait = (uint64_t)SS_CLIP_RETRY_MIN_MS << (c->net_failures - 1 < 5 ? c->net_failures - 1 : 5);
        if (wait > SS_CLIP_RETRY_MAX_MS) wait = SS_CLIP_RETRY_MAX_MS;
        c->next_try_ms = now_ms + wait;
        return false;
    }
    /* the server answered no: this address is spent; ask for a new one, a few times at most */
    clear_url(c);
    c->state = SS_CLIP_READY;
    c->refusals++;
    if (status == 413) {
        if (reason) snprintf(reason, rlen, "the server said the clip is too big (413)");
        return true;
    }
    if (c->refusals >= SS_CLIP_REFUSALS_MAX) {
        if (reason) snprintf(reason, rlen, "the server refused the clip %u times (last %d)", c->refusals, status);
        return true;
    }
    return false;
}

/* ---------- what an upload says ---------- */

/* the indexes of clips in the given states, newest first */
static int newest_first(const ss_clips_t *l, bool (*want)(ss_clip_state_t), int *out, int max)
{
    int n = 0;
    bool used[SS_CLIP_MAX] = { false };
    while (n < max) {
        int best = -1;
        for (int i = 0; i < SS_CLIP_MAX; i++) {
            if (used[i] || !want(l->c[i].state)) continue;
            if (best < 0 || older(&l->c[best], &l->c[i])) best = i;
        }
        if (best < 0) break;
        used[best] = true;
        out[n++] = best;
    }
    return n;
}

static bool is_waiting(ss_clip_state_t s)
{
    return s == SS_CLIP_RECORDING || s == SS_CLIP_READY || s == SS_CLIP_HAVE_URL;
}

static bool is_uploaded(ss_clip_state_t s)
{
    return s == SS_CLIP_UPLOADED;
}

void ss_clips_add_to_upload(const ss_clips_t *l, cJSON *root, ss_clip_sent_t *sent)
{
    if (sent) memset(sent, 0, sizeof(*sent));
    if (!l || !root) return;
    int idx[SS_CLIP_REPORT_MAX];

    int n = newest_first(l, is_waiting, idx, SS_CLIP_REPORT_MAX);
    if (n > 0) {
        cJSON *arr = cJSON_AddArrayToObject(root, "clips_waiting");
        for (int k = 0; arr && k < n; k++) {
            const ss_clip_t *c = &l->c[idx[k]];
            cJSON *e = cJSON_CreateObject();
            if (!e) break;
            cJSON_AddStringToObject(e, "image_id", c->image_id);
            cJSON_AddStringToObject(e, "state", c->state == SS_CLIP_RECORDING ? "recording"
                                               : c->state == SS_CLIP_READY ? "ready" : "uploading");
            if (c->ts > 0) cJSON_AddNumberToObject(e, "ts", (double)c->ts);
            if (c->state != SS_CLIP_RECORDING) {
                cJSON_AddNumberToObject(e, "bytes", c->bytes);
                cJSON_AddNumberToObject(e, "duration_ms", c->duration_ms);
            }
            cJSON_AddItemToArray(arr, e);
        }
    }

    n = newest_first(l, is_uploaded, idx, SS_CLIP_REPORT_MAX);
    if (n > 0) {
        cJSON *arr = cJSON_AddArrayToObject(root, "clip_done");
        for (int k = 0; arr && k < n; k++) {
            const ss_clip_t *c = &l->c[idx[k]];
            cJSON *e = cJSON_CreateObject();
            if (!e) break;
            cJSON_AddStringToObject(e, "id", c->upload_id);
            cJSON_AddStringToObject(e, "image_id", c->image_id);
            cJSON_AddNumberToObject(e, "bytes", c->bytes);
            cJSON_AddNumberToObject(e, "duration_ms", c->duration_ms);
            cJSON_AddStringToObject(e, "sha256", c->sha256);
            cJSON_AddNumberToObject(e, "width", c->width);
            cJSON_AddNumberToObject(e, "height", c->height);
            cJSON_AddStringToObject(e, "content_type", "video/mp4");
            cJSON_AddItemToArray(arr, e);
            if (sent) copy_str(sent->done[sent->done_count++], SS_ID_LEN, c->image_id);
        }
    }

    if (l->lost_count > 0) {
        cJSON *arr = cJSON_AddArrayToObject(root, "clips_lost");
        for (int k = 0; arr && k < l->lost_count && k < SS_CLIP_REPORT_MAX; k++) {
            cJSON *e = cJSON_CreateObject();
            if (!e) break;
            cJSON_AddStringToObject(e, "image_id", l->lost[k].image_id);
            cJSON_AddStringToObject(e, "reason", l->lost[k].reason);
            cJSON_AddItemToArray(arr, e);
            if (sent) copy_str(sent->lost[sent->lost_count++], SS_ID_LEN, l->lost[k].image_id);
        }
    }
}

int ss_clips_confirm(ss_clips_t *l, const ss_clip_sent_t *sent, int *remove, int max)
{
    if (!l || !sent) return 0;
    for (int s = 0; s < sent->lost_count; s++) {
        for (int i = 0; i < l->lost_count; i++) {
            if (strcmp(l->lost[i].image_id, sent->lost[s]) != 0) continue;
            memmove(&l->lost[i], &l->lost[i + 1], sizeof(l->lost[0]) * (size_t)(l->lost_count - i - 1));
            l->lost_count--;
            break;
        }
    }
    int n = 0;
    for (int s = 0; s < sent->done_count; s++) {
        int i = ss_clips_find(l, sent->done[s]);
        if (i < 0 || l->c[i].state != SS_CLIP_UPLOADED) continue;   /* e.g. offered a new address: upload again */
        if (remove && n < max) remove[n++] = i;
    }
    return n;
}

/* ---------- the record beside each file ---------- */

static bool hex64(const char *s)
{
    if (!s || strlen(s) != 64) return false;
    for (int i = 0; i < 64; i++) {
        char ch = s[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

cJSON *ss_clip_to_json(const ss_clip_t *c)
{
    if (!c || !written(c->state)) return NULL;
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    cJSON_AddNumberToObject(j, "v", 1);
    cJSON_AddStringToObject(j, "image_id", c->image_id);
    cJSON_AddStringToObject(j, "state", c->state == SS_CLIP_UPLOADED ? "uploaded" : "ready");
    cJSON_AddNumberToObject(j, "fs", c->fs);
    cJSON_AddNumberToObject(j, "ts", (double)c->ts);
    cJSON_AddNumberToObject(j, "duration_ms", c->duration_ms);
    cJSON_AddNumberToObject(j, "bytes", c->bytes);
    cJSON_AddNumberToObject(j, "width", c->width);
    cJSON_AddNumberToObject(j, "height", c->height);
    cJSON_AddStringToObject(j, "sha256", c->sha256);
    cJSON_AddNumberToObject(j, "refusals", c->refusals);
    if (c->state == SS_CLIP_UPLOADED) cJSON_AddStringToObject(j, "upload_id", c->upload_id);
    return j;
}

static bool num_in(const cJSON *j, const char *name, double lo, double hi, double *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, name);
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble) || v->valuedouble < lo || v->valuedouble > hi) return false;
    *out = v->valuedouble;
    return true;
}

bool ss_clip_from_json(const cJSON *j, ss_clip_t *c)
{
    if (!j || !c) return false;
    memset(c, 0, sizeof(*c));
    const cJSON *img = cJSON_GetObjectItemCaseSensitive(j, "image_id");
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(j, "state");
    const cJSON *sha = cJSON_GetObjectItemCaseSensitive(j, "sha256");
    double fs, ts, dur, bytes, w, h, ref = 0;
    if (!cJSON_IsString(img) || !usable_id(img->valuestring)) return false;
    if (!cJSON_IsString(st) || !cJSON_IsString(sha) || !hex64(sha->valuestring)) return false;
    if (!num_in(j, "fs", 0, 1, &fs) || !num_in(j, "ts", 0, 4102444800.0, &ts) ||
        !num_in(j, "duration_ms", 1, 600000, &dur) || !num_in(j, "bytes", 1, 4294967295.0, &bytes) ||
        !num_in(j, "width", 1, 65535, &w) || !num_in(j, "height", 1, 65535, &h)) return false;
    (void)num_in(j, "refusals", 0, 255, &ref);
    if (strcmp(st->valuestring, "uploaded") == 0) {
        const cJSON *up = cJSON_GetObjectItemCaseSensitive(j, "upload_id");
        if (!cJSON_IsString(up) || !usable_id(up->valuestring)) return false;
        copy_str(c->upload_id, sizeof(c->upload_id), up->valuestring);
        c->state = SS_CLIP_UPLOADED;
    } else if (strcmp(st->valuestring, "ready") == 0) {
        c->state = SS_CLIP_READY;
    } else {
        return false;
    }
    copy_str(c->image_id, sizeof(c->image_id), img->valuestring);
    copy_str(c->sha256, sizeof(c->sha256), sha->valuestring);
    c->fs = (uint8_t)fs;
    c->ts = (int64_t)ts;
    c->duration_ms = (uint32_t)dur;
    c->bytes = (uint32_t)bytes;
    c->width = (uint16_t)w;
    c->height = (uint16_t)h;
    c->refusals = (uint8_t)ref;
    return true;
}

void ss_clip_base_name(const char *image_id, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    size_t n = 0;
    for (const char *p = image_id ? image_id : ""; *p && n + 1 < out_size && n < 40; p++) {
        char ch = *p;
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        out[n++] = ok ? ch : '_';
    }
    if (n == 0 && out_size > 5) { memcpy(out, "clip", 4); n = 4; }
    out[n] = '\0';
}
