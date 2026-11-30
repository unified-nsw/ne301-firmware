/**
 * @file ss_arming.c
 * @brief SiteSentry fork (patch 5): the arming rule, ported from the portal's
 *        src/rules/arming.ts and src/rules/site-time.ts. Pure C, no hardware, no allocation.
 *
 * Each function below names the TypeScript function it mirrors. The comments that explain WHY
 * the rule is as it is live in arming.ts; they are summarised here only where C differs.
 */
#include "ss_arming.h"
#include <string.h>

/* ---------- small helpers ---------- */

static int64_t floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}

static int64_t floor_mod(int64_t a, int64_t b)
{
    return a - floor_div(a, b) * b;
}

int64_t ss_days_from_civil(int64_t y, int64_t m, int64_t d)
{
    /* Date.UTC rolls a month past 12 (or below 1) into the next (or previous) year */
    y += floor_div(m - 1, 12);
    m = floor_mod(m - 1, 12) + 1;
    /* Howard Hinnant's days_from_civil, then the day of the month added on (it may roll over) */
    y -= m <= 2;
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468 + (d - 1);
}

static void civil_from_days(int64_t z, int *year, int *month, int *day)
{
    z += 719468;
    int64_t era = floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    *year = (int)(y + (m <= 2));
    *month = (int)m;
    *day = (int)d;
}

/* ---------- clock (site-time.ts) ---------- */

/* offsetMinutes */
int ss_offset_min(const ss_tz_t *tz, int64_t utc_ms)
{
    if (!tz || tz->count == 0) return 0;
    int off = tz->rules[0].offset_min;
    for (int i = 0; i < tz->count; i++) {
        if (tz->rules[i].from_ms <= utc_ms) off = tz->rules[i].offset_min;
        else break;
    }
    return off;
}

/* localParts */
void ss_local_parts(const ss_tz_t *tz, int64_t utc_ms, ss_local_t *out)
{
    int64_t wall = utc_ms + (int64_t)ss_offset_min(tz, utc_ms) * SS_MIN_MS;
    int64_t days = floor_div(wall, SS_DAY_MS);
    int64_t sec = floor_mod(wall, SS_DAY_MS) / 1000;   /* Intl reports whole seconds */
    civil_from_days(days, &out->year, &out->month, &out->day);
    out->hour = (int)(sec / 3600);
    out->minute = (int)(sec / 60 % 60);
    out->second = (int)(sec % 60);
    out->weekday = (int)floor_mod(days + 3, 7);         /* 1970-01-01 was a Thursday (3) */
}

/* the site's wall clock as a comparable number (wall in arming.ts) */
static int64_t wall_of(const ss_tz_t *tz, int64_t t)
{
    return t + (int64_t)ss_offset_min(tz, t) * SS_MIN_MS;
}

/* wallToUtc */
int64_t ss_wall_to_utc(const ss_tz_t *tz, int year, int month, int day, int minute_of_day)
{
    int64_t wall = ss_days_from_civil(year, month, day) * SS_DAY_MS + (int64_t)minute_of_day * SS_MIN_MS;
    int64_t utc = wall - (int64_t)ss_offset_min(tz, wall) * SS_MIN_MS;
    utc = wall - (int64_t)ss_offset_min(tz, utc) * SS_MIN_MS;
    int64_t earlier = utc - 3600000LL;
    if (wall - (int64_t)ss_offset_min(tz, earlier) * SS_MIN_MS == earlier) utc = earlier;
    return utc;
}

