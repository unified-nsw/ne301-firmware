/**
 * @file ss_image_glue.h
 * @brief SiteSentry fork (us-v4.3.1-11): image colour and exposure on the camera. Keeps the
 *        set_image setting (NVS key "ss_image"), puts it into every built-in scene's ISP tuning
 *        (camera.c, camera_fill_isp_iq_scene), counts the sensor's frames and reads the ISP's
 *        numbers for sitesentry.image and the log. See ss_image.h.
 */
#ifndef SS_IMAGE_GLUE_H
#define SS_IMAGE_GLUE_H

#include "ss_image.h"
#include "isp_core.h"
#include "aicam_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * camera.c, camera_fill_isp_iq_scene: the kept setting on an indoor or outdoor tuning (never on the
 * installer's custom tuning, which does not go through there). Used by every camera start, the
 * quick snapshot path included, so it reads the setting from NVS itself the first time.
 */
void ss_image_glue_overlay(ISP_IQParamTypeDef *iq);

/**
 * camera.c, the camera's own thread, after each frame's ISP run (hIsp from CMW_CAMERA_GetISPHandle,
 * frame_id the count of the sensor's frames). Counts frames a second, logs the numbers every
 * 60 seconds, and after a camera start records the preset in force for ST's GET /api/v1/isp/awb.
 */
void ss_image_glue_frame(ISP_HandleTypeDef *hIsp, uint32_t frame_id);
/** us-v4.3.1-14: the once-a-minute image log line, from the camera's thread after the ISP lock is let go. */
void ss_image_glue_frame_log(void);

/** The setting kept (the defaults when none). */
void ss_image_glue_get(ss_image_cfg_t *cfg);
/** Keeps a new setting in NVS and in memory. Does not touch the ISP (the caller re-applies). */
aicam_result_t ss_image_glue_set(const ss_image_cfg_t *cfg);
/** True once set_image changed wb or anti_flicker on this camera (the NVS key exists). */
bool ss_image_glue_is_set(void);

/** The numbers for sitesentry.image: the setting always, the ISP's while the camera runs. */
void ss_image_glue_report(ss_image_report_t *r);

#ifdef __cplusplus
}
#endif

#endif /* SS_IMAGE_GLUE_H */
