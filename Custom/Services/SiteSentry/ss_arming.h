/**
 * @file ss_arming.h
 * @brief SiteSentry fork (patch 5): was the site armed at a given moment?
 *
 * A port to C of the SiteSentry portal's src/rules/arming.ts (Lucas, 2026-11-30), which is THE
 * arming rule. Keep the two in step: a change there is a change here, with the same tests
 * (Custom/Services/SiteSentry/test/arming_test.c mirrors src/rules/arming.test.ts).
 *
 * Pure: no RTOS, no hardware, no allocation, no time zone database. The portal sends the
 * site's UTC offset as a short table of rules ("from this instant the offset is N minutes"),
 * covering the next few weeks, so the camera needs no IANA data. See docs/SITESENTRY.md.
 *
 * All instants are milliseconds since 1970 UTC (int64), as in the TypeScript, so the two give
 * the same answer to the millisecond.
 *
 * The rule, in short (see arming.ts for the full text):
 *  - A BOUNDARY is an instant where the business hours take over again: the hours open or
 *    close (in the site's time zone, overnight hours included), or a day's re-arm time comes
 *    round while the site is closed. Open means disarmed, closed means armed.
 *  - Business hours ON: take the latest press and the latest boundary, both at or before the
 *    moment. A press at or after that boundary wins; otherwise the hours decide.
 *  - Business hours OFF: the latest press decides and lasts until the next press. With no
 *    press on record the site is ARMED (fail safe).
 */
#ifndef SS_ARMING_H
#define SS_ARMING_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SS_MIN_MS   60000LL
#define SS_DAY_MS   86400000LL
/** How far to look for a boundary, in days (LOOK_DAYS in arming.ts). */
#define SS_LOOK_DAYS 8

#define SS_TZ_RULES_MAX   32
#define SS_HISTORY_MAX    16
#define SS_BOUNDARIES_MAX 64

/** One day of business hours. Index 0 is Monday, 6 is Sunday (site_hours.day). */
typedef struct {
    bool present;      /**< false: no row for this day (read as closed) */
    bool is_open;
    int16_t opens;     /**< minutes after midnight, -1 when it cannot be read */
    int16_t closes;    /**< minutes after midnight, -1 when it cannot be read */
    int16_t rearm;     /**< re-arm time, minutes after midnight, -1 for none */
} ss_day_t;

/** From instant from_ms on, the site's clock is offset_min minutes ahead of UTC. */
typedef struct {
    int64_t from_ms;
    int16_t offset_min;
} ss_tz_rule_t;

/** Offset rules, sorted by from_ms. Before the first rule, the first rule's offset applies. */
typedef struct {
    ss_tz_rule_t rules[SS_TZ_RULES_MAX];
    uint8_t count;
} ss_tz_t;

/** One row of the arming history (site_mode_changes): armed is -1 when the row has no press. */
typedef struct {
    int64_t at_ms;
    bool hours_enabled;
    int8_t armed;
} ss_change_t;

typedef struct {
    ss_day_t days[7];
    ss_tz_t tz;
    bool hours_enabled;
    bool has_press;
    int64_t press_at_ms;
    bool press_armed;
    /** Optional history, oldest or newest first (any order). Empty: use the fields above. */
    ss_change_t history[SS_HISTORY_MAX];
    uint8_t history_count;
} ss_schedule_t;

typedef struct {
    int64_t at_ms;
    bool rearm;        /**< a re-arm time falls on this instant */
} ss_boundary_t;

typedef enum { SS_BY_HOURS = 0, SS_BY_PRESS = 1 } ss_by_t;

typedef struct {
    bool armed;
    bool hours_enabled;
    ss_by_t by;
    bool has_pressed_at;
    int64_t pressed_at_ms;
} ss_arming_now_t;

typedef struct {
    int year, month, day;      /* month 1 to 12 */
    int hour, minute, second;
    int weekday;               /* 0 Monday to 6 Sunday */
} ss_local_t;

/* ---------- clock ---------- */

/** Minutes the site's clock is ahead of UTC at this instant. 0 when there are no rules. */
int ss_offset_min(const ss_tz_t *tz, int64_t utc_ms);
/** The site's wall clock at an instant (localParts in site-time.ts). */
void ss_local_parts(const ss_tz_t *tz, int64_t utc_ms, ss_local_t *out);
/** The instant a wall clock time happens (wallToUtc in site-time.ts). */
int64_t ss_wall_to_utc(const ss_tz_t *tz, int year, int month, int day, int minute_of_day);
/** "17:00" or "17:00:00" as minutes after midnight, or -1 (minutesOfDay in site-time.ts). */
int ss_minutes_of_day(const char *value);
/** Days since 1970-01-01 of a calendar date (proleptic Gregorian; month may run past 12). */
int64_t ss_days_from_civil(int64_t year, int64_t month, int64_t day);

/* ---------- the rule ---------- */

/** Is the site inside its business hours? Opening time counts as open, closing time as closed. */
bool ss_is_open_by_schedule(const ss_day_t days[7], const ss_tz_t *tz, int64_t at_ms);

/**
 * Every boundary after after_ms and at or before upto_ms, oldest first.
 * @return the number written to out (at most max; extra ones are dropped, oldest kept)
 */
int ss_boundaries(const ss_day_t days[7], const ss_tz_t *tz, int64_t after_ms, int64_t upto_ms,
                  ss_boundary_t *out, int max);

/** Was the site armed at this moment, and what decided it? */
void ss_arming_at(const ss_schedule_t *s, int64_t at_ms, ss_arming_now_t *out);

/** Was the site armed at this moment? */
bool ss_is_armed_at(const ss_schedule_t *s, int64_t at_ms);

/**
 * The next instant the armed state will actually flip, looking up to eight days ahead.
 * @return true and fills *at_ms / *armed, or false when nothing ahead changes it
 */
bool ss_next_change(const ss_schedule_t *s, int64_t now_ms, int64_t *at_ms, bool *armed);

#ifdef __cplusplus
}
#endif

#endif /* SS_ARMING_H */
