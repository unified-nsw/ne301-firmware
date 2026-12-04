/**
 * @file ss_recmode.c
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the parts that decide things. Pure
 *        (cJSON and the C library only). See ss_recmode.h and docs/SITESENTRY.md "Recording mode".
 */
#include "ss_recmode.h"
#include "ss_mp4.h"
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
    if (reason && len) copy_str(reason, len, text);
    return false;
}

/* ====================================================================================== */
/* 1. the commands                                                                         */
/* ====================================================================================== */

const char *ss_recmode_name(ss_recmode_t m)
{
    switch (m) {
    case SS_RECMODE_CLIPS: return "clips";
    case SS_RECMODE_RECORDING: return "recording";
    default: return "off";
    }
}

void ss_recmode_defaults(ss_recmode_cfg_t *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->mode = SS_RECMODE_OFF;
    c->pre_s = SS_REC_PRE_DEFAULT_S;
    c->post_s = SS_REC_POST_DEFAULT_S;
    c->max_s = SS_REC_MAX_DEFAULT_S;
}

/* an optional whole number: absent or null keeps *val, present must be in [lo, hi] */
static bool opt_int(const cJSON *obj, const char *name, long lo, long hi, long *val)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (!v || cJSON_IsNull(v)) return true;
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble)) return false;
    double d = v->valuedouble;
    if (d != floor(d) || d < (double)lo || d > (double)hi) return false;
    *val = (long)d;
    return true;
}

bool ss_parse_record_mode(const cJSON *obj, ss_recmode_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_recmode_defaults(out);
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "record mode settings are not an object");
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(obj, "mode");
    if (!cJSON_IsString(m)) return fail_with(reason, rlen, "mode must be off, clips or recording");
    if (strcmp(m->valuestring, "off") == 0) out->mode = SS_RECMODE_OFF;
    else if (strcmp(m->valuestring, "clips") == 0) out->mode = SS_RECMODE_CLIPS;
    else if (strcmp(m->valuestring, "recording") == 0) out->mode = SS_RECMODE_RECORDING;
    else return fail_with(reason, rlen, "mode must be off, clips or recording");
    long v = out->pre_s;
    if (!opt_int(obj, "pre_s", 0, SS_REC_PRE_MAX_S, &v)) return fail_with(reason, rlen, "pre_s must be 0 to 3");
    out->pre_s = (uint8_t)v;
    v = out->post_s;
    if (!opt_int(obj, "post_s", SS_REC_POST_MIN_S, SS_REC_POST_MAX_S, &v)) return fail_with(reason, rlen, "post_s must be 2 to 30");
    out->post_s = (uint8_t)v;
    v = out->max_s;
    if (!opt_int(obj, "max_s", SS_REC_MAX_MIN_S, SS_REC_MAX_MAX_S, &v)) return fail_with(reason, rlen, "max_s must be 30 to 600");
    out->max_s = (uint16_t)v;
    return true;
}

const char *ss_sd_status_name(ss_sd_status_t s)
{
    switch (s) {
    case SS_SD_MISSING: return "missing";
    case SS_SD_ERROR: return "error";
    case SS_SD_READ_ONLY: return "read_only";
    case SS_SD_FULL_CYCLING: return "full_cycling";
    default: return "ok";
    }
}

const char *ss_sd_status_reason(ss_sd_status_t s, bool full_of_other_files)
{
    switch (s) {
    case SS_SD_MISSING: return "There is no SD card in the camera.";
    case SS_SD_ERROR:
        return full_of_other_files ? "The SD card is full of files the camera did not make. Nothing new can be recorded."
                                   : "The SD card could not be read or written. Try another card.";
    case SS_SD_READ_ONLY: return "The SD card can be read but not written. It may be worn out: replace it.";
    case SS_SD_FULL_CYCLING: return "The card is full. The oldest recordings are being replaced by new ones.";
    default: return NULL;
    }
}

