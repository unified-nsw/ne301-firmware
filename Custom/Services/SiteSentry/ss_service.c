/**
 * @file ss_service.c
 * @brief SiteSentry fork: the camera side of the SiteSentry portal.
 *        Patch 2 (reply commands), patch 5 (the site's arming schedule on the camera) and
 *        patch 6 (detect mode and check-ins). See docs/SITESENTRY.md.
 *
 * Threads:
 *  - the webhook push task calls ss_webhook_build_upload() and ss_webhook_upload_done() for
 *    every POST. Quick commands (settings) are carried out right there, so they are done
 *    before a battery camera goes back to sleep.
 *  - the SiteSentry task carries out the slow ones (taking photos, rebooting), runs the detect
 *    loop and sends check-ins. A capture uploads through the webhook task, so it must never be
 *    started from inside the webhook task.
 *  - system_service calls ss_capture_gate() for every capture.
 *
 * Off by default: until the portal sends set_schedule, set_detect or set_checkin_interval, the
 * camera behaves as stock firmware (no detect loop, no check-ins, every capture uploaded).
 *
 * State that must survive a reboot or a sleep (the command ledger, the schedule, the detect
 * settings, the start-up guard) is kept in one small JSON file on the camera's internal flash
 * (LittleFS), written only when it changes.
 */
#include "ss_service.h"
#include "ss_proto.h"
#include "ss_arming.h"
#include "ss_health.h"
#include "ss_osd_glue.h"
#include "ss_checkin.h"
#include "ss_version.h"         /* us-v4.3.1-14: the state file says which firmware wrote it */
#include "ss_clip_glue.h"
#include "ss_recmode.h"
#include "ss_rec_glue.h"           /* us-v4.3.1-13: Recording mode */
#include "ss_sdfmt.h"              /* us-v4.3.1-16: format_sd */
#include "sd_file.h"
#include "sd_guard.h"
#include "ss_super_glue.h"          /* us-v4.3.1-13: hang recovery */
#include "ss_live_glue.h"
#include "ss_play_glue.h"           /* us-v4.3.1-18: play_recording */
#include "ss_wake.h"
#include "ss_wake_glue.h"
#include "ss_venc.h"
#include "enc.h"                  /* us-v4.3.1-10: enc_set_video_quality, enc_get_video_report */
#include "ss_image.h"
#include "ss_image_glue.h"        /* us-v4.3.1-11: set_image, sitesentry.image */
#include "ss_image_isp.h"
#include "camera.h"               /* us-v4.3.1-11: camera_fill_isp_iq_scene */
#include "device_service.h"       /* us-v4.3.1-11: isp_mode, the ISP tuning hot-swap */
#include "webhook_service.h"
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

#define SS_TASK_STACK      (4096 * 6)   /* 9019: was 16 KB, see test/stack_budget.py */
#define SS_QUEUE_COUNT     8

/* the camera's clock is trusted from 2024-01-01 on; before that it was never set */
#define SS_CLOCK_VALID_FROM 1704067200ULL

/* check-ins (patch 6; intervals in ss_proto.h) */
#define SS_CHECKIN_TIMEOUT_MS         30000

/* detect loop: after failures, look less often (up to once a minute) */
#define SS_PROBE_BACKOFF_MAX_MS       60000

/* start-up guard: SS_GUARD_LIMIT starts in a row that did not stay up SS_GUARD_STABLE_MS turn
 * detect, recording, clips and instant wake off (safe mode) until the start has stayed up
 * SS_GUARD_STABLE_MS, or the portal sends set_detect or set_schedule. us-v4.3.1-14: check-ins are
 * never turned off by it (9013 field finding: a camera in safe mode went silent to the portal) */
/* SS_GUARD_LIMIT, SS_GUARD_STABLE_MS and the rules: ss_checkin.h (host-tested) */

#define SS_POWER_REFRESH_MS           10000

/* PROBE_WATCH (us-v4.3.1-13): a look during the cooldown in Recording mode, only to say whether a
 * recording goes on; its photo is never kept or uploaded */
typedef enum { PROBE_NONE = 0, PROBE_LOOK, PROBE_BURST, PROBE_WATCH } probe_state_t;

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

    /* patch 5 */
    aicam_bool_t have_schedule;
    ss_schedule_cmd_t sched;
    cJSON *schedule_json;           /* the payload as received, saved and re-read at start-up */
    volatile int armed_cache;       /* -1 no schedule, 0 disarmed, 1 armed */
    volatile aicam_bool_t armed_dirty;
    const char *schedule_state;     /* "none", "ok", "expired", "clock_not_set" */

    /* patch 6 */
    ss_detect_cfg_t detect;
    cJSON *detect_json;
    volatile probe_state_t probe;
    volatile aicam_bool_t gate_hit;
    ss_guard_t guard;               /* start-up guard: starts in a row (saved), safe mode, cleared */
    char saved_fw[32];              /* us-v4.3.1-14: the firmware that wrote the state file ("" when not said) */
    ss_power_t power;
    uint64_t power_read_at;
    uint64_t last_contact_ms;       /* uptime of the last upload answered 2xx */
    volatile uint32_t contacts;     /* us-v4.3.1-13: uploads answered 2xx since the start (hang recovery) */
    volatile aicam_bool_t checkin_webhook;   /* us-v4.3.1-13: the webhook was set up at the last pass */

    /* check-ins and live snapshots (Lucas, 2026-11-30) */
    ss_checkin_cfg_t checkin;
    cJSON *checkin_json;
    volatile aicam_bool_t checkin_now;   /* report_health, Check in now, a web page change: send one now */
    volatile uint64_t checkin_last_ms;   /* uptime of the last check-in sent (0: none), for the web page */
    volatile aicam_bool_t checkin_last_ok;
    volatile uint32_t checkin_interval_s;   /* the interval in force, for the web page */
    volatile aicam_bool_t checkin_wanted;
    /* 9015: for the supervisor's rule (c) and the slot (no lock) */
    volatile bool att_expected;
    volatile uint32_t att_since_ms;
    volatile uint32_t att_last_try_ms;
    uint64_t live_until_ms;              /* uptime when the live view stops (0: off) */
    uint32_t live_interval_ms;

    /* the on-screen display and the power override (Lucas, 2026-11-30) */
    ss_osd_cfg_t osd;
    cJSON *osd_json;                     /* set_osd as received (or as the web page changed it) */
    ss_power_override_t power_override;
    cJSON *power_json;

    /* alarm clips (Lucas, 2026-11-30: "playback of events") */
    ss_clips_cfg_t clips;
    cJSON *clips_json;
    volatile aicam_bool_t burst_active;  /* a detect burst's photos are being taken and uploaded */
    /* solar (9005): clips pause while the battery is low (ss_power_clips_low_battery) */
    volatile aicam_bool_t clips_low_battery;
    volatile int battery_pct;            /* last solar reading, -1 when not read or unreadable */

    /* instant wake (us-v4.3.1-8) */
    cJSON *wake_json;                    /* set_wake without the key (the key is in NVS) */
    volatile uint32_t wake_seq;          /* wakes heard (written by the MQTT client's task only) */
    volatile uint32_t wake_heard_ms;     /* uptime (ms, low 32 bits) of the last one, for the log */

    /* live video quality (us-v4.3.1-10) */
    ss_video_quality_t video;
    cJSON *video_json;                   /* set_video as kept: {"quality": "..."} */

    /* Recording mode (us-v4.3.1-13): clips, recording or off; the clips switch follows it */
    ss_recmode_cfg_t rec;
    cJSON *rec_json;
} ss_ctx_t;

static ss_ctx_t g_ss;

/* a wake puts this address on the SiteSentry task's queue, so the task wakes at once. It is only
 * compared, never read as a command. */
static uint8_t g_wake_marker_byte;
#define SS_WAKE_MARKER ((ss_command_t *)(void *)&g_wake_marker_byte)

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
static aicam_bool_t stays_awake(void);

static aicam_bool_t lock(void)
{
    return g_ss.mutex && osMutexAcquire(g_ss.mutex, osWaitForever) == osOK;
}

static void unlock(void)
{
    osMutexRelease(g_ss.mutex);
}

/* 9015: a bounded wait, for callers that must not wait for ever: the web server task (one task,
 * Realtime, every page of the camera's web UI) and the webhook task. 9014 and before waited for
 * ever there: while anything held this lock, the whole web UI and every upload waited with it. */
#define SS_LOCK_WEB_MS      2000u
#define SS_LOCK_UPLOAD_MS   5000u
static aicam_bool_t lock_for(uint32_t ms)
{
    return g_ss.mutex && osMutexAcquire(g_ss.mutex, ms) == osOK;
}

void ss_service_lock_holder(char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = '\0';
    TX_MUTEX *m = (TX_MUTEX *)g_ss.mutex;
    TX_THREAD *owner = m ? m->tx_mutex_owner : NULL;
    if (owner && owner->tx_thread_name) {
        strncpy(out, owner->tx_thread_name, n - 1);
        out[n - 1] = '\0';
    }
}

/* 9015: what the web page shows when the lock was not free: who holds it and where the
 * SiteSentry task is, so the page (and the log) say where the camera waits */
static char g_busy_text[160];
static void note_busy(const char *what)
{
    char holder[16];
    ss_service_lock_holder(holder, sizeof(holder));
    uint32_t for_s = 0;
    const char *w = ss_super_where_now(SS_SUP_SITESENTRY, &for_s);
    snprintf(g_busy_text, sizeof(g_busy_text), "SiteSentry is busy (%s): its lock is held by %s; the SiteSentry task is at \"%s\" for %lu s",
             what, holder[0] ? holder : "no task", w ? w : "unknown", (unsigned long)for_s);
    LOG_SVC_WARN("%s", g_busy_text);
}

const char *ss_settings_busy_text(void)
{
    return g_busy_text[0] ? g_busy_text : "SiteSentry is busy";
}

/* ---------- state file (call with the mutex held) ---------- */

static void apply_schedule_json_locked(const cJSON *obj)
{
    char why[SS_REASON_LEN];
    ss_schedule_cmd_t parsed;
    if (obj && ss_parse_schedule(obj, &parsed, why, sizeof(why)) && !parsed.clear) {
        g_ss.sched = parsed;
        g_ss.have_schedule = AICAM_TRUE;
    } else {
        g_ss.have_schedule = AICAM_FALSE;
    }
    g_ss.armed_dirty = AICAM_TRUE;
}

static void state_read_locked(void);
static void osd_sync_locked(void);

static void state_load_locked(void)
{
    if (g_ss.loaded) return;
    g_ss.loaded = AICAM_TRUE;
    state_read_locked();
    /* instant wake not set up (or the state file was deleted): no wake key is kept either */
    if (!g_ss.wake_json) (void)storage_nvs_delete(NVS_USER, SS_WAKE_NVS_KEY);
    /* hand the loaded settings over: the power override to the health code, the OSD settings
     * and the site's offset rules to the capture paths */
    ss_health_set_power_override(g_ss.power_override);
    osd_sync_locked();
    ss_clip_set_config(&g_ss.clips);
    ss_rec_set_config(&g_ss.rec);
    enc_set_video_quality(g_ss.video);
}

