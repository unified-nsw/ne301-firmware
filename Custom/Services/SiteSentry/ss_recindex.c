/**
 * @file ss_recindex.c
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the index of the recordings on the SD
 *        card. Pure (cJSON and the C library only). See ss_recindex.h.
 */
#include "ss_recindex.h"
#include "ss_recmode.h"
#include "ss_recmp4.h"
#include <string.h>
#include <stdio.h>

/* ---------- dates (UTC, proleptic Gregorian; H. Hinnant's algorithms) ---------- */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t yy = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yy + (*m <= 2));
}

typedef struct { int y; unsigned mo, d, h, mi, s; } tm_t;

static void split(uint32_t t, tm_t *o)
{
    civil_from_days((int64_t)(t / 86400u), &o->y, &o->mo, &o->d);
    uint32_t r = t % 86400u;
    o->h = r / 3600u;
    o->mi = (r / 60u) % 60u;
    o->s = r % 60u;
}

void ss_rec_iso(uint32_t t, char *out, size_t n)
{
    if (!out || n == 0) return;
    tm_t m;
    split(t, &m);
    snprintf(out, n, "%04d-%02u-%02uT%02u:%02u:%02uZ", m.y, m.mo, m.d, m.h, m.mi, m.s);
}

void ss_reckey_id(const ss_reckey_t *k, char *out, size_t n)
{
    if (!out || n == 0) return;
    if (!k) { out[0] = '\0'; return; }
    if (k->start == 0) {
        snprintf(out, n, "00000000T000000Z_%04x%04u", k->tag, (unsigned)(k->seq % 10000u));
        return;
    }
    tm_t m;
    split(k->start, &m);
    snprintf(out, n, "%04d%02u%02uT%02u%02u%02uZ_%04x%04u", m.y, m.mo, m.d, m.h, m.mi, m.s, k->tag,
             (unsigned)(k->seq % 10000u));
}

static bool digits(const char *s, int n, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (unsigned)(s[i] - '0');
    }
    *out = v;
    return true;
}

bool ss_reckey_parse(const char *id, ss_reckey_t *k)
{
    if (!id || !k || strlen(id) != 25 || id[8] != 'T' || id[15] != 'Z' || id[16] != '_') return false;
    unsigned y, mo, d, h, mi, s, seq, tag = 0;
    if (!digits(id, 4, &y) || !digits(id + 4, 2, &mo) || !digits(id + 6, 2, &d) || !digits(id + 9, 2, &h) ||
        !digits(id + 11, 2, &mi) || !digits(id + 13, 2, &s) || !digits(id + 21, 4, &seq)) return false;
    for (int i = 17; i < 21; i++) {
        char c = id[i];
        unsigned v;
        if (c >= '0' && c <= '9') v = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (unsigned)(c - 'a' + 10);
        else return false;
        tag = tag * 16u + v;
    }
    memset(k, 0, sizeof(*k));
    k->tag = (uint16_t)tag;
    k->seq = (uint16_t)seq;
    if (y == 0 && mo == 0 && d == 0 && h == 0 && mi == 0 && s == 0) return true;
    if (y < 1970 || y > 2105 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) return false;
    int64_t t = days_from_civil((int64_t)y, mo, d) * 86400 + (int64_t)h * 3600 + mi * 60 + s;
    if (t <= 0 || t > 0xffffffffLL) return false;
    k->start = (uint32_t)t;
    char back[32];
    ss_reckey_id(k, back, sizeof(back));   /* 31 February and the like */
    return strcmp(back, id) == 0;
}

bool ss_reckey_eq(const ss_reckey_t *a, const ss_reckey_t *b)
{
    return a && b && a->start == b->start && a->tag == b->tag && a->seq == b->seq;
}

void ss_reckey_paths(const ss_reckey_t *k, char *dir, char *mp4, char *idx, size_t n)
{
    char id[32];
    ss_reckey_id(k, id, sizeof(id));
    char day[9];
    memcpy(day, id, 8);
    day[8] = '\0';
    if (dir) snprintf(dir, n, SS_REC_DIR "/%s", day);
    if (mp4) snprintf(mp4, n, SS_REC_DIR "/%s/%s.mp4", day, id);
    if (idx) snprintf(idx, n, SS_REC_DIR "/%s/%s.idx", day, id);
}