const char *ss_recmode_refusal(ss_recmode_t mode, ss_power_t power, bool stays_awake, ss_sd_status_t sd, bool card_in)
{
    if (mode == SS_RECMODE_OFF) return NULL;
    if (mode == SS_RECMODE_CLIPS) return ss_power_allows_detect(power) ? NULL : SS_REC_WHY_CLIPS_BATTERY;
    if (!ss_power_allows_detect(power)) return SS_REC_WHY_BATTERY;
    if (!stays_awake) return SS_REC_WHY_LOW_POWER;
    if (sd == SS_SD_MISSING || (sd == SS_SD_UNKNOWN && !card_in)) return SS_REC_WHY_NO_CARD;
    if (sd == SS_SD_ERROR || sd == SS_SD_READ_ONLY) return SS_REC_WHY_CARD_BAD;
    return NULL;
}

void ss_recmode_switch(ss_recmode_t *mode, bool *clips_enabled, ss_recmode_t to)
{
    if (mode) *mode = to;
    if (clips_enabled) *clips_enabled = (to == SS_RECMODE_CLIPS);
}

void ss_recmode_on_set_clips(ss_recmode_t *mode, bool clips_enabled)
{
    if (!mode) return;
    if (clips_enabled) *mode = SS_RECMODE_CLIPS;
    else if (*mode == SS_RECMODE_CLIPS) *mode = SS_RECMODE_OFF;
}

ss_recmode_t ss_recmode_initial(bool have_saved, ss_recmode_t saved, bool clips_enabled)
{
    if (have_saved) return saved;
    return clips_enabled ? SS_RECMODE_CLIPS : SS_RECMODE_OFF;
}

static bool card_ok(ss_sd_status_t s)
{
    return s == SS_SD_OK || s == SS_SD_FULL_CYCLING;
}

bool ss_rec_wanted(const ss_rec_inputs_t *in)
{
    if (!in || in->mode != SS_RECMODE_RECORDING) return false;
    return in->detect_on && !in->safe_mode && in->stays_awake && ss_power_allows_detect(in->power) &&
           !in->low_battery && !in->live && (in->armed != 0 || in->record_while_disarmed) && card_ok(in->sd);
}

const char *ss_rec_state(const ss_rec_inputs_t *in)
{
    if (!in || in->mode != SS_RECMODE_RECORDING) return "off";
    if (in->recording) return "recording";
    if (in->sd == SS_SD_MISSING) return "no_card";
    if (in->sd == SS_SD_ERROR || in->sd == SS_SD_READ_ONLY) return "card_error";
    if (!ss_power_allows_detect(in->power)) return "paused_on_battery";
    if (in->low_battery) return "paused_low_battery";
    if (!in->stays_awake) return "paused_low_power";
    if (in->safe_mode) return "safe_mode";
    if (!in->detect_on) return "detect_off";
    if (in->armed == 0 && !in->record_while_disarmed) return "disarmed";
    if (in->live) return "paused_live";
    if (in->sd == SS_SD_UNKNOWN) return "checking_card";
    return "waiting";
}

/* ---------- upload_recording ---------- */

static bool printable_id(const char *s, size_t max)
{
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n >= max) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 0x21 || (unsigned char)s[i] > 0x7e) return false;
    return true;
}

static bool header_name_ok(const char *n)
{
    size_t len = strlen(n);
    if (len == 0 || len >= SS_REC_HEADER_NAME) return false;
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

static bool header_value_ok(const char *v)
{
    size_t n = strlen(v);
    if (n >= SS_REC_HEADER_VALUE) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)v[i] < 0x20 || (unsigned char)v[i] > 0x7e) return false;
    return true;
}

/* checks every field; stores them only when out is given (the reply's command list keeps just
 * the recording id: the URL and headers are read again from the reply when the command is done) */