static void state_read_locked(void)
{
    ss_ledger_init(&g_ss.ledger);
    ss_detect_defaults(&g_ss.detect);
    ss_checkin_defaults(&g_ss.checkin);
    ss_osd_defaults(&g_ss.osd);
    ss_clips_defaults(&g_ss.clips);
    ss_recmode_defaults(&g_ss.rec);
    g_ss.power_override = SS_POWER_OVERRIDE_AUTO;
    g_ss.video = SS_VIDEO_STANDARD;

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

    cJSON *sched = cJSON_DetachItemFromObjectCaseSensitive(root, "schedule");
    if (sched) {
        apply_schedule_json_locked(sched);
        if (g_ss.have_schedule) g_ss.schedule_json = sched;
        else cJSON_Delete(sched);
    }
    cJSON *det = cJSON_DetachItemFromObjectCaseSensitive(root, "detect");
    if (det) {
        char why[SS_REASON_LEN];
        if (ss_parse_detect(det, &g_ss.detect, why, sizeof(why))) g_ss.detect_json = det;
        else { ss_detect_defaults(&g_ss.detect); cJSON_Delete(det); }
    }
    cJSON *chk = cJSON_DetachItemFromObjectCaseSensitive(root, "checkin");
    if (chk) {
        char why[SS_REASON_LEN];
        if (ss_parse_checkin(chk, &g_ss.checkin, why, sizeof(why))) g_ss.checkin_json = chk;
        else { ss_checkin_defaults(&g_ss.checkin); cJSON_Delete(chk); }
    }
    cJSON *osd = cJSON_DetachItemFromObjectCaseSensitive(root, "osd");
    if (osd) {
        char why[SS_REASON_LEN];
        if (ss_parse_osd(osd, &g_ss.osd, why, sizeof(why))) g_ss.osd_json = osd;
        else { ss_osd_defaults(&g_ss.osd); cJSON_Delete(osd); }
    }
    cJSON *pw = cJSON_DetachItemFromObjectCaseSensitive(root, "power");
    if (pw) {
        char why[SS_REASON_LEN];
        if (ss_parse_power(pw, &g_ss.power_override, why, sizeof(why))) g_ss.power_json = pw;
        else { g_ss.power_override = SS_POWER_OVERRIDE_AUTO; cJSON_Delete(pw); }
    }
    cJSON *clips = cJSON_DetachItemFromObjectCaseSensitive(root, "clips");
    if (clips) {
        char why[SS_REASON_LEN];
        if (ss_parse_clips(clips, &g_ss.clips, why, sizeof(why))) g_ss.clips_json = clips;
        else { ss_clips_defaults(&g_ss.clips); cJSON_Delete(clips); }
    }
    /* us-v4.3.1-13: the record mode; a camera from before has none, and is in clips mode when
     * clips are on. The clips switch follows the mode. */
    cJSON *rm = cJSON_DetachItemFromObjectCaseSensitive(root, "record");
    bool have_rec = false;
    if (rm) {
        char why[SS_REASON_LEN];
        if (ss_parse_record_mode(rm, &g_ss.rec, why, sizeof(why))) { g_ss.rec_json = rm; have_rec = true; }
        else { ss_recmode_defaults(&g_ss.rec); cJSON_Delete(rm); }
    }
    g_ss.rec.mode = ss_recmode_initial(have_rec, g_ss.rec.mode, g_ss.clips.enabled);
    if (have_rec) g_ss.clips.enabled = g_ss.rec.mode == SS_RECMODE_CLIPS;
    cJSON *vid = cJSON_DetachItemFromObjectCaseSensitive(root, "video");
    if (vid) {
        char why[SS_REASON_LEN];
        if (ss_parse_video(vid, &g_ss.video, why, sizeof(why))) g_ss.video_json = vid;
        else { g_ss.video = SS_VIDEO_STANDARD; cJSON_Delete(vid); }
    }
    cJSON *wk = cJSON_DetachItemFromObjectCaseSensitive(root, "wake");
    if (wk) {
        char why[SS_REASON_LEN];
        ss_wake_cfg_t cfg;
        if (ss_parse_wake(wk, true, &cfg, why, sizeof(why)) && cfg.enabled) {
            /* the key is kept apart, in NVS, as the webhook secret */
            int n = storage_nvs_read(NVS_USER, SS_WAKE_NVS_KEY, cfg.password, sizeof(cfg.password));
            cfg.password[sizeof(cfg.password) - 1] = '\0';
            bool have_key = n > 0 && ss_wake_pass_ok(cfg.password);
            if (!have_key) LOG_SVC_WARN("SiteSentry: instant wake is set up but its key could not be read");
            ss_wake_glue_set(&cfg, have_key);
            g_ss.wake_json = wk;
        } else {
            cJSON_Delete(wk);
        }
        ss_wake_wipe(&cfg, sizeof(cfg));
    }
    const cJSON *fw = cJSON_GetObjectItemCaseSensitive(root, "fw");
    g_ss.saved_fw[0] = '\0';
    if (cJSON_IsString(fw) && fw->valuestring) {
        strncpy(g_ss.saved_fw, fw->valuestring, sizeof(g_ss.saved_fw) - 1);
        g_ss.saved_fw[sizeof(g_ss.saved_fw) - 1] = '\0';
    }
    /* 9015: this firmware's count is "guard_n". "guard_starts" is what 9012 to 9014 read, and is
     * always written 0: after FSBL rolls back to one of them, it must not find a count of 3 and
     * start in its old safe mode with check-ins off (bench, 2 Dec: 9014's count made the rolled
     * back 9012 silent for 12 minutes) */
    const cJSON *guard = cJSON_GetObjectItemCaseSensitive(root, "guard_n");
    if (cJSON_IsNumber(guard) && guard->valuedouble >= 0 && guard->valuedouble < 1000) {
        g_ss.guard.starts = (uint32_t)guard->valuedouble;
    }
    cJSON_Delete(root);
}

