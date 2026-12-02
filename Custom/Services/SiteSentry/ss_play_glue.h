/**
 * @file ss_play_glue.h
 * @brief SiteSentry fork (us-v4.3.1-18): playing a recording from the SD card over the live
 *        video path, on the camera (play_recording, stop_playback). The rules are in ss_play.c
 *        (host tested); see docs/SITESENTRY.md "Playing a recording (9018)".
 *
 * Threads: the webhook task hands commands over (quick checks only, at most 2 s for the card's
 * index); the live video task (ss_live_glue.c) connects and stops the one RTMP push for live view
 * and playback alike, so the push is only ever started or stopped by that task; the reader task
 * (its own, low priority, below detection, check-ins, uploads and the web page) reads the
 * recording one frame at a time and hands each frame to the RTMP send queue at its own time.
 */
#ifndef SS_PLAY_GLUE_H
#define SS_PLAY_GLUE_H

#include "ss_play.h"
#include "cJSON.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Starts the reader task (from ss_service_start). */
void ss_play_glue_start(void);
/** Stops playback and the reader task. */
void ss_play_glue_stop(void);

/**
 * play_recording or stop_playback from the portal (the webhook task). NULL when accepted, else the
 * plain reason (also shown in sitesentry.playback as failed). The command's key is wiped.
 */
const char *ss_play_glue_command(ss_play_cmd_t *c);
/** A play_recording refused before it reached here (a field could not be read). */
void ss_play_glue_refused(const char *recording_id, const char *reason);
/** live_stream was accepted: playback ends with reason (the latest command wins). */
void ss_play_glue_preempt(const char *reason);
/** A format is starting: playback fails with reason and lets go of the card (waits at most 3 s). */
void ss_play_glue_card_away(const char *reason);
/** The live video task, every pass: playback's connect or stop, if any (may block while connecting). */
void ss_play_glue_worker_pass(void);
/** Adds sitesentry.playback. */
void ss_play_glue_status(cJSON *sitesentry);

#ifdef __cplusplus
}
#endif

#endif /* SS_PLAY_GLUE_H */