static bool parse_up(const cJSON *obj, ss_recup_cmd_t *out, char *rid_out, size_t rid_len, char *reason, size_t rlen)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "upload settings are not an object");
    const cJSON *rid = cJSON_GetObjectItemCaseSensitive(obj, "recording_id");
    if (!cJSON_IsString(rid) || !printable_id(rid->valuestring, SS_REC_ID_LEN))
        return fail_with(reason, rlen, "recording_id must be a recording's id");
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(obj, "url");
    /* DECISION: https only, used exactly as given (it carries its own token), as clip_upload */
    if (!cJSON_IsString(url) || strncmp(url->valuestring, "https://", 8) != 0 || strlen(url->valuestring) <= 8 ||
        !printable_id(url->valuestring, SS_REC_URL_MAX))
        return fail_with(reason, rlen, "url must be https://");
    const cJSON *h = cJSON_GetObjectItemCaseSensitive(obj, "headers");
    uint8_t hc = 0;
    if (h && !cJSON_IsNull(h)) {
        if (!cJSON_IsObject(h)) return fail_with(reason, rlen, "headers must be an object");
        const cJSON *e;
        cJSON_ArrayForEach(e, h) {
            if (hc >= SS_REC_HEADERS_MAX) return fail_with(reason, rlen, "at most 4 headers");
            if (!e->string || !header_name_ok(e->string) || !cJSON_IsString(e) || !header_value_ok(e->valuestring))
                return fail_with(reason, rlen, "a header the camera cannot send");
            if (out) {
                copy_str(out->headers[hc].name, SS_REC_HEADER_NAME, e->string);
                copy_str(out->headers[hc].value, SS_REC_HEADER_VALUE, e->valuestring);
            }
            hc++;
        }
    }
    int64_t expires = 0;
    uint32_t max_bytes = 0;
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(obj, "expires_at");
    if (exp && !cJSON_IsNull(exp)) {
        if (!cJSON_IsNumber(exp) || !isfinite(exp->valuedouble) || exp->valuedouble <= 0 || exp->valuedouble >= 4102444800.0)
            return fail_with(reason, rlen, "expires_at must be seconds since 1970");
        expires = (int64_t)exp->valuedouble;
    }
    const cJSON *mb = cJSON_GetObjectItemCaseSensitive(obj, "max_bytes");
    if (mb && !cJSON_IsNull(mb)) {
        if (!cJSON_IsNumber(mb) || !isfinite(mb->valuedouble) || mb->valuedouble < 1 || mb->valuedouble > 4294967295.0)
            return fail_with(reason, rlen, "max_bytes must be a size in bytes");
        max_bytes = (uint32_t)mb->valuedouble;
    }
    /* us-v4.3.1-21: optional; 9018 to 9020 ignore it and queue */
    bool replace = false;
    const cJSON *rp = cJSON_GetObjectItemCaseSensitive(obj, "replace");
    if (rp && !cJSON_IsNull(rp)) {
        if (!cJSON_IsBool(rp)) return fail_with(reason, rlen, "replace must be true or false");
        replace = cJSON_IsTrue(rp);
    }
    if (rid_out) copy_str(rid_out, rid_len, rid->valuestring);
    if (out) {
        out->replace = replace;
        out->header_count = hc;
        out->expires_at = expires;
        out->max_bytes = max_bytes;
        copy_str(out->recording_id, sizeof(out->recording_id), rid->valuestring);
        copy_str(out->url, sizeof(out->url), url->valuestring);
    }
    return true;
}

bool ss_parse_upload_recording(const cJSON *obj, ss_recup_cmd_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    return parse_up(obj, out, NULL, 0, reason, rlen);
}

bool ss_check_upload_recording(const cJSON *obj, ss_recup_ref_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    return parse_up(obj, NULL, out->recording_id, sizeof(out->recording_id), reason, rlen);
}

/* ---------- the upload queue (us-v4.3.1-21) ---------- */

void ss_recup_q_init(ss_recup_q_t *q)
{
    if (q) memset(q, 0, sizeof(*q));
}

void ss_recup_end(ss_recup_q_t *q, int slot, ss_recup_ended_t *out)
{
    if (!q || slot < 0 || slot >= SS_RECUP_SLOTS) return;
    ss_recup_slot_t *e = &q->s[slot];
    if (out) {
        memset(out, 0, sizeof(*out));
        out->slot = slot;
        if (e->used) {
            copy_str(out->rec_id, sizeof(out->rec_id), e->rec_id);
            copy_str(out->cmd[out->n++], SS_REC_CMD_ID_LEN, e->cmd_id);
            for (uint8_t k = 0; k < e->alias_n && k < SS_RECUP_ALIASES; k++) copy_str(out->cmd[out->n++], SS_REC_CMD_ID_LEN, e->alias[k]);
        }
    }
    memset(e, 0, sizeof(*e));
}

static bool slot_has_cmd(const ss_recup_slot_t *e, const char *cmd_id)
{
    if (strcmp(e->cmd_id, cmd_id) == 0) return true;
    for (uint8_t k = 0; k < e->alias_n && k < SS_RECUP_ALIASES; k++) if (strcmp(e->alias[k], cmd_id) == 0) return true;
    return false;
}

