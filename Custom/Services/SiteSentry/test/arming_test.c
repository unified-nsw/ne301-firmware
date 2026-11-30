/*
 * SiteSentry fork: host-side tests for ss_arming.c (patch 5). Not part of the firmware.
 *
 * Mirrors the SiteSentry portal's src/rules/arming.test.ts case for case, so the camera and the
 * portal are held to the same rule. Each block below names the describe()/it() it ports. The
 * portal's re-arm VALIDATION tests (rearmProblem, hoursRearmProblem) are not ported: the camera
 * never validates hours, it only reads them, and a re-arm time inside open hours is ignored by
 * the rule itself (tested below, "is ignored when it falls inside open hours").
 *
 * Time zones: arming.test.ts uses the platform's IANA data; here the same zones come from
 * tz_fixtures.h, offset tables made from Python's zoneinfo, which is exactly what the portal
 * sends to a camera (an offset table, not a zone name).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_arming.h"
#include "tz_fixtures.h"

static int failures = 0, checks = 0;
static const char *current = "";

#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

/* ---------- fixtures (as in arming.test.ts) ---------- */

static const ss_tz_t *TZ = &TZ_SYDNEY;

static int mins(const char *hhmm) { return ss_minutes_of_day(hhmm); }

/* HOURS: Monday to Friday, 8:00am to 5:00pm, closed at weekends */
static void hours(ss_day_t d[7])
{
    for (int i = 0; i < 7; i++) {
        d[i].present = true;
        d[i].is_open = i < 5;
        d[i].opens = (int16_t)mins("08:00");
        d[i].closes = (int16_t)mins("17:00");
        d[i].rearm = -1;
    }
}
/* REARM: the same, with re-arm Monday to Friday 8:00pm and Saturday 5:00pm */
static void rearm_hours(ss_day_t d[7])
{
    hours(d);
    for (int i = 0; i < 7; i++) d[i].rearm = (int16_t)(i < 5 ? mins("20:00") : i == 5 ? mins("17:00") : -1);
}
static void closed_hours(ss_day_t d[7])
{
    hours(d);
    for (int i = 0; i < 7; i++) d[i].is_open = false;
}
static void set_times(ss_day_t d[7], const char *opens, const char *closes, int all_open)
{
    for (int i = 0; i < 7; i++) {
        d[i].opens = (int16_t)mins(opens);
        d[i].closes = (int16_t)mins(closes);
        if (all_open) d[i].is_open = true;
    }
}

static int64_t sydney(int y, int m, int d, int hh, int mm) { return ss_wall_to_utc(TZ, y, m, d, hh * 60 + mm); }
static int64_t mon(int hh, int mm) { return sydney(2026, 11, 23, hh, mm); }
static int64_t tue(int hh, int mm) { return sydney(2026, 11, 24, hh, mm); }
static int64_t wed(int hh, int mm) { return sydney(2026, 11, 25, hh, mm); }
static int64_t thu(int hh, int mm) { return sydney(2026, 11, 26, hh, mm); }
static int64_t fri(int hh, int mm) { return sydney(2026, 11, 27, hh, mm); }
static int64_t sat(int hh, int mm) { return sydney(2026, 11, 28, hh, mm); }
static int64_t sun(int hh, int mm) { return sydney(2026, 11, 29, hh, mm); }
static int64_t next_mon(int hh, int mm) { return sydney(2026, 11, 30, hh, mm); }

/* "2026-10-02T09:00:00Z" */
static int64_t utc(const char *iso)
{
    int y, mo, d, h, mi, s;
    if (sscanf(iso, "%d-%d-%dT%d:%d:%dZ", &y, &mo, &d, &h, &mi, &s) != 6) { printf("bad iso %s\n", iso); exit(2); }
    return ss_days_from_civil(y, mo, d) * SS_DAY_MS + ((int64_t)h * 3600 + mi * 60 + s) * 1000;
}

static ss_schedule_t schedule(void)
{
    ss_schedule_t s;
    memset(&s, 0, sizeof(s));
    s.tz = *TZ;
    s.hours_enabled = true;
    hours(s.days);
    return s;
}
static ss_schedule_t pressed(int64_t at, bool armed)
{
    ss_schedule_t s = schedule();
    s.has_press = true;
    s.press_at_ms = at;
    s.press_armed = armed;
    return s;
}
static bool armed(const ss_schedule_t *s, int64_t at) { return ss_is_armed_at(s, at); }

