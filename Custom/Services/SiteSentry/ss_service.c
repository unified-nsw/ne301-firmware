/**
 * @file ss_service.c
 * @brief SiteSentry fork: reply commands (patch 2) and the camera's SiteSentry state.
 *
 * Threads:
 *  - the webhook push task calls ss_webhook_build_upload() and ss_webhook_upload_done() for
 *    every POST. Quick commands (settings) are carried out right there, so they are done
 *    before a battery camera goes back to sleep.
 *  - the SiteSentry task carries out the slow ones (taking photos, rebooting), because a
 *    capture uploads through the webhook task and would deadlock if run inside it.
 *
 * State that must survive a reboot or a sleep (the command ledger) is kept in one small JSON
 * file on the camera's internal flash (LittleFS), written only when it changes.
 */
#include "ss_service.h"
#include "ss_proto.h"
#include "ss_health.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "tx_api.h"
#include "buffer_mgr.h"
#include "common_utils.h"
#include "storage.h"
#include "system_service.h"
#include "ai_service.h"
#include "json_config_mgr.h"
#include "drtc.h"
#include "u0_module.h"
#include "stm32n6xx_hal.h"
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>

#define SS_STATE_PATH      "/sitesentry.json"
#define SS_STATE_TMP_PATH  "/sitesentry.tmp"
#define SS_STATE_MAX_BYTES (16 * 1024)

#define SS_TASK_STACK      (4096 * 4)
#define SS_QUEUE_COUNT     8

typedef struct {
    aicam_bool_t initialized;
    aicam_bool_t running;
    service_state_t state;
    osMutexId_t mutex;
    osMessageQueueId_t queue;
    osThreadId_t task;
    aicam_bool_t loaded;            /* state file read (or found missing) */
    ss_ledger_t ledger;
    char queued[SS_QUEUE_COUNT][SS_ID_LEN];  /* ids handed to the task and not yet done */
} ss_ctx_t;

static ss_ctx_t g_ss;

static uint8_t ss_task_stack[SS_TASK_STACK] __attribute__((aligned(32))) IN_PSRAM;
static TX_QUEUE ss_queue_cb __attribute__((aligned(8)));
static uint8_t ss_queue_mem[SS_QUEUE_COUNT * sizeof(ULONG)] __attribute__((aligned(8)));
static const osMessageQueueAttr_t ss_queue_attr = {
    .name = "ss_q",
    .cb_mem = &ss_queue_cb,
    .cb_size = sizeof(ss_queue_cb),
    .mq_mem = ss_queue_mem,
    .mq_size = sizeof(ss_queue_mem),
};

static void ss_task(void *arg);

/* ---------- state file (call with the mutex held) ---------- */

static void state_load_locked(void)
{
    if (g_ss.loaded) return;
    g_ss.loaded = AICAM_TRUE;
    ss_ledger_init(&g_ss.ledger);

    struct stat st = {0};
    if (flash_lfs_stat(SS_STATE_PATH, &st) != 0 || st.st_size <= 0 || st.st_size > SS_STATE_MAX_BYTES) {
        return;   /* never configured: stock behaviour */
    }
    char *buf = (char *)buffer_calloc(1, (size_t)st.st_size + 1);
    if (!buf) return;
    void *fd = flash_lfs_fopen(SS_STATE_PATH, "r");
    int n = fd ? flash_lfs_fread(fd, buf, (size_t)st.st_size) : -1;
    if (fd) flash_lfs_fclose(fd);
    cJSON *root = (n > 0) ? cJSON_ParseWithLength(buf, (size_t)n) : NULL;
    buffer_free(buf);
    if (!root) {
        LOG_SVC_WARN("SiteSentry: state file unreadable, starting clean");
        return;
    }
    ss_ledger_from_json(&g_ss.ledger, cJSON_GetObjectItemCaseSensitive(root, "ledger"));
    cJSON_Delete(root);
}