ss_recup_admit_t ss_recup_admit(ss_recup_q_t *q, const char *cmd_id, const char *rec_id, bool replace, int *slot,
                                ss_recup_ended_t *ended, int ended_cap, int *ended_n)
{
    if (ended_n) *ended_n = 0;
    if (slot) *slot = -1;
    if (!q || !cmd_id || !rec_id) return SS_RECUP_FULL;
    for (int i = 0; i < SS_RECUP_SLOTS; i++) if (q->s[i].used && slot_has_cmd(&q->s[i], cmd_id)) return SS_RECUP_DUPLICATE;
    if (replace) {
        /* the same recording already asked for to watch: join it, never start it again */
        for (int i = 0; i < SS_RECUP_SLOTS; i++) {
            ss_recup_slot_t *e = &q->s[i];
            if (!e->used || !e->replace || e->cancel || strcmp(e->rec_id, rec_id) != 0) continue;
            if (e->alias_n >= SS_RECUP_ALIASES) {
                /* full: the oldest alias is pushed out and told it was replaced */
                if (ended && ended_n && *ended_n < ended_cap) {
                    ss_recup_ended_t *x = &ended[(*ended_n)++];
                    memset(x, 0, sizeof(*x));
                    x->slot = -1;
                    copy_str(x->rec_id, sizeof(x->rec_id), e->rec_id);
                    copy_str(x->cmd[x->n++], SS_REC_CMD_ID_LEN, e->alias[0]);
                }
                memmove(e->alias[0], e->alias[1], (size_t)(SS_RECUP_ALIASES - 1) * SS_REC_CMD_ID_LEN);
                e->alias_n = SS_RECUP_ALIASES - 1;
            }
            copy_str(e->alias[e->alias_n++], SS_REC_CMD_ID_LEN, cmd_id);
            if (slot) *slot = i;
            return SS_RECUP_ALIAS;
        }
        /* every other request to watch ends: waiting ones now, the one in flight at its next piece */
        for (int i = 0; i < SS_RECUP_SLOTS; i++) {
            ss_recup_slot_t *e = &q->s[i];
            if (!e->used || !e->replace) continue;
            if (e->in_flight) { e->cancel = true; continue; }
            ss_recup_ended_t tmp, *x = (ended && ended_n && *ended_n < ended_cap) ? &ended[(*ended_n)++] : &tmp;
            ss_recup_end(q, i, x);
        }
    }
    for (int i = 0; i < SS_RECUP_SLOTS; i++) {
        ss_recup_slot_t *e = &q->s[i];
        if (e->used) continue;
        memset(e, 0, sizeof(*e));
        e->used = true;
        e->replace = replace;
        e->seq = ++q->next_seq;
        copy_str(e->rec_id, sizeof(e->rec_id), rec_id);
        copy_str(e->cmd_id, sizeof(e->cmd_id), cmd_id);
        if (slot) *slot = i;
        return SS_RECUP_NEW;
    }
    return SS_RECUP_FULL;
}

int ss_recup_pick(const ss_recup_q_t *q, const bool ready[SS_RECUP_SLOTS])
{
    if (!q || !ready) return -1;
    int best = -1;
    for (int i = 0; i < SS_RECUP_SLOTS; i++) {
        const ss_recup_slot_t *e = &q->s[i];
        if (!e->used || e->in_flight || e->cancel || !ready[i]) continue;
        if (best < 0) { best = i; continue; }
        const ss_recup_slot_t *b = &q->s[best];
        if (e->replace != b->replace) { if (e->replace) best = i; continue; }
        if ((int32_t)(e->seq - b->seq) < 0) best = i;
    }
    return best;
}

/* ====================================================================================== */
/* 2. the recorder                                                                         */
/* ====================================================================================== */

uint8_t ss_rec_class_of(const char *label)
{
    if (!label) return 0;
    if (strcmp(label, "person") == 0) return SS_REC_CLASS_PERSON;
    static const char *const vehicles[] = { "car", "truck", "bus", "motorcycle", "bicycle" };
    for (size_t i = 0; i < sizeof(vehicles) / sizeof(vehicles[0]); i++) {
        if (strcmp(label, vehicles[i]) == 0) return SS_REC_CLASS_VEHICLE;
    }
    return 0;
}

