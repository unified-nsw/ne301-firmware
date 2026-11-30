/**
 * @file ss_power.c
 * @brief SiteSentry fork: the power source override and the rules that depend on the power
 *        source. Pure. See ss_power.h.
 */
#include "ss_power.h"
#include <string.h>

const char *ss_power_override_name(ss_power_override_t o)
{
    return o == SS_POWER_OVERRIDE_MAINS ? "mains" : o == SS_POWER_OVERRIDE_BATTERY ? "battery" : "auto";
}

bool ss_power_override_parse(const char *s, ss_power_override_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "auto") == 0) *out = SS_POWER_OVERRIDE_AUTO;
    else if (strcmp(s, "mains") == 0) *out = SS_POWER_OVERRIDE_MAINS;
    else if (strcmp(s, "battery") == 0) *out = SS_POWER_OVERRIDE_BATTERY;
    else return false;
    return true;
}

const char *ss_power_name(ss_power_t p)
{
    return p == SS_POWER_MAINS ? "mains" : p == SS_POWER_BATTERY ? "battery" : NULL;
}

ss_power_t ss_power_effective(ss_power_t detected, ss_power_override_t o)
{
    if (o == SS_POWER_OVERRIDE_MAINS) return SS_POWER_MAINS;
    if (o == SS_POWER_OVERRIDE_BATTERY) return SS_POWER_BATTERY;
    return detected;
}

bool ss_power_allows_detect(ss_power_t effective) { return effective == SS_POWER_MAINS; }
bool ss_power_allows_live(ss_power_t effective) { return effective == SS_POWER_MAINS; }
bool ss_power_counts_starts(ss_power_t effective) { return effective == SS_POWER_MAINS; }

uint32_t ss_power_checkin_interval_s(ss_power_t effective, uint32_t mains_s, uint32_t battery_s)
{
    /* DECISION: an unknown source is treated as battery (the longer interval), as before */
    return effective == SS_POWER_MAINS ? mains_s : battery_s;
}

bool ss_power_reports_battery(ss_power_t detected, ss_power_override_t o)
{
    /* DECISION: with the override on mains there may be no battery at all, so a reading would
     * be meaningless; with it on battery, a reading is sent only if the hardware has one */
    return detected == SS_POWER_BATTERY && o != SS_POWER_OVERRIDE_MAINS;
}
