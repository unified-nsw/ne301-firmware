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

#ifdef __cplusplus
}
#endif

#endif /* SS_SERVICE_H */
