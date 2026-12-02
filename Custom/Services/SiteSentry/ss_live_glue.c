/**
 * @file ss_live_glue.c
 * @brief SiteSentry fork (us-v4.3.1-6): live video on demand on the camera. See ss_live_glue.h.
 *
 * Threads: the webhook task hands commands over (ss_live_glue_command); the worker task below
 * does everything that can block (connecting can take seconds: name lookup, TCP, TLS, RTMP), so
 * neither the uploads nor the detect loop ever wait for the video server. rtmp_service's own send
 * task sends the frames and reconnects after a drop, as for an installer's stream.
 */
#include "ss_live_glue.h"
#include "ss_live.h"
#include "ss_play_glue.h"   /* us-v4.3.1-18: playback shares the RTMP push */
#include "ss_rtmps.h"
#include "ss_service.h"
#include "rtmp_service.h"
#include "rtmp.h"                 /* librtmp: RTMP_SetTLSOps */
#include "ms_network.h"           /* network_tls_config_t */
#include "webhook_service.h"
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "common_utils.h"
#include "stm32n6xx_hal.h"
#include <string.h>

/* the connect runs here: the TLS handshake (mbedTLS, SHA-384 for Let's Encrypt's ECDSA chain)
 * and then librtmp's SendConnectPacket (4 KB of stack on its own), under about 2 KB of the
 * fork's and rtmp_service's frames: 16 KB, in PSRAM */
#define LIVE_TASK_STACK   (16 * 1024)
#define LIVE_POLL_MS      250

static struct {
    osMutexId_t mutex;
    osSemaphoreId_t wake;
    osThreadId_t task;
    volatile bool running;
    ss_live_t live;
} g_lv;

static uint8_t live_task_stack[LIVE_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static ss_live_job_t g_job IN_PSRAM;   /* the address being connected to; wiped after use */

static bool lock(void)
{
    return g_lv.mutex && osMutexAcquire(g_lv.mutex, osWaitForever) == osOK;
}

static void unlock(void)
{
    osMutexRelease(g_lv.mutex);
}

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

/* ---------- rtmps:// (ss_rtmps.c) ---------- */

static int live_rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    extern RNG_HandleTypeDef hrng;
    uint32_t r;
    for (size_t n = 0; n < len; n += sizeof(r)) {
        if (HAL_RNG_GenerateRandomNumber(&hrng, &r) != HAL_OK) return -1;
        memcpy(buf + n, &r, (n + sizeof(r) > len) ? len - n : sizeof(r));
    }
    return 0;
}

static const RTMP_TLSOps g_tls_ops = {
    .tls_connect = ss_rtmps_connect,
    .tls_read = ss_rtmps_read,
    .tls_write = ss_rtmps_write,
    .tls_close = ss_rtmps_close,
};

/* ---------- the worker ---------- */

/* the installer's own stream (stock RTMP setting) is running or connecting */
static bool installer_streaming(void)
{
    if (rtmp_service_is_portal_stream()) return false;
    rtmp_stream_state_t s = rtmp_service_get_stream_state();
    return s != RTMP_STREAM_STATE_IDLE && s != RTMP_STREAM_STATE_ERROR;
}

static ss_live_link_t link_now(void)
{
    /* us-v4.3.1-18: a playback stream is not live view's */
    if (!rtmp_service_is_portal_stream() || rtmp_service_is_playback_stream()) return SS_LIVE_LINK_NONE;
    switch (rtmp_service_get_stream_state()) {
    case RTMP_STREAM_STATE_STREAMING:    return SS_LIVE_LINK_UP;
    case RTMP_STREAM_STATE_ERROR:        return SS_LIVE_LINK_LOST;
    case RTMP_STREAM_STATE_IDLE:         return SS_LIVE_LINK_NONE;
    default:                             return SS_LIVE_LINK_CONNECTING;   /* connecting, reconnecting, stopping */
    }
}

const char *ss_live_glue_reason(rtmp_portal_result_t why, bool tls)
{
    switch (why) {
    case RTMP_PORTAL_BUSY:    return SS_LIVE_WHY_INSTALLER;
    case RTMP_PORTAL_MEMORY:  return SS_LIVE_WHY_MEMORY;
    case RTMP_PORTAL_PUBLISH: return SS_LIVE_WHY_REFUSED;
    case RTMP_PORTAL_VIDEO:   return SS_LIVE_WHY_VIDEO;
    case RTMP_PORTAL_CONNECT:
        if (tls && ss_rtmps_last_error() == SS_RTMPS_ERR_CERT) {
            /* us-v4.3.1-7: with a hint, "... refused (not from a trusted root)". Only the live
             * video worker task calls this, so one buffer is enough. */
            static char cert_reason[SS_LIVE_REASON_LEN];
            ss_live_cert_reason(ss_rtmps_last_verify_flags(), cert_reason, sizeof(cert_reason));
            return cert_reason;
        }
        return SS_LIVE_WHY_UNREACHED;
    default:                  return SS_LIVE_WHY_FAILED;
    }
}

