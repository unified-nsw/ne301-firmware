/**
 * @file ss_power.h
 * @brief SiteSentry fork: the power source, and the installer's override of it.
 *
 * Lucas, 2026-11-30 (bench): an NE301 with no batteries, powered by a USB-C cable into the
 * battery module's input, reports "battery" (the U0 "USB in" flag is off and the battery ADC
 * still reads a level), so detect mode, check-ins and live snapshots stayed off. The hardware
 * cannot tell, so the installer or the portal can say: power_override "auto" (the hardware
 * decides, as before), "mains" or "battery".
 *
 * Pure (no RTOS, no hardware), so every rule that depends on the power source is decided here
 * and tested on a computer (test/osd_test.c, "power").
 */
#ifndef SS_POWER_H
#define SS_POWER_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SS_POWER_UNKNOWN = 0,
    SS_POWER_BATTERY,
    SS_POWER_MAINS,      /* external power (USB-C or the DC input); the battery is not in use */
} ss_power_t;

typedef enum {
    SS_POWER_OVERRIDE_AUTO = 0,
    SS_POWER_OVERRIDE_MAINS,
    SS_POWER_OVERRIDE_BATTERY,
} ss_power_override_t;

/** "auto", "mains", "battery" */
const char *ss_power_override_name(ss_power_override_t o);
/** Reads "auto", "mains" or "battery"; false for anything else. */
bool ss_power_override_parse(const char *s, ss_power_override_t *out);
/** "mains", "battery", or NULL when unknown. */
const char *ss_power_name(ss_power_t p);

/** The power source the camera acts on: the override, or what the hardware says on auto. */
ss_power_t ss_power_effective(ss_power_t detected, ss_power_override_t o);

/* What the effective power source allows (the camera's rules in one place) */
bool ss_power_allows_detect(ss_power_t effective);       /* detect mode runs only on mains */
bool ss_power_allows_live(ss_power_t effective);         /* live snapshots only on mains */
bool ss_power_counts_starts(ss_power_t effective);       /* the start-up guard counts mains starts */
/** Seconds between check-ins: mains_s on mains, battery_s otherwise. */
uint32_t ss_power_checkin_interval_s(ss_power_t effective, uint32_t mains_s, uint32_t battery_s);
/** Send battery_pct and battery_mv? Only when the hardware reads a battery and the override is not mains. */
bool ss_power_reports_battery(ss_power_t detected, ss_power_override_t o);

#ifdef __cplusplus
}
#endif

#endif /* SS_POWER_H */