static bool next_is(const ss_schedule_t *s, int64_t now, int64_t want_at, bool want_armed)
{
    int64_t at;
    bool a;
    if (!ss_next_change(s, now, &at, &a)) return false;
    return at == want_at && a == want_armed;
}
static bool no_next(const ss_schedule_t *s, int64_t now)
{
    int64_t at;
    bool a;
    return !ss_next_change(s, now, &at, &a);
}
static int boundaries(const ss_day_t d[7], int64_t from, int64_t to, ss_boundary_t *out)
{
    return ss_boundaries(d, TZ, from, to, out, SS_BOUNDARIES_MAX);
}

/* ---------- describe("business hours on, nothing pressed") ---------- */
static void test_nothing_pressed(void)
{
    IT("is armed when closed and disarmed when open");
    ss_schedule_t s = schedule();
    EXPECT(armed(&s, mon(7, 59)) == true);
    EXPECT(armed(&s, mon(8, 0)) == false);
    EXPECT(armed(&s, mon(16, 59)) == false);
    EXPECT(armed(&s, mon(17, 0)) == true);
    EXPECT(armed(&s, sat(12, 0)) == true);
    ss_arming_now_t n;
    ss_arming_at(&s, mon(12, 0), &n);
    EXPECT(n.armed == false && n.hours_enabled == true && n.by == SS_BY_HOURS && !n.has_pressed_at);
}

/* ---------- describe("a press with business hours on lasts until the next boundary") ---------- */
static void test_press_until_boundary(void)
{
    ss_arming_now_t n;
    IT("(a) auto armed at 5pm, disarmed at 7pm: disarmed overnight, re-arms itself at 5pm the next day");
    ss_schedule_t s = pressed(mon(19, 0), false);
    EXPECT(armed(&s, mon(18, 59)) == false);
    ss_arming_at(&s, mon(19, 0), &n);
    EXPECT(n.armed == false && n.hours_enabled && n.by == SS_BY_PRESS && n.has_pressed_at && n.pressed_at_ms == mon(19, 0));
    EXPECT(armed(&s, mon(23, 0)) == false);
    EXPECT(armed(&s, tue(7, 59)) == false);
    EXPECT(armed(&s, tue(8, 0)) == false);
    ss_arming_at(&s, tue(8, 0), &n);
    EXPECT(n.by == SS_BY_HOURS);
    EXPECT(armed(&s, tue(16, 59)) == false);
    EXPECT(armed(&s, tue(17, 0)) == true);
    EXPECT(armed(&s, tue(23, 0)) == true);
    EXPECT(next_is(&s, mon(19, 30), tue(17, 0), true));

    IT("(b) armed at 2pm on a work day: armed, still armed at 5pm, disarms at 8am the next day");
    s = pressed(mon(14, 0), true);
    EXPECT(armed(&s, mon(14, 0)) == true);
    EXPECT(armed(&s, mon(16, 59)) == true);
    EXPECT(armed(&s, mon(17, 0)) == true);
    EXPECT(armed(&s, tue(7, 59)) == true);
    EXPECT(armed(&s, tue(8, 0)) == false);
    EXPECT(next_is(&s, mon(15, 0), tue(8, 0), false));

    IT("(c) disarmed on Saturday at 10am: stays disarmed until Monday 5pm");
    s = pressed(sat(10, 0), false);
    EXPECT(armed(&s, sat(23, 0)) == false);
    EXPECT(armed(&s, sun(12, 0)) == false);
    EXPECT(armed(&s, next_mon(7, 59)) == false);
    EXPECT(armed(&s, next_mon(12, 0)) == false);
    EXPECT(armed(&s, next_mon(17, 0)) == true);
    EXPECT(next_is(&s, sat(11, 0), next_mon(17, 0), true));

    IT("(d) a press exactly at a boundary wins");
    s = pressed(mon(17, 0), false);
    EXPECT(armed(&s, mon(17, 0)) == false);
    EXPECT(armed(&s, mon(23, 0)) == false);
    EXPECT(armed(&s, tue(17, 0)) == true);
    s = pressed(mon(8, 0), true);
    EXPECT(armed(&s, mon(8, 0)) == true);
    EXPECT(armed(&s, mon(12, 0)) == true);
    EXPECT(armed(&s, mon(17, 0)) == true);
    EXPECT(armed(&s, tue(8, 0)) == false);
    s = pressed(mon(17, 0) - 1, false);
    EXPECT(armed(&s, mon(17, 0)) == true);

    IT("a press that agrees with the hours changes nothing, then or later");
    int64_t ats[] = { mon(12, 0), mon(17, 0), mon(23, 0), tue(8, 0), tue(12, 0), tue(17, 0), sat(12, 0) };
    ss_schedule_t plain = schedule();
    for (size_t i = 0; i < sizeof(ats) / sizeof(ats[0]); i++) {
        ss_schedule_t a = pressed(mon(10, 0), false), b = pressed(mon(6, 0), true);
        EXPECT(armed(&a, ats[i]) == armed(&plain, ats[i]));
        EXPECT(armed(&b, ats[i]) == armed(&plain, ats[i]));
    }

    IT("handles hours that run past midnight");
    s = pressed(mon(23, 0), true);
    set_times(s.days, "22:00", "06:00", 0);
    EXPECT(armed(&s, tue(2, 0)) == true);
    EXPECT(armed(&s, tue(5, 59)) == true);
    EXPECT(armed(&s, tue(6, 0)) == true);
    EXPECT(armed(&s, tue(22, 0)) == false);
    EXPECT(next_is(&s, tue(0, 30), tue(22, 0), false));
    ss_schedule_t off = pressed(tue(7, 0), false);
    set_times(off.days, "22:00", "06:00", 0);
    EXPECT(armed(&off, tue(21, 59)) == false);
    EXPECT(armed(&off, sydney(2026, 11, 25, 6, 0)) == true);
    EXPECT(next_is(&off, tue(8, 0), sydney(2026, 11, 25, 6, 0), true));

    IT("reads a day that opens and closes at the same time as closed, so it makes no boundary");
    s = schedule();
    set_times(s.days, "08:00", "08:00", 0);
    EXPECT(armed(&s, mon(12, 0)) == true);
    ss_boundary_t b[SS_BOUNDARIES_MAX];
    EXPECT(boundaries(s.days, mon(0, 0), next_mon(0, 0), b) == 0);

    IT("with every day closed there is no boundary, so a press stays until the next press");
    s = schedule();
    closed_hours(s.days);
    EXPECT(armed(&s, mon(12, 0)) == true);
    ss_schedule_t c = pressed(mon(10, 0), false);
    closed_hours(c.days);
    EXPECT(armed(&c, next_mon(10, 0)) == false);
    EXPECT(armed(&c, sydney(2027, 3, 1, 10, 0)) == false);
    EXPECT(no_next(&c, mon(11, 0)));
    EXPECT(no_next(&s, mon(11, 0)));

    IT("a press older than the look-back still gives way to a boundary");
    s = pressed(sydney(2026, 9, 1, 19, 0), false);
    EXPECT(armed(&s, mon(23, 0)) == true);
    EXPECT(armed(&s, mon(12, 0)) == false);
}

