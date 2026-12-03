/**
 * @file ss_wake_glue.c
 * @brief SiteSentry fork (us-v4.3.1-8): instant wake on the camera. See ss_wake_glue.h.
 *
 * Threads: the webhook task hands settings over (ss_wake_glue_set, from a set_wake in a reply, or
 * the saved ones when the state file is read); the wake task below makes and stops the MQTT client
 * (which can block for seconds: name lookup, TCP, TLS); the MQTT client's own task reports what
 * happens and counts the wakes (ss_service_wake_heard). The wake task never takes the SiteSentry
 * service's lock, so the two can never wait for each other.
 */
#include "ss_wake_glue.h"
#include "ss_super_glue.h"
#include "ss_wake.h"
#include "ss_wake_mqtt.h"
#include "ss_service.h"
#include "ms_network.h"           /* network_tls_config_t */
#include "webhook_service.h"      /* webhook_service_clip_tls: the built-in roots */
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "common_utils.h"
#include "storage.h"
#include <string.h>
#include <stdio.h>

/* the wake task makes the client: the roots are parsed here (mbedTLS x509, a few KB of stack);
 * the TLS handshake itself runs in the MQTT client's own task (16 KB) */
#define WAKE_TASK_STACK   (16 * 1024)   /* 9019: was 8 KB, see test/stack_budget.py */
#define WAKE_POLL_MS      250

static struct {
    osMutexId_t mutex;
    osSemaphoreId_t poke;
    osThreadId_t task;
    volatile bool running;
    ss_wake_cfg_t cfg;           /* the settings, the key included */
    bool have_key;
    uint32_t gen;                /* goes up whenever the settings change */
    ss_wake_t w;                 /* the state machine (ss_wake.c) */
} g_wg;

/* us-v4.3.1-14: the first connect of a start is marked in NVS ("ss_wakeb") until it settles. A
 * start after a watchdog or fault restart that finds the mark (the camera stopped while connecting)
 * does not connect at all; a later clean start tries again, and a loop is caught by recovery. */
#define WAKE_NVS_MARK "ss_wakeb"
static volatile bool g_wake_held;

bool ss_wake_glue_held(void) { return g_wake_held; }

static void wake_mark(uint8_t v)
{
    (void)storage_nvs_write(NVS_USER, WAKE_NVS_MARK, &v, sizeof(v));
}