void ss_rec_classes_json(cJSON *arr, uint8_t mask)
{
    if (!arr) return;
    if (mask & SS_REC_CLASS_PERSON) cJSON_AddItemToArray(arr, cJSON_CreateString("person"));
    if (mask & SS_REC_CLASS_VEHICLE) cJSON_AddItemToArray(arr, cJSON_CreateString("vehicle"));
}

static inline uint16_t at(const ss_recq_t *q, uint32_t k)
{
    return (uint16_t)((q->first + k) % q->tab_cap);
}

/* a <= b on a 32-bit millisecond clock that may wrap */
static inline bool ts_le(uint32_t a, uint32_t b)
{
    return (int32_t)(b - a) >= 0;
}

void ss_recq_init(ss_recq_t *q, uint8_t *arena, uint32_t cap, ss_recq_entry_t *tab, uint16_t tab_cap)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->arena = arena;
    q->cap = cap;
    q->tab = tab;
    q->tab_cap = tab_cap;
    q->pre_ms = SS_REC_PRE_DEFAULT_S * 1000u;
    q->post_ms = SS_REC_POST_DEFAULT_S * 1000u;
    q->max_ms = SS_REC_MAX_DEFAULT_S * 1000u;
    q->roll_bytes = 0xffffffffu;
}

void ss_recq_config(ss_recq_t *q, uint32_t pre_ms, uint32_t post_ms, uint32_t max_ms, uint32_t roll_bytes)
{
    if (!q) return;
    q->pre_ms = pre_ms;
    q->post_ms = post_ms;
    q->max_ms = max_ms;
    q->roll_bytes = roll_bytes ? roll_bytes : 0xffffffffu;
}

static void drop_front(ss_recq_t *q)
{
    if (q->count == 0) return;
    q->first = at(q, 1);
    q->count--;
    if (q->decided > q->count) q->decided = q->count;
    if (q->count == 0) q->first = 0;
}

/* drops the oldest pre-roll frame and everything up to the next key frame (only while nothing
 * is decided: the pre-roll is then the front of the queue) */
static void drop_gop(ss_recq_t *q)
{
    drop_front(q);
    while (q->count > 0 && !q->tab[q->first].key) drop_front(q);
}

static int second_key(const ss_recq_t *q)
{
    for (uint32_t k = 1; k < q->count; k++) if (q->tab[at(q, k)].key) return (int)k;
    return -1;
}

/* the pre-roll: keep from the latest key frame at or before limit_ms */
static void trim_to(ss_recq_t *q, uint32_t limit_ms)
{
    if (q->decided != 0) return;
    for (;;) {
        int k = second_key(q);
        if (k < 0 || !ts_le(q->tab[at(q, (uint32_t)k)].ts_ms, limit_ms)) return;
        drop_gop(q);
    }
}

static bool find_space(const ss_recq_t *q, uint32_t size, uint32_t *off)
{
    if (size > q->cap) return false;
    if (q->count == 0) { *off = 0; return true; }
    const ss_recq_entry_t *f = &q->tab[q->first];
    const ss_recq_entry_t *l = &q->tab[at(q, q->count - 1u)];
    uint32_t start = f->off, end = l->off + l->size;
    if (l->off >= start) {
        if (size <= q->cap - end) { *off = end; return true; }
        if (size <= start) { *off = 0; return true; }
        return false;
    }
    if (end + size <= start) { *off = end; return true; }
    return false;
}

/* copies a frame in; the pre-roll may give up its oldest GOPs for it (may_trim) */
static ss_recq_entry_t *store(ss_recq_t *q, const uint8_t *data, uint32_t size, uint32_t ts, bool key, bool may_trim)
{
    if (size > q->cap) return NULL;
    while (q->count >= q->tab_cap) {
        if (!may_trim || q->decided != 0 || q->count == 0) return NULL;
        drop_gop(q);
        if (q->count == 0 && !key) return NULL;
    }
    uint32_t off = 0;
    while (!find_space(q, size, &off)) {
        if (!may_trim || q->decided != 0 || q->count == 0) return NULL;
        drop_gop(q);
        if (q->count == 0 && !key) return NULL;
    }
    memcpy(q->arena + off, data, size);
    ss_recq_entry_t *e = &q->tab[at(q, q->count)];
    e->off = off;
    e->size = size;
    e->ts_ms = ts;
    e->key = key ? 1 : 0;
    e->file = 0;
    e->pad = 0;
    q->count++;
    return e;
}