/* ---------- describe("business hours off") ---------- */
static ss_schedule_t hours_off(bool has, int64_t at, bool a)
{
    ss_schedule_t s = schedule();
    s.hours_enabled = false;
    s.has_press = has;
    s.press_at_ms = at;
    s.press_armed = a;
    return s;
}
static void test_hours_off(void)
{
    IT("the latest press decides and lasts until the next press");
    ss_schedule_t d = hours_off(true, mon(19, 0), false);
    int64_t ats[] = { mon(19, 0), tue(8, 0), tue(17, 0), sat(3, 0), sydney(2027, 1, 1, 0, 0) };
    for (size_t i = 0; i < 5; i++) EXPECT(armed(&d, ats[i]) == false);
    ss_schedule_t a = hours_off(true, mon(10, 0), true);
    int64_t ats2[] = { mon(10, 0), mon(12, 0), tue(8, 0), tue(12, 0) };
    for (size_t i = 0; i < 4; i++) EXPECT(armed(&a, ats2[i]) == true);
    ss_arming_now_t n;
    ss_arming_at(&a, mon(12, 0), &n);
    EXPECT(n.armed && !n.hours_enabled && n.by == SS_BY_PRESS && n.pressed_at_ms == mon(10, 0));

    IT("is ARMED when nothing was ever pressed (fail safe)");
    ss_schedule_t none = hours_off(false, 0, false);
    EXPECT(armed(&none, mon(12, 0)) == true);
    EXPECT(armed(&none, sat(3, 0)) == true);

    IT("has no next change, and ignores re-arm times");
    ss_schedule_t r = hours_off(true, mon(18, 0), false);
    rearm_hours(r.days);
    EXPECT(no_next(&r, mon(19, 0)));
    EXPECT(armed(&r, mon(21, 0)) == false);
    EXPECT(armed(&r, sat(18, 0)) == false);
}

