/**
 * @file ss_image_glue.c
 * @brief SiteSentry fork (us-v4.3.1-11, -12, -13): image colour and exposure on the camera. See ss_image_glue.h.
 */
#include "ss_image_glue.h"
#include "ss_super_glue.h"   /* us-v4.3.1-14: the recovery state */
#include "ss_image_isp.h"
#include "isp_services.h"
#include "isp_api.h"
#include "cmw_camera.h"
#include "storage.h"
#include "device_service.h"
#include "json_config_mgr.h"
#include "debug.h"
#include "tx_api.h"
#include "cmsis_os2.h"
#include <string.h>
#include <stdio.h>

/* ST's last estimate of the scene's colour temperature (isp_algo.c, set by the automatic white balance) */
extern ISP_MetaTypeDef Meta;

#define SS_IMAGE_LOG_EVERY_MS   60000u
#define SS_IMAGE_RUNNING_MS     2000u    /* "running": a frame in the last 2 seconds */
#define SS_IMAGE_RESTART_MS     500u     /* no frame for this long, then one: the camera was started again */

/* the setting, shared by the SiteSentry service, the device service and the camera's thread */
static ss_image_cfg_t s_cfg = { .wb = SS_WB_AUTO, .flicker = SS_IMAGE_FLICKER_DEFAULT };
static volatile bool s_loaded = false;
static volatile bool s_set = false;

/* the camera's frames (written by the camera's thread only) */
static volatile uint32_t s_last_frame_ms;
static volatile uint16_t s_fps;
static volatile bool s_have_frames = false;
static uint32_t s_win_ms, s_win_frame, s_log_ms;

static void cfg_copy_out(ss_image_cfg_t *out)
{
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    *out = s_cfg;
    TX_RESTORE
}

/* Reads the kept copy once NVS is up (storage_nvs_read gives -1 before then: the quick snapshot
 * path can start the camera early, so it is tried again at the next use). A camera that was never
 * sent set_image has no key (-ENOENT): the defaults stand. */
static void load_once(void)
{
    if (s_loaded) return;
    char text[SS_IMAGE_SAVED_MAX];
    memset(text, 0, sizeof(text));
    int n = storage_nvs_read(NVS_USER, SS_IMAGE_NVS_KEY, text, sizeof(text) - 1);
    if (n == -1) return;
    if (n <= 0) { s_loaded = true; return; }
    text[sizeof(text) - 1] = '\0';
    ss_image_cfg_t cfg;
    if (!ss_image_saved_parse(text, &cfg)) {
        LOG_SVC_WARN("SiteSentry: image setting \"%s\" partly unreadable, the rest kept", text);
    }
    /* a set_image that landed while this was read wins */
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    if (!s_loaded) {
        s_cfg = cfg;
        s_set = cfg.wb_set || cfg.flicker_set;
        s_loaded = true;
    }
    TX_RESTORE
}

void ss_image_glue_get(ss_image_cfg_t *cfg)
{
    if (!cfg) return;
    load_once();
    cfg_copy_out(cfg);
}

bool ss_image_glue_is_set(void)
{
    load_once();
    return s_set;
}

aicam_result_t ss_image_glue_set(const ss_image_cfg_t *cfg)
{
    if (!cfg) return AICAM_ERROR_INVALID_PARAM;
    char text[SS_IMAGE_SAVED_MAX];
    size_t len = ss_image_saved_format(cfg, text, sizeof(text));
    if (len == 0) return AICAM_ERROR;   /* never: set_image always sets something */
    int w = storage_nvs_write(NVS_USER, SS_IMAGE_NVS_KEY, text, len + 1);
    if (w < 0) return AICAM_ERROR;
    TX_INTERRUPT_SAVE_AREA
    TX_DISABLE
    s_cfg = *cfg;
    s_set = true;
    s_loaded = true;
    TX_RESTORE
    return AICAM_OK;
}