static aicam_result_t state_save_locked(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return AICAM_ERROR_NO_MEMORY;
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddItemToObject(root, "ledger", ss_ledger_to_json(&g_ss.ledger));
    if (g_ss.schedule_json) cJSON_AddItemToObject(root, "schedule", cJSON_Duplicate(g_ss.schedule_json, 1));
    if (g_ss.detect_json) cJSON_AddItemToObject(root, "detect", cJSON_Duplicate(g_ss.detect_json, 1));
    if (g_ss.checkin_json) cJSON_AddItemToObject(root, "checkin", cJSON_Duplicate(g_ss.checkin_json, 1));
    if (g_ss.osd_json) cJSON_AddItemToObject(root, "osd", cJSON_Duplicate(g_ss.osd_json, 1));
    if (g_ss.power_json) cJSON_AddItemToObject(root, "power", cJSON_Duplicate(g_ss.power_json, 1));
    if (g_ss.clips_json) cJSON_AddItemToObject(root, "clips", cJSON_Duplicate(g_ss.clips_json, 1));
    if (g_ss.wake_json) cJSON_AddItemToObject(root, "wake", cJSON_Duplicate(g_ss.wake_json, 1));
    if (g_ss.video_json) cJSON_AddItemToObject(root, "video", cJSON_Duplicate(g_ss.video_json, 1));
    if (g_ss.rec_json) cJSON_AddItemToObject(root, "record", cJSON_Duplicate(g_ss.rec_json, 1));
    cJSON_AddNumberToObject(root, "guard_starts", 0);              /* 9015: for an older build after a rollback */
    cJSON_AddNumberToObject(root, "guard_n", g_ss.guard.starts);   /* 9015 */
    cJSON_AddStringToObject(root, "fw", SITESENTRY_FW_VERSION);   /* us-v4.3.1-14 */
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

/* the OSD settings and the site's offset rules, to the capture paths (mutex held) */
static void osd_sync_locked(void)
{
    ss_osd_glue_set(&g_ss.osd, g_ss.have_schedule ? &g_ss.sched.schedule.tz : NULL);
}

/* ---------- patch 5: armed or disarmed now ---------- */

/* -1: no schedule (stock behaviour), 0: disarmed, 1: armed. Task context only (stack). */
static int compute_armed(void)
{
    if (!lock()) return -1;
    if (!g_ss.have_schedule) {
        g_ss.schedule_state = "none";
        unlock();
        return -1;
    }
    ss_schedule_cmd_t s = g_ss.sched;
    unlock();

    uint64_t ts = rtc_get_timeStamp();
    int armed;
    const char *state;
    if (ts < SS_CLOCK_VALID_FROM) {
        /* DECISION: the camera's clock was never set, so it cannot know the site's time: armed */
        armed = 1;
        state = "clock_not_set";
    } else if ((int64_t)ts * 1000 > s.valid_until_ms) {
        /* DECISION: the time zone rules have run out (no set_schedule for weeks): armed, so the
         * camera keeps uploading rather than trusting an offset that may be an hour wrong */
        armed = 1;
        state = "expired";
    } else {
        armed = ss_is_armed_at(&s.schedule, (int64_t)ts * 1000) ? 1 : 0;
        state = "ok";
    }
    if (lock()) { g_ss.schedule_state = state; unlock(); }
    return armed;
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

static cJSON *settings_copy(const cJSON *raw);

/* raw is the command object as received (owned by the caller; duplicated here) */
static void do_set_schedule(const ss_command_t *c, const cJSON *raw)
{
    if (!lock()) return;
    if (g_ss.schedule_json) { cJSON_Delete(g_ss.schedule_json); g_ss.schedule_json = NULL; }
    if (c->u.schedule.clear) {
        g_ss.have_schedule = AICAM_FALSE;
        LOG_SVC_INFO("SiteSentry: schedule cleared, uploading every capture again");
    } else {
        g_ss.sched = c->u.schedule;
        g_ss.have_schedule = AICAM_TRUE;
        g_ss.schedule_json = settings_copy(raw);
    }
    g_ss.armed_dirty = AICAM_TRUE;
    osd_sync_locked();   /* the photo's time follows the site's offset rules */
    /* the portal turned a feature on: give the start-up guard a clean slate */
    g_ss.guard.tripped = false;
    g_ss.guard.starts = 0;
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
}

static void do_set_detect(const ss_command_t *c, const cJSON *raw)
{
    if (!lock()) return;
    g_ss.detect = c->u.detect;
    if (g_ss.detect_json) cJSON_Delete(g_ss.detect_json);
    g_ss.detect_json = settings_copy(raw);
    g_ss.guard.tripped = false;
    g_ss.guard.starts = 0;
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
    LOG_SVC_INFO("SiteSentry: detect mode %s", c->u.detect.enabled ? "on" : "off");
}

/* keep a copy of a settings command for the state file, without its id and type */
static cJSON *settings_copy(const cJSON *raw)
{
    cJSON *copy = raw ? cJSON_Duplicate(raw, 1) : NULL;
    if (copy) {
        cJSON_DeleteItemFromObjectCaseSensitive(copy, "id");
        cJSON_DeleteItemFromObjectCaseSensitive(copy, "type");
    }
    return copy;
}

static void do_set_checkin(const ss_command_t *c, const cJSON *raw)
{
    if (!lock()) return;
    g_ss.checkin = c->u.checkin;
    if (g_ss.checkin_json) cJSON_Delete(g_ss.checkin_json);
    g_ss.checkin_json = settings_copy(raw);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
    LOG_SVC_INFO("SiteSentry: check-ins %s (mains %us, battery %lus)", c->u.checkin.enabled ? "on" : "off",
                 c->u.checkin.mains_s, (unsigned long)c->u.checkin.battery_s);
}

/* the saved copy of the label settings, with size and live_view always written out (mutex held) */
static void osd_json_set_locked(cJSON *base)
{
    if (g_ss.osd_json) cJSON_Delete(g_ss.osd_json);
    g_ss.osd_json = base ? base : cJSON_CreateObject();
    if (!g_ss.osd_json) return;
    cJSON_DeleteItemFromObjectCaseSensitive(g_ss.osd_json, "size");
    cJSON_DeleteItemFromObjectCaseSensitive(g_ss.osd_json, "live_view");
    cJSON_AddStringToObject(g_ss.osd_json, "size", ss_osd_size_name(g_ss.osd.size));
    cJSON_AddBoolToObject(g_ss.osd_json, "live_view", g_ss.osd.live_view);
}

static void do_set_osd(const ss_command_t *c, const cJSON *raw)
{
    if (!lock()) return;
    state_load_locked();
    ss_osd_cfg_t cfg = c->u.osd;
    /* 9003: size and live_view keep the camera's values when the portal leaves them out */
    ss_osd_keep_unsent(raw, &g_ss.osd, &cfg);
    g_ss.osd = cfg;
    osd_json_set_locked(settings_copy(raw));
    osd_sync_locked();
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
    LOG_SVC_INFO("SiteSentry: photo label %s, %s, live view %s (%s / %s)", cfg.enabled ? "on" : "off",
                 ss_osd_size_name(cfg.size), cfg.live_view ? "on" : "off", cfg.site_name, cfg.camera_name);
}

/* the power override, from set_power or the web page (mutex held) */
static void set_power_locked(ss_power_override_t o)
{
    g_ss.power_override = o;
    if (g_ss.power_json) cJSON_Delete(g_ss.power_json);
    g_ss.power_json = cJSON_CreateObject();
    if (g_ss.power_json) cJSON_AddStringToObject(g_ss.power_json, "power", ss_power_override_name(o));
    ss_health_set_power_override(o);
    g_ss.power_read_at = 0;   /* the detect loop and check-ins see it at once */
    LOG_SVC_INFO("SiteSentry: power source %s", ss_power_override_name(o));
}

static void do_set_power(const ss_command_t *c)
{
    if (!lock()) return;
    set_power_locked(c->u.power);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
}

/* the clip settings, from set_clips or the web page (mutex held) */
static void set_clips_locked(const ss_clips_cfg_t *cfg)
{
    g_ss.clips = *cfg;
    if (g_ss.clips_json) cJSON_Delete(g_ss.clips_json);
    g_ss.clips_json = cJSON_CreateObject();
    if (g_ss.clips_json) {
        cJSON_AddBoolToObject(g_ss.clips_json, "enabled", cfg->enabled);
        cJSON_AddNumberToObject(g_ss.clips_json, "duration_s", cfg->duration_s);
        cJSON_AddNumberToObject(g_ss.clips_json, "pre_s", cfg->pre_s);
        cJSON_AddNumberToObject(g_ss.clips_json, "max_mb", cfg->max_mb);
    }
    ss_clip_set_config(cfg);
    LOG_SVC_INFO("SiteSentry: alarm clips %s (%us, %us before, up to %u MB)", cfg->enabled ? "on" : "off",
                 cfg->duration_s, cfg->pre_s, cfg->max_mb);
}

/* us-v4.3.1-13: the record mode, from set_record_mode or set_clips (mutex held) */
static void set_rec_locked(const ss_recmode_cfg_t *cfg)
{
    g_ss.rec = *cfg;
    if (g_ss.rec_json) cJSON_Delete(g_ss.rec_json);
    g_ss.rec_json = cJSON_CreateObject();
    if (g_ss.rec_json) {
        cJSON_AddStringToObject(g_ss.rec_json, "mode", ss_recmode_name(cfg->mode));
        cJSON_AddNumberToObject(g_ss.rec_json, "pre_s", cfg->pre_s);
        cJSON_AddNumberToObject(g_ss.rec_json, "post_s", cfg->post_s);
        cJSON_AddNumberToObject(g_ss.rec_json, "max_s", cfg->max_s);
    }
    ss_rec_set_config(cfg);
}

static void do_set_clips(const ss_command_t *c)
{
    if (c->u.clips.enabled && !ss_power_allows_detect(ss_health_power_source())) {
        /* DECISION (Lucas, 2026-11-30): clips are for mains cameras for now. A clip keeps the
         * video stream running while the site is armed; on battery that would flatten it.
         * 9005: and for solar cameras (Lucas: the lead-in "is fine for solar / mains powered
         * devices"), with clips paused while the battery is low. */
        record(c->id, AICAM_FALSE, "the camera is on battery power, clips need mains power");
        return;
    }
    if (!lock()) return;
    state_load_locked();
    set_clips_locked(&c->u.clips);
    /* us-v4.3.1-13: clips on means clips mode (recording off); off leaves recording alone */
    ss_recmode_cfg_t rc = g_ss.rec;
    ss_recmode_on_set_clips(&rc.mode, c->u.clips.enabled);
    set_rec_locked(&rc);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
}

/* us-v4.3.1-13: Recording mode. Refused on battery, in Low power mode or without a writable card
 * (ss_recmode_refusal); switching to recording turns clips off and back (the clip settings are kept). */
static void do_set_record_mode(const ss_command_t *c)
{
    const ss_recmode_cfg_t *cfg = &c->u.record_mode;
    bool card_in = false;
    ss_sd_status_t sd = ss_rec_sd_status(&card_in);
    const char *why = ss_recmode_refusal(cfg->mode, ss_health_power_source(), stays_awake() ? true : false, sd, card_in);
    if (why) {
        record(c->id, AICAM_FALSE, why);
        return;
    }
    if (!lock()) return;
    state_load_locked();
    ss_clips_cfg_t clips = g_ss.clips;
    ss_recmode_t mode = g_ss.rec.mode;
    bool clips_on = clips.enabled;
    ss_recmode_switch(&mode, &clips_on, cfg->mode);
    if (clips_on != clips.enabled) {
        clips.enabled = clips_on;
        set_clips_locked(&clips);
    }
    set_rec_locked(cfg);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
}

/* us-v4.3.1-10: live video quality. Kept in the state file and handed to the encoder, which
 * restarts cleanly before its next frame if it is running (live video, a clip's lead-in, the web
 * page's live view). DECISION: accepted on any power source and any network. "hd" is the same
 * 1280x720 picture at twice the bit rate, so it needs no more memory or power than "standard";
 * whether a 4G camera should be given it is the portal's choice (docs/PORTAL-CHANGES.md 16). */
static void do_set_video(const ss_command_t *c)
{
    if (!lock()) return;
    state_load_locked();
    g_ss.video = c->u.video;
    if (g_ss.video_json) cJSON_Delete(g_ss.video_json);
    g_ss.video_json = cJSON_CreateObject();
    if (g_ss.video_json) cJSON_AddStringToObject(g_ss.video_json, "quality", ss_video_quality_name(c->u.video));
    enc_set_video_quality(c->u.video);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
    LOG_SVC_INFO("SiteSentry: video quality %s", ss_video_quality_name(c->u.video));
}

/* us-v4.3.1-11: image colour and exposure. scene is the stock isp_mode, set through the device
 * service exactly as the camera's own web page sets it (kept in the stock image configuration, so the
 * page shows it). wb and anti_flicker are kept in NVS (ss_image_glue.c; the stock firmware keeps
 * neither outside a custom tuning) and go into the indoor and outdoor tunings, live and at every
 * camera start. DECISION: while the installer's custom tuning is in use, wb and anti_flicker are
 * refused unless scene comes with them, so a custom tuning is only ever replaced on purpose. The
 * device service is called without the SiteSentry lock held (it takes the camera's). */
static void do_set_image(const ss_command_t *c)
{
    const ss_image_cmd_t *cmd = &c->u.image;
    image_config_t ic;
    if (device_service_image_get_config(&ic) != AICAM_OK) {
        record(c->id, AICAM_FALSE, SS_IMAGE_WHY_READ);
        return;
    }
    if ((cmd->has_wb || cmd->has_flicker) && !cmd->has_scene && ic.isp_mode == IMAGE_ISP_MODE_CUSTOM) {
        record(c->id, AICAM_FALSE, SS_IMAGE_WHY_CUSTOM);
        return;
    }

    ss_image_cfg_t old_cfg, cfg;
    ss_image_glue_get(&old_cfg);
    cfg = old_cfg;
    ss_image_merge(&cfg, cmd);

    /* the preset's profile, from the sensor's tuning (the same in both scenes). us-v4.3.1-12: the
     * built-in one as it is, as the preset will be applied to it: with wb auto kept,
     * camera_fill_isp_iq_scene changes the list. us-v4.3.1-13: a preset between two profiles
     * mixes them (ss_image_wb_preset), named for example "TL84+D65". */
    char label[32] = "";
    const char *prof = NULL;
    uint32_t prof_k = 0;
    if (cfg.wb != SS_WB_AUTO) {
        ISP_IQParamTypeDef *iq = (ISP_IQParamTypeDef *)buffer_calloc(1, sizeof(ISP_IQParamTypeDef));
        if (!iq) { record(c->id, AICAM_FALSE, SS_IMAGE_WHY_READ); return; }
        camera_fill_isp_iq_builtin(iq);
        ss_image_wb_fix_t fix;
        bool found = ss_image_wb_preset(&iq->AWBAlgo, cfg.wb, NULL, NULL, &fix);
        if (found) {
            ss_image_wb_fix_label(&iq->AWBAlgo, &fix, label, sizeof(label));
            prof = label;
            prof_k = fix.temp;
        }
        buffer_free(iq);
        if (!found && cmd->has_wb) {
            record(c->id, AICAM_FALSE, SS_IMAGE_WHY_NO_PROFILE);
            return;
        }
    }

    bool cfg_changed = cfg.wb != old_cfg.wb || cfg.flicker != old_cfg.flicker ||
                       cfg.wb_set != old_cfg.wb_set || cfg.flicker_set != old_cfg.flicker_set;
    if (cfg_changed && ss_image_glue_set(&cfg) != AICAM_OK) {
        record(c->id, AICAM_FALSE, SS_IMAGE_WHY_SAVE);
        return;
    }

    aicam_result_t r = AICAM_OK;
    bool scene_changed = cmd->has_scene && ic.isp_mode != (uint32_t)cmd->scene;
    if (scene_changed) {
        /* the stock path: kept in the image configuration, the tuning rebuilt (with the setting
         * above) and hot-swapped */
        ic.isp_mode = (uint32_t)cmd->scene;
        r = device_service_image_set_config(&ic);
        if (r != AICAM_OK) {
            record(c->id, AICAM_FALSE, SS_IMAGE_WHY_SCENE_FAILED);
            return;
        }
    } else if (cfg_changed) {
        (void)device_service_image_reapply_isp();   /* a failure is logged; the next start has it */
    }

    record(c->id, AICAM_TRUE, NULL);
    LOG_SVC_INFO("SiteSentry: image %s (set_image %s): wb %s%s%s%s, anti_flicker %s%s",
                 ss_isp_mode_name(ic.isp_mode), c->id, ss_wb_name(cfg.wb),
                 prof ? " (" : "", prof ? prof : "", prof ? ")" : "",
                 ss_flicker_name(cfg.flicker), cfg.flicker_set ? "" : " (default)");
    if (prof) LOG_SVC_INFO("SiteSentry: white balance fixed on profile %s, %u K", prof, (unsigned)prof_k);
}

static void do_report_health(const ss_command_t *c)
{
    /* the ack goes in the check-in this asks for, with the fresh health */
    record(c->id, AICAM_TRUE, NULL);
    g_ss.checkin_now = AICAM_TRUE;
}

static void do_live(const ss_command_t *c)
{
    if (c->u.live.duration_s == 0) {
        if (lock()) { g_ss.live_until_ms = 0; unlock(); }
        record(c->id, AICAM_TRUE, NULL);
        return;
    }
    if (!ss_power_allows_live(ss_health_power_source())) {
        /* DECISION: a frame every few seconds keeps the 4G modem busy; refused on battery
         * (the power source follows the override, set_power) */
        record(c->id, AICAM_FALSE, "the camera is on battery power, live view needs mains power");
        return;
    }
    if (!stays_awake()) {
        record(c->id, AICAM_FALSE, "the camera is in low power mode, set Power mode to Full speed");
        return;
    }
    if (lock()) {
        g_ss.live_interval_ms = (uint32_t)c->u.live.interval_s * 1000u;
        g_ss.live_until_ms = rtc_get_uptime_ms() + (uint64_t)c->u.live.duration_s * 1000u;
        unlock();
    }
    record(c->id, AICAM_TRUE, NULL);
    LOG_SVC_INFO("SiteSentry: live snapshots every %us for %us", c->u.live.interval_s, c->u.live.duration_s);
}

/* us-v4.3.1-6: live video on demand (ss_live_glue.c). Acked when accepted; whether the stream
 * connects is reported as sitesentry.live_stream, with a check-in at once. */
static void do_live_stream(ss_command_t *c)
{
    const char *refuse = ss_live_glue_command(&c->u.live_stream);   /* wipes the key */
    record(c->id, refuse == NULL, refuse);
}

/* us-v4.3.1-8: instant wake. Acked when the settings are kept; whether the connection comes up is
 * reported as sitesentry.wake, with a check-in at once. DECISION: accepted on any power source and
 * kept, but the camera connects only on mains or solar power in Full speed (ss_wake_gate), so a
 * camera whose power setting changes later needs no new set_wake. */
static void do_set_wake(ss_command_t *c)
{
    ss_wake_cfg_t *w = &c->u.wake;
    if (!lock()) { ss_wake_wipe(w, sizeof(*w)); return; }
    state_load_locked();
    if (w->enabled) {
        /* the key first: settings that point to a key that is not there would only fail */
        int r = storage_nvs_write(NVS_USER, SS_WAKE_NVS_KEY, w->password, strlen(w->password) + 1);
        if (r < 0) {
            record_locked(c->id, AICAM_FALSE, "could not save the wake key");
            unlock();
            ss_wake_wipe(w, sizeof(*w));
            return;
        }
    }
    if (g_ss.wake_json) { cJSON_Delete(g_ss.wake_json); g_ss.wake_json = NULL; }
    if (w->enabled) g_ss.wake_json = ss_wake_to_json(w);
    /* off: the settings go from the file first, then the key (enabled false forgets them) */
    if (!w->enabled) (void)state_save_locked();
    if (!w->enabled) (void)storage_nvs_delete(NVS_USER, SS_WAKE_NVS_KEY);
    ss_wake_glue_set(w, true);
    record_locked(c->id, AICAM_TRUE, NULL);
    unlock();
    ss_wake_wipe(w, sizeof(*w));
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

/* ---------- patch 6: the detect loop and check-ins (task context) ---------- */

typedef struct {
    uint64_t next_probe_ms;
    uint32_t probe_failures;
    uint64_t started_ms;
    ss_checkin_state_t checkin;
    uint64_t next_armed_ms;
    uint64_t next_live_ms;
    aicam_bool_t warned_power;
    ss_wake_coalesce_t wake;            /* instant wake: wakes coalesced into check-ins */
    uint64_t next_watch_ms;             /* us-v4.3.1-13: Recording mode's looks during the cooldown */
    ss_powerwatch_t power_watch;        /* us-v4.3.1-13, decision 229: mains cut or back */
    ss_soon_t power_soon;
    uint64_t next_power_watch_ms;
} loop_t;

/* solar (9005): the low battery pause of alarm clips, looked at with the power source */
static void clips_battery_step(void)
{
    ss_power_override_t o = ss_health_power_override();
    int pct = (o == SS_POWER_OVERRIDE_SOLAR) ? ss_health_battery_pct() : -1;
    aicam_bool_t was = g_ss.clips_low_battery;
    aicam_bool_t paused = ss_power_clips_low_battery(was ? true : false, o, pct) ? AICAM_TRUE : AICAM_FALSE;
    g_ss.battery_pct = pct;
    if (paused == was) return;
    g_ss.clips_low_battery = paused;
    if (paused) {
        LOG_SVC_WARN("SiteSentry: solar battery at %d%%, alarm clips paused until it is back to %d%% "
                     "(detect mode carries on)", pct, SS_SOLAR_CLIPS_RESUME_AT_PCT);
    } else if (pct >= 0) {
        LOG_SVC_INFO("SiteSentry: solar battery at %d%%, alarm clips running again", pct);
    } else {
        LOG_SVC_INFO("SiteSentry: alarm clips running again (%s)", o == SS_POWER_OVERRIDE_SOLAR ?
                     "the battery cannot be read" : "power source is not solar");
    }
    /* DECISION: tell the portal at once (solar checks in only every battery_s otherwise); the
     * 30 / 40 gap means this happens a few times a day at most */
    if (g_ss.clips.enabled) g_ss.checkin_now = AICAM_TRUE;
}

static ss_power_t power_now(uint64_t now)
{
    if (g_ss.power_read_at == 0 || now - g_ss.power_read_at >= SS_POWER_REFRESH_MS) {
        g_ss.power = ss_health_power_source();
        g_ss.power_read_at = now ? now : 1;
        clips_battery_step();
    }
    return g_ss.power;
}

/* DECISION: the detect loop, regular check-ins and live snapshots run only while the camera is
 * set to stay awake (Power mode "Full speed"). In "Low power" mode the camera sleeps as soon as
 * its wake-up task is done, and starting a capture as it goes to sleep is not something stock
 * firmware ever does, so the fork does not either. A mains camera is set to Full speed on site. */
static aicam_bool_t stays_awake(void)
{
    return system_service_get_current_power_mode() == POWER_MODE_FULL_SPEED;
}

static void detect_step(loop_t *L, uint64_t now, const ss_detect_cfg_t *d, int armed)
{
    if (!d->enabled || g_ss.guard.tripped || !stays_awake()) return;
    if (!ss_power_allows_detect(power_now(now))) {
        /* DECISION: detect mode runs the camera and its AI all the time, so only on mains power
         * (as the hardware reports it, or as set_power says), or solar (set_power, 9005).
         * On battery (or a power cut) the camera goes back to its normal triggers. */
        if (!L->warned_power) {
            LOG_SVC_INFO("SiteSentry: detect mode paused, camera is not on mains power");
            L->warned_power = AICAM_TRUE;
        }
        return;
    }
    L->warned_power = AICAM_FALSE;
    if (now < L->next_probe_ms) {
        /* us-v4.3.1-13: during the cooldown after an alarm, Recording mode keeps looking every
         * interval (photo and AI, never kept or uploaded) so a recording goes on while someone is
         * still in view; the alarm's own timing is unchanged */
        if (g_ss.rec.mode == SS_RECMODE_RECORDING && ss_rec_watching() && now >= L->next_watch_ms &&
            (armed != 0 || d->record_while_disarmed)) {
            L->next_watch_ms = now + d->interval_ms;
            system_capture_request_t wr = {
                .enable_ai = AICAM_TRUE,
                .chunk_size = 0,
                .store_to_sd = AICAM_FALSE,
                .fast_fail_mqtt = AICAM_TRUE,
                .trigger_type = AICAM_CAPTURE_TRIGGER_DETECT,
            };
            g_ss.probe = PROBE_WATCH;
            (void)system_service_capture_request(&wr, NULL);
            g_ss.probe = PROBE_NONE;
        }
        return;
    }
    if (armed == 0 && !d->record_while_disarmed) {
        /* disarmed: no photo, no AI, no upload. Looked at again every interval, so arming is
         * picked up within a second or so. */
        L->next_probe_ms = now + d->interval_ms;
        return;
    }

    /* one look: a photo plus an AI run; the gate drops it unless a person or vehicle is seen */
    g_ss.gate_hit = AICAM_FALSE;
    g_ss.probe = PROBE_LOOK;
    system_capture_request_t req = {
        .enable_ai = AICAM_TRUE,
        .chunk_size = 0,
        .store_to_sd = AICAM_TRUE,
        .fast_fail_mqtt = AICAM_TRUE,
        .trigger_type = AICAM_CAPTURE_TRIGGER_DETECT,
    };
    aicam_result_t r = system_service_capture_request(&req, NULL);
    g_ss.probe = PROBE_NONE;

    if (r == AICAM_OK && g_ss.gate_hit) {
        LOG_SVC_INFO("SiteSentry: detection (site %s), burst of %u", armed == 0 ? "disarmed" : "armed", d->burst);
        g_ss.burst_active = AICAM_TRUE;   /* set by the gate already; a clip upload waits for it */
        for (int i = 1; i < d->burst; i++) {
            osDelay(d->burst_gap_ms);
            g_ss.probe = PROBE_BURST;
            aicam_result_t br = system_service_capture_request(&req, NULL);
            g_ss.probe = PROBE_NONE;
            if (br != AICAM_OK) LOG_SVC_WARN("SiteSentry: burst photo %d failed (%d)", i + 1, br);
        }
        g_ss.burst_active = AICAM_FALSE;
        L->probe_failures = 0;
        L->next_probe_ms = rtc_get_uptime_ms() + (uint64_t)d->cooldown_s * 1000u;
    } else if (r == AICAM_OK || r == AICAM_ERROR_BUSY) {
        g_ss.burst_active = AICAM_FALSE;
        L->probe_failures = 0;
        L->next_probe_ms = now + d->interval_ms;
    } else {
        g_ss.burst_active = AICAM_FALSE;
        /* the camera or the AI failed: look less often, so a fault cannot spin */
        if (L->probe_failures < 16) L->probe_failures++;
        uint64_t wait = (uint64_t)d->interval_ms << (L->probe_failures < 7 ? L->probe_failures : 7);
        if (wait > SS_PROBE_BACKOFF_MAX_MS) wait = SS_PROBE_BACKOFF_MAX_MS;
        L->next_probe_ms = now + wait;
        if (L->probe_failures == 1 || L->probe_failures == 16) {
            LOG_SVC_WARN("SiteSentry: detect look failed (%d), backing off", r);
        }
    }
}

/* Bench fix (9003): the due time is worked out on every pass from the interval in force now
 * (ss_checkin.c), so a change of power source, override or set_checkin_interval applies at
 * once. 9002 stored an absolute time computed with the interval of the moment: a camera that
 * started on battery (1800 s) and was then set to Mains did not check in again for 30 minutes
 * or, with battery_s 86400, for a day. */
static void checkin_step(loop_t *L, uint64_t now, aicam_bool_t wanted, const ss_checkin_cfg_t *cfg)
{
    /* instant wake (us-v4.3.1-8): a wake asks for a check-in, at most one every 2 seconds, and one
     * more after a check-in during which a wake arrived (ss_wake_coalesce) */
    uint32_t wake_seq = g_ss.wake_seq;
    bool wake_due = ss_wake_coalesce_due(&L->wake, now, wake_seq);
    ss_checkin_in_t in = {
        .wanted = wanted ? true : false,
        /* report_health, Check in now, a web page change, a wake */
        .asked = (g_ss.checkin_now || wake_due) ? true : false,
        .webhook_enabled = webhook_service_is_enabled() ? true : false,
        /* us-v4.3.1-14: safe mode and the recovery state never stop check-ins (no input for them) */
        .stays_awake = stays_awake() ? true : false,
        .power = power_now(now),
        .mains_s = cfg->mains_s,
        .battery_s = cfg->battery_s,
        .last_contact_ms = g_ss.last_contact_ms,
        .started_ms = L->started_ms,
    };
    uint32_t interval_s = 0;
    bool due = ss_checkin_due(&L->checkin, &in, now, &interval_s);
    g_ss.checkin_interval_s = interval_s;
    g_ss.checkin_wanted = (in.wanted && in.stays_awake) ? AICAM_TRUE : AICAM_FALSE;
    g_ss.checkin_webhook = in.webhook_enabled ? AICAM_TRUE : AICAM_FALSE;
    /* 9015: what the supervisor's rule (c) and the slot check read */
    bool expected = in.wanted && in.stays_awake && in.webhook_enabled;
    if (expected && !g_ss.att_expected) g_ss.att_since_ms = (uint32_t)now;
    g_ss.att_expected = expected;
    if (!due) return;
    g_ss.att_last_try_ms = (uint32_t)rtc_get_uptime_ms() ? (uint32_t)rtc_get_uptime_ms() : 1u;
    ss_super_where(SS_SUP_SITESENTRY, "check-in: waiting for the webhook");
    g_ss.checkin_now = AICAM_FALSE;
    /* any check-in fetches what the portal had queued: it answers every wake heard up to now */
    uint32_t heard_ms = g_ss.wake_heard_ms;
    uint64_t start = rtc_get_uptime_ms();
    ss_wake_coalesce_started(&L->wake, start, wake_seq);
    aicam_result_t r = webhook_service_push_checkin_wait(SS_CHECKIN_TIMEOUT_MS);
    uint64_t after = rtc_get_uptime_ms();
    if (wake_due) {
        /* the camera's side of the bench timing (docs/SITESENTRY.md "Instant wake", bench T) */
        LOG_SVC_INFO("SiteSentry: wake check-in started %lu ms after the wake was heard, %s in %lu ms",
                     (unsigned long)((uint32_t)start - heard_ms),
                     r == AICAM_OK ? "answered" : "not answered", (unsigned long)(after - start));
    }
    ss_checkin_sent(&L->checkin, r == AICAM_OK, after);
    g_ss.checkin_last_ok = (r == AICAM_OK) ? AICAM_TRUE : AICAM_FALSE;
    g_ss.checkin_last_ms = after ? after : 1;
    if (r != AICAM_OK && (L->checkin.failures == 1 || L->checkin.failures == 6)) {
        LOG_SVC_WARN("SiteSentry: check-in not answered (%d), trying again in %lu s", r,
                     (unsigned long)ss_checkin_wait_s(interval_s, L->checkin.failures));
    }
}

/* one live frame when one is due; returns true while a live view is running */
static aicam_bool_t live_step(loop_t *L, uint64_t now)
{
    uint64_t until = 0;
    uint32_t interval = 0;
    if (lock()) { until = g_ss.live_until_ms; interval = g_ss.live_interval_ms; unlock(); }
    if (until == 0 || now >= until) {
        if (until && lock()) { g_ss.live_until_ms = 0; unlock(); }
        L->next_live_ms = 0;
        return AICAM_FALSE;
    }
    if (!ss_power_allows_live(power_now(now)) || !stays_awake()) {
        LOG_SVC_INFO("SiteSentry: live snapshots stopped, camera is not on mains power or not set to stay awake");
        if (lock()) { g_ss.live_until_ms = 0; unlock(); }
        return AICAM_FALSE;
    }
    if (now < L->next_live_ms) return AICAM_TRUE;
    L->next_live_ms = now + interval;
    system_capture_request_t req = {
        .enable_ai = AICAM_FALSE,      /* speed: the portal does not alert on live frames */
        .chunk_size = 0,
        .store_to_sd = AICAM_FALSE,
        .fast_fail_mqtt = AICAM_TRUE,
        .trigger_type = AICAM_CAPTURE_TRIGGER_LIVE,
    };
    aicam_result_t r = system_service_capture_request(&req, NULL);
    if (r != AICAM_OK && r != AICAM_ERROR_BUSY) LOG_SVC_INFO("SiteSentry: live frame not sent (%d)", r);
    return AICAM_TRUE;
}

static void guard_step(uint64_t now)
{
    if (g_ss.guard.cleared || now < SS_GUARD_STABLE_MS) return;
    if (lock()) {
        /* us-v4.3.1-14: 10 clean minutes end safe mode for this start too, without a restart or
         * a portal command (9013 kept it until set_detect or set_schedule) */
        bool was_tripped = g_ss.guard.tripped;
        if (ss_guard_step(&g_ss.guard, now)) state_save_locked();
        unlock();
        if (was_tripped) {
            LOG_SVC_INFO("SiteSentry: up %lu minutes without a restart, safe mode is over; detect, recording and "
                         "clips are back", (unsigned long)(SS_GUARD_STABLE_MS / 60000u));
        }
    }
}

static void guard_at_start(void)
{
    if (!lock()) return;
    state_load_locked();
    aicam_bool_t features = g_ss.have_schedule || g_ss.detect.enabled;
    /* us-v4.3.1-14: the first start of a new firmware version begins with a clean count, so a
     * count left by an earlier build (9013's restart loop) cannot trap the camera in safe mode */
    if (strcmp(g_ss.saved_fw, SITESENTRY_FW_VERSION) != 0) {
        uint32_t was = g_ss.guard.starts;
        g_ss.guard.starts = ss_guard_starts_on_load(was, g_ss.saved_fw, SITESENTRY_FW_VERSION);
        if (was != 0) {
            LOG_SVC_INFO("SiteSentry: first start of %s (state written by %s), start-up guard count %lu cleared",
                         SITESENTRY_FW_VERSION, g_ss.saved_fw[0] ? g_ss.saved_fw : "an older build", (unsigned long)was);
        }
        if (state_save_locked() == AICAM_OK) {
            strncpy(g_ss.saved_fw, SITESENTRY_FW_VERSION, sizeof(g_ss.saved_fw) - 1);
            g_ss.saved_fw[sizeof(g_ss.saved_fw) - 1] = '\0';
        }
    }
    unlock();
    /* counted only for a mains camera with a feature on: a battery camera starts at every wake.
     * us-v4.3.1-14: a start after a watchdog, lock-up or supervisor restart always counts (no
     * battery wake looks like that), whatever the power source reads this early */
    if (!features || !(ss_power_counts_starts(ss_health_power_source()) || ss_super_start_was_fault())) return;
    if (!lock()) return;
    if (ss_guard_start(&g_ss.guard, true)) {
        state_save_locked();
    } else if (g_ss.guard.tripped) {
        LOG_SVC_ERROR("SiteSentry: restarted %lu times in a row soon after starting; safe mode: detect, recording "
                      "and clips are off until 10 minutes up or the portal's next set_detect or set_schedule "
                      "(check-ins carry on)",
                      (unsigned long)g_ss.guard.starts);
    }
    unlock();
}

/* us-v4.3.1-16: format_sd. The command id is kept in NVS while the format runs, so a restart
 * during it still ends the command (failed, with why) instead of formatting again on the resend */
#define SS_NVS_FMT_ID "ss_fmtid"

/* once per start: a format command id kept from before the restart ends that command (failed) */
static bool fmt_restart_check(const char *this_id)
{
    static volatile bool done;
    if (__atomic_exchange_n(&done, true, __ATOMIC_ACQ_REL)) return false;
    char id[SS_ID_LEN];
    memset(id, 0, sizeof(id));
    if (storage_nvs_read(NVS_USER, SS_NVS_FMT_ID, id, sizeof(id)) != (int)sizeof(id) || !id[0]) return false;
    id[sizeof(id) - 1] = '\0';
    bool same = this_id && strcmp(this_id, id) == 0;
    if (lock()) {
        state_load_locked();
        record_locked(id, AICAM_FALSE, ss_fmt_restart_reason(sd_problem_code() == SD_PROBLEM_FORMAT_CUT));
        unlock();
    }
    memset(id, 0, sizeof(id));
    (void)storage_nvs_write(NVS_USER, SS_NVS_FMT_ID, id, sizeof(id));
    return same;
}

static void format_step(void)
{
    char id[SS_ID_LEN];
    char why[SS_REASON_LEN];
    bool ok = false;
    (void)fmt_restart_check(NULL);
    if (!ss_rec_format_collect(id, sizeof(id), &ok, why, sizeof(why))) return;
    if (id[0]) {
        record(id, ok ? AICAM_TRUE : AICAM_FALSE, ok ? NULL : why);
        memset(id, 0, sizeof(id));
        (void)storage_nvs_write(NVS_USER, SS_NVS_FMT_ID, id, sizeof(id));
    }
}

static void do_format_sd(const ss_command_t *c)
{
    if (fmt_restart_check(c->id)) return;   /* the command cut by a restart, sent again: ended above */
    bool dup = false;
    const char *why = ss_rec_format_request(c->id, &dup);
    if (dup) return;   /* this command is already queued or running: its result follows */
    if (why) { record(c->id, AICAM_FALSE, why); return; }
    /* taken: recorded by format_step when it ends; the id is kept until then */
    char id[SS_ID_LEN];
    memset(id, 0, sizeof(id));
    snprintf(id, sizeof(id), "%s", c->id);
    (void)storage_nvs_write(NVS_USER, SS_NVS_FMT_ID, id, sizeof(id));
}

const char *ss_sd_format_from_web(void)
{
    bool dup = false;
    return ss_rec_format_request("", &dup);
}

static void execute_queued(ss_command_t *c)
{
    switch (c->type) {
    case SS_CMD_CAPTURE: do_capture(c); break;
    case SS_CMD_REBOOT:  do_reboot(c); break;
    default:             record(c->id, AICAM_FALSE, "unknown command"); break;
    }
}

static void ss_task(void *arg)
{
    (void)arg;
    LOG_SVC_INFO("SiteSentry task started");
    ss_super_where(SS_SUP_SITESENTRY, "start: reading the state file");
    guard_at_start();
    loop_t L;
    memset(&L, 0, sizeof(L));
    ss_wake_coalesce_init(&L.wake, g_ss.wake_seq);
    /* first check-in shortly after start, once the network has had time to come up */
    L.started_ms = rtc_get_uptime_ms();

    while (g_ss.running) {
        /* us-v4.3.1-13: hang recovery watches this loop (each pass is progress); the console's
         * "sitesentry_stall sitesentry" bench test holds it here */
        ss_super_beat(SS_SUP_SITESENTRY);
        ss_super_where(SS_SUP_SITESENTRY, "loop: waiting for a command");
        while (ss_super_test_hold()) osDelay(1000);
        ss_command_t *c = NULL;
        if (osMessageQueueGet(g_ss.queue, &c, NULL, 200) == osOK) {
            if (!c) break;   /* stop signal */
            if (c != SS_WAKE_MARKER) {   /* a wake only wakes the task; the check-in follows below */
                ss_super_where(SS_SUP_SITESENTRY, "loop: running a command");
                execute_queued(c);
                buffer_free(c);
            }
        }

        uint64_t now = rtc_get_uptime_ms();
        ss_super_where(SS_SUP_SITESENTRY, "loop: format result");
        format_step();   /* us-v4.3.1-16 */
        ss_super_where(SS_SUP_SITESENTRY, "loop: start-up guard");
        guard_step(now);
        ss_super_where(SS_SUP_SITESENTRY, "loop: reading the settings");

        ss_detect_cfg_t d;
        ss_checkin_cfg_t ck;
        aicam_bool_t checkins = AICAM_FALSE;
        aicam_bool_t clips = AICAM_FALSE;
        ss_recmode_t rec_mode = SS_RECMODE_OFF;
        if (lock()) {
            d = g_ss.detect;
            ck = g_ss.checkin;
            clips = g_ss.clips.enabled;
            rec_mode = g_ss.rec.mode;
            /* DECISION: check-ins start only when the portal has turned something on, so a camera
             * that is not yet set up in the portal is not sending a request every 10 seconds.
             * Not tied to arming: an Arm press reaches a disarmed camera by a check-in. */
            checkins = ss_checkins_wanted(g_ss.checkin.enabled, g_ss.checkin_json != NULL,
                                          g_ss.have_schedule, g_ss.detect.enabled);
            unlock();
        } else {
            continue;
        }

        if (g_ss.armed_dirty || now >= L.next_armed_ms) {
            g_ss.armed_dirty = AICAM_FALSE;
            g_ss.armed_cache = compute_armed();
            L.next_armed_ms = now + 1000u;
        }
        /* DECISION: while someone watches live snapshots, the detect loop waits */
        ss_super_where(SS_SUP_SITESENTRY, "loop: live snapshots");
        aicam_bool_t live = live_step(&L, now);
        ss_super_where(SS_SUP_SITESENTRY, "loop: clips and recording");
        /* alarm clips: the rolling buffer is kept exactly while detect mode is looking, and not
         * while a solar camera's battery is low (9005; detect mode itself carries on) */
        ss_clip_set_standby(clips && !live && d.enabled && !g_ss.guard.tripped && !ss_super_recovery() && stays_awake() &&
                            ss_power_allows_detect(power_now(now)) && !g_ss.clips_low_battery &&
                            (g_ss.armed_cache != 0 || d.record_while_disarmed));
        /* us-v4.3.1-13: Recording mode, the same rule as the clips' rolling buffer, plus the card
         * (the recorder adds the card's state itself) */
        ss_rec_inputs_t ri;
        memset(&ri, 0, sizeof(ri));
        ri.mode = rec_mode;
        ri.detect_on = d.enabled;
        ri.safe_mode = (g_ss.guard.tripped || ss_super_recovery()) ? true : false;   /* 9014: no recording in recovery */
        ri.stays_awake = stays_awake() ? true : false;
        ri.power = power_now(now);
        ri.low_battery = g_ss.clips_low_battery ? true : false;
        ri.live = live ? true : false;
        ri.armed = g_ss.armed_cache;
        ri.record_while_disarmed = d.record_while_disarmed;
        ss_rec_set_inputs(&ri);
        /* us-v4.3.1-13, decision 229: a check-in at once when mains power goes or comes back (the
         * hardware's reading, every 2 s, two readings in a row; at most one every 30 s) */
        if (now >= L.next_power_watch_ms) {
            L.next_power_watch_ms = now + 2000u;
            ss_super_where(SS_SUP_SITESENTRY, "loop: reading the power");
            ss_health_supply_sample();   /* us-v4.3.1-14: the lowest supply voltage since the start */
            ss_power_t det = ss_health_power_detected();
            if (ss_powerwatch_step(&L.power_watch, det)) {
                LOG_SVC_WARN("SiteSentry: power now %s, checking in at once", ss_power_name(det) ? ss_power_name(det) : "unknown");
                g_ss.power_read_at = 0;   /* detect mode, clips and recording follow at once */
                ss_soon_request(&L.power_soon);
            }
        }
        if (ss_soon_due(&L.power_soon, now, SS_POWER_CHECKIN_GAP_MS)) g_ss.checkin_now = AICAM_TRUE;
        /* instant wake: a wake waiting for its check-in goes before the detect loop's next look,
         * so the check-in starts within a second */
        aicam_bool_t wake_waiting = (g_ss.wake_seq != L.wake.seen_seq || L.wake.pending) ? AICAM_TRUE : AICAM_FALSE;
        if (wake_waiting) checkin_step(&L, rtc_get_uptime_ms(), checkins, &ck);
        ss_super_where(SS_SUP_SITESENTRY, "loop: detect");
        if (!live) detect_step(&L, now, &d, g_ss.armed_cache);
        ss_super_where(SS_SUP_SITESENTRY, "loop: check-in");
        if (!wake_waiting) checkin_step(&L, rtc_get_uptime_ms(), checkins, &ck);
    }
    LOG_SVC_INFO("SiteSentry task exited");
}

/* ---------- the capture gate (system_service, capture context) ---------- */

ss_capture_action_t ss_capture_gate(aicam_capture_trigger_t trigger, const nn_result_t *nn)
{
    if (trigger == AICAM_CAPTURE_TRIGGER_LIVE) return SS_CAPTURE_DIRECT;
    if (trigger != AICAM_CAPTURE_TRIGGER_DETECT) return SS_CAPTURE_UPLOAD;
    probe_state_t p = g_ss.probe;
    bool nn_ok = nn && nn->is_valid && nn->type == PP_TYPE_OD && nn->od.detects;
    float threshold = (float)ai_get_confidence_threshold() / 100.0f;
    /* us-v4.3.1-13: Recording mode hears every look (the alarm's, the burst's, the watch looks) */
    if (nn_ok && g_ss.rec.mode == SS_RECMODE_RECORDING) {
        uint8_t classes = 0;
        float peak = 0.0f;
        for (int i = 0; i < nn->od.nb_detect; i++) {
            const od_detect_t *det = &nn->od.detects[i];
            uint8_t cl = det->conf >= threshold ? ss_rec_class_of(det->class_name) : 0;
            if (cl) { classes |= cl; if (det->conf > peak) peak = det->conf; }
        }
        if (classes) ss_rec_detection(classes, (uint8_t)(peak * 100.0f + 0.5f));
    }
    if (p == PROBE_WATCH) return SS_CAPTURE_DROP;     /* only for the recording: never kept */
    if (p != PROBE_LOOK) return SS_CAPTURE_UPLOAD;   /* the rest of a burst, or anything unexpected: keep it */
    if (!nn_ok) return SS_CAPTURE_DROP;
    for (int i = 0; i < nn->od.nb_detect; i++) {
        const od_detect_t *det = &nn->od.detects[i];
        if (det->conf >= threshold && ss_is_target_label(det->class_name)) {
            g_ss.gate_hit = AICAM_TRUE;
            g_ss.burst_active = AICAM_TRUE;
            /* alarm clips: start recording now; the photos are not held up by it. Not while a
             * solar camera's battery is low (9005): the burst's photos still go */
            if (g_ss.clips.enabled && !g_ss.clips_low_battery && !ss_super_recovery()) (void)ss_clip_trigger();
            return SS_CAPTURE_UPLOAD;
        }
    }
    return SS_CAPTURE_DROP;
}

void ss_capture_named(aicam_capture_trigger_t trigger, const char *image_id)
{
    /* the first photo of a detect burst: its clip belongs to this photo's event */
    if (trigger == AICAM_CAPTURE_TRIGGER_DETECT && g_ss.probe == PROBE_LOOK && g_ss.gate_hit) ss_clip_name(image_id);
}

aicam_bool_t ss_burst_active(void)
{
    return g_ss.burst_active;
}

uint32_t ss_service_contacts(void)
{
    return g_ss.contacts;
}

bool ss_service_checkins_on(void)
{
    /* as the SiteSentry task last saw it (no lock: the supervisor must never wait) */
    return (g_ss.checkin_wanted && g_ss.checkin_webhook) ? true : false;
}

void ss_service_attempt(ss_sup_attempt_t *out)
{
    if (!out) return;
    out->expected = g_ss.att_expected;
    out->expected_since_ms = g_ss.att_since_ms;
    out->last_try_ms = g_ss.att_last_try_ms;
    out->interval_s = g_ss.checkin_interval_s;
}

bool ss_service_checkin_info(bool *ok, uint32_t *ago_s)
{
    uint64_t last = g_ss.checkin_last_ms;
    if (!last) return false;
    if (ok) *ok = g_ss.checkin_last_ok ? true : false;
    if (ago_s) *ago_s = (uint32_t)((rtc_get_uptime_ms() - last) / 1000u);
    return true;
}

void ss_service_checkin_soon(void)
{
    if (g_ss.initialized && webhook_service_is_enabled()) g_ss.checkin_now = AICAM_TRUE;
}

const char *ss_service_live_gate(void)
{
    /* the power source the SiteSentry task last read (every 10 s, at once after set_power) */
    ss_power_t p = g_ss.power_read_at ? g_ss.power : ss_health_power_source();
    return ss_live_gate(p, stays_awake() ? true : false);
}

const char *ss_service_play_gate(void)
{
    if (ss_super_recovery()) return SS_PLAY_WHY_RECOVERY;
    if (g_ss.guard.tripped) return SS_PLAY_WHY_SAFE_MODE;
    return ss_service_live_gate();
}

const char *ss_service_wake_gate(aicam_bool_t have_key)
{
    /* us-v4.3.1-14: instant wake is off in the recovery state (its connection is the leading
     * suspect of the 2 Dec loop), and comes back with everything else after 10 clean minutes */
    if (ss_super_recovery()) return SS_WAKE_WHY_RECOVERY;
    if (ss_wake_glue_held()) return SS_WAKE_WHY_HELD;
    ss_power_t p = g_ss.power_read_at ? g_ss.power : ss_health_power_source();
    return ss_wake_gate(p, stays_awake() ? true : false, g_ss.guard.tripped ? true : false,
                        webhook_service_is_enabled() ? true : false, have_key ? true : false);
}

void ss_service_wake_heard(void)
{
    g_ss.wake_heard_ms = (uint32_t)rtc_get_uptime_ms();
    g_ss.wake_seq++;   /* one writer: the MQTT client's task */
    if (g_ss.running && g_ss.queue) {
        ss_command_t *m = SS_WAKE_MARKER;
        /* when the queue is full the task is busy anyway and sees the count on its next pass */
        (void)osMessageQueuePut(g_ss.queue, &m, 0, 0);
    }
}

aicam_result_t ss_push_direct(const uint8_t *jpeg, uint32_t size, const mqtt_image_metadata_t *meta,
                              const mqtt_ai_result_t *ai)
{
    if (!jpeg || size == 0 || !meta) return AICAM_ERROR_INVALID_PARAM;
    if (!webhook_service_is_enabled()) return AICAM_ERROR_UNAVAILABLE;
    uint8_t *copy = (uint8_t *)buffer_calloc(1, size);
    if (!copy) return AICAM_ERROR_NO_MEMORY;
    memcpy(copy, jpeg, size);
    /* the webhook service takes the copy over, whatever happens */
    return webhook_service_push_capture_wait(copy, size, meta, ai, 15000);
}

/* ---------- webhook hooks ---------- */

void ss_webhook_build_upload(cJSON *root, ss_sent_t *sent)
{
    if (sent) memset(sent, 0, sizeof(*sent));
    if (!root) return;
    /* alarm clips: clips_waiting, clip_done, clips_lost (their own lock) */
    ss_clip_build_upload(root, sent ? &sent->clips : NULL);
    /* us-v4.3.1-13: recordings_new, recordings_gone, recording_done, recording_failed (their own
     * lock), and the recorder's state, built before this lock is taken */
    ss_rec_build_upload(root, sent ? &sent->rec : NULL);
    cJSON *rec_st = (ss_rec_has_status() || ss_super_has_status()) ? cJSON_CreateObject() : NULL;
    if (rec_st) ss_rec_status_json(rec_st);
    /* us-v4.3.1-13: why the camera restarted, once after an unexpected restart */
    if (rec_st) ss_super_add_to_status(rec_st, sent ? &sent->last_restart : NULL);
    ss_power_t power = ss_health_power_source();   /* for clips_state; asks the hardware, so not under the lock */
    /* us-v4.3.1-10: the encoder's numbers, while it runs (waits up to 200 ms for a frame; not under the lock) */
    ss_venc_report_t video;
    enc_get_video_report(&video);
    /* us-v4.3.1-11: the image setting, and the ISP's numbers while the camera runs (not under the lock) */
    ss_image_report_t image;
    ss_image_glue_report(&image);
    bool image_set = ss_image_glue_is_set();
    /* 9015: bounded: the upload goes without the SiteSentry block rather than wait for ever */
    if (!lock_for(SS_LOCK_UPLOAD_MS)) {
        note_busy("upload");
        cJSON_AddStringToObject(root, "sitesentry_busy", g_busy_text);
        if (sent) memset(sent, 0, sizeof(*sent));
        cJSON_Delete(rec_st);
        return;
    }
    state_load_locked();
    ss_ledger_add_to_upload(&g_ss.ledger, root, sent);
    /* what the camera is doing, so staff can see it (the portal may ignore it) */
    bool recovery = ss_super_recovery();
    if (g_ss.have_schedule || g_ss.detect.enabled || g_ss.checkin.enabled || g_ss.guard.tripped || recovery ||
        g_ss.guard.starts != 0 ||
        ss_live_glue_state() != SS_LIVE_OFF || ss_wake_glue_state() != SS_WAKE_OFF ||
        video.running || g_ss.video != SS_VIDEO_STANDARD || image.running || image_set || rec_st) {
        cJSON *st = cJSON_CreateObject();
        if (st) {
            int armed = g_ss.armed_cache;
            if (armed < 0) cJSON_AddNullToObject(st, "armed");
            else cJSON_AddBoolToObject(st, "armed", armed == 1);
            cJSON_AddStringToObject(st, "schedule", g_ss.have_schedule ? (g_ss.schedule_state ? g_ss.schedule_state : "ok") : "none");
            cJSON_AddBoolToObject(st, "detect", g_ss.detect.enabled);
            if (g_ss.detect.enabled) cJSON_AddBoolToObject(st, "record_while_disarmed", g_ss.detect.record_while_disarmed);
            /* us-v4.3.1-14: in every upload and check-in, so the portal can show it */
            bool safe = g_ss.guard.tripped || recovery;
            cJSON_AddBoolToObject(st, "safe_mode", safe);
            cJSON_AddNumberToObject(st, "guard_starts", g_ss.guard.starts);
            const char *why = ss_safe_mode_reason(g_ss.guard.tripped, recovery);
            if (why) cJSON_AddStringToObject(st, "safe_mode_reason", why);
            else cJSON_AddNullToObject(st, "safe_mode_reason");
            const char *detail = ss_safe_mode_detail(g_ss.guard.tripped, recovery);
            if (detail) cJSON_AddStringToObject(st, "safe_mode_detail", detail);
            if (g_ss.live_until_ms) cJSON_AddBoolToObject(st, "live", AICAM_TRUE);
            cJSON_AddStringToObject(st, "power_mode", stays_awake() ? "full_speed" : "low_power");
            cJSON_AddBoolToObject(st, "osd", g_ss.osd.enabled);
            cJSON_AddStringToObject(st, "osd_size", ss_osd_size_name(g_ss.osd.size));
            cJSON_AddBoolToObject(st, "osd_live_view", g_ss.osd.enabled && g_ss.osd.live_view);
            cJSON_AddBoolToObject(st, "clips", g_ss.clips.enabled);
            /* 9005: "off", "on", "paused_on_battery" or "paused_low_battery" (solar) */
            cJSON_AddStringToObject(st, "clips_state", ss_power_clips_state(g_ss.clips.enabled, power,
                                    g_ss.clips_low_battery));
            /* us-v4.3.1-6: "off", "starting", "on" or "failed" (with live_stream_reason) */
            ss_live_glue_status(st);
            /* us-v4.3.1-18: playback { state, recording_id, position_ms, duration_ms, width, height, fps, reason } */
            ss_play_glue_status(st);
            /* us-v4.3.1-8: "off", "connecting", "connected" or "failed" (with wake_reason) */
            ss_wake_glue_status(st);
            /* us-v4.3.1-10: the setting, and the encoder's numbers while it runs */
            cJSON_AddStringToObject(st, "video_quality", ss_video_quality_name(g_ss.video));
            ss_venc_report_json(st, &video);
            /* us-v4.3.1-11: white balance, anti-flicker, the exposure and the sensor's frame rate */
            ss_image_report_json(st, &image);
            /* us-v4.3.1-13: record_mode, recording, sd, recording_upload */
            while (rec_st && rec_st->child) {
                cJSON *it = cJSON_DetachItemViaPointer(rec_st, rec_st->child);
                cJSON_AddItemToObject(st, it->string, it);
            }
            cJSON_AddItemToObject(root, "sitesentry", st);
        }
    }
    unlock();
    cJSON_Delete(rec_st);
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

/* the command object with this id in a reply body (NULL if none); points into root */
static const cJSON *raw_command(const cJSON *root, const char *id)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "commands")) {
        const cJSON *cid = cJSON_GetObjectItemCaseSensitive(item, "id");
        if (cJSON_IsString(cid) && strcmp(cid->valuestring, id) == 0) return item;
    }
    return NULL;
}

void ss_webhook_upload_done(aicam_bool_t ok, const char *body, size_t len, const ss_sent_t *sent)
{
    if (!ok) return;   /* nothing reached the portal: keep every ack for the next upload */
    g_ss.last_contact_ms = rtc_get_uptime_ms();
    g_ss.contacts++;
    /* us-v4.3.1-13: the restart report reached the portal: cleared */
    ss_super_status_done(sent ? sent->last_restart : false);

    if (sent && sent->count > 0 && lock()) {
        state_load_locked();
        ss_ledger_confirm(&g_ss.ledger, sent);
        state_save_locked();
        unlock();
    }
    /* alarm clips: upload addresses in the reply, and the clips this upload reported as done */
    ss_clip_upload_done(body, len, sent ? &sent->clips : NULL);
    /* us-v4.3.1-13: the recordings this upload listed, and its upload results */
    ss_rec_upload_done(sent ? &sent->rec : NULL);
    if (!body || len == 0) return;

    ss_command_t *cmds = (ss_command_t *)buffer_calloc(SS_REPLY_MAX_COMMANDS, sizeof(ss_command_t));
    if (!cmds) return;
    int n = ss_parse_reply(body, len, cmds, SS_REPLY_MAX_COMMANDS);
    cJSON *raw_root = NULL;
    for (int i = 0; i < n; i++) {
        ss_command_t *c = &cmds[i];
        ss_outcome_t before;
        aicam_bool_t seen = AICAM_FALSE, queued = AICAM_FALSE;
        if (lock()) {
            state_load_locked();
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
            /* us-v4.3.1-18: a refused play_recording is also shown in sitesentry.playback */
            if (c->type == SS_CMD_PLAY_RECORDING) ss_play_glue_refused(c->u.play.recording_id, c->reason);
            record(c->id, AICAM_FALSE, c->reason);
            continue;
        }
        switch (c->type) {
        case SS_CMD_SET_CHECK_TIME: do_set_check_time(c); break;
        case SS_CMD_SET_CONFIDENCE: do_set_confidence(c); break;
        case SS_CMD_SET_SCHEDULE:
        case SS_CMD_SET_DETECT:
        case SS_CMD_SET_CHECKIN_INTERVAL:
            if (!raw_root) raw_root = cJSON_ParseWithLength(body, len);
            if (c->type == SS_CMD_SET_SCHEDULE) do_set_schedule(c, raw_command(raw_root, c->id));
            else if (c->type == SS_CMD_SET_DETECT) do_set_detect(c, raw_command(raw_root, c->id));
            else do_set_checkin(c, raw_command(raw_root, c->id));
            break;
        case SS_CMD_SET_OSD:
            if (!raw_root) raw_root = cJSON_ParseWithLength(body, len);
            do_set_osd(c, raw_command(raw_root, c->id));
            break;
        case SS_CMD_SET_POWER: do_set_power(c); break;
        case SS_CMD_SET_CLIPS: do_set_clips(c); break;
        case SS_CMD_REPORT_HEALTH: do_report_health(c); break;
        case SS_CMD_FORMAT_SD: do_format_sd(c); break;   /* us-v4.3.1-16 */
        case SS_CMD_LIVE_SNAPSHOTS: do_live(c); break;
        case SS_CMD_LIVE_STREAM: do_live_stream(c); break;
        case SS_CMD_PLAY_RECORDING:   /* us-v4.3.1-18 */
        case SS_CMD_STOP_PLAYBACK: {
            const char *why = ss_play_glue_command(&c->u.play);   /* wipes the key */
            record(c->id, why == NULL, why);
            break;
        }
        case SS_CMD_SET_WAKE: do_set_wake(c); break;
        case SS_CMD_SET_VIDEO: do_set_video(c); break;
        case SS_CMD_SET_IMAGE: do_set_image(c); break;
        case SS_CMD_SET_RECORD_MODE: do_set_record_mode(c); break;
        case SS_CMD_UPLOAD_RECORDING: {
            /* the address is read again from the reply (the command list keeps only the recording) */
            if (!raw_root) raw_root = cJSON_ParseWithLength(body, len);
            const char *why = ss_rec_upload_request(c->id, raw_command(raw_root, c->id));
            record(c->id, why == NULL, why);
            break;
        }
        case SS_CMD_CAPTURE:
        case SS_CMD_REBOOT:
            if (!hand_to_task(c)) LOG_SVC_WARN("SiteSentry: command %s not queued, will be retried", c->id);
            break;
        default:
            record(c->id, AICAM_FALSE, "unknown command");
            break;
        }
    }
    if (raw_root) cJSON_Delete(raw_root);
    /* a live_stream command holds a stream password: nothing of it stays in freed memory */
    memset(cmds, 0, SS_REPLY_MAX_COMMANDS * sizeof(ss_command_t));
    buffer_free(cmds);
}

/* ---------- service lifecycle ---------- */

aicam_result_t ss_service_init(void *config)
{
    (void)config;
    memset(&g_ss, 0, sizeof(g_ss));
    g_ss.armed_cache = -1;
    g_ss.battery_pct = -1;
    g_ss.schedule_state = "none";
    ss_detect_defaults(&g_ss.detect);
    ss_checkin_defaults(&g_ss.checkin);
    ss_osd_defaults(&g_ss.osd);
    ss_clips_defaults(&g_ss.clips);
    ss_recmode_defaults(&g_ss.rec);
    g_ss.mutex = osMutexNew(NULL);
    g_ss.queue = osMessageQueueNew(SS_QUEUE_COUNT, sizeof(ss_command_t *), &ss_queue_attr);
    ss_wake_glue_init();   /* before the state file can be read: it hands the wake settings over */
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
    /* alarm clips: their own task, so a slow upload never holds up detection or check-ins */
    ss_clip_start();
    /* us-v4.3.1-13: Recording mode, its own writer and upload tasks */
    ss_rec_start();
    /* us-v4.3.1-13: hang recovery; it rules the hardware watchdog from here on (us-v4.3.1-14: with
     * wdgTask, see ss_super.h) */
    ss_super_start();
    /* live video on demand: its own task, so connecting never holds up uploads or detection */
    ss_live_glue_start();
    /* us-v4.3.1-18: playback from the card; its reader task (the live video task connects it) */
    ss_play_glue_start();
    /* instant wake: its own task (connecting can take seconds); the MQTT client has another */
    ss_wake_glue_start();
    if (lock()) {
        state_load_locked();
        ss_clips_cfg_t cfg = g_ss.clips;
        ss_recmode_cfg_t rc = g_ss.rec;
        unlock();
        ss_clip_set_config(&cfg);
        ss_rec_set_config(&rc);
    }
    LOG_SVC_INFO("SiteSentry service started");
    return AICAM_OK;
}

aicam_result_t ss_service_stop(void)
{
    if (!g_ss.running) return AICAM_OK;
    ss_wake_glue_stop();
    ss_live_glue_stop();
    ss_play_glue_stop();
    ss_rec_stop();
    ss_clip_stop();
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
    if (g_ss.schedule_json) { cJSON_Delete(g_ss.schedule_json); g_ss.schedule_json = NULL; }
    if (g_ss.detect_json) { cJSON_Delete(g_ss.detect_json); g_ss.detect_json = NULL; }
    if (g_ss.checkin_json) { cJSON_Delete(g_ss.checkin_json); g_ss.checkin_json = NULL; }
    if (g_ss.osd_json) { cJSON_Delete(g_ss.osd_json); g_ss.osd_json = NULL; }
    if (g_ss.power_json) { cJSON_Delete(g_ss.power_json); g_ss.power_json = NULL; }
    if (g_ss.clips_json) { cJSON_Delete(g_ss.clips_json); g_ss.clips_json = NULL; }
    if (g_ss.wake_json) { cJSON_Delete(g_ss.wake_json); g_ss.wake_json = NULL; }
    if (g_ss.video_json) { cJSON_Delete(g_ss.video_json); g_ss.video_json = NULL; }
    if (g_ss.rec_json) { cJSON_Delete(g_ss.rec_json); g_ss.rec_json = NULL; }
    g_ss.initialized = AICAM_FALSE;
    g_ss.state = SERVICE_STATE_UNINITIALIZED;
    return AICAM_OK;
}

service_state_t ss_service_get_state(void)
{
    return g_ss.state;
}

void ss_service_load_state(void)
{
    /* 9015: bounded: called from the webhook task (the power source for an upload) */
    if (!g_ss.initialized || g_ss.loaded || !lock_for(SS_LOCK_UPLOAD_MS)) return;
    state_load_locked();
    unlock();
}

/* ---------- the camera's own web page (Capture settings, SiteSentry) ---------- */

cJSON *ss_settings_json(void)
{
    /* 9015: the web server task never waits for ever (NULL: busy, ss_settings_busy_text says why) */
    if (!lock_for(SS_LOCK_WEB_MS)) {
        note_busy("settings page");
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) { unlock(); return NULL; }
    state_load_locked();
    ss_osd_cfg_t osd = g_ss.osd;
    aicam_bool_t configured = g_ss.osd_json != NULL;
    ss_power_override_t power = g_ss.power_override;
    aicam_bool_t detect_on = g_ss.detect.enabled;
    unlock();

    cJSON *o = cJSON_AddObjectToObject(root, "osd");
    if (o) {
        cJSON_AddBoolToObject(o, "enabled", osd.enabled);
        cJSON_AddBoolToObject(o, "configured", configured);
        cJSON_AddBoolToObject(o, "show_logo", osd.show_logo);
        cJSON_AddBoolToObject(o, "show_time", osd.show_time);
        cJSON_AddStringToObject(o, "size", ss_osd_size_name(osd.size));
        cJSON_AddBoolToObject(o, "live_view", osd.live_view);
        cJSON_AddStringToObject(o, "site_name", osd.site_name);
        cJSON_AddStringToObject(o, "camera_name", osd.camera_name);
        ss_osd_text_t t;
        ss_osd_glue_preview(&t);
        cJSON *pv = cJSON_AddObjectToObject(o, "preview");
        if (pv) {
            cJSON_AddStringToObject(pv, "brand", t.show_brand ? SS_OSD_BRAND : "");
            cJSON_AddStringToObject(pv, "middle", t.middle);
            cJSON_AddStringToObject(pv, "time", t.time);
        }
    }
    cJSON *ck = cJSON_AddObjectToObject(root, "checkin");
    if (ck) {
        uint64_t last = g_ss.checkin_last_ms;
        cJSON_AddBoolToObject(ck, "webhook", webhook_service_is_enabled());
        cJSON_AddBoolToObject(ck, "running", g_ss.checkin_wanted);
        cJSON_AddNumberToObject(ck, "interval_s", g_ss.checkin_interval_s);
        cJSON_AddBoolToObject(ck, "pending", g_ss.checkin_now);
        if (last) {
            cJSON_AddNumberToObject(ck, "last_s_ago", (double)((rtc_get_uptime_ms() - last) / 1000u));
            cJSON_AddBoolToObject(ck, "last_ok", g_ss.checkin_last_ok);
        } else {
            cJSON_AddNullToObject(ck, "last_s_ago");
            cJSON_AddNullToObject(ck, "last_ok");
        }
    }
    cJSON *cl = cJSON_AddObjectToObject(root, "clips");
    if (cl) {
        ss_clip_status_json(cl);
        /* clips need mains or solar power (the effective source, after the override) */
        cJSON_AddBoolToObject(cl, "mains", ss_power_allows_detect(ss_power_effective(ss_health_power_detected_cached(), power)));
        cJSON_AddBoolToObject(cl, "detect", detect_on);
        /* 9005: solar, paused while the battery is low */
        cJSON_AddBoolToObject(cl, "low_battery", g_ss.clips_low_battery);
        if (power == SS_POWER_OVERRIDE_SOLAR && g_ss.battery_pct >= 0) cJSON_AddNumberToObject(cl, "battery_pct", g_ss.battery_pct);
    }
    /* us-v4.3.1-13: Recording mode, read only (mode, state, the card) */
    cJSON *rcd = cJSON_AddObjectToObject(root, "record");
    if (rcd) ss_rec_status_json(rcd);
    /* us-v4.3.1-8: instant wake, read only (state, reason, server; never the key) */
    cJSON *wk = cJSON_AddObjectToObject(root, "wake");
    if (wk) ss_wake_glue_settings(wk);
    cJSON *p = cJSON_AddObjectToObject(root, "power");
    if (p) {
        ss_power_t detected = ss_health_power_detected_cached();   /* 9015: never the hardware here */
        const char *d = ss_power_name(detected);
        const char *e = ss_power_name(ss_power_effective(detected, power));
        cJSON_AddStringToObject(p, "override", ss_power_override_name(power));
        cJSON_AddStringToObject(p, "detected", d ? d : "unknown");
        cJSON_AddStringToObject(p, "effective", e ? e : "unknown");
    }
    return root;
}

aicam_result_t ss_settings_set_osd(int enabled, int size, int live_view)
{
    if (!lock_for(SS_LOCK_WEB_MS)) { note_busy("saving the photo label"); return AICAM_ERROR_BUSY; }
    state_load_locked();
    if (enabled >= 0) g_ss.osd.enabled = enabled ? true : false;
    if (size >= 0 && size <= SS_OSD_SIZE_LARGE) g_ss.osd.size = (ss_osd_size_t)size;
    if (live_view >= 0) g_ss.osd.live_view = live_view ? true : false;
    /* keep what the portal sent (names, logo, time) and change only what was set here */
    cJSON *base = g_ss.osd_json;
    g_ss.osd_json = NULL;
    if (!base) base = cJSON_CreateObject();
    if (base && enabled >= 0) {
        cJSON_DeleteItemFromObjectCaseSensitive(base, "enabled");
        cJSON_AddBoolToObject(base, "enabled", g_ss.osd.enabled);
    }
    osd_json_set_locked(base);
    osd_sync_locked();
    aicam_result_t r = state_save_locked();
    ss_osd_cfg_t now = g_ss.osd;
    unlock();
    g_ss.checkin_now = AICAM_TRUE;   /* so the portal sees the change within a second or two */
    LOG_SVC_INFO("SiteSentry: photo label set on the camera's web page: %s, %s, live view %s",
                 now.enabled ? "on" : "off", ss_osd_size_name(now.size), now.live_view ? "on" : "off");
    return r;
}

aicam_result_t ss_settings_set_power(ss_power_override_t o)
{
    if (!lock_for(SS_LOCK_WEB_MS)) { note_busy("saving the power setting"); return AICAM_ERROR_BUSY; }
    state_load_locked();
    set_power_locked(o);
    aicam_result_t r = state_save_locked();
    unlock();
    g_ss.checkin_now = AICAM_TRUE;   /* so the portal sees the change within a second or two */
    return r;
}

aicam_result_t ss_settings_set_clips(aicam_bool_t enabled)
{
    if (!lock_for(SS_LOCK_WEB_MS)) { note_busy("saving the clips setting"); return AICAM_ERROR_BUSY; }
    ss_power_t src = ss_power_effective(ss_health_power_detected_cached(), g_ss.power_override);   /* 9015: no hardware */
    if (enabled && !ss_power_allows_detect(src)) { unlock(); return AICAM_ERROR_UNAVAILABLE; }
    state_load_locked();
    ss_clips_cfg_t cfg = g_ss.clips;   /* keeps the duration, lead-in and size the portal set */
    cfg.enabled = enabled ? true : false;
    set_clips_locked(&cfg);
    /* us-v4.3.1-13: clips on here means clips mode; off leaves recording alone */
    ss_recmode_cfg_t rc = g_ss.rec;
    ss_recmode_on_set_clips(&rc.mode, cfg.enabled);
    set_rec_locked(&rc);
    aicam_result_t r = state_save_locked();
    unlock();
    g_ss.checkin_now = AICAM_TRUE;   /* so the portal sees the change within a second or two */
    return r;
}

aicam_result_t ss_settings_checkin_now(void)
{
    if (!g_ss.initialized) return AICAM_ERROR_NOT_INITIALIZED;
    if (!webhook_service_is_enabled()) return AICAM_ERROR_UNAVAILABLE;
    g_ss.checkin_now = AICAM_TRUE;
    LOG_SVC_INFO("SiteSentry: check-in asked for on the camera's web page");
    return AICAM_OK;
}
