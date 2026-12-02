/**
 * @file ss_service.h
 * @brief SiteSentry fork: the camera side of the SiteSentry portal (reply commands, and the
 *        hooks the webhook service calls). See docs/SITESENTRY.md.
 *
 * Everything here is off until the portal asks for it: a camera that never receives a reply
 * command behaves exactly as stock firmware (except for the health fields it sends).
 */
#ifndef SS_SERVICE_H
#define SS_SERVICE_H

#include "aicam_types.h"
#include "service_interfaces.h"
#include "cJSON.h"
#include "ss_proto.h"
#include "nn.h"
#include "mqtt_service.h"
#include "ss_super.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* service lifecycle (registered in service_init.c) */
aicam_result_t ss_service_init(void *config);
aicam_result_t ss_service_start(void);
aicam_result_t ss_service_stop(void);
aicam_result_t ss_service_deinit(void);
service_state_t ss_service_get_state(void);

/**
 * Webhook hook, called while an upload's metadata JSON is built: adds ack_command_ids /
 * failed_command_ids (and anything else the fork reports) to root, and notes in *sent which
 * outcomes this upload carries.
 */
void ss_webhook_build_upload(cJSON *root, ss_sent_t *sent);

/**
 * Webhook hook, called after the POST. ok is true for a 2xx reply; body is the reply body
 * (may be NULL). Clears the outcomes in *sent, then reads the reply's commands. Quick ones are
 * done here; anything slow is handed to the SiteSentry task.
 */
void ss_webhook_upload_done(aicam_bool_t ok, const char *body, size_t len, const ss_sent_t *sent);

/* ---------- patches 5 and 6: detection-triggered uploads ---------- */

typedef enum {
    SS_CAPTURE_UPLOAD = 0,   /* go on as stock firmware does */
    SS_CAPTURE_DROP,         /* do not keep or upload this capture */
    SS_CAPTURE_DIRECT,       /* a live snapshot: send it straight away, do not store or retry it */
} ss_capture_action_t;

/**
 * Called by system_service for every capture, after the photo and AI result exist and before
 * anything is stored or uploaded. Only a capture made by the detect loop (trigger "detect")
 * can be dropped: one in which the AI saw no person or vehicle at or above the camera's
 * confidence threshold. A live snapshot (trigger "live") returns SS_CAPTURE_DIRECT. Every
 * other capture returns SS_CAPTURE_UPLOAD.
 */
ss_capture_action_t ss_capture_gate(aicam_capture_trigger_t trigger, const nn_result_t *nn);

/**
 * Called by system_service once a capture has its image id (after ss_capture_gate). The first
 * photo of a detect burst names the alarm clip being recorded for it.
 */
void ss_capture_named(aicam_capture_trigger_t trigger, const char *image_id);

/** True while a detect burst's photos are being taken and uploaded (a clip upload waits). */
aicam_bool_t ss_burst_active(void);

/** us-v4.3.1-13, hang recovery (no lock): uploads answered 2xx since the start. */
uint32_t ss_service_contacts(void);
/** us-v4.3.1-13: regular check-ins are running (no lock). */
bool ss_service_checkins_on(void);
/** us-v4.3.1-13: the last check-in's result and how long ago (false when none yet; no lock). */
bool ss_service_checkin_info(bool *ok, uint32_t *ago_s);
/** 9015: what check-ins the settings expect and when the last was attempted (no lock). */
void ss_service_attempt(ss_sup_attempt_t *out);
/** 9015: the name of the task holding the SiteSentry lock ("" none; no lock, never blocks). */
void ss_service_lock_holder(char *out, size_t n);

/** Asks the SiteSentry task for a check-in within a second or so (a clip is ready or uploaded). */
void ss_service_checkin_soon(void);

/**
 * us-v4.3.1-6, live_stream: NULL while live video is allowed (mains or solar power, Power mode
 * Full speed: the same gate as detect mode), else the reason (ss_live_gate).
 */
const char *ss_service_live_gate(void);

/**
 * us-v4.3.1-18, play_recording: NULL while playback is allowed (not in recovery or safe mode,
 * then the same power gate as live_stream), else the reason.
 */
const char *ss_service_play_gate(void);

/**
 * us-v4.3.1-8, instant wake: NULL while the wake connection is allowed (mains or solar power,
 * Full speed, not in safe mode, the webhook set up, the key present), else the reason
 * (ss_wake_gate). Takes no lock: called by the wake task.
 */
const char *ss_service_wake_gate(aicam_bool_t have_key);

/**
 * us-v4.3.1-8, instant wake: a message arrived on the camera's wake topic (called by the MQTT
 * client's task). The SiteSentry task checks in within a second, coalesced (ss_wake_coalesce).
 * Takes no lock and never blocks.
 */
void ss_service_wake_heard(void);

/**
 * Sends a live snapshot straight to the webhook and waits for the answer. It is not stored on
 * the camera and not retried: a live frame that does not arrive is simply replaced by the next.
 * jpeg is not taken over (the caller still frees it).
 */
aicam_result_t ss_push_direct(const uint8_t *jpeg, uint32_t size, const mqtt_image_metadata_t *meta,
                              const mqtt_ai_result_t *ai);

/**
 * Reads /sitesentry.json now if it has not been read yet (it is otherwise read on first use),
 * so the power override applies from the first upload after a start.
 */
void ss_service_load_state(void);

/* ---------- the camera's own web page (Lucas, 2026-11-30) ---------- */

/**
 * The SiteSentry settings an installer can see and change on the camera: the photo label
 * (OSD) with a preview of its text, and the power source override. Caller owns the JSON.
 */
cJSON *ss_settings_json(void);
/** 9015: why the settings were not read or saved (the lock holder and where the task is). */
const char *ss_settings_busy_text(void);
/**
 * Changes the photo label from the camera's web page; each argument is -1 to keep it as it is.
 * enabled 0 or 1; size an ss_osd_size_t; live_view 0 or 1 (9003). The names and the other
 * settings from the portal are kept.
 */
aicam_result_t ss_settings_set_osd(int enabled, int size, int live_view);
/** Sets the power source override: auto, mains, battery or solar (9005). */
aicam_result_t ss_settings_set_power(ss_power_override_t o);
/**
 * Alarm clips on or off from the camera's web page (the duration, lead-in and size the portal
 * set are kept). AICAM_ERROR_UNAVAILABLE when turning them on while the camera is on battery.
 */
aicam_result_t ss_settings_set_clips(aicam_bool_t enabled);
/**
 * "Check in now" on the camera's web page: a check-in is sent within a second or so (the
 * SiteSentry task sends it). AICAM_ERROR_UNAVAILABLE when the webhook is not set up.
 * Every change made on the web page also asks for one, so the portal sees it promptly.
 */
aicam_result_t ss_settings_checkin_now(void);

/** us-v4.3.1-16: the camera's web page: format the SD card (the same worker as format_sd). NULL
 *  when started, else the reason it is refused. Returns at once. */
const char *ss_sd_format_from_web(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_SERVICE_H */
