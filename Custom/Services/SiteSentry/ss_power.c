/**
 * @file ss_power.c
 * @brief SiteSentry fork: the power source override and the rules that depend on the power
 *        source. Pure. See ss_power.h.
 */
#include "ss_power.h"
#include <string.h>

const char *ss_power_override_name(ss_power_override_t o)
{
    return o == SS_POWER_OVERRIDE_MAINS ? "mains" : o == SS_POWER_OVERRIDE_BATTERY ? "battery"
         : o == SS_POWER_OVERRIDE_SOLAR ? "solar" : "auto";
}

bool ss_power_override_parse(const char *s, ss_power_override_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "auto") == 0) *out = SS_POWER_OVERRIDE_AUTO;
    else if (strcmp(s, "mains") == 0) *out = SS_POWER_OVERRIDE_MAINS;
    else if (strcmp(s, "battery") == 0) *out = SS_POWER_OVERRIDE_BATTERY;
    else if (strcmp(s, "solar") == 0) *out = SS_POWER_OVERRIDE_SOLAR;
    else return false;
    return true;
}

const char *ss_power_name(ss_power_t p)
{
    return p == SS_POWER_MAINS ? "mains" : p == SS_POWER_BATTERY ? "battery" : p == SS_POWER_SOLAR ? "solar" : NULL;
}

ss_power_t ss_power_effective(ss_power_t detected, ss_power_override_t o)
{
    if (o == SS_POWER_OVERRIDE_MAINS) return SS_POWER_MAINS;
    if (o == SS_POWER_OVERRIDE_BATTERY) return SS_POWER_BATTERY;
    if (o == SS_POWER_OVERRIDE_SOLAR) return SS_POWER_SOLAR;
    /* the hardware never reports solar (it cannot tell), so auto never gives it */
    return detected == SS_POWER_SOLAR ? SS_POWER_UNKNOWN : detected;
}

/* DECISION (Lucas, 2026-11-30, build 9005): solar runs like mains for everything that keeps the
 * camera looking: detect mode, alarm clips (with their 2 s lead-in, the video pipeline running
 * while armed: "is fine for solar / mains powered devices. and this is whats wanted"), live
 * snapshots (a staff press, at most 2 minutes, small beside detect mode running all night) and
 * the start-up guard (a solar camera with detect mode on runs all the time, so a restart loop
 * must be caught as on mains). */
static bool runs_like_mains(ss_power_t p) { return p == SS_POWER_MAINS || p == SS_POWER_SOLAR; }

bool ss_power_allows_detect(ss_power_t effective) { return runs_like_mains(effective); }
bool ss_power_allows_live(ss_power_t effective) { return runs_like_mains(effective); }
bool ss_power_counts_starts(ss_power_t effective) { return runs_like_mains(effective); }

uint32_t ss_power_checkin_interval_s(ss_power_t effective, uint32_t mains_s, uint32_t battery_s)
{
    /* DECISION: an unknown source is treated as battery (the longer interval), as before.
     * DECISION (9005 brief): solar uses the battery interval too (battery_s, 30 minutes by
     * default). A check-in every 10 seconds keeps the 4G modem busy all night on a battery. Any
     * upload (a detect burst, the daily photo) also collects commands, and the camera applies
     * the schedule's arming itself; only an Arm or Disarm press outside the schedule waits for
     * the next check-in. A clips pause or resume sends one at once (ss_service.c). */
    return effective == SS_POWER_MAINS ? mains_s : battery_s;
}

bool ss_power_reports_battery(ss_power_t detected, ss_power_override_t o)
{
    /* DECISION (9005): on solar the battery is what the portal must watch, so a reading is sent
     * whether the panel is charging (the hardware says "mains") or not; the caller reads the
     * battery driver directly, because CamThink's cached reading is zero while USB power is in */
    if (o == SS_POWER_OVERRIDE_SOLAR) return true;
    /* DECISION: with the override on mains there may be no battery at all, so a reading would
     * be meaningless; with it on battery, a reading is sent only if the hardware has one */
    return detected == SS_POWER_BATTERY && o != SS_POWER_OVERRIDE_MAINS;
}

int ss_power_battery_reading(uint32_t rate, uint32_t mv)
{
    /* the battery driver says 255 when it finds no battery; before its first measurement the
     * voltage is 0, and a voltage outside the range a 2S pack can have is not believed */
    if (rate > 100u || mv < 3000u || mv > 6500u) return -1;
    return (int)rate;
}

bool ss_power_clips_low_battery(bool paused, ss_power_override_t o, int battery_pct)
{
    if (o != SS_POWER_OVERRIDE_SOLAR) return false;
    /* DECISION (9005 brief): a battery that cannot be read never pauses clips (and lifts a
     * pause): missing evidence of an alarm is worse than a flat battery we cannot see */
    if (battery_pct < 0) return false;
    if (battery_pct < SS_SOLAR_CLIPS_PAUSE_BELOW_PCT) return true;
    if (battery_pct >= SS_SOLAR_CLIPS_RESUME_AT_PCT) return false;
    return paused;   /* 30 to 39: as it was, so the level hovering near a line does not flap */
}

const char *ss_power_clips_state(bool enabled, ss_power_t effective, bool low_battery)
{
    if (!enabled) return "off";
    if (!ss_power_allows_detect(effective)) return "paused_on_battery";
    if (low_battery) return "paused_low_battery";
    return "on";
}
