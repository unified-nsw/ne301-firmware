/**
 * @file ss_wake_mqtt.h
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake, the MQTT connection.
 *
 * One MQTT-over-TLS connection to the portal's wake server, made with CamThink's own MQTT client
 * (Custom/Hal/Network/mqtt_client/ms_mqtt_client.c, the client the stock MQTT service uses over
 * lwIP) and its TLS layer (ms_network.c, mbedTLS), as a second, separate instance:
 *  - TLS 1.2 with MBEDTLS_SSL_VERIFY_REQUIRED, the camera's built-in root bundle and the server's
 *    host name for SNI and the name check (the webhook's, clip upload's and RTMPS's checks);
 *  - MQTT 3.1.1, clean session, keepalive 60 s, client id and username the camera's id, the
 *    wake key as the password; one subscription, the camera's own topic, QoS 0; nothing is ever
 *    published;
 *  - small buffers (512 bytes each way): a wake message is about 50 bytes.
 * The client's own reconnect is off: ss_wake.c decides when to try again (the back-off), and each
 * try is a fresh client, stopped (and its memory freed) when the try ends.
 *
 * Only CamThink's MQTT client and the C library are used here (no cmsis_os2, no camera services),
 * so this file is also built and run on the build computer against a real MQTT broker over TLS
 * (test/wake_e2e.c and wake_e2e.sh, with the camera's mbedTLS configuration).
 */
#ifndef SS_WAKE_MQTT_H
#define SS_WAKE_MQTT_H

#include <stddef.h>
#include <stdbool.h>
#include "ss_wake.h"

#ifdef __cplusplus
extern "C" {
#endif

/* the client's settings (also the memory it holds, see docs/SITESENTRY.md "Instant wake") */
#define SS_WAKE_MQTT_KEEPALIVE_S     60       /* contract */
#define SS_WAKE_MQTT_BUFFER          512      /* bytes, each way */
#define SS_WAKE_MQTT_TIMEOUT_MS      10000    /* TCP connect, TLS reads and writes */
#define SS_WAKE_MQTT_STACK_WORDS     4096     /* 16 KB, as the stock MQTT client (TLS handshake) */
#define SS_WAKE_MQTT_PRIORITY        32       /* the stock MQTT client's own task priority */
#define SS_WAKE_STOP_MS              45000    /* us-v4.3.1-14: the longest a stop waits for the client's task */

/** Called from the MQTT client's task for every message on the camera's own topic. */
typedef void (*ss_wake_heard_fn)(void *arg);

/**
 * Starts a fresh client (stopping any running one first) with cfg and the trust settings: ca_pem
 * the root certificates (PEM text, NUL terminated), verify true for MBEDTLS_SSL_VERIFY_REQUIRED
 * and the host name check. Returns false, with a reason (SS_WAKE_WHY_MEMORY), when the client
 * could not be made. The password is copied by the client and never logged.
 */
bool ss_wake_mqtt_start(const ss_wake_cfg_t *cfg, const char *ca_pem, bool verify,
                        ss_wake_heard_fn heard, void *arg, char *reason, size_t reason_len);

/** Stops the client (a clean MQTT disconnect when connected) and frees it. Blocks until done. */
void ss_wake_mqtt_stop(void);

/**
 * What the running client is doing: NONE (none running), CONNECTING, UP (subscribed) or DOWN
 * (this try ended; reason says why, at most SS_WAKE_REASON_MAX characters).
 */
ss_wake_link_t ss_wake_mqtt_link(char *reason, size_t reason_len);

/** Messages heard on the topic since the camera started (for the log and the tests). */
uint32_t ss_wake_mqtt_heard_count(void);
/** us-v4.3.1-14: clients left to their task because it did not stop within SS_WAKE_STOP_MS. */
uint32_t ss_wake_mqtt_abandoned(void);

#ifdef __cplusplus
}
#endif

#endif /* SS_WAKE_MQTT_H */
