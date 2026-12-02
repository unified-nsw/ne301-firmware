/**
 * @file ss_proto.c
 * @brief SiteSentry fork (patch 2): reply commands and acks. Pure (cJSON only).
 *
 * The limits here are the portal's (src/commands/validate.ts): a command the portal would
 * refuse is refused here too, so a fault or a tampered reply cannot make the camera do
 * anything the portal could not ask for.
 */
#include "ss_proto.h"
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

static void refuse(ss_command_t *c, const char *reason)
{
    c->valid = false;
    copy_str(c->reason, sizeof(c->reason), reason);
}

/* an id must be 1 to 63 printable ASCII characters */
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

/* "HH:MM", 00:00 to 23:59, exactly as validate.ts (after trimming spaces) */
static int hhmm(const char *s)
{
    if (!s) return -1;
    while (*s == ' ') s++;
    char b[6];
    size_t n = 0;
    while (s[n] && n < 5) { b[n] = s[n]; n++; }
    b[n] = '\0';
    const char *rest = s + n;
    while (*rest == ' ') rest++;
    if (n != 5 || *rest != '\0' || b[2] != ':') return -1;
    for (int i = 0; i < 5; i++) if (i != 2 && (b[i] < '0' || b[i] > '9')) return -1;
    int h = (b[0] - '0') * 10 + (b[1] - '0');
    int m = (b[3] - '0') * 10 + (b[4] - '0');
    if (h > 23 || m > 59) return -1;
    return h * 60 + m;
}

static ss_cmd_type_t type_of(const char *t)
{
    if (!t) return SS_CMD_UNKNOWN;
    if (strcmp(t, "capture") == 0) return SS_CMD_CAPTURE;
    if (strcmp(t, "set_check_time") == 0) return SS_CMD_SET_CHECK_TIME;
    if (strcmp(t, "set_confidence") == 0) return SS_CMD_SET_CONFIDENCE;
    if (strcmp(t, "reboot") == 0) return SS_CMD_REBOOT;
    if (strcmp(t, "upload_original") == 0) return SS_CMD_UPLOAD_ORIGINAL;
    if (strcmp(t, "set_schedule") == 0) return SS_CMD_SET_SCHEDULE;
    if (strcmp(t, "set_detect") == 0) return SS_CMD_SET_DETECT;
    if (strcmp(t, "report_health") == 0) return SS_CMD_REPORT_HEALTH;
    if (strcmp(t, "set_checkin_interval") == 0) return SS_CMD_SET_CHECKIN_INTERVAL;
    if (strcmp(t, "live_snapshots") == 0) return SS_CMD_LIVE_SNAPSHOTS;
    if (strcmp(t, "set_osd") == 0) return SS_CMD_SET_OSD;
    if (strcmp(t, "set_power") == 0) return SS_CMD_SET_POWER;
    if (strcmp(t, "set_clips") == 0) return SS_CMD_SET_CLIPS;
    if (strcmp(t, "live_stream") == 0) return SS_CMD_LIVE_STREAM;
    if (strcmp(t, "set_wake") == 0) return SS_CMD_SET_WAKE;
    if (strcmp(t, "set_video") == 0) return SS_CMD_SET_VIDEO;
    if (strcmp(t, "set_image") == 0) return SS_CMD_SET_IMAGE;
    if (strcmp(t, "set_record_mode") == 0) return SS_CMD_SET_RECORD_MODE;
    if (strcmp(t, "upload_recording") == 0) return SS_CMD_UPLOAD_RECORDING;
    if (strcmp(t, "format_sd") == 0) return SS_CMD_FORMAT_SD;
    if (strcmp(t, "play_recording") == 0) return SS_CMD_PLAY_RECORDING;
    if (strcmp(t, "stop_playback") == 0) return SS_CMD_STOP_PLAYBACK;
    return SS_CMD_UNKNOWN;
}