/* the SPS and PPS of a key frame (NULL when it has none) */
static void params_of(const uint8_t *d, uint32_t n, const uint8_t **sps, uint32_t *sl, const uint8_t **pps, uint32_t *pl)
{
    *sps = *pps = NULL;
    *sl = *pl = 0;
    uint32_t pos = 0, len = 0;
    const uint8_t *nal;
    while (ss_h264_next_nal(d, n, &pos, &nal, &len)) {
        uint8_t t = nal[0] & 0x1f;
        if (t == 7 && !*sps) { *sps = nal; *sl = len; }
        else if (t == 8 && !*pps) { *pps = nal; *pl = len; }
        else if (t == 5 || t == 1) break;   /* the picture: no parameter set after it */
    }
}

static void keep_params(ss_recq_t *q, const uint8_t *d, uint32_t n)
{
    const uint8_t *s, *p;
    uint32_t sl, pl;
    params_of(d, n, &s, &sl, &p, &pl);
    q->sps_len = (s && sl <= SS_RECQ_PARAM_MAX) ? (uint8_t)sl : 0;
    q->pps_len = (p && pl <= SS_RECQ_PARAM_MAX) ? (uint8_t)pl : 0;
    if (q->sps_len) memcpy(q->sps, s, q->sps_len);
    if (q->pps_len) memcpy(q->pps, p, q->pps_len);
}

/* true when a key frame carries parameter sets different from the file's */
static bool params_changed(const ss_recq_t *q, const uint8_t *d, uint32_t n)
{
    const uint8_t *s, *p;
    uint32_t sl, pl;
    params_of(d, n, &s, &sl, &p, &pl);
    if (!s || !p) return false;   /* none repeated: nothing to compare */
    if (!q->sps_len || !q->pps_len) return false;
    return sl != q->sps_len || pl != q->pps_len || memcmp(s, q->sps, sl) != 0 || memcmp(p, q->pps, pl) != 0;
}

static ss_recq_file_t *slot(ss_recq_t *q, uint16_t number)
{
    return &q->files[number % SS_RECQ_FILES];
}

static uint16_t open_file(ss_recq_t *q, uint32_t first_ts)
{
    uint16_t n = (uint16_t)(q->last_file + 1u);
    if (n == 0 || n == SS_RECQ_DISCARD) n = 1;
    q->last_file = n;
    ss_recq_file_t *f = slot(q, n);
    memset(f, 0, sizeof(*f));
    f->number = n;
    f->first_ts_ms = first_ts;
    f->last_ts_ms = first_ts;
    f->classes = q->det_classes;
    f->peak_pct = q->det_peak;
    q->file = n;
    return n;
}

static void end_file(ss_recq_t *q, ss_recq_end_t why)
{
    ss_recq_file_t *f = slot(q, q->file);
    if (f->number == q->file && !f->closed) {
        f->closed = true;
        f->why = why;
    }
}

static void add_to_file(ss_recq_t *q, ss_recq_entry_t *e)
{
    ss_recq_file_t *f = slot(q, q->file);
    e->file = q->file;
    f->frames++;
    f->bytes += e->size;
    f->last_ts_ms = e->ts_ms;
}

void ss_recq_set_wanted(ss_recq_t *q, bool wanted)
{
    if (!q) return;
    if (wanted) {
        if (q->state == SS_RECQ_OFF && q->arena && q->tab) {
            q->state = SS_RECQ_STANDBY;
            q->skip_to_key = false;
        }
        return;
    }
    if (q->state == SS_RECQ_RECORDING && !q->start_at_key) end_file(q, SS_RECQ_END_STOPPED);
    q->start_at_key = false;
    q->skip_to_key = false;
    q->count = q->decided;   /* the undecided pre-roll is at the back: forget it */
    if (q->count == 0) q->first = 0;
    q->state = SS_RECQ_OFF;
}