/* ---------- describe("flipping the Business hours switch never changes the state by itself") ---------- */
static ss_schedule_t flip(int64_t at, bool hours_enabled, bool state, const ss_change_t *before, int nbefore)
{
    ss_schedule_t s = schedule();
    s.hours_enabled = hours_enabled;
    s.has_press = true;
    s.press_at_ms = at;
    s.press_armed = state;
    for (int i = 0; i < nbefore; i++) s.history[s.history_count++] = before[i];
    s.history[s.history_count++] = (ss_change_t){ at, hours_enabled, state ? 1 : 0 };
    return s;
}
static void test_switch_flips(void)
{
    const ss_change_t start = { sydney(2026, 1, 1, 0, 0), true, -1 };

    IT("off while armed by the hours: frozen armed, even through the next day's open hours");
    ss_schedule_t s = flip(mon(19, 0), false, true, &start, 1);
    EXPECT(armed(&s, mon(18, 59)) == true);
    EXPECT(armed(&s, mon(19, 0)) == true);
    EXPECT(armed(&s, tue(12, 0)) == true);

    IT("off while disarmed by the hours: frozen disarmed, even after closing time");
    s = flip(mon(12, 0), false, false, &start, 1);
    EXPECT(armed(&s, mon(11, 59)) == false);
    EXPECT(armed(&s, mon(12, 0)) == false);
    EXPECT(armed(&s, mon(23, 0)) == false);

    IT("on while armed: stays armed until the next boundary, then the hours run");
    ss_change_t before[2] = { start, { sydney(2026, 11, 20, 9, 0), false, 1 } };
    s = flip(mon(12, 0), true, true, before, 2);
    EXPECT(armed(&s, mon(11, 59)) == true);
    EXPECT(armed(&s, mon(12, 0)) == true);
    EXPECT(armed(&s, mon(16, 59)) == true);
    EXPECT(armed(&s, mon(17, 0)) == true);
    EXPECT(armed(&s, tue(8, 0)) == false);
    EXPECT(next_is(&s, mon(13, 0), tue(8, 0), false));

    IT("on while disarmed: stays disarmed until the next boundary, then the hours run");
    ss_change_t before2[2] = { start, { sydney(2026, 11, 20, 9, 0), false, 0 } };
    s = flip(mon(19, 0), true, false, before2, 2);
    EXPECT(armed(&s, mon(18, 59)) == false);
    EXPECT(armed(&s, mon(19, 0)) == false);
    EXPECT(armed(&s, tue(7, 59)) == false);
    EXPECT(armed(&s, tue(12, 0)) == false);
    EXPECT(armed(&s, tue(17, 0)) == true);
    EXPECT(next_is(&s, mon(20, 0), tue(17, 0), true));
}

/* ---------- describe("a late photo is judged by how the site stood when it was taken") ---------- */
static void test_late_photo(void)
{
    ss_schedule_t s = schedule();
    s.has_press = true;
    s.press_at_ms = sat(10, 0);
    s.press_armed = false;
    ss_change_t history[] = {
        { sat(10, 0), true, 0 },
        { sydney(2026, 1, 1, 0, 0), true, -1 },
        { thu(10, 0), true, 1 },
        { mon(19, 0), true, 0 },
        { wed(9, 0), false, 1 },
        { tue(12, 0), false, 0 },
    };
    memcpy(s.history, history, sizeof(history));
    s.history_count = 6;

    IT("uses the presses and the switch as they were at the camera's time");
    EXPECT(armed(&s, mon(18, 0)) == true);
    EXPECT(armed(&s, mon(22, 0)) == false);
    EXPECT(armed(&s, tue(9, 0)) == false);
    EXPECT(armed(&s, tue(20, 0)) == false);
    EXPECT(armed(&s, wed(8, 0)) == false);
    EXPECT(armed(&s, wed(12, 0)) == true);
    EXPECT(armed(&s, thu(9, 0)) == true);
    EXPECT(armed(&s, thu(12, 0)) == true);
    EXPECT(armed(&s, fri(7, 0)) == true);
    EXPECT(armed(&s, fri(9, 0)) == false);
    EXPECT(armed(&s, fri(18, 0)) == true);
    EXPECT(armed(&s, sat(9, 0)) == true);
    EXPECT(armed(&s, sat(11, 0)) == false);
    EXPECT(armed(&s, next_mon(18, 0)) == true);

    IT("takes a moment before the first row on record as business hours");
    EXPECT(armed(&s, sydney(2025, 12, 30, 12, 0)) == false);
    EXPECT(armed(&s, sydney(2025, 12, 30, 22, 0)) == true);

    IT("with no history uses the switch and the press as they stand");
    ss_schedule_t h = hours_off(true, mon(9, 0), true);
    EXPECT(armed(&h, mon(12, 0)) == true);
    ss_schedule_t p = pressed(mon(19, 0) + 400, false);
    EXPECT(armed(&p, mon(19, 0)) == false);

    IT("when two rows share an instant, the later one in the list wins");
    ss_schedule_t two = schedule();
    two.history[0] = (ss_change_t){ mon(19, 0), true, 0 };
    two.history[1] = (ss_change_t){ mon(19, 0), true, 1 };
    two.history_count = 2;
    EXPECT(armed(&two, mon(20, 0)) == true);
}

