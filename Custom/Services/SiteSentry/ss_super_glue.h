/**
 * @file ss_super_glue.h
 * @brief SiteSentry fork (us-v4.3.1-13): hang recovery on the camera: the supervisor task, the
 *        only feeder of the hardware watchdog from the time it starts, the heartbeats, the
 *        network probe, the hang report in NVS and sitesentry.last_restart. The rules are in
 *        ss_super.c (host tested); see docs/SITESENTRY.md "Hang recovery (9013)".
 */
#ifndef SS_SUPER_GLUE_H
#define SS_SUPER_GLUE_H

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "ss_super.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Starts the supervisor (from the SiteSentry service): it takes the watchdog over from wdgTask. */
void ss_super_start(void);
/** A task made progress (no lock, never blocks: callable from any task, the encoder's included). */
void ss_super_beat(ss_sup_task_t t);
/** A task became busy (or a stream started: true) or idle (false). */
void ss_super_busy(ss_sup_task_t t, bool busy);
/** main.c, at start-up, before the reset flags are cleared: the RCC reset status register. */
void ss_super_note_reset_flags(uint32_t rsr);
/** True while the serial console's "sitesentry_stall sitesentry" test holds the SiteSentry task. */
bool ss_super_test_hold(void);

/** Webhook task: adds sitesentry.last_restart once after a start; *sent notes it was added. */
void ss_super_add_to_status(cJSON *st, bool *sent);
/** Webhook task: the upload carrying it was answered 2xx: it is cleared from NVS. */
void ss_super_status_done(bool sent);
/** True when a last_restart is waiting to be reported. */
bool ss_super_has_status(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_SUPER_GLUE_H */