/* minutesOfDay: "H:MM", "HH:MM", optionally ":SS" and a fraction; hours 0 to 23 */
int ss_minutes_of_day(const char *v)
{
    if (!v) return -1;
    while (*v == ' ' || *v == '\t') v++;
    int h = 0, digits = 0;
    while (*v >= '0' && *v <= '9' && digits < 2) { h = h * 10 + (*v - '0'); v++; digits++; }
    if (digits == 0 || *v != ':') return -1;
    v++;
    if (!(v[0] >= '0' && v[0] <= '5' && v[1] >= '0' && v[1] <= '9')) return -1;
    int m = (v[0] - '0') * 10 + (v[1] - '0');
    v += 2;
    if (*v == ':') {
        if (!(v[1] >= '0' && v[1] <= '5' && v[2] >= '0' && v[2] <= '9')) return -1;
        v += 3;
        if (*v == '.') {
            v++;
            if (!(*v >= '0' && *v <= '9')) return -1;
            while (*v >= '0' && *v <= '9') v++;
        }
    }
    while (*v == ' ' || *v == '\t') v++;
    if (*v != '\0' || h > 23) return -1;
    return h * 60 + m;
}

/* ---------- the rule (arming.ts) ---------- */

typedef struct {
    bool valid;
    int opens, closes;
    bool overnight;
} span_t;

/* span: null when closed or unreadable; equal open and close times are read as closed */
static span_t span_of(const ss_day_t *row)
{
    span_t s = { false, 0, 0, false };
    if (!row || !row->present || !row->is_open) return s;
    if (row->opens < 0 || row->closes < 0 || row->opens == row->closes) return s;
    s.valid = true;
    s.opens = row->opens;
    s.closes = row->closes;
    s.overnight = row->closes < row->opens;
    return s;
}

/* isOpenBySchedule */
bool ss_is_open_by_schedule(const ss_day_t days[7], const ss_tz_t *tz, int64_t at_ms)
{
    ss_local_t p;
    ss_local_parts(tz, at_ms, &p);
    int64_t sec = (int64_t)p.hour * 3600 + p.minute * 60 + p.second;
    span_t today = span_of(&days[p.weekday]);
    if (today.valid) {
        int64_t o = (int64_t)today.opens * 60, c = (int64_t)today.closes * 60;
        if (today.overnight ? sec >= o : (sec >= o && sec < c)) return true;
    }
    span_t yesterday = span_of(&days[(p.weekday + 6) % 7]);
    return yesterday.valid && yesterday.overnight && sec < (int64_t)yesterday.closes * 60;
}

/* scratch limits for one ss_boundaries call (ranges used are at most eight days) */
#define FLIPS_MAX   512
#define REARMS_MAX  128
#define CHANGES_MAX 16
#define OFFSETS_MAX 8

static void sort_i64(int64_t *a, int n)
{
    /* insertion sort: n is a few hundred at most, called rarely */
    for (int i = 1; i < n; i++) {
        int64_t v = a[i];
        int j = i - 1;
        while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; }
        a[j + 1] = v;
    }
}

static int unique_i64(int64_t *a, int n)
{
    if (n == 0) return 0;
    int w = 1;
    for (int i = 1; i < n; i++) if (a[i] != a[w - 1]) a[w++] = a[i];
    return w;
}

static bool contains_i64(const int64_t *a, int n, int64_t v)
{
    for (int i = 0; i < n; i++) if (a[i] == v) return true;
    return false;
}

/* clockChanges: the instants in a stretch where the clocks change, to the minute */
static int clock_changes(const ss_tz_t *tz, int64_t from, int64_t to, int64_t *out, int max)
{
    int n = 0;
    for (int i = 1; tz && i < tz->count && n < max; i++) {
        if (tz->rules[i].offset_min == tz->rules[i - 1].offset_min) continue;
        /* arming.ts finds a change to the minute: the first whole minute at or after it */
        int64_t t = floor_div(tz->rules[i].from_ms + SS_MIN_MS - 1, SS_MIN_MS) * SS_MIN_MS;
        if (t > from - SS_DAY_MS && t <= to + SS_DAY_MS) out[n++] = t;
    }
    return n;
}