static void connect_job(void)
{
    /* a replace: the old stream goes first (one RTMP push at a time) */
    (void)rtmp_service_stop_portal_stream();
    const char *reason = NULL;
    aicam_result_t r = AICAM_ERROR;
    char masked[SS_LIVE_FULL_MAX];
    ss_live_mask(g_job.url, g_job.key, masked, sizeof(masked));
    if (installer_streaming()) {
        reason = SS_LIVE_WHY_INSTALLER;
    } else {
        LOG_SVC_INFO("SiteSentry: live video connecting to %s", masked);
        ss_rtmps_clear_error();
        rtmp_portal_result_t why = RTMP_PORTAL_OTHER;
        uint32_t t0 = osKernelGetTickCount();
        r = rtmp_service_start_portal_stream(g_job.url, g_job.key, &why);
        if (r == AICAM_OK) {
            LOG_SVC_INFO("SiteSentry: live video on (connected in %lu ms)", (unsigned long)(osKernelGetTickCount() - t0));
        } else {
            reason = ss_live_glue_reason(why, g_job.tls);
        }
    }
    if (reason) LOG_SVC_WARN("SiteSentry: live video to %s failed: %s", masked, reason);
    uint32_t gen = g_job.gen;
    wipe(&g_job, sizeof(g_job));
    bool notify = false;
    if (lock()) {
        ss_live_result(&g_lv.live, gen, r == AICAM_OK, reason);
        notify = ss_live_take_notify(&g_lv.live);
        unlock();
    }
    /* the brief: a check-in straight away when the stream starts or fails */
    if (notify) ss_service_checkin_soon();
}

static void live_task(void *arg)
{
    (void)arg;
    while (g_lv.running) {
        (void)osSemaphoreAcquire(g_lv.wake, LIVE_POLL_MS);
        if (!g_lv.running) break;
        const char *gate = ss_service_live_gate();
        ss_live_link_t link = link_now();
        ss_live_do_t todo = SS_LIVE_DO_NOTHING;
        ss_live_state_t before = SS_LIVE_OFF, after = SS_LIVE_OFF;
        bool notify = false;
        char reason[SS_LIVE_REASON_LEN] = "";
        if (lock()) {
            before = g_lv.live.state;
            todo = ss_live_step(&g_lv.live, rtc_get_uptime_ms(), gate, link, &g_job);
            after = g_lv.live.state;
            memcpy(reason, g_lv.live.reason, sizeof(reason));
            notify = ss_live_take_notify(&g_lv.live);
            unlock();
        }
        if (notify) ss_service_checkin_soon();
        if (todo == SS_LIVE_DO_CONNECT) {
            connect_job();
        } else if (todo == SS_LIVE_DO_DISCONNECT) {
            /* us-v4.3.1-18: only live view's own stream (playback may have taken the push) */
            if (!rtmp_service_is_playback_stream()) (void)rtmp_service_stop_portal_stream();
            if (after == SS_LIVE_FAILED) LOG_SVC_WARN("SiteSentry: live video stopped: %s", reason);
            else LOG_SVC_INFO("SiteSentry: live video off");
        } else if (before != after && after == SS_LIVE_FAILED) {
            LOG_SVC_WARN("SiteSentry: live video stopped: %s", reason);
        }
        /* us-v4.3.1-18: playback's connects and stops run here too, so the one RTMP push is only
         * ever started or stopped by this task */
        ss_play_glue_worker_pass();
    }
    (void)rtmp_service_stop_portal_stream();
}

/* ---------- the API ---------- */

