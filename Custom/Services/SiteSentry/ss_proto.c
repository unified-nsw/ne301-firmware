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