/* boundaries */
int ss_boundaries(const ss_day_t days[7], const ss_tz_t *tz, int64_t after_ms, int64_t upto_ms,
                  ss_boundary_t *out, int max)
{
    const int64_t lo = after_ms, hi = upto_ms;
    if (!(hi > lo) || max <= 0) return 0;
    const int64_t from = lo - 2 * SS_DAY_MS;
    const int64_t to = hi + 2 * SS_DAY_MS;

    int64_t changes[CHANGES_MAX];
    int nchanges = clock_changes(tz, from, to, changes, CHANGES_MAX);

    int offsets[OFFSETS_MAX];
    int noffsets = 0;
    offsets[noffsets++] = ss_offset_min(tz, from);
    for (int i = 0; i < nchanges && noffsets < OFFSETS_MAX; i++) {
        int o = ss_offset_min(tz, changes[i]);
        bool seen = false;
        for (int k = 0; k < noffsets; k++) if (offsets[k] == o) seen = true;
        if (!seen) offsets[noffsets++] = o;
    }

    int64_t flips[FLIPS_MAX];
    int nflips = 0;
    int64_t rearms[REARMS_MAX];
    int nrearms = 0;

    ss_local_t first;
    ss_local_parts(tz, from, &first);
    const int64_t first_day = ss_days_from_civil(first.year, first.month, first.day);
    const int64_t ndays = (to - from + SS_DAY_MS - 1) / SS_DAY_MS + 2;

    for (int64_t i = 0; i < ndays; i++) {
        const int64_t midnight = (first_day + i) * SS_DAY_MS;
        const int weekday = (int)floor_mod(first_day + i + 3, 7);
        const ss_day_t *row = &days[weekday];
        span_t today = span_of(row);
        span_t yesterday = span_of(&days[(weekday + 6) % 7]);
        int marks[3];
        int nmarks = 0;
        if (today.valid) { marks[nmarks++] = today.opens; marks[nmarks++] = today.closes; }
        if (yesterday.valid) marks[nmarks++] = yesterday.closes;
        for (int k = 0; k < nmarks; k++) {
            for (int o = 0; o < noffsets && nflips < FLIPS_MAX; o++) {
                flips[nflips++] = midnight + (int64_t)(marks[k] - offsets[o]) * SS_MIN_MS;
            }
        }
        if (row->present && row->rearm >= 0) {
            const int64_t mark = midnight + (int64_t)row->rearm * SS_MIN_MS;
            /* the clock reaches the mark at t when it read earlier a minute before and reads the mark, or later, now */
            for (int c = 0; c < noffsets + nchanges; c++) {
                int64_t t = (c < noffsets) ? mark - (int64_t)offsets[c] * SS_MIN_MS : changes[c - noffsets];
                if (t > lo && t <= hi && wall_of(tz, t - SS_MIN_MS) < mark && mark <= wall_of(tz, t) &&
                    !ss_is_open_by_schedule(days, tz, t) && nrearms < REARMS_MAX) {
                    rearms[nrearms++] = t;
                }
            }
        }
    }
    for (int c = 0; c < nchanges && nflips < FLIPS_MAX; c++) flips[nflips++] = changes[c];

    sort_i64(flips, nflips);
    nflips = unique_i64(flips, nflips);
    sort_i64(rearms, nrearms);
    nrearms = unique_i64(rearms, nrearms);

    /* merge, oldest first: a real flip of the open hours, or a re-arm instant (which wins a tie) */
    int n = 0, fi = 0, ri = 0;
    while ((fi < nflips || ri < nrearms) && n < max) {
        int64_t tf = fi < nflips ? flips[fi] : INT64_MAX;
        int64_t tr = ri < nrearms ? rearms[ri] : INT64_MAX;
        if (tr <= tf) {
            out[n].at_ms = tr;
            out[n].rearm = true;
            n++;
            ri++;
            if (tf == tr) fi++;
            continue;
        }
        fi++;
        if (tf > lo && tf <= hi && !contains_i64(rearms, nrearms, tf) &&
            ss_is_open_by_schedule(days, tz, tf) != ss_is_open_by_schedule(days, tz, tf - 1000)) {
            out[n].at_ms = tf;
            out[n].rearm = false;
            n++;
        }
    }
    return n;
}