const char *ss_recgone_text(ss_recgone_t r)
{
    switch (r) {
    case SS_RECGONE_OVERWRITTEN: return "overwritten to make room on the card";
    case SS_RECGONE_TOO_MANY: return "overwritten: the camera keeps at most 32768 recordings";
    case SS_RECGONE_CUT: return "cut short by a power cut before anything was saved";
    case SS_RECGONE_MISSING: return "its files are missing or damaged on the card";
    case SS_RECGONE_CARD: return "the SD card was replaced";
    case SS_RECGONE_WRITE: return "the SD card failed while it was being written";
    default: return "gone";
    }
}

/* ---------- the index ---------- */

void ss_recindex_init(ss_recindex_t *ix, ss_recent_t *buf, uint32_t cap, void *(*grow)(void *, size_t))
{
    if (!ix) return;
    memset(ix, 0, sizeof(*ix));
    ix->e = buf;
    ix->cap = buf ? cap : 0;
    ix->grow = grow;
    ix->limit = SS_RECINDEX_LIMIT;
}

void ss_recindex_clear(ss_recindex_t *ix)
{
    if (!ix) return;
    ix->count = 0;
    ix->holes = 0;
    ix->card_id = 0;
}

static bool same(const ss_recent_t *e, const ss_reckey_t *k)
{
    return e->start == k->start && e->tag == k->tag && e->seq == k->seq;
}

int32_t ss_recindex_find(const ss_recindex_t *ix, const ss_reckey_t *k)
{
    if (!ix || !k) return -1;
    /* newest first: the ones asked about are usually recent */
    for (uint32_t i = ix->count; i-- > 0;) {
        if (!(ix->e[i].flags & SS_RECE_REMOVED) && same(&ix->e[i], k)) return (int32_t)i;
    }
    return -1;
}

void ss_recindex_compact(ss_recindex_t *ix)
{
    if (!ix || ix->holes == 0) return;
    uint32_t w = 0;
    for (uint32_t i = 0; i < ix->count; i++) {
        if (ix->e[i].flags & SS_RECE_REMOVED) continue;
        if (w != i) ix->e[w] = ix->e[i];
        w++;
    }
    ix->count = w;
    ix->holes = 0;
}

uint32_t ss_recindex_live(const ss_recindex_t *ix)
{
    uint32_t n = 0;
    if (!ix) return 0;
    for (uint32_t i = 0; i < ix->count; i++) if (!(ix->e[i].flags & (SS_RECE_GONE | SS_RECE_REMOVED))) n++;
    return n;
}

int32_t ss_recindex_open(ss_recindex_t *ix, const ss_reckey_t *k)
{
    if (!ix || !k) return -1;
    if (ix->count - ix->holes >= ix->limit) return -1;
    if (ix->count >= ix->cap) {
        ss_recindex_compact(ix);
        if (ix->count >= ix->cap) {
            if (!ix->grow) return -1;
            uint32_t want = ix->cap ? ix->cap * 2u : 256u;
            if (want > ix->limit) want = ix->limit;
            if (want <= ix->cap) return -1;
            ss_recent_t *n = (ss_recent_t *)ix->grow(ix->e, (size_t)want * sizeof(ss_recent_t));
            if (!n) return -1;
            ix->e = n;
            ix->cap = want;
        }
    }
    ss_recent_t *e = &ix->e[ix->count];
    memset(e, 0, sizeof(*e));
    e->start = k->start;
    e->tag = k->tag;
    e->seq = k->seq;
    e->flags = SS_RECE_OPEN;
    return (int32_t)ix->count++;
}

void ss_recindex_span(const ss_recindex_t *ix, ss_recspan_t *o)
{
    if (!o) return;
    memset(o, 0, sizeof(*o));
    if (!ix) return;
    for (uint32_t i = 0; i < ix->count; i++) {
        const ss_recent_t *e = &ix->e[i];
        if (e->flags & SS_RECE_REMOVED) continue;
        if (e->flags & SS_RECE_GONE) { o->gone_unreported++; continue; }
        if (e->flags & SS_RECE_OPEN) continue;
        o->count++;
        o->bytes += e->bytes;
        if (!(e->flags & SS_RECE_NEW_ACKED)) o->unreported++;
        if (e->start) {
            if (!o->oldest || e->start < o->oldest) o->oldest = e->start;
            if (e->start > o->newest) o->newest = e->start;
        }
    }
}

int32_t ss_recindex_oldest(const ss_recindex_t *ix, const ss_reckey_t *pinned)
{
    return ss_recindex_oldest2(ix, pinned, NULL);
}