static aicam_result_t state_save_locked(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return AICAM_ERROR_NO_MEMORY;
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddItemToObject(root, "ledger", ss_ledger_to_json(&g_ss.ledger));
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) return AICAM_ERROR_NO_MEMORY;

    /* write a new file, then rename it over the old one: a power cut leaves one or the other */
    aicam_result_t r = AICAM_ERROR;
    size_t len = strlen(text);
    void *fd = flash_lfs_fopen(SS_STATE_TMP_PATH, "w");
    if (fd) {
        int w = flash_lfs_fwrite(fd, text, len);
        flash_lfs_fclose(fd);
        if (w == (int)len && flash_lfs_rename(SS_STATE_TMP_PATH, SS_STATE_PATH) == 0) r = AICAM_OK;
        else flash_lfs_remove(SS_STATE_TMP_PATH);
    }
    cJSON_free(text);
    if (r != AICAM_OK) LOG_SVC_WARN("SiteSentry: could not save state (kept in memory)");
    return r;
}

static aicam_bool_t lock(void)
{
    return g_ss.mutex && osMutexAcquire(g_ss.mutex, osWaitForever) == osOK;
}

static void unlock(void)
{
    osMutexRelease(g_ss.mutex);
}

/* record an outcome and save it (mutex held) */
static aicam_result_t record_locked(const char *id, aicam_bool_t ok, const char *reason)
{
    ss_ledger_record(&g_ss.ledger, id, ok, reason);
    for (int i = 0; i < SS_QUEUE_COUNT; i++) {
        if (strcmp(g_ss.queued[i], id) == 0) g_ss.queued[i][0] = '\0';
    }
    aicam_result_t r = state_save_locked();
    LOG_SVC_INFO("SiteSentry: command %s %s%s%s", id, ok ? "done" : "failed",
                 ok ? "" : ": ", ok ? "" : (reason ? reason : ""));
    return r;
}

static void record(const char *id, aicam_bool_t ok, const char *reason)
{
    if (!lock()) return;
    record_locked(id, ok, reason);
    unlock();
}

/* ---------- carrying out commands ---------- */

static void do_set_check_time(const ss_command_t *c)
{
    system_controller_t *ctl = system_service_get_controller();
    work_mode_config_t *cfg = (work_mode_config_t *)buffer_calloc(1, sizeof(*cfg));
    if (!ctl || !cfg || system_controller_get_work_config(ctl, cfg) != AICAM_OK) {
        if (cfg) buffer_free(cfg);
        record(c->id, AICAM_FALSE, "camera settings not available");
        return;
    }
    timer_trigger_config_t *t = &cfg->timer_trigger;
    /* DECISION: only change a timer that is off, or that already takes one daily photo at a
     * fixed time. A timer set up on the camera for anything else (an interval, several times
     * a day) is left alone and the command fails with a reason, rather than silently
     * replacing what an installer set. */
    aicam_bool_t single_daily = t->capture_mode == AICAM_TIMER_CAPTURE_MODE_ABSOLUTE &&
                                t->time_node_count <= 1 && t->weekdays[0] == 0;
    if (t->enable && !single_daily) {
        buffer_free(cfg);
        record(c->id, AICAM_FALSE, "camera timer is set up for other photos");
        return;
    }
    t->enable = AICAM_TRUE;
    t->capture_mode = AICAM_TIMER_CAPTURE_MODE_ABSOLUTE;
    t->time_node_count = 1;
    t->time_node[0] = (uint32_t)c->u.check_minute * 60u;   /* seconds after local midnight */
    t->weekdays[0] = 0;                                     /* every day */
    aicam_result_t r = system_controller_set_work_config(ctl, cfg);
    buffer_free(cfg);
    record(c->id, r == AICAM_OK, r == AICAM_OK ? NULL : "could not save the timer");
}

static void do_set_confidence(const ss_command_t *c)
{
    aicam_result_t r = ai_set_confidence_threshold(c->u.confidence_pct);
    if (r == AICAM_ERROR_NOT_INITIALIZED) {
        /* AI not running on this wake: save it, it applies when the AI next starts */
        r = json_config_set_confidence_threshold(c->u.confidence_pct);
    }
    record(c->id, r == AICAM_OK, r == AICAM_OK ? NULL : "could not save the confidence");
}