/* overtaken: a boundary falls after the press and at or before the moment */
static bool overtaken(const ss_schedule_t *s, int64_t press_at, int64_t at)
{
    int64_t after = press_at > at - SS_LOOK_DAYS * SS_DAY_MS ? press_at : at - SS_LOOK_DAYS * SS_DAY_MS;
    ss_boundary_t one[1];
    return ss_boundaries(s->days, &s->tz, after, at, one, 1) > 0;
}

/* standingAt: the switch and the latest press as they were at a moment */
static void standing_at(const ss_schedule_t *s, int64_t at, bool *hours_enabled, bool *has_press,
                        int64_t *press_at, bool *press_armed)
{
    if (s->history_count == 0) {
        *hours_enabled = s->hours_enabled;
        *has_press = s->has_press;
        *press_at = s->press_at_ms;
        *press_armed = s->press_armed;
        return;
    }
    const ss_change_t *latest = NULL;
    for (int i = 0; i < s->history_count && i < SS_HISTORY_MAX; i++) {
        const ss_change_t *c = &s->history[i];
        if (c->at_ms <= at && (!latest || c->at_ms >= latest->at_ms)) latest = c;
    }
    if (!latest) {
        /* before the first row on record the site followed its business hours */
        *hours_enabled = true;
        *has_press = false;
        *press_at = 0;
        *press_armed = false;
        return;
    }
    *hours_enabled = latest->hours_enabled;
    *has_press = latest->armed >= 0;
    *press_at = latest->at_ms;
    *press_armed = latest->armed > 0;
}

/* armingAt */
void ss_arming_at(const ss_schedule_t *s, int64_t at_ms, ss_arming_now_t *out)
{
    bool hours_enabled, has_press, press_armed;
    int64_t press_at;
    standing_at(s, at_ms, &hours_enabled, &has_press, &press_at, &press_armed);
    out->hours_enabled = hours_enabled;
    if (!hours_enabled) {
        /* fail safe: business hours off and nothing pressed means armed */
        out->armed = has_press ? press_armed : true;
        out->by = SS_BY_PRESS;
        out->has_pressed_at = has_press;
        out->pressed_at_ms = has_press ? press_at : 0;
        return;
    }
    if (has_press && !overtaken(s, press_at, at_ms)) {
        out->armed = press_armed;
        out->by = SS_BY_PRESS;
        out->has_pressed_at = true;
        out->pressed_at_ms = press_at;
        return;
    }
    out->armed = !ss_is_open_by_schedule(s->days, &s->tz, at_ms);
    out->by = SS_BY_HOURS;
    out->has_pressed_at = false;
    out->pressed_at_ms = 0;
}

/* isArmedAt */
bool ss_is_armed_at(const ss_schedule_t *s, int64_t at_ms)
{
    ss_arming_now_t now;
    ss_arming_at(s, at_ms, &now);
    return now.armed;
}

/* nextChange */
bool ss_next_change(const ss_schedule_t *s, int64_t now_ms, int64_t *at_ms, bool *armed)
{
    ss_arming_now_t state;
    ss_arming_at(s, now_ms, &state);
    if (!state.hours_enabled) return false;
    ss_boundary_t list[SS_BOUNDARIES_MAX];
    int n = ss_boundaries(s->days, &s->tz, now_ms, now_ms + SS_LOOK_DAYS * SS_DAY_MS, list, SS_BOUNDARIES_MAX);
    for (int i = 0; i < n; i++) {
        bool a = !ss_is_open_by_schedule(s->days, &s->tz, list[i].at_ms);
        if (a != state.armed) {
            if (at_ms) *at_ms = list[i].at_ms;
            if (armed) *armed = a;
            return true;
        }
    }
    return false;
}
