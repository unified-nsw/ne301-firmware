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

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SS_POWER_UNKNOWN = 0,
    SS_POWER_BATTERY,
    SS_POWER_MAINS,      /* external power present (USB-C or the DC input), the battery is not in use */
} ss_power_t;

/** Builds the health object (caller owns it), or NULL when out of memory. */
cJSON *ss_health_build(void);

/** The power source as the hardware reports it now. */
ss_power_t ss_health_power_source(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_HEALTH_H */