bool ss_parse_command(const cJSON *obj, ss_command_t *c)
{
    if (!c) return false;
    memset(c, 0, sizeof(*c));
    if (!cJSON_IsObject(obj)) return false;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(obj, "id");
    if (!cJSON_IsString(id) || !usable_id(id->valuestring)) return false;
    copy_str(c->id, sizeof(c->id), id->valuestring);

    const cJSON *type = cJSON_GetObjectItemCaseSensitive(obj, "type");
    c->type = type_of(cJSON_IsString(type) ? type->valuestring : NULL);
    c->valid = true;

    switch (c->type) {
    case SS_CMD_CAPTURE: {
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(obj, "count");
        double v = cJSON_IsNumber(n) ? n->valuedouble : 0;
        if (!cJSON_IsNumber(n) || v != floor(v) || v < 1 || v > 3) refuse(c, "count must be 1 to 3");
        else c->u.capture_count = (uint8_t)v;
        break;
    }
    case SS_CMD_SET_CHECK_TIME: {
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(obj, "time");
        int m = cJSON_IsString(t) ? hhmm(t->valuestring) : -1;
        if (m < 0) refuse(c, "time must be HH:MM");
        else c->u.check_minute = (uint16_t)m;
        break;
    }
    case SS_CMD_SET_CONFIDENCE: {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, "confidence");
        if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble)) { refuse(c, "confidence must be 0.30 to 0.90"); break; }
        double pct = floor(v->valuedouble * 100.0 + 0.5);   /* Math.round(confidence * 100) */
        if (pct < 30 || pct > 90) refuse(c, "confidence must be 0.30 to 0.90");
        else c->u.confidence_pct = (uint8_t)pct;
        break;
    }
    case SS_CMD_REBOOT:
        break;
    case SS_CMD_UPLOAD_ORIGINAL:
        /* DECISION: needs the SD archive (patch 4), which is not built yet */
        refuse(c, "not supported yet");
        break;
    case SS_CMD_SET_SCHEDULE:
        if (!ss_parse_schedule(obj, &c->u.schedule, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_DETECT:
        if (!ss_parse_detect(obj, &c->u.detect, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_REPORT_HEALTH:
    case SS_CMD_FORMAT_SD:       /* us-v4.3.1-16: no fields (any are ignored) */
        break;
    case SS_CMD_SET_CHECKIN_INTERVAL:
        if (!ss_parse_checkin(obj, &c->u.checkin, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_LIVE_SNAPSHOTS:
        if (!ss_parse_live(obj, &c->u.live, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_OSD:
        if (!ss_parse_osd(obj, &c->u.osd, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_POWER:
        if (!ss_parse_power(obj, &c->u.power, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_CLIPS:
        if (!ss_parse_clips(obj, &c->u.clips, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_LIVE_STREAM:
        if (!ss_parse_live_stream(obj, &c->u.live_stream, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_WAKE:
        if (!ss_parse_wake(obj, false, &c->u.wake, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_VIDEO:
        if (!ss_parse_video(obj, &c->u.video, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_IMAGE:
        if (!ss_parse_image(obj, &c->u.image, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_SET_RECORD_MODE:
        if (!ss_parse_record_mode(obj, &c->u.record_mode, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_UPLOAD_RECORDING:
        if (!ss_check_upload_recording(obj, &c->u.upload_recording, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_PLAY_RECORDING:  /* us-v4.3.1-18 */
        if (!ss_parse_play_recording(obj, &c->u.play, c->reason, sizeof(c->reason))) c->valid = false;
        break;
    case SS_CMD_STOP_PLAYBACK:
        ss_parse_stop_playback(&c->u.play);
        break;
    default:
        refuse(c, "unknown command");
        break;
    }
    return true;
}

int ss_parse_reply(const char *body, size_t len, ss_command_t *out, int max)
{
    if (!body || len == 0 || !out || max <= 0) return 0;
    cJSON *root = cJSON_ParseWithLength(body, len);
    if (!root) return 0;
    int n = 0;
    const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(root, "commands");
    if (cJSON_IsArray(cmds)) {
        const cJSON *item;
        cJSON_ArrayForEach(item, cmds) {
            if (n >= max) break;
            if (ss_parse_command(item, &out[n])) n++;
        }
    }
    cJSON_Delete(root);
    return n;
}

/* ---------- ledger ---------- */

void ss_ledger_init(ss_ledger_t *l)
{
    if (l) memset(l, 0, sizeof(*l));
}

static int find_done(const ss_ledger_t *l, const char *id)
{
    for (int i = 0; i < l->done_count; i++) if (strcmp(l->done[i].id, id) == 0) return i;
    return -1;
}

static int find_pending(const ss_ledger_t *l, const char *id)
{
    for (int i = 0; i < l->pending_count; i++) if (strcmp(l->pending[i].id, id) == 0) return i;
    return -1;
}

bool ss_ledger_done(const ss_ledger_t *l, const char *id, ss_outcome_t *out)
{
    if (!l || !id) return false;
    int i = find_done(l, id);
    if (i < 0) return false;
    if (out) *out = l->done[i];
    return true;
}

static void queue_pending(ss_ledger_t *l, const ss_outcome_t *o)
{
    int i = find_pending(l, o->id);
    if (i >= 0) { l->pending[i] = *o; return; }
    if (l->pending_count >= SS_PENDING_MAX) {
        /* full: drop the oldest. If the portal still wants it, it resends the command and the
         * outcome is reported again from the done list. */
        memmove(&l->pending[0], &l->pending[1], sizeof(l->pending[0]) * (SS_PENDING_MAX - 1));
        l->pending_count--;
    }
    l->pending[l->pending_count++] = *o;
}

void ss_ledger_record(ss_ledger_t *l, const char *id, bool ok, const char *reason)
{
    if (!l || !usable_id(id)) return;
    ss_outcome_t o;
    memset(&o, 0, sizeof(o));
    copy_str(o.id, sizeof(o.id), id);
    o.ok = ok;
    copy_str(o.reason, sizeof(o.reason), ok ? "" : (reason && reason[0] ? reason : "failed"));
    int i = find_done(l, id);
    if (i >= 0) {
        l->done[i] = o;
    } else {
        l->done[l->done_next] = o;
        l->done_next = (uint8_t)((l->done_next + 1) % SS_DONE_MAX);
        if (l->done_count < SS_DONE_MAX) l->done_count++;
    }
    queue_pending(l, &o);
}

void ss_ledger_report_again(ss_ledger_t *l, const ss_outcome_t *o)
{
    if (l && o && usable_id(o->id)) queue_pending(l, o);
}

void ss_ledger_add_to_upload(const ss_ledger_t *l, cJSON *root, ss_sent_t *sent)
{
    if (sent) sent->count = 0;
    if (!l || !root || l->pending_count == 0) return;
    cJSON *acks = cJSON_CreateArray();
    cJSON *fails = cJSON_CreateArray();
    if (!acks || !fails) { cJSON_Delete(acks); cJSON_Delete(fails); return; }
    for (int i = 0; i < l->pending_count; i++) {
        const ss_outcome_t *o = &l->pending[i];
        if (o->ok) {
            cJSON_AddItemToArray(acks, cJSON_CreateString(o->id));
        } else {
            cJSON *f = cJSON_CreateObject();
            if (!f) continue;
            cJSON_AddStringToObject(f, "id", o->id);
            cJSON_AddStringToObject(f, "reason", o->reason);
            cJSON_AddItemToArray(fails, f);
        }
        if (sent && sent->count < SS_PENDING_MAX) copy_str(sent->ids[sent->count++], SS_ID_LEN, o->id);
    }
    if (cJSON_GetArraySize(acks) > 0) cJSON_AddItemToObject(root, "ack_command_ids", acks);
    else cJSON_Delete(acks);
    if (cJSON_GetArraySize(fails) > 0) cJSON_AddItemToObject(root, "failed_command_ids", fails);
    else cJSON_Delete(fails);
}

void ss_ledger_confirm(ss_ledger_t *l, const ss_sent_t *sent)
{
    if (!l || !sent) return;
    for (int s = 0; s < sent->count; s++) {
        int i = find_pending(l, sent->ids[s]);
        if (i < 0) continue;
        memmove(&l->pending[i], &l->pending[i + 1], sizeof(l->pending[0]) * (size_t)(l->pending_count - i - 1));
        l->pending_count--;
    }
}

static cJSON *outcome_json(const ss_outcome_t *o)
{
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    cJSON_AddStringToObject(j, "id", o->id);
    cJSON_AddBoolToObject(j, "ok", o->ok);
    if (!o->ok) cJSON_AddStringToObject(j, "reason", o->reason);
    return j;
}

static bool outcome_from(const cJSON *j, ss_outcome_t *o)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(j, "id");
    if (!cJSON_IsString(id) || !usable_id(id->valuestring)) return false;
    memset(o, 0, sizeof(*o));
    copy_str(o->id, sizeof(o->id), id->valuestring);
    o->ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "ok"));
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(j, "reason");
    if (!o->ok) copy_str(o->reason, sizeof(o->reason), cJSON_IsString(r) ? r->valuestring : "failed");
    return true;
}

cJSON *ss_ledger_to_json(const ss_ledger_t *l)
{
    cJSON *j = cJSON_CreateObject();
    if (!j || !l) return j;
    cJSON *done = cJSON_AddArrayToObject(j, "done");
    cJSON *pending = cJSON_AddArrayToObject(j, "pending");
    /* oldest first, so loading in order rebuilds the same ring */
    for (int k = 0; k < l->done_count; k++) {
        int i = (l->done_count < SS_DONE_MAX) ? k : (l->done_next + k) % SS_DONE_MAX;
        cJSON_AddItemToArray(done, outcome_json(&l->done[i]));
    }
    for (int i = 0; i < l->pending_count; i++) cJSON_AddItemToArray(pending, outcome_json(&l->pending[i]));
    return j;
}

void ss_ledger_from_json(ss_ledger_t *l, const cJSON *obj)
{
    if (!l) return;
    ss_ledger_init(l);
    if (!cJSON_IsObject(obj)) return;
    const cJSON *item;
    ss_outcome_t o;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(obj, "done")) {
        if (!outcome_from(item, &o)) continue;
        l->done[l->done_next] = o;
        l->done_next = (uint8_t)((l->done_next + 1) % SS_DONE_MAX);
        if (l->done_count < SS_DONE_MAX) l->done_count++;
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(obj, "pending")) {
        if (outcome_from(item, &o)) queue_pending(l, &o);
    }
}

/* ---------- patch 5: set_schedule ---------- */

static bool fail_with(char *reason, size_t len, const char *text)
{
    if (reason && len) copy_str(reason, len, text);
    return false;
}

/* a whole number held in a JSON number, within [lo, hi] */
static bool int_in(const cJSON *v, double lo, double hi, long *out)
{
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble)) return false;
    double d = v->valuedouble;
    if (d != floor(d) || d < lo || d > hi) return false;
    *out = (long)d;
    return true;
}

/* seconds since 1970 (fractions allowed) as milliseconds; years 2000 to 2100 only */
static bool epoch_ms(const cJSON *v, int64_t *out)
{
    if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble)) return false;
    double d = v->valuedouble;
    if (d < 946684800.0 || d > 4102444800.0) return false;
    *out = (int64_t)floor(d * 1000.0 + 0.5);
    return true;
}

/* "HH:MM" read the portal's way (minutesOfDay): unreadable is -1, which the rule reads as closed */
static int16_t day_minutes(const cJSON *v)
{
    return (int16_t)(cJSON_IsString(v) ? ss_minutes_of_day(v->valuestring) : -1);
}

bool ss_parse_schedule(const cJSON *obj, ss_schedule_cmd_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "schedule is not an object");
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "clear"))) {
        out->clear = true;
        return true;
    }
    ss_schedule_t *s = &out->schedule;
    for (int d = 0; d < 7; d++) { s->days[d].opens = s->days[d].closes = s->days[d].rearm = -1; }

    const cJSON *he = cJSON_GetObjectItemCaseSensitive(obj, "hours_enabled");
    if (!cJSON_IsBool(he)) return fail_with(reason, rlen, "hours_enabled must be true or false");
    s->hours_enabled = cJSON_IsTrue(he);

    const cJSON *days = cJSON_GetObjectItemCaseSensitive(obj, "days");
    if (!cJSON_IsArray(days) || cJSON_GetArraySize(days) > 7) return fail_with(reason, rlen, "days must be a list of up to 7 days");
    const cJSON *row;
    cJSON_ArrayForEach(row, days) {
        long day;
        if (!cJSON_IsObject(row) || !int_in(cJSON_GetObjectItemCaseSensitive(row, "day"), 0, 6, &day))
            return fail_with(reason, rlen, "each day needs a day number 0 (Monday) to 6");
        if (s->days[day].present) return fail_with(reason, rlen, "a day is listed twice");
        const cJSON *open = cJSON_GetObjectItemCaseSensitive(row, "open");
        if (!cJSON_IsBool(open)) return fail_with(reason, rlen, "each day needs open true or false");
        s->days[day].present = true;
        s->days[day].is_open = cJSON_IsTrue(open);
        s->days[day].opens = day_minutes(cJSON_GetObjectItemCaseSensitive(row, "opens"));
        s->days[day].closes = day_minutes(cJSON_GetObjectItemCaseSensitive(row, "closes"));
        s->days[day].rearm = day_minutes(cJSON_GetObjectItemCaseSensitive(row, "rearm_at"));
    }

    const cJSON *pressed = cJSON_GetObjectItemCaseSensitive(obj, "pressed");
    if (pressed && !cJSON_IsNull(pressed)) {
        const cJSON *armed = cJSON_GetObjectItemCaseSensitive(pressed, "armed");
        if (!cJSON_IsObject(pressed) || !cJSON_IsBool(armed) ||
            !epoch_ms(cJSON_GetObjectItemCaseSensitive(pressed, "at"), &s->press_at_ms))
            return fail_with(reason, rlen, "pressed needs armed and at (seconds since 1970)");
        s->has_press = true;
        s->press_armed = cJSON_IsTrue(armed);
    }

    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(obj, "tz");
    const cJSON *offsets = cJSON_IsObject(tz) ? cJSON_GetObjectItemCaseSensitive(tz, "offsets") : NULL;
    int n = cJSON_IsArray(offsets) ? cJSON_GetArraySize(offsets) : 0;
    if (n < 1 || n > SS_TZ_RULES_MAX) return fail_with(reason, rlen, "tz.offsets must hold 1 to 32 rules");
    const cJSON *rule;
    cJSON_ArrayForEach(rule, offsets) {
        int64_t from;
        long off;
        if (!cJSON_IsObject(rule) || !epoch_ms(cJSON_GetObjectItemCaseSensitive(rule, "from"), &from) ||
            !int_in(cJSON_GetObjectItemCaseSensitive(rule, "offset_min"), SS_TZ_MIN_OFFSET, SS_TZ_MAX_OFFSET, &off))
            return fail_with(reason, rlen, "each tz rule needs from (seconds) and offset_min (-720 to 840)");
        if (s->tz.count > 0 && from <= s->tz.rules[s->tz.count - 1].from_ms)
            return fail_with(reason, rlen, "tz rules must be in time order");
        s->tz.rules[s->tz.count].from_ms = from;
        s->tz.rules[s->tz.count].offset_min = (int16_t)off;
        s->tz.count++;
    }
    if (!epoch_ms(cJSON_GetObjectItemCaseSensitive(tz, "valid_until"), &out->valid_until_ms))
        return fail_with(reason, rlen, "tz.valid_until must be seconds since 1970");
    return true;
}

/* ---------- patch 6: set_detect ---------- */

void ss_detect_defaults(ss_detect_cfg_t *d)
{
    if (!d) return;
    memset(d, 0, sizeof(*d));
    d->interval_ms = SS_DETECT_INTERVAL_DEFAULT_MS;
    d->burst = SS_DETECT_BURST_DEFAULT;
    d->burst_gap_ms = SS_DETECT_GAP_DEFAULT_MS;
    d->cooldown_s = SS_DETECT_COOLDOWN_DEFAULT_S;
}

/* an optional whole number: absent keeps the default, present must be in range */
static bool opt_int(const cJSON *obj, const char *name, long lo, long hi, long *val)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (!v || cJSON_IsNull(v)) return true;
    return int_in(v, (double)lo, (double)hi, val);
}

bool ss_parse_detect(const cJSON *obj, ss_detect_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_detect_defaults(out);
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "detect settings are not an object");
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(obj, "enabled");
    if (!cJSON_IsBool(en)) return fail_with(reason, rlen, "enabled must be true or false");
    out->enabled = cJSON_IsTrue(en);
    const cJSON *rwd = cJSON_GetObjectItemCaseSensitive(obj, "record_while_disarmed");
    if (rwd && !cJSON_IsNull(rwd) && !cJSON_IsBool(rwd)) return fail_with(reason, rlen, "record_while_disarmed must be true or false");
    out->record_while_disarmed = cJSON_IsTrue(rwd);
    long v = out->interval_ms;
    if (!opt_int(obj, "interval_ms", SS_DETECT_INTERVAL_MIN_MS, SS_DETECT_INTERVAL_MAX_MS, &v))
        return fail_with(reason, rlen, "interval_ms must be 500 to 10000");
    out->interval_ms = (uint16_t)v;
    v = out->burst;
    if (!opt_int(obj, "burst", 1, SS_DETECT_BURST_MAX, &v)) return fail_with(reason, rlen, "burst must be 1 to 5");
    out->burst = (uint8_t)v;
    v = out->burst_gap_ms;
    if (!opt_int(obj, "burst_gap_ms", SS_DETECT_GAP_MIN_MS, SS_DETECT_GAP_MAX_MS, &v))
        return fail_with(reason, rlen, "burst_gap_ms must be 500 to 5000");
    out->burst_gap_ms = (uint16_t)v;
    v = out->cooldown_s;
    if (!opt_int(obj, "cooldown_s", SS_DETECT_COOLDOWN_MIN_S, SS_DETECT_COOLDOWN_MAX_S, &v))
        return fail_with(reason, rlen, "cooldown_s must be 5 to 600");
    out->cooldown_s = (uint16_t)v;
    return true;
}

bool ss_is_target_label(const char *label)
{
    static const char *const targets[] = { "person", "car", "truck", "bus", "motorcycle", "bicycle" };
    if (!label) return false;
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        if (strcmp(label, targets[i]) == 0) return true;
    }
    return false;
}

/* ---------- check-ins and live snapshots ---------- */

void ss_checkin_defaults(ss_checkin_cfg_t *c)
{
    if (!c) return;
    c->enabled = false;
    c->mains_s = SS_CHECKIN_MAINS_DEFAULT_S;
    c->battery_s = SS_CHECKIN_BATTERY_DEFAULT_S;
}

bool ss_parse_checkin(const cJSON *obj, ss_checkin_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_checkin_defaults(out);
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "check-in settings are not an object");
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(obj, "enabled");
    if (en && !cJSON_IsNull(en) && !cJSON_IsBool(en)) return fail_with(reason, rlen, "enabled must be true or false");
    out->enabled = en ? !cJSON_IsFalse(en) : true;   /* sending the command turns check-ins on unless it says false */
    long v = out->mains_s;
    if (!opt_int(obj, "mains_s", SS_CHECKIN_MAINS_MIN_S, SS_CHECKIN_MAINS_MAX_S, &v))
        return fail_with(reason, rlen, "mains_s must be 5 to 3600");
    out->mains_s = (uint16_t)v;
    v = (long)out->battery_s;
    if (!opt_int(obj, "battery_s", SS_CHECKIN_BATTERY_MIN_S, SS_CHECKIN_BATTERY_MAX_S, &v))
        return fail_with(reason, rlen, "battery_s must be 300 to 86400");
    out->battery_s = (uint32_t)v;
    return true;
}

bool ss_parse_live(const cJSON *obj, ss_live_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    out->interval_s = SS_LIVE_INTERVAL_DEFAULT_S;
    out->duration_s = SS_LIVE_DURATION_DEFAULT_S;
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "live settings are not an object");
    long v = out->interval_s;
    if (!opt_int(obj, "interval_s", SS_LIVE_INTERVAL_MIN_S, SS_LIVE_INTERVAL_MAX_S, &v))
        return fail_with(reason, rlen, "interval_s must be 1 to 10");
    out->interval_s = (uint8_t)v;
    v = out->duration_s;
    if (!opt_int(obj, "duration_s", 0, SS_LIVE_DURATION_MAX_S, &v))
        return fail_with(reason, rlen, "duration_s must be 0 to 120");
    out->duration_s = (uint8_t)v;
    return true;
}

/* ---------- the on-screen display and the power override ---------- */

/* an optional true or false: absent or null keeps *val */
static bool opt_bool(const cJSON *obj, const char *name, bool *val)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (!v || cJSON_IsNull(v)) return true;
    if (!cJSON_IsBool(v)) return false;
    *val = cJSON_IsTrue(v);
    return true;
}

static bool opt_name(const cJSON *obj, const char *name, char *out, size_t out_size, char *reason, size_t rlen)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, name);
    out[0] = '\0';
    if (!v || cJSON_IsNull(v)) return true;
    char msg[SS_REASON_LEN];
    if (!cJSON_IsString(v)) {
        snprintf(msg, sizeof(msg), "%s must be text", name);
        return fail_with(reason, rlen, msg);
    }
    if (strlen(v->valuestring) > SS_OSD_NAME_MAX_BYTES) {
        snprintf(msg, sizeof(msg), "%s must be at most %d bytes", name, SS_OSD_NAME_MAX_BYTES);
        return fail_with(reason, rlen, msg);
    }
    ss_osd_sanitize(v->valuestring, out, out_size, SS_OSD_NAME_MAX);
    return true;
}

bool ss_parse_osd(const cJSON *obj, ss_osd_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_osd_defaults(out);   /* DECISION: a set_osd that leaves enabled out turns the OSD on */
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "OSD settings are not an object");
    if (!opt_bool(obj, "enabled", &out->enabled)) return fail_with(reason, rlen, "enabled must be true or false");
    if (!opt_bool(obj, "show_logo", &out->show_logo)) return fail_with(reason, rlen, "show_logo must be true or false");
    if (!opt_bool(obj, "show_time", &out->show_time)) return fail_with(reason, rlen, "show_time must be true or false");
    if (!opt_name(obj, "site_name", out->site_name, sizeof(out->site_name), reason, rlen)) return false;
    if (!opt_name(obj, "camera_name", out->camera_name, sizeof(out->camera_name), reason, rlen)) return false;
    /* 9003 */
    const cJSON *sz = cJSON_GetObjectItemCaseSensitive(obj, "size");
    if (sz && !cJSON_IsNull(sz) && (!cJSON_IsString(sz) || !ss_osd_size_parse(sz->valuestring, &out->size))) {
        return fail_with(reason, rlen, "size must be small, medium or large");
    }
    if (!opt_bool(obj, "live_view", &out->live_view)) return fail_with(reason, rlen, "live_view must be true or false");
    return true;
}

void ss_osd_keep_unsent(const cJSON *obj, const ss_osd_cfg_t *prev, ss_osd_cfg_t *cfg)
{
    if (!cfg || !prev) return;
    const cJSON *sz = cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, "size") : NULL;
    const cJSON *lv = cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, "live_view") : NULL;
    if (!sz || cJSON_IsNull(sz)) cfg->size = prev->size;
    if (!lv || cJSON_IsNull(lv)) cfg->live_view = prev->live_view;
}

bool ss_parse_power(const cJSON *obj, ss_power_override_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    *out = SS_POWER_OVERRIDE_AUTO;
    const cJSON *p = cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, "power") : NULL;
    if (!cJSON_IsString(p) || !ss_power_override_parse(p->valuestring, out)) {
        *out = SS_POWER_OVERRIDE_AUTO;
        return fail_with(reason, rlen, "power must be auto, mains, battery or solar");
    }
    return true;
}

