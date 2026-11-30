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
 * Lucas, 2026-11-30 (build 9005): the board cannot tell a solar regulator from mains either. A
 * solar camera reads "mains" while the panel charges and "battery" at night, so at night detect
 * mode and alarm clips stopped exactly when the site is armed. The override "solar" says: run
 * like mains (detect mode, clips, live view), report the battery like a battery camera, check in
 * at the battery interval, and pause clips while the battery is low (below 30%, again at 40%).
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
    SS_POWER_SOLAR,      /* 9005: only from the override; a solar panel and a battery */
} ss_power_t;

typedef enum {
    SS_POWER_OVERRIDE_AUTO = 0,
    SS_POWER_OVERRIDE_MAINS,
    SS_POWER_OVERRIDE_BATTERY,
    SS_POWER_OVERRIDE_SOLAR,     /* 9005 */
} ss_power_override_t;

/* Solar only: alarm clips pause below this battery level and start again at the second one */
#define SS_SOLAR_CLIPS_PAUSE_BELOW_PCT  30
#define SS_SOLAR_CLIPS_RESUME_AT_PCT    40

/** "auto", "mains", "battery", "solar" */
const char *ss_power_override_name(ss_power_override_t o);
/** Reads "auto", "mains", "battery" or "solar"; false for anything else. */
bool ss_power_override_parse(const char *s, ss_power_override_t *out);
/** "mains", "battery", "solar", or NULL when unknown. */
const char *ss_power_name(ss_power_t p);

/** The power source the camera acts on: the override, or what the hardware says on auto. */
ss_power_t ss_power_effective(ss_power_t detected, ss_power_override_t o);

/* What the effective power source allows (the camera's rules in one place) */
bool ss_power_allows_detect(ss_power_t effective);       /* detect mode and clips: mains or solar */
bool ss_power_allows_live(ss_power_t effective);         /* live snapshots: mains or solar */
bool ss_power_counts_starts(ss_power_t effective);       /* the start-up guard counts mains and solar starts */
/** Seconds between check-ins: mains_s on mains, battery_s otherwise (solar included). */
uint32_t ss_power_checkin_interval_s(ss_power_t effective, uint32_t mains_s, uint32_t battery_s);
/**
 * Send battery_pct and battery_mv? On solar always (when the battery can be read). Otherwise only
 * when the hardware reads a battery and the override is not mains.
 */
bool ss_power_reports_battery(ss_power_t detected, ss_power_override_t o);
/**
 * Solar: the battery as the battery driver last measured it (rate 0 to 100, or 255 when it found
 * no battery; mv the voltage). The level 0 to 100, or -1 when there is no believable reading
 * (no battery, the driver not started yet, a voltage outside 3000 to 6500 mV).
 */
int ss_power_battery_reading(uint32_t rate, uint32_t mv);
/**
 * Solar low battery protection for alarm clips, with hysteresis: paused is the state now; the
 * result is the new state. Paused below SS_SOLAR_CLIPS_PAUSE_BELOW_PCT, running again at
 * SS_SOLAR_CLIPS_RESUME_AT_PCT or more, unchanged in between. Never paused unless the override
 * is solar, and never paused on an unreadable battery (battery_pct < 0).
 */
bool ss_power_clips_low_battery(bool paused, ss_power_override_t o, int battery_pct);
/**
 * The clips state reported to the portal (sitesentry.clips_state): "off" (clips not on), "on",
 * "paused_on_battery" (the camera acts on battery) or "paused_low_battery" (solar, battery low).
 */
const char *ss_power_clips_state(bool enabled, ss_power_t effective, bool low_battery);

#ifdef __cplusplus
}
#endif

#endif /* SS_POWER_H */
