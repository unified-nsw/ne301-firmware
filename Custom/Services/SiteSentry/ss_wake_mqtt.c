/**
 * @file ss_wake_mqtt.c
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake, the MQTT connection. See ss_wake_mqtt.h.
 *
 * Threads: ss_wake_mqtt_start, _stop and _link are called by the wake task only (ss_wake_glue.c,
 * or the host test's loop); the event handler runs in the MQTT client's own task. They share the
 * link state below; each try has a number, and an event from an older try is ignored.
 */
#include "ss_wake_mqtt.h"
#include "ms_mqtt_client.h"
#include "ms_mqtt_client_priv.h"   /* the client's network handle: the certificate verify flags */
#include "ms_network.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>
#include <stdio.h>

static struct {
    ms_mqtt_client_handle_t client;
    volatile uint32_t attempt;          /* the running try; events from another try are ignored */
    volatile ss_wake_link_t link;
    char reason[SS_WAKE_REASON_LEN];
    char topic[SS_WAKE_TOPIC_MAX + 1];
    ss_wake_heard_fn heard;
    void *heard_arg;
    volatile uint32_t heard_count;
    volatile uint32_t abandoned;        /* us-v4.3.1-14: clients whose task did not stop in time */
} g_wm;

static void copy_str(char *dst, size_t size, const char *src)
{
    if (!dst || size == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= size) n = size - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* this try ended (the first reason wins) */
static void went_down(const char *reason)
{
    if (g_wm.link == SS_WAKE_LINK_DOWN) return;
    copy_str(g_wm.reason, sizeof(g_wm.reason), reason);
    g_wm.link = SS_WAKE_LINK_DOWN;
}

/* why a connect failed, from the client's error event */
static void connect_failed(const ms_mqtt_event_data_t *ev)
{
    if (ev->connect_rsp_code != 0) {
        /* the server answered CONNECT with a refusal: 4 bad user name or password, 5 not authorised */
        went_down(ev->connect_rsp_code == 4 || ev->connect_rsp_code == 5 ? SS_WAKE_WHY_LOGIN : SS_WAKE_WHY_REFUSED);
        return;
    }
    switch (ev->error_code) {
    case NET_ERR_DNS:
    case NET_ERR_SOCKET:
    case NET_ERR_SELECT:
    case NET_ERR_CONN:
    case NET_ERR_TIMEOUT:
        went_down(SS_WAKE_WHY_UNREACHED);
        return;
    case NET_ERR_TLS_HANDSHAKE: {
        uint32_t flags = 0;
        ms_mqtt_client_handle_t c = ev->client;
        if (c && c->network_handle) {
            ms_network_handle_t n = (ms_network_handle_t)c->network_handle;
            flags = mbedtls_ssl_get_verify_result(&n->ssl);
        }
        if (flags != 0 && flags != (uint32_t)-1) {
            char r[SS_WAKE_REASON_LEN];
            ss_wake_cert_reason(flags, r, sizeof(r));
            went_down(r);
        } else {
            went_down(SS_WAKE_WHY_REFUSED);   /* a TLS alert, no common cipher, ... */
        }
        return;
    }
    case MQTT_ERR_MEM:
        went_down(SS_WAKE_WHY_MEMORY);
        return;
    default:
        went_down(SS_WAKE_WHY_REFUSED);
        return;
    }
}

static void on_event(ms_mqtt_event_data_t *ev, void *user_arg)
{
    if (!ev || (uint32_t)(uintptr_t)user_arg != g_wm.attempt) return;   /* an older try */
    switch (ev->event_id) {
    case MQTT_EVENT_CONNECTED: {
        /* in the client's own task, before it reads again: the SUBACK cannot be missed */
        int r = ms_mqtt_client_subscribe_single(ev->client, g_wm.topic, 0);
        if (r < 0) went_down(SS_WAKE_WHY_NO_ANSWER);
        break;
    }
    case MQTT_EVENT_SUBSCRIBED:
        /* SUBACK return code: 0x80 or above is a refusal (the server's access list; NanoMQ
         * 0.25.7 sends 0x87 even on MQTT 3.1.1) */
        if (ev->data_len >= 1 && ev->data && ss_wake_suback_refused(ev->data[0])) went_down(SS_WAKE_WHY_TOPIC);
        else if (g_wm.link == SS_WAKE_LINK_CONNECTING) g_wm.link = SS_WAKE_LINK_UP;
        break;
    case MQTT_EVENT_DATA:
        /* contract: the payload is {"v":1} or empty, and it is not read: any message on the
         * camera's own topic means "check in now", nothing more */
        if (ev->topic && ev->topic_len == (int)strlen(g_wm.topic) &&
            memcmp(ev->topic, g_wm.topic, (size_t)ev->topic_len) == 0) {
            g_wm.heard_count++;
            if (g_wm.heard) g_wm.heard(g_wm.heard_arg);
        }
        break;
    case MQTT_EVENT_ERROR:
        connect_failed(ev);
        break;
    case MQTT_EVENT_DISCONNECTED:
        went_down(SS_WAKE_WHY_LOST);
        break;
    case MQTT_EVENT_DELETED:
        /* the SUBSCRIBE was never answered */
        went_down(SS_WAKE_WHY_NO_ANSWER);
        break;
    default:
        break;
    }
}

void ss_wake_mqtt_stop(void)
{
    ms_mqtt_client_handle_t c = g_wm.client;
    g_wm.attempt++;                       /* from here on its events are ignored */
    g_wm.client = NULL;
    g_wm.link = SS_WAKE_LINK_NONE;
    if (!c) return;
    if (ms_mqtt_client_get_state(c) == MQTT_STATE_CONNECTED) {
        /* the client's task sends DISCONNECT and closes the TLS session itself, so the TLS
         * context is never used by two tasks at once */
        ms_mqtt_client_disconnect(c);
        for (int i = 0; i < 100 && ms_mqtt_client_get_state(c) == MQTT_STATE_CONNECTED; i++) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    /* us-v4.3.1-14: never waits for ever. The client's task ends its current step within
     * SS_WAKE_STOP_MS (name lookup, a 10 s connect, a handshake of at most 30 s); if it has not, the
     * client is left to its task (a little memory) rather than the wake task waiting for ever */
    if (ms_mqtt_client_stop_wait(c, SS_WAKE_STOP_MS) == MQTT_ERR_TIMEOUT) {
        g_wm.abandoned++;
        return;
    }
    /* the client's own copy of the wake key: wiped before it is freed */
    if (c->config && c->config->authentication.password) {
        ss_wake_wipe(c->config->authentication.password, strlen(c->config->authentication.password));
    }
    ms_mqtt_client_destroy(c);            /* frees the copies of the settings */
}

bool ss_wake_mqtt_start(const ss_wake_cfg_t *cfg, const char *ca_pem, bool verify,
                        ss_wake_heard_fn heard, void *arg, char *reason, size_t reason_len)
{
    ss_wake_mqtt_stop();
    if (!cfg || !cfg->enabled || !ca_pem) {
        copy_str(reason, reason_len, SS_WAKE_WHY_FAILED);
        return false;
    }
    copy_str(g_wm.topic, sizeof(g_wm.topic), cfg->topic);
    g_wm.reason[0] = '\0';
    g_wm.heard = heard;
    g_wm.heard_arg = arg;

    ms_mqtt_config_t mc;
    memset(&mc, 0, sizeof(mc));
    mc.base.protocol_ver = 4;                         /* MQTT 3.1.1 */
    mc.base.hostname = (char *)cfg->host;
    mc.base.port = cfg->port;
    mc.base.client_id = (char *)cfg->username;        /* contract: client id and username are the camera's id */
    mc.base.clean_session = 1;
    mc.base.keepalive = SS_WAKE_MQTT_KEEPALIVE_S;
    mc.authentication.username = (char *)cfg->username;
    mc.authentication.password = (char *)cfg->password;
    mc.authentication.ca_data = (char *)ca_pem;
    /* with the NUL: mbedtls_x509_crt_parse reads a buffer as PEM only when it ends in one */
    mc.authentication.ca_len = strlen(ca_pem) + 1;
    mc.authentication.is_verify_hostname = verify ? 1 : 0;
    mc.task.priority = SS_WAKE_MQTT_PRIORITY;
    mc.task.stack_size = SS_WAKE_MQTT_STACK_WORDS;
    mc.network.disable_auto_reconnect = 1;            /* ss_wake.c decides when to try again */
    mc.network.outbox_limit = 4;
    mc.network.outbox_resend_interval_ms = 10000;
    mc.network.outbox_expired_timeout = 30000;
    mc.network.reconnect_interval_ms = 5000;
    mc.network.timeout_ms = SS_WAKE_MQTT_TIMEOUT_MS;
    mc.network.buffer_size = SS_WAKE_MQTT_BUFFER;

    uint32_t attempt = ++g_wm.attempt;
    g_wm.link = SS_WAKE_LINK_CONNECTING;
    ms_mqtt_client_handle_t c = ms_mqtt_client_init(&mc);
    if (!c) {
        g_wm.link = SS_WAKE_LINK_NONE;
        copy_str(reason, reason_len, SS_WAKE_WHY_MEMORY);
        return false;
    }
    if (ms_mqtt_client_register_event(c, on_event, (void *)(uintptr_t)attempt) != MQTT_ERR_OK ||
        ms_mqtt_client_start(c) != MQTT_ERR_OK) {
        g_wm.attempt++;
        g_wm.link = SS_WAKE_LINK_NONE;
        ms_mqtt_client_destroy(c);
        copy_str(reason, reason_len, SS_WAKE_WHY_MEMORY);
        return false;
    }
    g_wm.client = c;
    return true;
}

ss_wake_link_t ss_wake_mqtt_link(char *reason, size_t reason_len)
{
    ss_wake_link_t l = g_wm.link;
    if (reason && reason_len) {
        if (l == SS_WAKE_LINK_DOWN) copy_str(reason, reason_len, g_wm.reason);
        else reason[0] = '\0';
    }
    return l;
}

uint32_t ss_wake_mqtt_heard_count(void)
{
    return g_wm.heard_count;
}

uint32_t ss_wake_mqtt_abandoned(void)
{
    return g_wm.abandoned;
}