/* ---------- describe("backup re-arm times") ---------- */
static ss_schedule_t pressed_rearm(int64_t at, bool a)
{
    ss_schedule_t s = pressed(at, a);
    rearm_hours(s.days);
    return s;
}
static void test_rearm(void)
{
    ss_arming_now_t n;
    ss_boundary_t b[SS_BOUNDARIES_MAX];

    IT("a disarm before the re-arm time is overridden at it");
    ss_schedule_t s = pressed_rearm(mon(18, 0), false);
    EXPECT(armed(&s, mon(19, 59)) == false);
    EXPECT(armed(&s, mon(20, 0)) == true);
    EXPECT(armed(&s, tue(7, 0)) == true);
    EXPECT(next_is(&s, mon(18, 30), mon(20, 0), true));
    ss_arming_at(&s, mon(20, 0), &n);
    EXPECT(n.by == SS_BY_HOURS);

    IT("a disarm after the re-arm time lasts until the next morning's boundary, then 5pm arms");
    s = pressed_rearm(mon(21, 0), false);
    EXPECT(armed(&s, mon(23, 0)) == false);
    EXPECT(armed(&s, tue(7, 59)) == false);
    EXPECT(armed(&s, tue(12, 0)) == false);
    EXPECT(armed(&s, tue(17, 0)) == true);
    EXPECT(next_is(&s, mon(22, 0), tue(17, 0), true));

    IT("a press exactly at the re-arm time wins");
    s = pressed_rearm(mon(20, 0), false);
    EXPECT(armed(&s, mon(20, 0)) == false);
    EXPECT(armed(&s, mon(23, 0)) == false);

    IT("on a closed Saturday with a 5pm re-arm: a 10am disarm is armed again from 5pm");
    s = pressed_rearm(sat(10, 0), false);
    EXPECT(armed(&s, sat(16, 59)) == false);
    EXPECT(armed(&s, sat(17, 0)) == true);
    EXPECT(armed(&s, sun(12, 0)) == true);
    EXPECT(next_is(&s, sat(11, 0), sat(17, 0), true));

    IT("a Saturday 6pm disarm lasts until Sunday's re-arm when there is one, otherwise until Monday 5pm");
    s = pressed_rearm(sat(18, 0), false);
    EXPECT(armed(&s, sun(23, 0)) == false);
    EXPECT(armed(&s, next_mon(12, 0)) == false);
    EXPECT(armed(&s, next_mon(17, 0)) == true);
    EXPECT(next_is(&s, sat(19, 0), next_mon(17, 0), true));
    ss_schedule_t t = pressed_rearm(sat(18, 0), false);
    t.days[6].rearm = (int16_t)mins("09:00");
    EXPECT(armed(&t, sun(8, 59)) == false);
    EXPECT(armed(&t, sun(9, 0)) == true);
    EXPECT(next_is(&t, sat(19, 0), sun(9, 0), true));

    IT("changes nothing visible when the site is already armed, and never disarms anything");
    ss_schedule_t r = schedule();
    rearm_hours(r.days);
    int64_t ats[] = { mon(19, 0), mon(20, 0), mon(21, 0), sat(16, 0), sat(17, 0), sat(18, 0) };
    for (size_t i = 0; i < 6; i++) EXPECT(armed(&r, ats[i]) == true);
    EXPECT(next_is(&r, mon(18, 0), tue(8, 0), false));
    s = pressed_rearm(mon(18, 0), true);
    EXPECT(armed(&s, mon(21, 0)) == true);
    EXPECT(armed(&s, tue(8, 0)) == false);

    IT("is ignored when it falls inside open hours (the database refuses to store one)");
    s = pressed(mon(9, 0), true);
    for (int i = 0; i < 7; i++) s.days[i].rearm = (int16_t)mins("12:00");
    EXPECT(armed(&s, mon(13, 0)) == true);
    EXPECT(boundaries(s.days, mon(9, 0), mon(16, 0), b) == 0);
    ss_day_t nights[7];
    hours(nights);
    set_times(nights, "22:00", "06:00", 0);
    for (int i = 0; i < 7; i++) nights[i].rearm = (int16_t)mins("02:00");
    EXPECT(boundaries(nights, tue(1, 0), tue(3, 0), b) == 0);

    IT("judges a late photo at the camera's time, either side of a re-arm instant");
    s = pressed_rearm(mon(18, 0), false);
    s.history[0] = (ss_change_t){ sydney(2026, 1, 1, 0, 0), true, -1 };
    s.history[1] = (ss_change_t){ mon(18, 0), true, 0 };
    s.history_count = 2;
    EXPECT(armed(&s, mon(19, 59)) == false);
    EXPECT(armed(&s, mon(20, 0)) == true);
    EXPECT(armed(&s, mon(20, 1)) == true);

    IT("lists every boundary of a week in order");
    ss_day_t rh[7];
    rearm_hours(rh);
    int nb = boundaries(rh, mon(0, 0), sun(23, 0), b);
    int64_t (*week[5])(int, int) = { mon, tue, wed, thu, fri };
    int k = 0;
    bool ok = nb == 16;
    for (int d = 0; d < 5 && ok; d++) {
        ok = ok && b[k].at_ms == week[d](8, 0) && !b[k].rearm; k++;
        ok = ok && b[k].at_ms == week[d](17, 0) && !b[k].rearm; k++;
        ok = ok && b[k].at_ms == week[d](20, 0) && b[k].rearm; k++;
    }
    ok = ok && b[15].at_ms == sat(17, 0) && b[15].rearm;
    EXPECT(ok);
    ss_day_t at_close[7];
    hours(at_close);
    for (int i = 0; i < 7; i++) at_close[i].rearm = (int16_t)mins("17:00");
    nb = boundaries(at_close, mon(16, 0), mon(18, 0), b);
    EXPECT(nb == 1 && b[0].at_ms == mon(17, 0) && b[0].rearm);
}

