/**
 * @file ss_rec_glue.h
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode on the camera. The video hub
 *        subscription and the recorder's memory, the writer task that puts recordings on the SD
 *        card, the card's journal and status, and the upload task that sends one recording when
 *        the portal asks (upload_recording). The rules are in ss_recmode.c, ss_recmp4.c,
 *        ss_recindex.c and ss_recfs.c (host tested); see docs/SITESENTRY.md "Recording mode".
 *
 * Threads: the encoder's thread hands frames over through the video hub (a copy into the queue,
 * nothing else); the capture gate reports detections; the SiteSentry task says on every pass
 * whether recording is wanted; the writer task (low priority, its own) writes the queue to the
 * card; the upload task (lowest, its own) sends a recording; the webhook task adds the index and
 * the results to every upload and hands over the portal's confirmations and commands.
 */
#ifndef SS_REC_GLUE_H
#define SS_REC_GLUE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_recmode.h"
#include "ss_recindex.h"
#include "ss_recfs.h"

#ifdef __cplusplus
extern "C" {
#endif

void ss_rec_start(void);
void ss_rec_stop(void);

/** The mode and its times (set_record_mode, the state file, set_clips). */
void ss_rec_set_config(const ss_recmode_cfg_t *cfg);
/** From the SiteSentry task, every pass: what recording depends on (the card is the glue's own). */
void ss_rec_set_inputs(const ss_rec_inputs_t *in);
/** The capture gate saw a person or vehicle (classes from ss_rec_class_of, confidence 0 to 100). */
void ss_rec_detection(uint8_t classes, uint8_t peak_pct);
/** True while the recorder wants detections (it is keeping the pre-roll or recording). */
bool ss_rec_watching(void);
/** 0 off, 1 keeping the pre-roll, 2 recording (no lock: for the hang report) */
uint8_t ss_rec_state_code(void);
/** The card for set_record_mode's refusals; *card_in: a card is in the slot. */
ss_sd_status_t ss_rec_sd_status(bool *card_in);

/**
 * upload_recording: the command as received (raw, with its URL). NULL when it is taken (the
 * outcome comes later as recording_done or recording_failed), else the reason to refuse it.
 */
const char *ss_rec_upload_request(const char *command_id, const cJSON *raw);

/** Webhook task: recordings_new, recordings_gone, recording_done, recording_failed. */
void ss_rec_build_upload(cJSON *root, ss_rec_sent_t *sent);
/** Webhook task: the upload carrying *sent was answered 2xx. */
void ss_rec_upload_done(const ss_rec_sent_t *sent);
/** The sitesentry block: record_mode, recording, sd, recording_upload. */
void ss_rec_status_json(cJSON *st);
/** True when there is anything to report in the sitesentry block (mode on, or a card with recordings). */
bool ss_rec_has_status(void);
/** us-v4.3.1-16: format_sd (command id) or the web page (""): NULL when queued (or *dup: the same
 *  command is already queued or running), else the reason it is refused. Never waits for the card. */
const char *ss_rec_format_request(const char *command_id, bool *dup);
/** us-v4.3.1-16: the SiteSentry task: a format that ended, once (its command id, result, reason). */
bool ss_rec_format_collect(char *id, size_t idn, bool *ok, char *reason, size_t rn);

/* ---------- us-v4.3.1-18: playback (ss_play_glue.c) ---------- */

/** The card's file calls (FileX through CamThink's generic_file). */
const ss_recfs_ops_t *ss_rec_card_ops(void);
/**
 * Finds the recording and, with pin, pins it (making room never removes it) until ss_rec_play_unpin. NULL
 * when it can be played (*open: still being recorded; *duration_ms from the index), else the
 * plain reason (no card, card error, gone, formatting, not running). Waits at most 2 s.
 */
const char *ss_rec_play_pin(const char *recording_id, ss_reckey_t *key, bool *open, uint32_t *duration_ms, bool pin);
/** True while the recording is still being written. Waits at most 2 s (false then). */
bool ss_rec_play_still_open(const ss_reckey_t *key);
void ss_rec_play_unpin(void);
/** A format is queued or running (no lock). */
bool ss_rec_format_busy(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_REC_GLUE_H */
