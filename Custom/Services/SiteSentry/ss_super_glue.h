/**
 * @file ss_super_glue.h
 * @brief SiteSentry fork (us-v4.3.1-13, -14): hang recovery on the camera: the supervisor task,
 *        which rules the hardware watchdog from the time it starts, the heartbeats, the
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

/** Starts the supervisor (from the SiteSentry service): wdgTask then feeds by its rule. */
void ss_super_start(void);
/** A task made progress (no lock, never blocks: callable from any task, the encoder's included). */
void ss_super_beat(ss_sup_task_t t);
/** A task became busy (or a stream started: true) or idle (false). */
void ss_super_busy(ss_sup_task_t t, bool busy);
/** 9015: where a watched task is now (a string constant: it is kept by pointer; no lock). It goes
 *  into the hang report, so a restart says where the stalled task waited. */
void ss_super_where(ss_sup_task_t t, const char *where);
/** 9015: where a task said it was, and for how many seconds (NULL: not said). */
const char *ss_super_where_now(ss_sup_task_t t, uint32_t *for_s);
/** 9015: the fault handlers (stm32n6xx_it.c), first thing: kind SS_FAULT_*, the handler's
 *  EXC_RETURN and stack pointer at entry. Writes the breadcrumb; never blocks, never faults. */
void ss_crumb_fault(uint32_t kind, uint32_t exc_return, uint32_t entry_sp);
/** main.c, at start-up, before the reset flags are cleared: the RCC reset status register. */
void ss_super_note_reset_flags(uint32_t rsr);
/** True while the serial console's "sitesentry_stall sitesentry" test holds the SiteSentry task. */
bool ss_super_test_hold(void);
/** 9014: the recovery state (2 or more watchdog or fault restarts in a row, for 10 minutes):
 *  recording, clips and the SD card off; check-ins and the web page on. */
bool ss_super_recovery(void);
/** 9014: this start's RCC reset flags (health.reset_cause). */
uint32_t ss_super_reset_flags(void);
/** 9014: main.c, once a second: confirms the firmware slot once the camera has proven healthy. */
void ss_super_slot_step(void);
/** 9014: main.c, before a planned sleep: that confirms the slot too. */
void ss_super_slot_before_sleep(void);
/** 9014: this start followed a watchdog, lock-up or supervisor restart (for the start-up guard). */
bool ss_super_start_was_fault(void);
/** us-v4.3.1-17: the last start ended with a fault in the web_server task: the SiteSentry web
 *  endpoints answer 503 for this whole start (the restart also counts toward recovery). */
bool ss_super_web_blocked(void);
/** us-v4.3.1-17: the least free stack (bytes) a ThreadX thread has had since it started. */
uint32_t ss_super_stack_free(void *thread);
/** us-v4.3.1-17: the same for the web server's task (0 if not found). */
uint32_t ss_super_web_stack_free(void);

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
