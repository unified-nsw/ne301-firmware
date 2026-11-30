/**
 * @file ss_clip_glue.h
 * @brief SiteSentry fork: alarm clips on the camera (Lucas, 2026-11-30: "playback of events").
 *        The video hub subscription, the rolling buffer's memory, writing the MP4 to the SD card
 *        or flash, and the HTTPS PUT to the portal's one-time Storage upload address. The rules
 *        are in ss_clip.c (host tested); see docs/SITESENTRY.md "Alarm clips".
 *
 * Threads: the SiteSentry task says when the rolling buffer is wanted (ss_clip_set_standby);
 * the capture gate starts a clip (ss_clip_trigger) and the capture names it after the burst's
 * first photo (ss_clip_name); the webhook task adds the clip fields to every upload and hands
 * over the reply; the encoder thread delivers frames through the video hub; and the clip task
 * (its own, so a slow upload never holds up detection or a check-in) writes and uploads.
 */
#ifndef SS_CLIP_GLUE_H
#define SS_CLIP_GLUE_H

#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"
#include "ss_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Starts the clip task (it reads back the clips kept on the SD card and flash). */
void ss_clip_start(void);
void ss_clip_stop(void);

/** The set_clips settings now in force (from the portal, the web page or the state file). */
void ss_clip_set_config(const ss_clips_cfg_t *cfg);

/**
 * From the SiteSentry task, on every pass: true while detect mode is looking (mains, Full
 * speed, armed or recording while disarmed) and clips are on, so the rolling buffer is kept.
 */
void ss_clip_set_standby(bool wanted);

/** The capture gate saw a detection: start a clip now. False when none is started. */
bool ss_clip_trigger(void);

/** The burst's first photo has its image id: the clip belongs to that photo's event. */
void ss_clip_name(const char *image_id);

/** Webhook task: clips_waiting, clip_done and clips_lost for this upload. */
void ss_clip_build_upload(cJSON *root, ss_clip_sent_t *sent);

/** Webhook task: an upload was answered 2xx (body is the reply, may be NULL). */
void ss_clip_upload_done(const char *body, size_t len, const ss_clip_sent_t *sent);

/** For the camera's web page: the settings and what the camera holds. */
void ss_clip_status_json(cJSON *obj);

#ifdef __cplusplus
}
#endif

#endif /* SS_CLIP_GLUE_H */