static void do_capture(const ss_command_t *c)
{
    int taken = 0;
    for (int i = 0; i < c->u.capture_count; i++) {
        if (i > 0) osDelay(1000);
        system_capture_request_t req = {
            .enable_ai = AICAM_TRUE,
            .chunk_size = 0,
            .store_to_sd = AICAM_TRUE,
            .fast_fail_mqtt = AICAM_TRUE,
            .trigger_type = AICAM_CAPTURE_TRIGGER_REMOTE,   /* the portal reads "remote" */
        };
        aicam_result_t r = AICAM_ERROR_BUSY;
        /* another capture may be running (the daily photo, a button press): wait for it */
        for (int tries = 0; tries < 30 && r == AICAM_ERROR_BUSY; tries++) {
            r = system_service_capture_request(&req, NULL);
            if (r == AICAM_ERROR_BUSY) osDelay(500);
        }
        if (r == AICAM_OK) taken++;
        else LOG_SVC_WARN("SiteSentry: capture %d of %d failed (%d)", i + 1, c->u.capture_count, r);
    }
    /* DECISION: done when at least one photo was taken and queued for upload. Each photo is kept
     * on the camera until the portal has it, so "done" never means "lost". */
    record(c->id, taken > 0, taken > 0 ? NULL : "the camera could not take a photo");
}

static void do_reboot(const ss_command_t *c)
{
    /* save "done" BEFORE restarting, so a resent reboot is never acted on twice */
    aicam_result_t saved = AICAM_ERROR;
    if (lock()) {
        saved = record_locked(c->id, AICAM_TRUE, NULL);
        if (saved != AICAM_OK) {
            /* cannot promise "at most once": do not restart */
            ss_ledger_record(&g_ss.ledger, c->id, AICAM_FALSE, "could not save state, not restarted");
        }
        unlock();
    }
    if (saved != AICAM_OK) return;

    /* let a running capture and its upload finish first (up to 30 seconds) */
    for (int i = 0; i < 60 && system_service_capture_in_progress(); i++) osDelay(500);
    LOG_SVC_WARN("SiteSentry: restarting on the portal's request");
    osDelay(2000);
#if ENABLE_U0_MODULE
    u0_module_clear_wakeup_flag();
    u0_module_reset_chip_n6();
#endif
    HAL_NVIC_SystemReset();
}

static void ss_task(void *arg)
{
    (void)arg;
    LOG_SVC_INFO("SiteSentry task started");
    while (g_ss.running) {
        ss_command_t *c = NULL;
        if (osMessageQueueGet(g_ss.queue, &c, NULL, osWaitForever) != osOK) continue;
        if (!c) break;   /* stop signal */
        switch (c->type) {
        case SS_CMD_CAPTURE: do_capture(c); break;
        case SS_CMD_REBOOT:  do_reboot(c); break;
        default:             record(c->id, AICAM_FALSE, "unknown command"); break;
        }
        buffer_free(c);
    }
    LOG_SVC_INFO("SiteSentry task exited");
}

/* ---------- webhook hooks ---------- */

void ss_webhook_build_upload(cJSON *root, ss_sent_t *sent)
{
    if (sent) sent->count = 0;
    if (!root || !lock()) return;
    state_load_locked();
    ss_ledger_add_to_upload(&g_ss.ledger, root, sent);
    unlock();
}

static aicam_bool_t is_queued_locked(const char *id)
{
    for (int i = 0; i < SS_QUEUE_COUNT; i++) if (strcmp(g_ss.queued[i], id) == 0) return AICAM_TRUE;
    return AICAM_FALSE;
}

/* hand a slow command to the task; returns false when it cannot be queued (it is then not
 * recorded, so the portal sends it again and it is tried again) */
static aicam_bool_t hand_to_task(const ss_command_t *c)
{
    if (!g_ss.running || !g_ss.queue) return AICAM_FALSE;
    ss_command_t *copy = (ss_command_t *)buffer_calloc(1, sizeof(*copy));
    if (!copy) return AICAM_FALSE;
    *copy = *c;
    if (!lock()) { buffer_free(copy); return AICAM_FALSE; }
    int slot = -1;
    for (int i = 0; i < SS_QUEUE_COUNT; i++) if (!g_ss.queued[i][0]) { slot = i; break; }
    aicam_bool_t ok = AICAM_FALSE;
    if (slot >= 0 && osMessageQueuePut(g_ss.queue, &copy, 0, 0) == osOK) {
        memcpy(g_ss.queued[slot], c->id, SS_ID_LEN);
        ok = AICAM_TRUE;
    }
    unlock();
    if (!ok) buffer_free(copy);
    return ok;
}