/* ---------- alarm clips ---------- */

void ss_clips_defaults(ss_clips_cfg_t *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->duration_s = SS_CLIPS_DURATION_DEFAULT_S;
    c->pre_s = SS_CLIPS_PRE_DEFAULT_S;
    c->max_mb = SS_CLIPS_MAX_MB_DEFAULT;
}

bool ss_parse_clips(const cJSON *obj, ss_clips_cfg_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    ss_clips_defaults(out);
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "clip settings are not an object");
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(obj, "enabled");
    if (!cJSON_IsBool(en)) return fail_with(reason, rlen, "enabled must be true or false");
    out->enabled = cJSON_IsTrue(en);
    long v = out->duration_s;
    if (!opt_int(obj, "duration_s", SS_CLIPS_DURATION_MIN_S, SS_CLIPS_DURATION_MAX_S, &v))
        return fail_with(reason, rlen, "duration_s must be 5 to 15");
    out->duration_s = (uint8_t)v;
    v = out->pre_s;
    if (!opt_int(obj, "pre_s", 0, SS_CLIPS_PRE_MAX_S, &v)) return fail_with(reason, rlen, "pre_s must be 0 to 3");
    out->pre_s = (uint8_t)v;
    v = out->max_mb;
    if (!opt_int(obj, "max_mb", SS_CLIPS_MAX_MB_MIN, SS_CLIPS_MAX_MB_MAX, &v))
        return fail_with(reason, rlen, "max_mb must be 1 to 8");
    out->max_mb = (uint8_t)v;
    /* pre_s is at most 3 and duration_s at least 5, so the clip always has time after the detection */
    return true;
}