void ss_recq_detect(ss_recq_t *q, uint32_t now_ms, uint8_t classes, uint8_t peak_pct)
{
    if (!q || q->state == SS_RECQ_OFF) return;
    if (q->state == SS_RECQ_RECORDING) {
        if (ts_le(q->last_det_ms, now_ms)) q->last_det_ms = now_ms;
        q->det_classes = classes;
        q->det_peak = peak_pct;
        if (!q->start_at_key) {
            ss_recq_file_t *f = slot(q, q->file);
            f->classes |= classes;
            if (peak_pct > f->peak_pct) f->peak_pct = peak_pct;
        }
        return;
    }
    /* standby: start from the pre-roll */
    q->last_det_ms = now_ms;
    q->det_classes = classes;
    q->det_peak = peak_pct;
    q->state = SS_RECQ_RECORDING;
    q->skip_to_key = false;
    uint32_t limit = now_ms - q->pre_ms;
    int start = -1;
    for (uint32_t k = q->decided; k < q->count; k++) {
        const ss_recq_entry_t *e = &q->tab[at(q, k)];
        if (!e->key) continue;
        if (start < 0 || ts_le(e->ts_ms, limit)) start = (int)k;
        else break;
    }
    if (start < 0) {
        /* nothing kept (the pre-roll is off or the stream just started): from the next key frame */
        for (uint32_t k = q->decided; k < q->count; k++) q->tab[at(q, k)].file = SS_RECQ_DISCARD;
        q->decided = q->count;
        q->start_at_key = true;
        return;
    }
    /* a pre-roll bigger than half a file (never with the real limits): start at a later key frame */
    for (;;) {
        uint64_t held = 0;
        for (uint32_t k = (uint32_t)start; k < q->count; k++) held += q->tab[at(q, k)].size;
        if (held <= q->roll_bytes / 2u) break;
        int next = -1;
        for (uint32_t k = (uint32_t)start + 1u; k < q->count; k++) if (q->tab[at(q, k)].key) { next = (int)k; break; }
        if (next < 0) break;
        start = next;
    }
    for (uint32_t k = q->decided; k < (uint32_t)start; k++) q->tab[at(q, k)].file = SS_RECQ_DISCARD;
    ss_recq_entry_t *s = &q->tab[at(q, (uint32_t)start)];
    keep_params(q, q->arena + s->off, s->size);
    open_file(q, s->ts_ms);
    for (uint32_t k = (uint32_t)start; k < q->count; k++) add_to_file(q, &q->tab[at(q, k)]);
    q->decided = q->count;
    q->start_at_key = false;
}

void ss_recq_push(ss_recq_t *q, const uint8_t *data, uint32_t size, uint32_t ts, bool key)
{
    if (!q || !q->arena || !q->tab || q->state == SS_RECQ_OFF || !data || size == 0) return;

    /* the GOP's length and size, for rolling before a limit rather than after it */
    if (key) {
        if (q->have_key) {
            q->gop_ms = ts - q->last_key_ms;
            q->gop_bytes = q->gop_acc_bytes;
        }
        q->last_key_ms = ts;
        q->have_key = true;
        q->gop_acc_bytes = 0;
    }
    q->gop_acc_bytes += size;

    if (q->state == SS_RECQ_RECORDING && !q->start_at_key && ts_le(q->last_det_ms + q->post_ms, ts)) {
        end_file(q, SS_RECQ_END_QUIET);
        q->state = SS_RECQ_STANDBY;
        q->skip_to_key = false;
    }

    if (q->state == SS_RECQ_RECORDING) {
        if (q->start_at_key) {
            if (!key) return;
            keep_params(q, data, size);
            open_file(q, ts);
            q->start_at_key = false;
            q->skip_to_key = false;
        } else if (key) {
            const ss_recq_file_t *f = slot(q, q->file);
            ss_recq_end_t roll = SS_RECQ_END_NONE;
            if (params_changed(q, data, size)) roll = SS_RECQ_END_PARAMS;
            else if ((uint32_t)(ts - f->first_ts_ms) + q->gop_ms > q->max_ms) roll = SS_RECQ_END_MAX;
            else if ((uint64_t)f->bytes + size + q->gop_bytes > q->roll_bytes) roll = SS_RECQ_END_BYTES;
            if (roll != SS_RECQ_END_NONE) {
                end_file(q, roll);
                keep_params(q, data, size);
                open_file(q, ts);
            }
            q->skip_to_key = false;
        }
        if (q->skip_to_key) { q->dropped++; return; }
        const ss_recq_file_t *f = slot(q, q->file);
        if ((uint64_t)f->bytes + size > q->roll_bytes) {
            /* never past the limit: wait for the next key frame, which rolls */
            q->dropped++;
            q->skip_to_key = true;
            return;
        }
        ss_recq_entry_t *e = store(q, data, size, ts, key, false);
        if (!e) {
            /* the writer is behind and the queue is full */
            q->dropped++;
            q->skip_to_key = true;
            return;
        }
        add_to_file(q, e);
        q->decided = q->count;
        return;
    }

    /* standby: the pre-roll, always from a key frame */
    if (q->skip_to_key) {
        if (!key) return;
        q->skip_to_key = false;
    }
    if (q->count == q->decided && !key) return;
    ss_recq_entry_t *e = store(q, data, size, ts, key, true);
    if (!e) {
        q->dropped_standby++;
        q->skip_to_key = true;
        return;
    }
    trim_to(q, ts - q->pre_ms);
}

