/**
 * @file ss_wake_glue.h
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake on the camera (set_wake).
 *
 * A small task keeps the camera's wake connection (ss_wake_mqtt.c) in step with the settings, the
 * power gate and the rules in ss_wake.c (host tested): it connects while the camera is on mains or
 * solar power in Full speed, reconnects with the back-off, and asks for a check-in at once when the
 * state the portal sees changes. A message on the camera's topic is handed to the SiteSentry task
 * (ss_service_wake_heard), which checks in through the normal check-in path, coalesced.
 *
 * The settings are kept by ss_service.c: everything but the wake key in /sitesentry.json, the key
 * in the camera's NVS beside the webhook secret (never in a file the web page can show).
 */
#ifndef SS_WAKE_GLUE_H
#define SS_WAKE_GLUE_H

#include "ss_wake.h"
#include "cJSON.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* the NVS key the wake key is kept under (NVS_USER, as the webhook secret "wh_secret") */
#define SS_WAKE_NVS_KEY "ss_wake_key"

/** Once, before anything else (ss_service_init). */
void ss_wake_glue_init(void);
/** Starts and stops the wake task (ss_service_start and _stop). */
void ss_wake_glue_start(void);
void ss_wake_glue_stop(void);

/**
 * New settings (set_wake, or the saved ones at start). cfg is copied (the key included); the caller
 * wipes its own copy. have_key false when the settings were saved but the key could not be read
 * back: the camera then reports "failed" with SS_WAKE_WHY_KEY. Settings the same as the running
 * ones change nothing (no reconnect).
 */
void ss_wake_glue_set(const ss_wake_cfg_t *cfg, bool have_key);

/** The state now (sitesentry.wake). */
ss_wake_state_t ss_wake_glue_state(void);

/** Adds "wake" and, when failed, "wake_reason" to the sitesentry block. */
void ss_wake_glue_status(cJSON *st);

/** For the camera's own web page (GET /api/v1/sitesentry/settings): state, reason, server; no key. */
void ss_wake_glue_settings(cJSON *obj);

/** us-v4.3.1-14: wake held off this start (the last one stopped while connecting it). */
bool ss_wake_glue_held(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_WAKE_GLUE_H */