void ss_live_glue_start(void)
{
    if (g_lv.running) return;
    if (!g_lv.mutex) g_lv.mutex = osMutexNew(NULL);
    if (!g_lv.wake) g_lv.wake = osSemaphoreNew(1, 0, NULL);
    if (!g_lv.mutex || !g_lv.wake) {
        LOG_SVC_ERROR("SiteSentry: live video not started (no mutex)");
        return;
    }
    if (lock()) { ss_live_init(&g_lv.live); unlock(); }

    /* rtmps:// with the webhook's checks: the built-in roots, the chain and the host name.
     * DECISION: the built-in roots only (as the clip upload): a custom CA loaded for the
     * portal's own host would not cover the video server. Also lets the installer's own RTMP
     * setting use rtmps://, which stock firmware refused. */
    network_tls_config_t tls;
    webhook_service_clip_tls(&tls);
    ss_rtmps_setup(tls.ca_data, tls.ca_len, tls.is_verify_hostname, live_rng, NULL);
    RTMP_SetTLSOps(&g_tls_ops);

    g_lv.running = true;
    osThreadAttr_t attr = {
        .name = "ss_live",
        .stack_size = LIVE_TASK_STACK,
        .stack_mem = live_task_stack,
        .priority = osPriorityBelowNormal,
    };
    g_lv.task = osThreadNew(live_task, NULL, &attr);
    if (!g_lv.task) {
        g_lv.running = false;
        LOG_SVC_ERROR("SiteSentry: live video task not started");
    }
}

void ss_live_glue_stop(void)
{
    if (!g_lv.running) return;
    g_lv.running = false;
    if (g_lv.wake) osSemaphoreRelease(g_lv.wake);
    if (g_lv.task) {
        osThreadJoin(g_lv.task);
        osThreadTerminate(g_lv.task);
        g_lv.task = NULL;
    }
    if (lock()) { ss_live_init(&g_lv.live); unlock(); }
}

const char *ss_live_glue_command(ss_live_stream_cmd_t *c)
{
    if (!c) return SS_LIVE_WHY_FAILED;
    const char *refuse = NULL;
    if (!g_lv.running) {
        refuse = SS_LIVE_WHY_FAILED;
    } else if (!c->stop) {
        /* the same gate as detect mode, checked now so the portal hears at once */
        refuse = ss_service_live_gate();
        /* DECISION: the installer's own stream wins; its settings are never touched */
        if (!refuse && installer_streaming()) refuse = SS_LIVE_WHY_INSTALLER;
    }
    /* us-v4.3.1-18, DECISION: one RTMP push, the latest command wins: live view ends playback */
    if (!refuse && !c->stop) ss_play_glue_preempt(SS_PLAY_WHY_LIVE);
    if (!refuse) {
        char masked[SS_LIVE_FULL_MAX];
        if (!c->stop) ss_live_mask(c->url, c->key, masked, sizeof(masked));
        if (lock()) {
            ss_live_request(&g_lv.live, c, rtc_get_uptime_ms());
            unlock();
        }
        if (c->stop) LOG_SVC_INFO("SiteSentry: live video stop asked for");
        else LOG_SVC_INFO("SiteSentry: live video asked for, %s for %u s", masked, (unsigned)c->duration_s);
        osSemaphoreRelease(g_lv.wake);
    }
    wipe(c->url, sizeof(c->url));
    wipe(c->key, sizeof(c->key));
    return refuse;
}

/* us-v4.3.1-18 */
void ss_live_glue_kick(void)
{
    if (g_lv.running && g_lv.wake) osSemaphoreRelease(g_lv.wake);
}

bool ss_live_glue_installer_streaming(void)
{
    return installer_streaming();
}

void ss_live_glue_preempt(void)
{
    bool was = false;
    if (lock()) {
        was = g_lv.live.want;
        if (was) {
            ss_live_stream_cmd_t stop;
            memset(&stop, 0, sizeof(stop));
            stop.stop = true;
            ss_live_request(&g_lv.live, &stop, rtc_get_uptime_ms());   /* off; the worker stops its stream */
        }
        unlock();
    }
    if (was) LOG_SVC_INFO("SiteSentry: live video off (a recording is to play)");
}

ss_live_state_t ss_live_glue_state(void)
{
    return g_lv.live.state;
}

void ss_live_glue_status(cJSON *st)
{
    if (!st) return;
    ss_live_state_t s = SS_LIVE_OFF;
    char reason[SS_LIVE_REASON_LEN] = "";
    if (lock()) {
        s = g_lv.live.state;
        memcpy(reason, g_lv.live.reason, sizeof(reason));
        unlock();
    }
    cJSON_AddStringToObject(st, "live_stream", ss_live_state_name(s));
    if (s == SS_LIVE_FAILED) cJSON_AddStringToObject(st, "live_stream_reason", reason[0] ? reason : SS_LIVE_WHY_FAILED);
}