/* ---------- describe("daylight saving changeovers (Sydney)") ---------- */
static bool rearm_fires(const ss_day_t d[7], const ss_tz_t *tz, int64_t t);

static void test_dst(void)
{
    ss_boundary_t b[SS_BOUNDARIES_MAX];
    int nb;

    IT("a Friday evening disarm lasts across the weekend the clocks go forward, until Monday 5pm by the wall clock");
    ss_schedule_t s = pressed(utc("2026-10-02T09:00:00Z"), false);
    EXPECT(armed(&s, utc("2026-10-04T12:00:00Z")) == false);
    EXPECT(armed(&s, utc("2026-10-04T21:00:00Z")) == false);
    EXPECT(armed(&s, utc("2026-10-05T05:59:00Z")) == false);
    EXPECT(armed(&s, utc("2026-10-05T06:00:00Z")) == true);
    EXPECT(next_is(&s, utc("2026-10-03T02:00:00Z"), utc("2026-10-05T06:00:00Z"), true));

    IT("and across the weekend they go back");
    s = pressed(utc("2026-04-03T08:00:00Z"), false);
    EXPECT(armed(&s, utc("2026-04-06T06:59:00Z")) == false);
    EXPECT(armed(&s, utc("2026-04-06T07:00:00Z")) == true);
    EXPECT(next_is(&s, utc("2026-04-04T02:00:00Z"), utc("2026-04-06T07:00:00Z"), true));

    IT("finds each boundary once on a changeover day, at the wall clock time");
    ss_day_t daily[7];
    hours(daily);
    for (int i = 0; i < 7; i++) daily[i].is_open = true;
    nb = boundaries(daily, utc("2026-10-03T14:00:00Z"), utc("2026-10-04T13:00:00Z"), b);
    EXPECT(nb == 2 && b[0].at_ms == utc("2026-10-03T21:00:00Z") && b[1].at_ms == utc("2026-10-04T06:00:00Z"));
    nb = boundaries(daily, utc("2026-04-04T13:00:00Z"), utc("2026-04-05T14:00:00Z"), b);
    EXPECT(nb == 2 && b[0].at_ms == utc("2026-04-04T22:00:00Z") && b[1].at_ms == utc("2026-04-05T07:00:00Z"));

    IT("a re-arm time in the hour that is skipped happens the moment the clocks go forward");
    ss_day_t cl[7];
    closed_hours(cl);
    for (int i = 0; i < 7; i++) cl[i].rearm = (int16_t)mins("02:30");
    nb = boundaries(cl, utc("2026-10-03T14:00:00Z"), utc("2026-10-03T18:00:00Z"), b);
    EXPECT(nb == 1 && b[0].at_ms == utc("2026-10-03T16:00:00Z") && b[0].rearm);
    s = pressed(utc("2026-10-03T15:00:00Z"), false);
    memcpy(s.days, cl, sizeof(cl));
    EXPECT(armed(&s, utc("2026-10-03T15:59:00Z")) == false);
    EXPECT(armed(&s, utc("2026-10-03T16:00:00Z")) == true);

    IT("a re-arm time in the hour that happens twice happens both times");
    nb = boundaries(cl, utc("2026-04-04T13:00:00Z"), utc("2026-04-04T18:00:00Z"), b);
    EXPECT(nb == 2 && b[0].at_ms == utc("2026-04-04T15:30:00Z") && b[1].at_ms == utc("2026-04-04T16:30:00Z"));
    s = pressed(utc("2026-04-04T15:45:00Z"), false);
    memcpy(s.days, cl, sizeof(cl));
    EXPECT(armed(&s, utc("2026-04-04T16:29:00Z")) == false);
    EXPECT(armed(&s, utc("2026-04-04T16:30:00Z")) == true);

    IT("follows the wall clock through the hour that happens twice, exactly as the open hours do");
    ss_day_t nights[7];
    hours(nights);
    set_times(nights, "22:00", "02:30", 1);
    nb = boundaries(nights, utc("2026-04-04T12:00:00Z"), utc("2026-04-04T18:00:00Z"), b);
    EXPECT(nb == 3 && b[0].at_ms == utc("2026-04-04T15:30:00Z") && b[1].at_ms == utc("2026-04-04T16:00:00Z") &&
           b[2].at_ms == utc("2026-04-04T16:30:00Z"));
    for (int64_t t = utc("2026-04-04T12:00:00Z"); t < utc("2026-04-04T18:00:00Z"); t += SS_MIN_MS) {
        bool flips = ss_is_open_by_schedule(nights, TZ, t) != ss_is_open_by_schedule(nights, TZ, t - SS_MIN_MS);
        bool listed = false;
        for (int i = 0; i < nb; i++) if (b[i].at_ms == t) listed = true;
        if (flips != listed) { EXPECT(flips == listed); break; }
    }

    IT("agrees with a minute by minute walk of the open hours over both changeover weeks, in several zones");
    ss_day_t sets[3][7];
    rearm_hours(sets[0]);
    hours(sets[1]);
    set_times(sets[1], "22:00", "02:30", 1);
    for (int i = 0; i < 7; i++) sets[1][i].rearm = (int16_t)mins("03:15");
    hours(sets[2]);
    set_times(sets[2], "01:30", "02:15", 0);
    for (int i = 0; i < 7; i++) { sets[2][i].is_open = i != 2; sets[2][i].rearm = (int16_t)mins("02:45"); }
    const char *south[2][2] = { { "2026-10-02T00:00:00Z", "2026-10-06T00:00:00Z" }, { "2026-04-03T00:00:00Z", "2026-04-07T00:00:00Z" } };
    const char *north[2][2] = { { "2026-03-07T00:00:00Z", "2026-03-10T00:00:00Z" }, { "2026-10-31T00:00:00Z", "2026-11-03T00:00:00Z" } };
    struct { const ss_tz_t *tz; const char *(*ranges)[2]; int n; const char *name; } zones[] = {
        { &TZ_SYDNEY, south, 2, "Sydney" }, { &TZ_LORD_HOWE, south, 2, "Lord Howe" },
        { &TZ_NEW_YORK, north, 2, "New York" }, { &TZ_PERTH, south, 1, "Perth" },
    };
    const ss_tz_t *saved = TZ;
    for (size_t z = 0; z < sizeof(zones) / sizeof(zones[0]); z++) {
        TZ = zones[z].tz;
        for (int h = 0; h < 3; h++) {
            for (int r = 0; r < zones[z].n; r++) {
                int64_t from = utc(zones[z].ranges[r][0]), to = utc(zones[z].ranges[r][1]);
                nb = boundaries(sets[h], from, to, b);
                int k = 0;
                bool ok = true;
                bool open_before = ss_is_open_by_schedule(sets[h], TZ, from);
                for (int64_t t = from + SS_MIN_MS; t <= to; t += SS_MIN_MS) {
                    bool open_now = ss_is_open_by_schedule(sets[h], TZ, t);
                    if (open_now != open_before || (!open_now && rearm_fires(sets[h], TZ, t))) {
                        if (k >= nb || b[k].at_ms != t) ok = false;
                        k++;
                    }
                    open_before = open_now;
                }
                if (k != nb) ok = false;
                if (!ok) printf("        walk mismatch: %s, hours set %d, range %d (%d listed, %d walked)\n", zones[z].name, h, r, nb, k);
                EXPECT(ok);
            }
        }
    }
    TZ = saved;
}