void ss_webhook_upload_done(aicam_bool_t ok, const char *body, size_t len, const ss_sent_t *sent)
{
    if (!ok) return;   /* nothing reached the portal: keep every ack for the next upload */

    if (sent && sent->count > 0 && lock()) {
        state_load_locked();
        ss_ledger_confirm(&g_ss.ledger, sent);
        state_save_locked();
        unlock();
    }
    if (!body || len == 0) return;

    ss_command_t *cmds = (ss_command_t *)buffer_calloc(SS_REPLY_MAX_COMMANDS, sizeof(ss_command_t));
    if (!cmds) return;
    int n = ss_parse_reply(body, len, cmds, SS_REPLY_MAX_COMMANDS);
    for (int i = 0; i < n; i++) {
        ss_command_t *c = &cmds[i];
        ss_outcome_t before;
        aicam_bool_t seen = AICAM_FALSE, queued = AICAM_FALSE;
        if (lock()) {
            seen = ss_ledger_done(&g_ss.ledger, c->id, &before);
            if (seen) {
                /* sent again: the portal missed our ack. Say it again, do not do it again. */
                ss_ledger_report_again(&g_ss.ledger, &before);
                state_save_locked();
            }
            queued = is_queued_locked(c->id);
            unlock();
        }
        if (seen || queued) continue;

        if (!c->valid) {
            record(c->id, AICAM_FALSE, c->reason);
            continue;
        }
        switch (c->type) {
        case SS_CMD_SET_CHECK_TIME: do_set_check_time(c); break;
        case SS_CMD_SET_CONFIDENCE: do_set_confidence(c); break;
        case SS_CMD_CAPTURE:
        case SS_CMD_REBOOT:
            if (!hand_to_task(c)) LOG_SVC_WARN("SiteSentry: command %s not queued, will be retried", c->id);
            break;
        default:
            record(c->id, AICAM_FALSE, "unknown command");
            break;
        }
    }
    buffer_free(cmds);
}

/* ---------- service lifecycle ---------- */

aicam_result_t ss_service_init(void *config)
{
    (void)config;
    memset(&g_ss, 0, sizeof(g_ss));
    g_ss.mutex = osMutexNew(NULL);
    g_ss.queue = osMessageQueueNew(SS_QUEUE_COUNT, sizeof(ss_command_t *), &ss_queue_attr);
    if (!g_ss.mutex || !g_ss.queue) {
        LOG_SVC_ERROR("SiteSentry: init failed");
        return AICAM_ERROR;
    }
    g_ss.initialized = AICAM_TRUE;
    g_ss.state = SERVICE_STATE_INITIALIZED;
    return AICAM_OK;
}

aicam_result_t ss_service_start(void)
{
    if (!g_ss.initialized) return AICAM_ERROR_NOT_INITIALIZED;
    if (g_ss.running) return AICAM_OK;
    g_ss.running = AICAM_TRUE;
    osThreadAttr_t attr = {
        .name = "sitesentry",
        .stack_size = SS_TASK_STACK,
        .stack_mem = ss_task_stack,
        .priority = osPriorityBelowNormal,
    };
    g_ss.task = osThreadNew(ss_task, NULL, &attr);
    if (!g_ss.task) {
        g_ss.running = AICAM_FALSE;
        LOG_SVC_ERROR("SiteSentry: task not started");
        return AICAM_ERROR;
    }
    g_ss.state = SERVICE_STATE_RUNNING;
    LOG_SVC_INFO("SiteSentry service started");
    return AICAM_OK;
}

aicam_result_t ss_service_stop(void)
{
    if (!g_ss.running) return AICAM_OK;
    g_ss.running = AICAM_FALSE;
    ss_command_t *stop = NULL;
    osMessageQueuePut(g_ss.queue, &stop, 0, 0);
    if (g_ss.task) {
        osThreadJoin(g_ss.task);
        osThreadTerminate(g_ss.task);
        g_ss.task = NULL;
    }
    g_ss.state = SERVICE_STATE_INITIALIZED;
    return AICAM_OK;
}

aicam_result_t ss_service_deinit(void)
{
    ss_service_stop();
    if (g_ss.queue) { osMessageQueueDelete(g_ss.queue); g_ss.queue = NULL; }
    if (g_ss.mutex) { osMutexDelete(g_ss.mutex); g_ss.mutex = NULL; }
    g_ss.initialized = AICAM_FALSE;
    g_ss.state = SERVICE_STATE_UNINITIALIZED;
    return AICAM_OK;
}

service_state_t ss_service_get_state(void)
{
    return g_ss.state;
}