void ss_recq_tick(ss_recq_t *q, uint32_t now_ms)
{
    if (!q || q->state != SS_RECQ_RECORDING) return;
    /* the stream stopped: no frame will end it, so the clock does (a second of grace) */
    if (ts_le(q->last_det_ms + q->post_ms + 1000u, now_ms)) {
        if (!q->start_at_key) end_file(q, SS_RECQ_END_QUIET);
        q->start_at_key = false;
        q->state = SS_RECQ_STANDBY;
    }
}

const ss_recq_entry_t *ss_recq_peek(const ss_recq_t *q, uint16_t k)
{
    if (!q || k >= q->decided) return NULL;
    return &q->tab[at(q, k)];
}

void ss_recq_release(ss_recq_t *q, uint16_t n)
{
    if (!q) return;
    if (n > q->decided) n = q->decided;
    for (uint16_t i = 0; i < n; i++) drop_front(q);
    q->decided = (uint16_t)(q->decided >= n ? q->decided - n : 0);
    if (q->decided > q->count) q->decided = q->count;
}

const ss_recq_file_t *ss_recq_file(const ss_recq_t *q, uint16_t number)
{
    if (!q || number == 0 || number == SS_RECQ_DISCARD) return NULL;
    const ss_recq_file_t *f = &q->files[number % SS_RECQ_FILES];
    return f->number == number ? f : NULL;
}

bool ss_recq_file_drained(const ss_recq_t *q, uint16_t number)
{
    if (!q) return true;
    for (uint32_t k = 0; k < q->decided; k++) if (q->tab[at(q, k)].file == number) return false;
    return true;
}

uint32_t ss_recq_bytes(const ss_recq_t *q)
{
    uint32_t b = 0;
    if (!q) return 0;
    for (uint32_t k = 0; k < q->count; k++) b += q->tab[at(q, k)].size;
    return b;
}

/* ====================================================================================== */
/* 3. check-in rules                                                                       */
/* ====================================================================================== */

void ss_soon_request(ss_soon_t *s)
{
    if (s) s->pending = true;
}

bool ss_soon_due(ss_soon_t *s, uint64_t now_ms, uint32_t min_gap_ms)
{
    if (!s || !s->pending) return false;
    if (s->ever && now_ms - s->last_ms < min_gap_ms) return false;
    s->pending = false;
    s->ever = true;
    s->last_ms = now_ms;
    return true;
}

void ss_powerwatch_init(ss_powerwatch_t *w)
{
    if (w) memset(w, 0, sizeof(*w));
}

bool ss_powerwatch_step(ss_powerwatch_t *w, ss_power_t detected)
{
    if (!w) return false;
    if (detected != SS_POWER_MAINS && detected != SS_POWER_BATTERY) return false;
    if (w->settled == SS_POWER_UNKNOWN) {
        w->settled = detected;
        w->seen = 0;
        return false;
    }
    if (detected == w->settled) {
        w->seen = 0;
        return false;
    }
    if (detected == w->candidate && w->seen > 0) w->seen++;
    else { w->candidate = detected; w->seen = 1; }
    if (w->seen >= SS_POWER_WATCH_CONFIRM) {
        w->settled = detected;
        w->seen = 0;
        return true;
    }
    return false;
}