void ss_image_glue_overlay(ISP_IQParamTypeDef *iq)
{
    if (!iq) return;
    ss_image_cfg_t cfg;
    ss_image_glue_get(&cfg);
    /* us-v4.3.1-14: in the recovery state (restarted in a loop) a stored white balance preset is not
     * used until the camera has run cleanly: the tuning's automatic white balance instead. The
     * setting itself is kept and comes back when recovery ends. */
    if (ss_super_recovery() && cfg.wb != SS_WB_AUTO) {
        cfg.wb = SS_WB_AUTO;
        cfg.wb_set = false;
    }
    if (cfg.wb == SS_WB_AUTO) {
        /* us-v4.3.1-13: the list the automatic white balance gets, said once a boot (the overlay
         * below does the same again, which changes nothing) */
        static bool s_auto_logged = false;
        char why[64];
        int n = ss_image_iq_awb_auto(iq, why, sizeof(why));
        if (!s_auto_logged) {
            s_auto_logged = true;
            if (n > 0) {
                char list[96];
                size_t used = 0;
                list[0] = '\0';
                for (int i = 0; i < n && used + 1 < sizeof(list); i++) {
                    snprintf(list + used, sizeof(list) - used, "%s%.15s %u K", i ? ", " : "", iq->AWBAlgo.label[i],
                             (unsigned)iq->AWBAlgo.referenceColorTemp[i]);
                    used = strlen(list);
                }
                LOG_SVC_INFO("SiteSentry: automatic white balance on, profiles %s (those with a reference colour)",
                             list);
            } else {
                LOG_SVC_WARN("SiteSentry: automatic white balance cannot start on this tuning (%s), so the "
                             "tuning's own white balance stays. A set_image wb preset fixes the colours", why);
            }
        }
    }
    (void)ss_image_overlay_iq(iq, &cfg);
}

/* after a camera start: the preset baked into the tuning is in force from the first frame, but
 * ST's GET /api/v1/isp/awb reads the manual colour temperature from ISP_SetWBRefMode's own note,
 * so make the note match (the camera's thread, as the ISP's own algorithms) */
static void note_wb_ref(ISP_HandleTypeDef *h)
{
    uint32_t k = ss_image_iq_note_temp(ISP_SVC_IQParam_Get(h));
    if (k) (void)ISP_SVC_Misc_SetWBRefMode(h, k);
}

void ss_image_glue_frame(ISP_HandleTypeDef *hIsp, uint32_t frame_id)
{
    uint32_t now = (uint32_t)osKernelGetTickCount();
    if (!s_have_frames || now - s_last_frame_ms > SS_IMAGE_RESTART_MS) {
        s_win_ms = now;
        s_win_frame = frame_id;
        s_fps = 0;
        s_log_ms = now;
        s_have_frames = true;
        if (hIsp) note_wb_ref(hIsp);
    } else if (now - s_win_ms >= 1000u) {
        uint32_t el = now - s_win_ms;
        uint32_t fr = frame_id - s_win_frame;
        uint32_t fps = (fr * 1000u + el / 2u) / el;
        s_fps = (uint16_t)(fps > 0xFFFFu ? 0xFFFFu : fps);
        s_win_ms = now;
        s_win_frame = frame_id;
    }
    s_last_frame_ms = now;
    /* us-v4.3.1-14: the minute's log line is written by ss_image_glue_frame_log, after the camera's
     * thread has let the ISP lock go */

    /* us-v4.3.1-12: ST's automatic white balance refusing to start (ISP_ERR_AWB from ISP_AWB_Init,
     * every frame) was silent: CMW_CAMERA_Run's result is not read. Say so once, in plain words,
     * and again only if it fails again after having run. */
    if (hIsp) {
        static bool s_awb_fail_logged = false;
        if (ISP_GetStatus(hIsp) == ISP_ERR_AWB) {
            if (!s_awb_fail_logged) {
                s_awb_fail_logged = true;
                char why[64];
                if (ss_image_iq_awb_check(ISP_SVC_IQParam_Get(hIsp), why, sizeof(why))) {
                    snprintf(why, sizeof(why), "the ISP refused its tuning");
                }
                LOG_SVC_WARN("SiteSentry: automatic white balance could not start (%s), so the picture has "
                             "the sensor's own colours. A set_image wb preset fixes the colours", why);
            }
        } else if (s_awb_fail_logged && ISP_SVC_IQParam_Get(hIsp)->AWBAlgo.enable) {
            s_awb_fail_logged = false;
        }
    }

}

