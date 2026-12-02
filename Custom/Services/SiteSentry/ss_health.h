/**
 * @file ss_health.h
 * @brief SiteSentry fork (patch 1): the "health" object sent with every webhook upload.
 *
 * Every field is optional: a field is left out when the hardware cannot report it, never
 * filled with a guess or a zero. Field names are the portal's (DESIGN.md "Patch 1",
 * src/gateway/ne301/parse.ts in the portal).
 */
#ifndef SS_HEALTH_H
#define SS_HEALTH_H

#include "aicam_types.h"
#include "cJSON.h"
#include "ss_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Builds the health object (caller owns it), or NULL when out of memory. */
cJSON *ss_health_build(void);

/**
 * The power source the camera acts on: the installer's or the portal's override (set_power,
 * the web page) when it is not "auto", otherwise what the hardware reports.
 */
ss_power_t ss_health_power_source(void);

/** The power source as the hardware reports it now (ignores the override). */
ss_power_t ss_health_power_detected(void);
/** 9015: the same, asked of the hardware without keeping it (ss_health_power_detected keeps it). */
ss_power_t ss_health_power_detected_hw(void);
/** 9015: the last reading kept, never the hardware (UNKNOWN before the first): for the web page. */
ss_power_t ss_health_power_detected_cached(void);

/**
 * The battery level 0 to 100 from the battery driver (read even while USB or solar power is in),
 * or -1 when it cannot be read. Used for solar's low battery protection of alarm clips (9005).
 */
int ss_health_battery_pct(void);
/** us-v4.3.1-14: the SiteSentry task, every 2 s: the lowest supply voltage since the start. */
void ss_health_supply_sample(void);

/** Sets the override (called by the SiteSentry service when it loads or changes it). */
void ss_health_set_power_override(ss_power_override_t o);
ss_power_override_t ss_health_power_override(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_HEALTH_H */