/* the slow, obvious way to say a re-arm time is reached at minute t: the wall clock passed it in the last minute */
static bool rearm_fires(const ss_day_t d[7], const ss_tz_t *tz, int64_t t)
{
    int64_t before = (t - SS_MIN_MS) + (int64_t)ss_offset_min(tz, t - SS_MIN_MS) * SS_MIN_MS;
    int64_t now = t + (int64_t)ss_offset_min(tz, t) * SS_MIN_MS;
    before -= ((before % SS_MIN_MS) + SS_MIN_MS) % SS_MIN_MS;
    now -= ((now % SS_MIN_MS) + SS_MIN_MS) % SS_MIN_MS;
    if (now <= before) return false;
    for (int64_t w = before + SS_MIN_MS; w <= now; w += SS_MIN_MS) {
        int64_t days = w / SS_DAY_MS;
        int weekday = (int)(((days + 3) % 7 + 7) % 7);
        int minute = (int)((w % SS_DAY_MS) / SS_MIN_MS);
        if (d[weekday].rearm >= 0 && d[weekday].rearm == minute) return true;
    }
    return false;
}

/* ---------- site-time.ts helpers the rule leans on ---------- */
static void test_clock(void)
{
    IT("minutesOfDay reads the same strings as the portal");
    EXPECT(ss_minutes_of_day("17:00") == 1020);
    EXPECT(ss_minutes_of_day("17:00:00") == 1020);
    EXPECT(ss_minutes_of_day(" 7:05 ") == 425);
    EXPECT(ss_minutes_of_day("23:59:59.123") == 1439);
    EXPECT(ss_minutes_of_day("24:00") == -1);
    EXPECT(ss_minutes_of_day("25:00") == -1);
    EXPECT(ss_minutes_of_day("12:6") == -1);
    EXPECT(ss_minutes_of_day("") == -1);
    EXPECT(ss_minutes_of_day(NULL) == -1);

    IT("wallToUtc and localParts agree with Sydney's clock either side of a changeover");
    EXPECT(sydney(2026, 11, 23, 8, 0) == utc("2026-11-22T21:00:00Z"));   /* AEDT, +11 */
    EXPECT(sydney(2026, 7, 1, 8, 0) == utc("2026-06-30T22:00:00Z"));     /* AEST, +10 */
    ss_local_t p;
    ss_local_parts(TZ, utc("2026-11-22T21:00:00Z"), &p);
    EXPECT(p.year == 2026 && p.month == 11 && p.day == 23 && p.hour == 8 && p.minute == 0 && p.weekday == 0);
    /* the repeated hour on 5 April 2026 means its first pass */
    EXPECT(sydney(2026, 4, 5, 2, 30) == utc("2026-04-04T15:30:00Z"));
    /* the skipped hour on 4 October 2026 lands just after the change */
    EXPECT(sydney(2026, 10, 4, 2, 30) == utc("2026-10-03T16:30:00Z"));
}

int main(void)
{
    printf("== Arming rule (patch 5), mirroring src/rules/arming.test.ts ==\n");
    test_clock();
    test_nothing_pressed();
    test_press_until_boundary();
    test_hours_off();
    test_switch_flips();
    test_late_photo();
    test_rearm();
    test_dst();
    if (failures) printf("%d of %d arming checks FAILED\n", failures, checks);
    else printf("All %d arming checks passed\n", checks);
    return failures ? 1 : 0;
}
