/**
 * @file ss_checkin.h
 * @brief SiteSentry fork: when the next check-in is due. Pure (no RTOS, no hardware), so it is
 *        tested on a computer (test/osd_test.c, "check-in schedule").
 *
 * Bench, build 9002 (2026-11-30): a camera that started on battery (interval 1800 s) and was
 * then set to Mains never checked in again, because the old loop stored an absolute "next
 * check-in" time worked out with the battery interval and never recomputed it. Here nothing
 * absolute is stored: the due time is worked out on every pass from the last check-in, the
 * last upload the portal answered, and the interval in force NOW (power source, override and
 * set_checkin_interval as they are at that moment). So a change takes effect within one pass
 * of the loop (200 ms), with no restart.
 *
 * Check-ins do not depend on arming or on detect mode being quiet: they are how an Arm press,
 * a schedule change or any other command reaches the camera.
 */
#ifndef SS_CHECKIN_H
#define SS_CHECKIN_H

#include <stdint.h>
#include <stdbool.h>
#include "ss_power.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_CHECKIN_FIRST_DELAY_MS  15000u   /* after a start, so the network can come up */
#define SS_CHECKIN_BACKOFF_MAX_S   300u     /* failing check-ins slow down to every 5 minutes */

/** What the loop remembers between passes. Zeroed at start. */
typedef struct {
    uint64_t last_try_ms;        /* uptime of the last check-in sent (0: none yet) */
    uint32_t failures;           /* check-ins in a row with no 2xx answer */
} ss_checkin_state_t;

/** Everything the decision depends on, read fresh on every pass. */
typedef struct {
    bool wanted;                 /* ss_checkins_wanted() */
    bool asked;                  /* report_health, "Check in now", or a web page change */
    bool webhook_enabled;
    bool stays_awake;            /* Power mode Full speed */
    ss_power_t power;            /* the effective power source now (override applied) */
    uint32_t mains_s, battery_s; /* set_checkin_interval now */
    uint64_t last_contact_ms;    /* uptime of the last upload answered 2xx (0: none) */
    uint64_t started_ms;         /* uptime when the loop started */
} ss_checkin_in_t;

/**
 * Whether regular check-ins run at all. DECISION (9001): only once the portal has turned
 * something on (a schedule, detect mode, or set_checkin_interval enabled), so a camera not yet
 * set up does not call every 10 seconds; set_checkin_interval enabled false turns them off.
 * @param cfg_enabled   set_checkin_interval "enabled" (false by default)
 * @param cfg_received  a set_checkin_interval has been received (saved)
 */
bool ss_checkins_wanted(bool cfg_enabled, bool cfg_received, bool have_schedule, bool detect_enabled);

/** The wait after `failures` failed check-ins in a row: the interval doubling, up to 5 minutes. */
uint32_t ss_checkin_wait_s(uint32_t interval_s, uint32_t failures);

/**
 * True when a check-in should be sent now. *interval_s (optional) gets the interval in force.
 * A request (asked) is sent whenever the webhook is on, even in safe mode or Low power.
 */
bool ss_checkin_due(const ss_checkin_state_t *s, const ss_checkin_in_t *in, uint64_t now_ms,
                    uint32_t *interval_s);

/** Records a check-in that was sent at now_ms and whether the portal answered 2xx. */
void ss_checkin_sent(ss_checkin_state_t *s, bool ok, uint64_t now_ms);

/* ---------- 9014: safe mode never stops check-ins ----------
 * 9013 field finding (2 Dec): the start-up guard's safe mode turned regular check-ins off, so a
 * camera left in safe mode by the restart loop checked in once at start-up and then went silent
 * to the portal, the one thing that could fix it. Safe mode and the recovery state now only turn
 * detect, recording and clips off; ss_checkin_due() has no safe mode input at all. */

#define SS_GUARD_LIMIT                3                   /* unstable starts in a row: safe mode */
#define SS_GUARD_STABLE_MS            (10u * 60u * 1000u) /* up this long: a clean start */

/** The start-up guard of one start. starts is saved in the state file. */
typedef struct {
    uint32_t starts;             /* unstable starts in a row (saved) */
    bool tripped;                /* safe mode for this start */
    bool cleared;                /* this start has stayed up SS_GUARD_STABLE_MS */
} ss_guard_t;

/** At start-up. counts: a mains camera with a feature on, or a start after a fault. Returns
 *  true when starts changed and must be saved. */
bool ss_guard_start(ss_guard_t *g, bool counts);
/** On every pass. After SS_GUARD_STABLE_MS up: safe mode ends for this start (9014; 9013 waited
 *  for the portal) and the count goes to 0. Returns true when starts changed and must be saved. */
bool ss_guard_step(ss_guard_t *g, uint64_t up_ms);

/** The saved count of unstable starts, as the new start sees it: 0 when the state file was
 *  written by another firmware version (or by one that did not say), so a count left by an
 *  earlier build (9013's loop) cannot trap a camera after it is updated. */
uint32_t ss_guard_starts_on_load(uint32_t saved, const char *saved_fw, const char *fw);

/** sitesentry.safe_mode_reason: "restart_loop" (the recovery state: watchdog or fault restarts
 *  in a row), "unstable_starts" (the start-up guard), or NULL when neither is on. */
const char *ss_safe_mode_reason(bool guard_tripped, bool recovery);
/** A plain sentence for sitesentry.safe_mode_detail; NULL when neither is on. */
const char *ss_safe_mode_detail(bool guard_tripped, bool recovery);

#ifdef __cplusplus
}
#endif

#endif /* SS_CHECKIN_H */
