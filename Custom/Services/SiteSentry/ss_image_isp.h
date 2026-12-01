/**
 * @file ss_image_isp.h
 * @brief SiteSentry fork (us-v4.3.1-11): a set_image setting applied to the ISP's tuning structure
 *        (ISP_IQParamTypeDef). Uses only ST's ISP header, so it is tested on the build computer
 *        against the camera's own IMX335 tuning (test/image_test.c). See ss_image.h.
 */
#ifndef SS_IMAGE_ISP_H
#define SS_IMAGE_ISP_H

#include "ss_image.h"
#include "isp_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Applies the setting to a built-in scene's tuning (indoor or outdoor; never called for the
 * installer's custom tuning). Anti-flicker goes into the exposure control. A white balance preset
 * turns the automatic white balance off and makes the chosen profile's gains and colour matrix the
 * tuning's fixed ones, exactly what ST's ISP_SetWBRefMode does on a running camera, so they are in
 * force from the first frame (ISP_Start applies them when automatic white balance is off). "auto"
 * leaves the white balance as the tuning has it. Returns the profile used, or -1 (auto, or the
 * tuning has none for the preset, in which case the white balance is left as it is).
 */
int ss_image_overlay_iq(ISP_IQParamTypeDef *iq, const ss_image_cfg_t *cfg);

/**
 * The profile a tuning is fixed on: automatic white balance off, and the fixed gains and colour
 * matrix both on and equal to one profile's. -1 otherwise (auto, grayscale, a custom matrix).
 */
int ss_image_iq_manual_profile(const ISP_IQParamTypeDef *iq);

/** ss_image_awb_check on a tuning. */
bool ss_image_iq_awb_check(const ISP_IQParamTypeDef *iq, char *why, size_t why_len);

/** ss_image_pick_profile on a tuning. */
int ss_image_iq_pick_profile(const ISP_IQParamTypeDef *iq, ss_wb_t wb);

#ifdef __cplusplus
}
#endif

#endif /* SS_IMAGE_ISP_H */
