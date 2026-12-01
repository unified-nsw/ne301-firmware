/**
 * @file ss_image_glue.c
 * @brief SiteSentry fork (us-v4.3.1-11, -12): image colour and exposure on the camera. See ss_image_glue.h.
 */
#include "ss_image_glue.h"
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
    if (cfg.wb == SS_WB_AUTO) {
        /* us-v4.3.1-12: the unmeasured profiles out of the automatic white balance's list (the
         * overlay below does the same; done here first to log it, once a boot) */
        static bool s_drop_logged = false;
        char dropped[48];
        if (ss_image_iq_awb_drop_unreferenced(iq, dropped, sizeof(dropped)) > 0 && !s_drop_logged) {
            s_drop_logged = true;
            LOG_SVC_INFO("SiteSentry: automatic white balance leaves out %s: it has no reference colour", dropped);
        }
    }
    (void)ss_image_overlay_iq(iq, &cfg);
}

/* after a camera start: the preset baked into the tuning is in force from the first frame, but
 * ST's GET /api/v1/isp/awb reads the manual colour temperature from ISP_SetWBRefMode's own note,
 * so make the note match (the camera's thread, as the ISP's own algorithms) */
static void note_wb_ref(ISP_HandleTypeDef *h)
{
    ISP_IQParamTypeDef *iq = ISP_SVC_IQParam_Get(h);
    int p = ss_image_iq_manual_profile(iq);
    if (p >= 0) (void)ISP_SVC_Misc_SetWBRefMode(h, iq->AWBAlgo.referenceColorTemp[p]);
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

    if (now - s_log_ms >= SS_IMAGE_LOG_EVERY_MS) {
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

    uint32_t now = (uint32_t)osKernelGetTickCount();
    r->running = s_have_frames && (now - s_last_frame_ms) < SS_IMAGE_RUNNING_MS;
    if (!r->running) return;
    ISP_HandleTypeDef *h = CMW_CAMERA_GetISPHandle();
    if (!h) { r->running = false; return; }

    /* the same reads as ST's GET /api/v1/isp/awb and /api/v1/isp/aec (api_isp_module.c) */
    ISP_IQParamTypeDef *iq = ISP_SVC_IQParam_Get(h);
    r->awb_enabled = iq->AWBAlgo.enable != 0;
    r->awb_ok = ss_image_iq_awb_check(iq, r->awb_problem, sizeof(r->awb_problem));
    /* us-v4.3.1-12: and ST's algorithm agrees (its error is in the ISP's status every frame) */
    if (r->awb_ok && r->awb_enabled && ISP_GetStatus(h) == ISP_ERR_AWB) {
        r->awb_ok = false;
        snprintf(r->awb_problem, sizeof(r->awb_problem), "the ISP refused its tuning");
    }
    r->flicker_hz = (uint32_t)iq->AECAlgo.antiFlickerFreq;

    ISP_ISPGainTypeDef g;
    memset(&g, 0, sizeof(g));
    if (ISP_SVC_ISP_GetGain(h, &g) == ISP_OK && g.enable) {
        r->gain_on = true;
        r->gain_r = g.ispGainR;
        r->gain_g = g.ispGainG;
        r->gain_b = g.ispGainB;
    }
    ISP_ColorConvTypeDef cc;
    memset(&cc, 0, sizeof(cc));
    r->ccm_on = (ISP_SVC_ISP_GetColorConv(h, &cc) == ISP_OK && cc.enable);

    if (!r->awb_enabled) {
        /* manual: the profile whose gains are in the ISP now (a preset, or ST's page) */
        for (int i = 0; r->gain_on && i < SS_IMAGE_PROFILES && iq->AWBAlgo.referenceColorTemp[i] != 0; i++) {
            if (r->gain_r == iq->AWBAlgo.ispGainR[i] && r->gain_g == iq->AWBAlgo.ispGainG[i] &&
                r->gain_b == iq->AWBAlgo.ispGainB[i]) {
                r->profile = i;
                break;
            }
        }
        if (r->profile >= 0) {
            r->color_temp = iq->AWBAlgo.referenceColorTemp[r->profile];
        } else {
            uint8_t automatic = 0;
            uint32_t temp = 0;
            if (ISP_GetWBRefMode(h, &automatic, &temp) == ISP_OK && !automatic) r->color_temp = temp;
        }
    } else if (r->awb_ok) {
        r->color_temp = Meta.colorTemp;
        for (int i = 0; r->color_temp && i < SS_IMAGE_PROFILES && iq->AWBAlgo.referenceColorTemp[i] != 0; i++) {
            if (iq->AWBAlgo.referenceColorTemp[i] == r->color_temp) { r->profile = i; break; }
        }
    }
    if (r->profile >= 0) {
        memcpy(r->profile_label, iq->AWBAlgo.label[r->profile], sizeof(r->profile_label) - 1);
        r->profile_label[sizeof(r->profile_label) - 1] = '\0';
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
