/**
 * @file ss_image_isp.h
 * @brief SiteSentry fork (us-v4.3.1-11): a set_image setting applied to the ISP's tuning structure
 *        (ISP_IQParamTypeDef). Uses only ST's ISP header, so it is tested on the build computer
 *        against the camera's own tunings: the OS04C10's (the bench camera's sensor, us-v4.3.1-13,
 *        test/awb_test.c) and the IMX335's (test/image_test.c). See ss_image.h.
 */
#ifndef SS_IMAGE_ISP_H
#define SS_IMAGE_ISP_H

#include "ss_image.h"
#include "isp_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * us-v4.3.1-13: a fixed white balance. One profile of the tuning (hi -1), or two neighbouring
 * profiles mixed for a preset whose colour temperature lies between them.
 */
typedef struct {
    int lo;              /* the profile; when mixing, the warmer one. -1 none */
    int hi;              /* the cooler profile mixed in, -1 when one profile alone */
    uint32_t permille;   /* how much of hi, 1 to 999 (0 when one profile alone) */
    uint32_t temp;       /* the colour temperature: the profile's, or the preset's when mixing */
} ss_image_wb_fix_t;

/**
 * us-v4.3.1-13: the gains and colour matrix of a preset on a tuning's profile list, and which
 * profiles they come from. Uses every profile (before the first empty one) that has gains, in
 * colour temperature order whatever order the tuning lists them in. A preset at or beyond the
 * warmest or coolest profile, or on one exactly, gets that profile's numbers as they are; one in
 * between gets the two neighbours mixed in proportion to the reciprocal colour temperature (mired),
 * the gains and each matrix coefficient alike, so no two presets share a white balance unless the
 * tuning has only one profile. False for auto or a tuning with no usable profile.
 */
bool ss_image_wb_preset(const ISP_AWBAlgoTypeDef *a, ss_wb_t wb, ISP_ISPGainTypeDef *gain,
                        ISP_ColorConvTypeDef *ccm, ss_image_wb_fix_t *fix);

/** The fix as words for wb_profile: "TL84", or "TL84+D65" when mixed. Returns its length. */
size_t ss_image_wb_fix_label(const ISP_AWBAlgoTypeDef *a, const ss_image_wb_fix_t *fix, char *buf, size_t len);

/**
 * us-v4.3.1-13: makes a built-in tuning's list one ST's automatic white balance starts with, and
 * turns the algorithm on. Takes out the unmeasured profiles (no reference colour,
 * ss_image_iq_awb_drop_unreferenced), puts the rest in rising colour temperature (ISP_AWB_Init needs
 * their red to blue ratios falling; CamThink's OS04C10 table lists D65, TL84, A, the wrong way
 * round) and sets AWBAlgo.enable (CamThink ship the OS04C10 tuning with it off). Nothing is changed
 * if the list would still fail ST's check; why says why. Returns how many profiles it has, or -1.
 */
int ss_image_iq_awb_auto(ISP_IQParamTypeDef *iq, char *why, size_t why_len);

/**
 * us-v4.3.1-13: the fixed white balance in a tuning: automatic white balance off, the fixed gains
 * and matrix on and equal to one profile's or to a preset's mix. False otherwise (auto, grayscale,
 * gains set by hand).
 */
bool ss_image_iq_manual_fix(const ISP_IQParamTypeDef *iq, ss_image_wb_fix_t *fix);

/**
 * Applies the setting to a built-in scene's tuning (indoor or outdoor; never called for the
 * installer's custom tuning). Anti-flicker goes into the exposure control. A white balance preset
 * turns the automatic white balance off and makes the preset's gains and colour matrix
 * (ss_image_wb_preset) the tuning's fixed ones, as ST's ISP_SetWBRefMode does on a running camera,
 * so they are in force from the first frame (ISP_Start applies them when automatic white balance
 * is off). "auto" turns the automatic white balance on with a list it starts with
 * (ss_image_iq_awb_auto, us-v4.3.1-13). Returns the profile used (the warmer one when mixing), or
 * -1 (auto, or the tuning has none for the preset, in which case the white balance is left as it is).
 */
int ss_image_overlay_iq(ISP_IQParamTypeDef *iq, const ss_image_cfg_t *cfg);

/**
 * us-v4.3.1-12: the white balance profiles the automatic white balance is given. Takes out of the
 * list every profile, before the first free slot, whose reference colour is all zero (never
 * measured), and moves the later ones up, so ST's ISP_AWB_Init no longer refuses the whole tuning
 * for it. On CamThink's IMX335 tuning that is D65 (6500 K), the last one: the list then ends at
 * D50, with CamThink's own numbers for A, TL84 and D50 unchanged. Nothing is done when no profile
 * is unmeasured, or when none would be left. Called only for "auto" on a built-in tuning, never for
 * a preset (the presets keep every profile) or the installer's custom tuning. Returns how many
 * were taken out; dropped gets them as text, for example "D65 (6500 K)" ("" for none).
 */
int ss_image_iq_awb_drop_unreferenced(ISP_IQParamTypeDef *iq, char *dropped, size_t dropped_len);

/**
 * The profile a tuning is fixed on: automatic white balance off, and the fixed gains and colour
 * matrix both on and equal to one profile's. -1 otherwise (auto, grayscale, a custom matrix).
 */
int ss_image_iq_manual_profile(const ISP_IQParamTypeDef *iq);

/**
 * The colour temperature ST's GET /api/v1/isp/awb should show for a tuning whose white balance is
 * fixed (ISP_SVC_Misc_SetWBRefMode's note): the fixed profile's, or the preset's when mixed
 * (ss_image_iq_manual_fix). 0 when it is not fixed.
 */
uint32_t ss_image_iq_note_temp(const ISP_IQParamTypeDef *iq);

/** What the ISP holds now, read by the glue (ss_image_glue_report) from the running camera. */
typedef struct {
    ISP_ISPGainTypeDef gain;   /* ISP_SVC_ISP_GetGain: the gain stage, read back from the hardware */
    bool ccm_on;               /* ISP_SVC_ISP_GetColorConv: the colour matrix is on */
    bool awb_error;            /* ISP_GetStatus is ISP_ERR_AWB: ST's algorithm refused its tuning */
    uint32_t awb_temp;         /* Meta.colorTemp: the algorithm's last estimate */
    uint32_t ref_temp;         /* ISP_GetWBRefMode's manual colour temperature, 0 when none */
} ss_image_isp_now_t;

/**
 * The white balance part of sitesentry.image (awb_enabled, awb_ok, awb_problem, the gains, ccm,
 * the profile and colour temperature, the anti-flicker in use) from the ISP's tuning cache (the
 * structure ST's algorithms read, ISP_SVC_IQParam_Get) and what the ISP holds now.
 */
void ss_image_report_wb(ss_image_report_t *r, const ISP_IQParamTypeDef *iq, const ss_image_isp_now_t *now);

/** ss_image_awb_check on a tuning. */
bool ss_image_iq_awb_check(const ISP_IQParamTypeDef *iq, char *why, size_t why_len);

/** ss_image_pick_profile on a tuning. */
int ss_image_iq_pick_profile(const ISP_IQParamTypeDef *iq, ss_wb_t wb);

#ifdef __cplusplus
}
#endif

#endif /* SS_IMAGE_ISP_H */