static uint8_t wake_task_stack[WAKE_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static ss_wake_cfg_t g_try IN_PSRAM;   /* the settings being connected with; wiped after use */

static bool lock(void)
{
    return g_wg.mutex && osMutexAcquire(g_wg.mutex, osWaitForever) == osOK;
}

static void unlock(void)
{
    osMutexRelease(g_wg.mutex);
}

void ss_wake_glue_init(void)
{
    if (!g_wg.mutex) g_wg.mutex = osMutexNew(NULL);
    if (!g_wg.poke) g_wg.poke = osSemaphoreNew(1, 0, NULL);
    if (lock()) {
        ss_wake_init(&g_wg.w, 0);
        unlock();
    }
}

void ss_wake_glue_set(const ss_wake_cfg_t *cfg, bool have_key)
{
    if (!cfg) return;
    char line[SS_WAKE_HOST_MAX + SS_WAKE_USER_MAX + SS_WAKE_TOPIC_MAX + 48];
    ss_wake_describe(cfg, line, sizeof(line));
    bool changed = false;
    if (lock()) {
        if (!ss_wake_same(&g_wg.cfg, cfg) || g_wg.have_key != have_key) {
            ss_wake_wipe(&g_wg.cfg, sizeof(g_wg.cfg));
            if (cfg->enabled) g_wg.cfg = *cfg;
            g_wg.have_key = cfg->enabled && have_key;
            g_wg.gen++;
            if (g_wg.gen == 0) g_wg.gen = 1;   /* 0 means "none yet" in ss_wake.c */
            changed = true;
        }
        unlock();
    }
    if (changed) {
        LOG_SVC_INFO("SiteSentry: instant wake set to %s%s", line, (cfg->enabled && !have_key) ? " (the key is missing)" : "");
        if (g_wg.poke) osSemaphoreRelease(g_wg.poke);
    } else {
        LOG_SVC_INFO("SiteSentry: instant wake settings unchanged (%s)", line);
    }
}

static void heard(void *arg)
{
    (void)arg;
    ss_service_wake_heard();
}

static void wake_task(void *arg)
{
    (void)arg;
    network_tls_config_t tls;
    /* the webhook's, clip upload's and RTMPS's checks: the built-in roots, MBEDTLS_SSL_VERIFY_REQUIRED
     * and the server's host name (DECISION: built-in roots only, as live video) */
    webhook_service_clip_tls(&tls);
    /* the first try after a start waits as long as the first check-in (the network coming up) */
    if (lock()) {
        ss_wake_init(&g_wg.w, rtc_get_uptime_ms() + SS_WAKE_FIRST_DELAY_MS);
        unlock();
    }
    ss_wake_state_t shown = SS_WAKE_OFF;
    char shown_reason[SS_WAKE_REASON_LEN] = "";
    uint8_t mark = 0;
    if (storage_nvs_read(NVS_USER, WAKE_NVS_MARK, &mark, sizeof(mark)) != (int)sizeof(mark)) mark = 0;
    if (mark == 1 && ss_super_start_was_fault()) {
        g_wake_held = true;
        LOG_SVC_WARN("SiteSentry: instant wake not started: the camera restarted while connecting it last time");
    }
    bool marking = false;      /* the first connect of this start is marked until it settles */
    bool first_done = g_wake_held;

    ss_super_busy(SS_SUP_WAKE, true);   /* us-v4.3.1-13: hang recovery watches this loop */
    while (g_wg.running) {
        (void)osSemaphoreAcquire(g_wg.poke, WAKE_POLL_MS);
        ss_super_beat(SS_SUP_WAKE);
        if (!g_wg.running) break;
        bool have_key = false;
        if (lock()) { have_key = g_wg.have_key || !g_wg.cfg.enabled; unlock(); }
        const char *gate = ss_service_wake_gate(have_key);
        char link_reason[SS_WAKE_REASON_LEN];
        ss_wake_link_t link = ss_wake_mqtt_link(link_reason, sizeof(link_reason));

        ss_wake_do_t todo = SS_WAKE_DO_NOTHING;
        bool notify = false;
        ss_wake_state_t st = SS_WAKE_OFF;
        char reason[SS_WAKE_REASON_LEN] = "";
        if (lock()) {
            todo = ss_wake_step(&g_wg.w, rtc_get_uptime_ms(), g_wg.cfg.enabled, g_wg.gen, gate, link, link_reason);
            notify = ss_wake_take_notify(&g_wg.w);
            st = g_wg.w.state;
            memcpy(reason, g_wg.w.reason, sizeof(reason));
            if (todo == SS_WAKE_DO_CONNECT) g_try = g_wg.cfg;
            unlock();
        }

        /* us-v4.3.1-14: the first connect's mark is cleared once it has settled either way */
        if (marking && (link == SS_WAKE_LINK_UP || link == SS_WAKE_LINK_DOWN)) {
            wake_mark(0);
            marking = false;
        }
        if (todo == SS_WAKE_DO_CONNECT && !first_done) {
            first_done = true;
            if (mark != 1) wake_mark(1);
            marking = true;
        }
        if (todo == SS_WAKE_DO_CONNECT) {
            char line[SS_WAKE_HOST_MAX + SS_WAKE_USER_MAX + SS_WAKE_TOPIC_MAX + 48];
            ss_wake_describe(&g_try, line, sizeof(line));
            LOG_SVC_INFO("SiteSentry: instant wake connecting to %s", line);
            char why[SS_WAKE_REASON_LEN];
            if (!ss_wake_mqtt_start(&g_try, tls.ca_data, tls.is_verify_hostname ? true : false, heard, NULL, why, sizeof(why))) {
                LOG_SVC_WARN("SiteSentry: instant wake: %s", why);
            }
            ss_wake_wipe(&g_try, sizeof(g_try));
            if (g_wg.poke) osSemaphoreRelease(g_wg.poke);   /* look at the new client at once */
        } else if (todo == SS_WAKE_DO_DISCONNECT) {
            ss_wake_mqtt_stop();
        }

        if (st != shown || strcmp(reason, shown_reason) != 0) {
            if (st == SS_WAKE_CONNECTED) LOG_SVC_INFO("SiteSentry: instant wake connected");
            else if (st == SS_WAKE_FAILED) LOG_SVC_WARN("SiteSentry: instant wake not connected: %s", reason);
            else if (st == SS_WAKE_OFF) LOG_SVC_INFO("SiteSentry: instant wake off");
            shown = st;
            memcpy(shown_reason, reason, sizeof(shown_reason));
        }
        /* contract: a check-in straight away when the state the portal sees changes */
        if (notify) ss_service_checkin_soon();
    }
    ss_wake_mqtt_stop();
}

void ss_wake_glue_start(void)
{
    if (g_wg.running) return;
    if (!g_wg.mutex || !g_wg.poke) ss_wake_glue_init();
    if (!g_wg.mutex || !g_wg.poke) {
        LOG_SVC_ERROR("SiteSentry: instant wake not started (no mutex)");
        return;
    }
    g_wg.running = true;
    osThreadAttr_t attr = {
        .name = "ss_wake",
        .stack_size = WAKE_TASK_STACK,
        .stack_mem = wake_task_stack,
        .priority = osPriorityBelowNormal,
    };
    g_wg.task = osThreadNew(wake_task, NULL, &attr);
    if (!g_wg.task) {
        g_wg.running = false;
        LOG_SVC_ERROR("SiteSentry: instant wake task not started");
    }
}

void ss_wake_glue_stop(void)
{
    if (!g_wg.running) return;
    g_wg.running = false;
    if (g_wg.poke) osSemaphoreRelease(g_wg.poke);
    if (g_wg.task) {
        osThreadJoin(g_wg.task);
        osThreadTerminate(g_wg.task);
        g_wg.task = NULL;
    }
    ss_super_busy(SS_SUP_WAKE, false);
}

ss_wake_state_t ss_wake_glue_state(void)
{
    return g_wg.w.state;
}

void ss_wake_glue_status(cJSON *st)
{
    if (!st) return;
    ss_wake_state_t s = SS_WAKE_OFF;
    char reason[SS_WAKE_REASON_LEN] = "";
    if (lock()) {
        s = g_wg.w.state;
        memcpy(reason, g_wg.w.reason, sizeof(reason));
        unlock();
    }
    cJSON_AddStringToObject(st, "wake", ss_wake_state_name(s));
    if (s == SS_WAKE_FAILED) cJSON_AddStringToObject(st, "wake_reason", reason[0] ? reason : SS_WAKE_WHY_FAILED);
}

void ss_wake_glue_settings(cJSON *obj)
{
    if (!obj) return;
    ss_wake_glue_status(obj);
    char server[SS_WAKE_HOST_MAX + 8] = "";
    if (lock()) {
        if (g_wg.cfg.enabled) snprintf(server, sizeof(server), "%s:%u", g_wg.cfg.host, (unsigned)g_wg.cfg.port);
        unlock();
    }
    if (server[0]) cJSON_AddStringToObject(obj, "server", server);
}