int32_t ss_recindex_oldest2(const ss_recindex_t *ix, const ss_reckey_t *pin_a, const ss_reckey_t *pin_b)
{
    if (!ix) return -1;
    for (uint32_t i = 0; i < ix->count; i++) {
        const ss_recent_t *e = &ix->e[i];
        if (e->flags & (SS_RECE_OPEN | SS_RECE_GONE | SS_RECE_REMOVED)) continue;
        if (pin_a && same(e, pin_a)) continue;
        if (pin_b && same(e, pin_b)) continue;
        return (int32_t)i;
    }
    return -1;
}

/* ---------- the journal ---------- */

void ss_recj_encode(uint8_t out[SS_RECJ_BYTES], ss_recj_type_t type, const ss_recent_t *e, uint32_t card_id)
{
    memset(out, 0, SS_RECJ_BYTES);
    ss_rec_put32(out, SS_RECJ_MAGIC);
    out[4] = (uint8_t)type;
    if (e) {
        out[5] = e->flags;
        out[6] = e->classes;
        out[7] = e->peak_pct;
        ss_rec_put32(out + 8, e->start);
        ss_rec_put16(out + 12, e->tag);
        ss_rec_put16(out + 14, e->seq);
        ss_rec_put32(out + 16, e->duration_ms);
        ss_rec_put32(out + 20, e->bytes);
        ss_rec_put16(out + 24, e->width);
        ss_rec_put16(out + 26, e->height);
        out[28] = e->reason;
    }
    ss_rec_put32(out + 32, card_id);
    ss_rec_put32(out + 60, ss_rec_crc32(out, 60));
}

bool ss_recj_apply(ss_recindex_t *ix, const uint8_t in[SS_RECJ_BYTES])
{
    if (!ix || !in) return false;
    if (ss_rec_get32(in) != SS_RECJ_MAGIC || ss_rec_get32(in + 60) != ss_rec_crc32(in, 60)) return false;
    ss_recent_t r;
    memset(&r, 0, sizeof(r));
    r.flags = in[5];
    r.classes = in[6];
    r.peak_pct = in[7];
    r.start = ss_rec_get32(in + 8);
    r.tag = ss_rec_get16(in + 12);
    r.seq = ss_rec_get16(in + 14);
    r.duration_ms = ss_rec_get32(in + 16);
    r.bytes = ss_rec_get32(in + 20);
    r.width = ss_rec_get16(in + 24);
    r.height = ss_rec_get16(in + 26);
    r.reason = in[28];
    ss_reckey_t k = { r.start, r.tag, r.seq };
    int32_t i;
    switch ((ss_recj_type_t)in[4]) {
    case SS_RECJ_CARD:
        ix->card_id = ss_rec_get32(in + 32);
        return true;
    case SS_RECJ_OPEN:
        if (ss_recindex_find(ix, &k) >= 0) return true;
        return ss_recindex_open(ix, &k) >= 0;
    case SS_RECJ_CLOSE:
        i = ss_recindex_find(ix, &k);
        if (i < 0) i = ss_recindex_open(ix, &k);
        if (i < 0) return false;
        {
            ss_recent_t *e = &ix->e[i];
            uint8_t keep = e->flags & (SS_RECE_NEW_ACKED | SS_RECE_GONE);
            *e = r;
            e->flags = (uint8_t)(keep | (r.flags & SS_RECE_CUT));
        }
        return true;
    case SS_RECJ_GONE:
        i = ss_recindex_find(ix, &k);
        if (i < 0) i = ss_recindex_open(ix, &k);
        if (i < 0) return false;
        ix->e[i].flags = (uint8_t)((ix->e[i].flags & ~SS_RECE_OPEN) | SS_RECE_GONE);
        ix->e[i].reason = r.reason;
        return true;
    case SS_RECJ_ACK_NEW:
        i = ss_recindex_find(ix, &k);
        if (i >= 0) ix->e[i].flags |= SS_RECE_NEW_ACKED;
        return true;
    case SS_RECJ_ACK_GONE:
        i = ss_recindex_find(ix, &k);
        if (i >= 0) { ix->e[i].flags |= SS_RECE_REMOVED; ix->holes++; }
        return true;
    case SS_RECJ_SNAP:
        i = ss_recindex_find(ix, &k);
        if (i < 0) i = ss_recindex_open(ix, &k);
        if (i < 0) return false;
        ix->e[i] = r;
        ix->e[i].flags = (uint8_t)(r.flags & ~SS_RECE_REMOVED);
        return true;
    default:
        return false;
    }
}