void ss_image_glue_frame_log(void)
{
    uint32_t now = (uint32_t)osKernelGetTickCount();
    if (s_have_frames && now - s_log_ms >= SS_IMAGE_LOG_EVERY_MS) {
        s_log_ms = now;
        ss_image_report_t r;
        ss_image_glue_report(&r);
        char line[256];
        ss_image_report_log(&r, line, sizeof(line));
        LOG_SVC_INFO("%s", line);
    }
}

void ss_image_glue_report(ss_image_report_t *r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->profile = -1;
    r->lux = -1;
    image_config_t ic;
    r->isp_mode = (device_service_image_get_config(&ic) == AICAM_OK) ? ic.isp_mode : 0xFFFFFFFFu;
    ss_image_glue_get(&r->cfg);

    uint32_t tick = (uint32_t)osKernelGetTickCount();
    r->running = s_have_frames && (tick - s_last_frame_ms) < SS_IMAGE_RUNNING_MS;
    if (!r->running) return;
    ISP_HandleTypeDef *h = CMW_CAMERA_GetISPHandle();
    if (!h) { r->running = false; return; }

    /* the same reads as ST's GET /api/v1/isp/awb and /api/v1/isp/aec (api_isp_module.c) */
    ss_image_isp_now_t now;
    memset(&now, 0, sizeof(now));
    if (ISP_SVC_ISP_GetGain(h, &now.gain) != ISP_OK) now.gain.enable = 0;
    ISP_ColorConvTypeDef cc;
    memset(&cc, 0, sizeof(cc));
    now.ccm_on = (ISP_SVC_ISP_GetColorConv(h, &cc) == ISP_OK && cc.enable);
    now.awb_error = ISP_GetStatus(h) == ISP_ERR_AWB;
    now.awb_temp = Meta.colorTemp;
    uint8_t automatic = 0;
    uint32_t temp = 0;
    if (ISP_GetWBRefMode(h, &automatic, &temp) == ISP_OK && !automatic) now.ref_temp = temp;
    ss_image_report_wb(r, ISP_SVC_IQParam_Get(h), &now);

    /* us-v4.3.1-13: the sensor, so the report says which tuning it is (9011 and 9012 were written
     * for the IMX335; the bench camera is an OS04C10) */
    CMW_Sensor_Name_t sensor = CMW_UNKNOWN_Sensor;
    if (CMW_CAMERA_GetSensorName(&sensor) == CMW_ERROR_NONE) {
        const char *name = sensor == CMW_OS04C10_Sensor ? "OS04C10" : sensor == CMW_IMX335_Sensor ? "IMX335" :
                           sensor == CMW_VD66GY_Sensor ? "VD66GY" : "";
        snprintf(r->sensor, sizeof(r->sensor), "%s", name);
    }

    ISP_SensorExposureTypeDef e = { 0 };
    ISP_SensorGainTypeDef sg = { 0 };
    if (ISP_SVC_Sensor_GetExposure(h, &e) == ISP_OK) r->exposure_us = e.exposure;
    if (ISP_SVC_Sensor_GetGain(h, &sg) == ISP_OK) r->gain_mdb = sg.gain;
    r->exposure_max_us = h->sensorInfo.exposure_max;
    uint32_t lux = 0;
    if (ISP_GetLuxEstimation(h, &lux) == ISP_OK) r->lux = (int32_t)lux;
    r->sensor_fps = s_fps;
}
