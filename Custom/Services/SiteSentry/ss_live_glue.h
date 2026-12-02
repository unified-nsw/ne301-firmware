/**
 * @file ss_live_glue.h
 * @brief SiteSentry fork (us-v4.3.1-6): live video on demand on the camera (live_stream).
 *
 * A worker task connects the camera's RTMP push (rtmp_service, the same stream as the camera's
 * own live view, with the photo label) to the address the portal gave, for duration_s, and stops
 * it when the time is up, on a stop command, or when the camera leaves mains or solar power.
 * The rules are in ss_live.c (host tested); this file holds the task and the calls into
 * rtmp_service. Also installs rtmps:// support into librtmp (ss_rtmps.c).
 */
#ifndef SS_LIVE_GLUE_H
#define SS_LIVE_GLUE_H

#include "ss_live.h"
#include "cJSON.h"
#include "rtmp_service.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Starts the worker task and installs the rtmps:// support (from ss_service_start). */
void ss_live_glue_start(void);
/** Stops a portal stream and the worker task. */
void ss_live_glue_stop(void);

/**
 * A live_stream command from the portal (the webhook task). Checks what can be checked at once
 * (the power gate and the installer's own stream) and hands the rest to the worker. Returns NULL
 * when accepted, else the reason to report in failed_command_ids. The command's key is wiped.
 */
const char *ss_live_glue_command(ss_live_stream_cmd_t *c);

/** us-v4.3.1-18: wakes the worker (playback asked for a connect or a stop). */
void ss_live_glue_kick(void);
/** us-v4.3.1-18: the installer's own RTMP stream is running or connecting. */
bool ss_live_glue_installer_streaming(void);
/** us-v4.3.1-18: playback takes the RTMP push: live view goes off (the latest command wins). */
void ss_live_glue_preempt(void);
/** us-v4.3.1-18: the plain reason for a failed portal connect (rtmp_service's result). */
const char *ss_live_glue_reason(rtmp_portal_result_t why, bool tls);

/** The state now, for the sitesentry block. */
ss_live_state_t ss_live_glue_state(void);
/** Adds live_stream (and live_stream_reason when failed) to the sitesentry block. */
void ss_live_glue_status(cJSON *sitesentry);

#ifdef __cplusplus
}
#endif

#endif /* SS_LIVE_GLUE_H */