/* ---------- the wire ---------- */

cJSON *ss_recent_json(const ss_recent_t *e)
{
    if (!e) return NULL;
    cJSON *j = cJSON_CreateObject();
    if (!j) return NULL;
    char id[32], iso[24];
    ss_reckey_t k = { e->start, e->tag, e->seq };
    ss_reckey_id(&k, id, sizeof(id));
    cJSON_AddStringToObject(j, "id", id);
    if (e->start) { ss_rec_iso(e->start, iso, sizeof(iso)); cJSON_AddStringToObject(j, "start", iso); }
    else cJSON_AddNullToObject(j, "start");
    cJSON_AddNumberToObject(j, "duration_ms", e->duration_ms);
    cJSON *cl = cJSON_AddArrayToObject(j, "classes");
    ss_rec_classes_json(cl, e->classes);
    cJSON_AddNumberToObject(j, "peak_confidence", (double)e->peak_pct / 100.0);
    cJSON_AddNumberToObject(j, "bytes", e->bytes);
    cJSON_AddNumberToObject(j, "width", e->width);
    cJSON_AddNumberToObject(j, "height", e->height);
    if (e->flags & SS_RECE_CUT) cJSON_AddBoolToObject(j, "cut_short", true);
    return j;
}

void ss_recindex_add_to_upload(const ss_recindex_t *ix, cJSON *root, ss_rec_sent_t *sent)
{
    if (sent) memset(sent, 0, sizeof(*sent));
    if (!ix || !root) return;
    cJSON *arr = NULL;
    uint32_t n = 0;
    for (uint32_t i = ix->count; i-- > 0 && n < SS_REC_REPORT_MAX;) {
        const ss_recent_t *e = &ix->e[i];
        if (e->flags & (SS_RECE_OPEN | SS_RECE_GONE | SS_RECE_REMOVED | SS_RECE_NEW_ACKED)) continue;
        if (!arr) arr = cJSON_AddArrayToObject(root, "recordings_new");
        cJSON *j = arr ? ss_recent_json(e) : NULL;
        if (!j) break;
        cJSON_AddItemToArray(arr, j);
        if (sent) { ss_reckey_t k = { e->start, e->tag, e->seq }; sent->new_keys[sent->new_count++] = k; }
        n++;
    }
    arr = NULL;
    n = 0;
    for (uint32_t i = ix->count; i-- > 0 && n < SS_REC_REPORT_MAX;) {
        const ss_recent_t *e = &ix->e[i];
        if (!(e->flags & SS_RECE_GONE) || (e->flags & SS_RECE_REMOVED)) continue;
        if (!arr) arr = cJSON_AddArrayToObject(root, "recordings_gone");
        if (!arr) break;
        char id[32];
        ss_reckey_t k = { e->start, e->tag, e->seq };
        ss_reckey_id(&k, id, sizeof(id));
        cJSON_AddItemToArray(arr, cJSON_CreateString(id));
        if (sent) sent->gone_keys[sent->gone_count++] = k;
        n++;
    }
}

uint32_t ss_recindex_confirm(ss_recindex_t *ix, const ss_rec_sent_t *sent, uint8_t *out, uint32_t out_max)
{
    uint32_t n = 0;
    if (!ix || !sent) return 0;
    for (uint8_t s = 0; s < sent->new_count; s++) {
        int32_t i = ss_recindex_find(ix, &sent->new_keys[s]);
        if (i < 0 || (ix->e[i].flags & SS_RECE_NEW_ACKED)) continue;
        ix->e[i].flags |= SS_RECE_NEW_ACKED;
        if (out && n < out_max) ss_recj_encode(out + (size_t)n++ * SS_RECJ_BYTES, SS_RECJ_ACK_NEW, &ix->e[i], ix->card_id);
    }
    for (uint8_t s = 0; s < sent->gone_count; s++) {
        int32_t i = ss_recindex_find(ix, &sent->gone_keys[s]);
        if (i < 0 || !(ix->e[i].flags & SS_RECE_GONE)) continue;
        if (out && n < out_max) ss_recj_encode(out + (size_t)n++ * SS_RECJ_BYTES, SS_RECJ_ACK_GONE, &ix->e[i], ix->card_id);
        ix->e[i].flags |= SS_RECE_REMOVED;
        ix->holes++;
    }
    return n;
}
