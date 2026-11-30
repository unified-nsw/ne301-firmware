/**
 * @file webhook_service.h
 * @brief Webhook service — push capture images via HTTP(S) POST
 */

#ifndef WEBHOOK_SERVICE_H
#define WEBHOOK_SERVICE_H

#include "aicam_types.h"
#include "service_interfaces.h"
#include "mqtt_service.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==================== Service Lifecycle ==================== */

aicam_result_t webhook_service_init(void *config);
aicam_result_t webhook_service_start(void);
aicam_result_t webhook_service_stop(void);
aicam_result_t webhook_service_deinit(void);
service_state_t webhook_service_get_state(void);

aicam_bool_t webhook_service_is_enabled(void);

/**
 * @brief Push a JPEG capture image to the configured webhook URL
 *        Runs asynchronously in a dedicated task — does not block the caller.
 *        The caller must provide a jpeg_data buffer that remains valid until
 *        the push completes (the service takes ownership and frees it via buffer_free).
 * @param jpeg_data   JPEG image buffer (ownership transferred on success)
 * @param jpeg_size   JPEG image size in bytes
 * @param metadata    Image metadata (copied internally)
 * @param ai_result   AI inference result (copied internally), may be NULL
 */
aicam_result_t webhook_service_push_capture(
    const uint8_t *jpeg_data, uint32_t jpeg_size,
    const mqtt_image_metadata_t *metadata,
    const mqtt_ai_result_t *ai_result);

/**
 * @brief SiteSentry fork: push a capture and wait for the result of THIS push.
 *        Unlike push_capture + wait_pending (which only waits for the queue to empty and
 *        reports success even when the POST failed), this returns AICAM_OK only when the
 *        server answered 2xx, so a failed upload stays queued on the camera and is retried.
 *        Ownership of jpeg_data always passes to the service, whatever the result.
 * @return AICAM_OK on a 2xx reply; an error (AICAM_ERROR_TIMEOUT if not finished in time) otherwise
 */
aicam_result_t webhook_service_push_capture_wait(
    uint8_t *jpeg_data, uint32_t jpeg_size,
    const mqtt_image_metadata_t *metadata,
    const mqtt_ai_result_t *ai_result,
    uint32_t timeout_ms);

/**
 * @brief SiteSentry fork, patch 6: send a check-in (the metadata part only, no photo,
 *        trigger_type "checkin") and wait for its result. It carries health and command acks,
 *        and its reply brings new commands.
 * @return AICAM_OK on a 2xx reply
 */
aicam_result_t webhook_service_push_checkin_wait(uint32_t timeout_ms);

/**
 * @brief SiteSentry fork, alarm clips: the TLS settings for the clip upload (an HTTPS PUT straight
 *        to Storage). The same checks as the webhook (patch 3: the chain must lead to a trusted
 *        root and the certificate must be for the URL's host), always with the built-in roots:
 *        a custom CA loaded for the portal's own host would not cover Storage's.
 */
void webhook_service_clip_tls(void *network_tls_config);

/**
 * @brief Send a test push with a minimal payload
 */
aicam_result_t webhook_service_test_push(void);

/**
 * @brief Wait until all queued webhook pushes complete
 * @param timeout_ms Maximum wait time in milliseconds
 * @return AICAM_OK if all pushes completed, AICAM_ERROR_TIMEOUT on timeout
 */
aicam_result_t webhook_service_wait_pending(uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* WEBHOOK_SERVICE_H */
