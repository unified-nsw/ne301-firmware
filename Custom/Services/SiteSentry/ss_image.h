/**
 * @file ss_image.h
 * @brief SiteSentry fork (us-v4.3.1-11): image colour and exposure. The reply command set_image
 *        (white balance preset, anti-flicker, indoor or outdoor), how a preset is matched to the
 *        sensor tuning's white balance profiles, the copy kept in NVS, the check that finds why
 *        automatic white balance cannot start, and the ISP's numbers for the portal
 *        (sitesentry.image) and the log.
 *
 * Bench, 2026-12-01 (build 9010, OS04C10, office under white LED panels, isp_mode Indoor): a strong
 * warm yellow-orange cast in the live video and photos, the stream at 16 to 17 frames a second,
 * dark corners, and Outdoor looking blurrier. What the code shows (docs/SITESENTRY.md, "Image
 * colour and exposure (9011)"):
 *
 *  - The cast (corrected in us-v4.3.1-13): the bench camera and this build use the OS04C10
 *    (Appli/Makefile: USE_OS04C10_SENSOR). CamThink's OS04C10 tuning (Appli/Core/Inc/
 *    isp_param_conf.h, ISP_IQParamCacheInit_OS04C10) ships with the automatic white balance off and
 *    fixed daylight (D65) gains, so indoors under 4000 K panels the picture is warm; and its profiles
 *    are listed coolest first (D65, TL84, A), which ST's ISP_AWB_Init refuses even when turned on.
 *    us-v4.3.1-11 and -12 analysed and fixed CamThink's IMX335 table, which this build does not use;
 *    us-v4.3.1-13 fixes the OS04C10 one (ss_image_iq_awb_auto, test/awb_test.c).
 *  - The frame rate: the OS04C10 runs at a fixed 30 frames a second (VTS 3150 lines; its
 *    SetFramerate does nothing) and its longest exposure is 33,266 us (OS04C10_EXPOSURE_MAX), inside
 *    one frame. ST's exposure control has no slower frame rate to fall back to, so exposure cannot be
 *    what holds the stream at 16 or 17 (sensor_fps below tells them apart).
 *
 * This module is pure (the C library and cJSON only) so it is tested on the build computer.
 * ss_image_isp.c applies a setting to the ISP's tuning structure; ss_image_glue.c is the camera
 * side (NVS, the ISP, the camera's frames).
 */
#ifndef SS_IMAGE_H
#define SS_IMAGE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- the settings ---------- */

typedef enum {
    SS_WB_AUTO = 0,      /* the tuning's automatic white balance (stock behaviour) */
    SS_WB_WARM,          /* the profile nearest 2850 K (incandescent, warm white LED) */
    SS_WB_OFFICE,        /* nearest 4000 K (fluorescent, neutral white LED panels) */
    SS_WB_NEUTRAL,       /* nearest 5000 K */
    SS_WB_DAYLIGHT,      /* nearest 6500 K (daylight, cool white LED) */
    SS_WB_COUNT
} ss_wb_t;

typedef enum {
    SS_FLICKER_OFF = 0,
    SS_FLICKER_50,       /* mains at 50 Hz: Australia. The default for our cameras */
    SS_FLICKER_60,
} ss_flicker_t;

/* the same numbers as image_config_t.isp_mode (IMAGE_ISP_MODE_OUTDOOR 0, INDOOR 1) */
typedef enum {
    SS_SCENE_OUTDOOR = 0,
    SS_SCENE_INDOOR = 1,
} ss_scene_t;

#define SS_ISP_MODE_CUSTOM          255u   /* IMAGE_ISP_MODE_CUSTOM: the installer's own tuning */
#define SS_IMAGE_FLICKER_DEFAULT    SS_FLICKER_50

const char *ss_wb_name(ss_wb_t wb);                 /* "auto", "warm", "office", "neutral", "daylight" */
bool ss_wb_parse(const char *s, ss_wb_t *out);      /* exactly one of those, lower case */
/** The colour temperature a preset looks for (2850, 4000, 5000, 6500), 0 for auto. */
uint32_t ss_wb_target_k(ss_wb_t wb);

const char *ss_flicker_name(ss_flicker_t f);        /* "off", "50", "60" */
bool ss_flicker_parse(const char *s, ss_flicker_t *out);
uint32_t ss_flicker_hz(ss_flicker_t f);             /* 0, 50, 60: ISP_AntiFlickerTypeDef */

const char *ss_scene_name(ss_scene_t s);            /* "indoor", "outdoor" */
bool ss_scene_parse(const char *s, ss_scene_t *out);
/** image_config_t.isp_mode as a word: "outdoor", "indoor", "custom", or "unknown". */
const char *ss_isp_mode_name(uint32_t isp_mode);

/* what the camera keeps (NVS), with the defaults for a camera that was never sent set_image */
typedef struct {
    ss_wb_t wb;              /* SS_WB_AUTO when never set */
    bool wb_set;
    ss_flicker_t flicker;    /* SS_IMAGE_FLICKER_DEFAULT (50) when never set */
    bool flicker_set;
} ss_image_cfg_t;

void ss_image_defaults(ss_image_cfg_t *cfg);

/* ---------- the command (set_image) ---------- */

typedef struct {
    bool has_wb, has_flicker, has_scene;
    ss_wb_t wb;
    ss_flicker_t flicker;
    ss_scene_t scene;
} ss_image_cmd_t;

/**
 * Reads a set_image payload. Every field is optional; at least one of wb, anti_flicker and scene
 * must be there. max_exposure is refused with any value (it is not built, see SS_IMAGE_WHY_*).
 * Returns false with a reason of at most 63 characters.
 */
bool ss_parse_image(const cJSON *obj, ss_image_cmd_t *out, char *reason, size_t reason_len);

/* the refusals, word for word (docs/PORTAL-CHANGES.md 17) */
#define SS_IMAGE_WHY_NOT_OBJECT    "image settings are not an object"
#define SS_IMAGE_WHY_EMPTY         "set_image needs wb, anti_flicker or scene"
#define SS_IMAGE_WHY_WB            "wb must be auto, warm, office, neutral or daylight"
#define SS_IMAGE_WHY_FLICKER       "anti_flicker must be off, 50 or 60"
#define SS_IMAGE_WHY_SCENE         "scene must be indoor or outdoor"
#define SS_IMAGE_WHY_MAX_EXPOSURE  "max_exposure is not supported on this camera"
#define SS_IMAGE_WHY_CUSTOM        "custom ISP tuning in use: send scene to replace it"
#define SS_IMAGE_WHY_NO_PROFILE    "the tuning has no white balance profile for this"
#define SS_IMAGE_WHY_READ          "the camera's image settings could not be read"
#define SS_IMAGE_WHY_SAVE          "the image settings could not be saved"
#define SS_IMAGE_WHY_SCENE_FAILED  "the scene could not be set"

/** Puts the fields the command carries into *cfg (scene is not part of it: it is isp_mode). */
void ss_image_merge(ss_image_cfg_t *cfg, const ss_image_cmd_t *cmd);

/* ---------- the copy in NVS ---------- */

#define SS_IMAGE_NVS_KEY     "ss_image"
#define SS_IMAGE_SAVED_MAX   64

/**
 * The kept copy as text, only the fields that were set, for example "wb=office;anti_flicker=50",
 * or "" when nothing was ever set. Returns the length (0 also on a too small buffer).
 */
size_t ss_image_saved_format(const ss_image_cfg_t *cfg, char *buf, size_t len);
/**
 * Reads it back. An unknown or damaged field is left at its default (false is returned, so the
 * caller can log it); the other fields still count.
 */
bool ss_image_saved_parse(const char *text, ss_image_cfg_t *out);

/* ---------- the tuning's white balance profiles ---------- */

#define SS_IMAGE_PROFILES    5   /* ISP_AWB_COLORTEMP_REF */

/**
 * The profile a preset uses: the one whose reference colour temperature is nearest the preset's
 * (the first on a tie), among the profiles before the first empty one (temperature 0) that have
 * white balance gains. -1 for auto, or when the tuning has no usable profile.
 */
int ss_image_pick_profile(const uint32_t temps[SS_IMAGE_PROFILES], const uint32_t gain_r[SS_IMAGE_PROFILES],
                          const uint32_t gain_g[SS_IMAGE_PROFILES], const uint32_t gain_b[SS_IMAGE_PROFILES],
                          ss_wb_t wb);

/**
 * The same check ST's automatic white balance makes before it starts (ISP_AWB_Init): every profile
 * before the first empty one needs a reference colour with no zero component, and their red to blue
 * ratios must fall from one profile to the next. Returns true when automatic white balance can
 * start; otherwise false and why, for example "profile D65 (6500 K) has no reference colour".
 */
bool ss_image_awb_check(const uint32_t temps[SS_IMAGE_PROFILES], const uint8_t rgb[SS_IMAGE_PROFILES][3],
                        const char labels[SS_IMAGE_PROFILES][32], char *why, size_t why_len);

/**
 * us-v4.3.1-13: a white balance gain (100000000 = x1.0) as the ISP's gain stage holds it. ST's
 * ISP_SVC_ISP_SetGain writes a shift and a multiplier of 1/128 (To_Shift_Multiplier) and
 * ISP_SVC_ISP_GetGain reads that back, so 2.20 reads back as 2.1875 and 1.81 as 1.8046875. The
 * report compares the gains it reads with this, never with the tuning's numbers as they are.
 */
uint32_t ss_image_gain_in_isp(uint32_t gain);

/* ---------- what the camera reports ---------- */

/* the sensor at 30 frames a second (the OS04C10's fixed rate; the IMX335's too): one frame is 33,333 us */
#define SS_IMAGE_SENSOR_FPS  30u

/** True when an exposure of exposure_us cannot fit one frame at fps (exposure_us * fps > 1 s). */
bool ss_image_exposure_limits_fps(uint32_t exposure_us, uint32_t fps);

typedef struct {
    /* always */
    uint32_t isp_mode;            /* image_config_t.isp_mode */
    ss_image_cfg_t cfg;           /* the kept setting */
    bool running;                 /* the camera delivered a frame in the last 2 seconds */
    /* while running: read from the ISP */
    bool awb_enabled;             /* the tuning in force has its automatic white balance on */
    bool awb_ok;                  /* ... and it can start (ss_image_awb_check) */
    char awb_problem[64];         /* why not, when it cannot */
    int profile;                  /* the profile in force: manual, or auto sitting on one; -1 none */
    char profile_label[32];
    uint32_t color_temp;          /* manual: the profile's; auto: the algorithm's last estimate; 0 none */
    bool gain_on;                 /* the ISP's white balance gain stage is on */
    uint32_t gain_r, gain_g, gain_b;   /* its gains, 100000000 = x1.0 */
    bool ccm_on;                  /* the colour matrix is on */
    uint32_t flicker_hz;          /* the anti-flicker the exposure control is using now */
    uint32_t exposure_us;         /* the sensor's exposure now */
    uint32_t exposure_max_us;     /* the sensor's longest (33,266 us for the OS04C10 at 30 fps, as the IMX335) */
    uint32_t gain_mdb;            /* the sensor's analogue and digital gain, in thousandths of a dB */
    int32_t lux;                  /* ST's estimate of the scene's light, -1 when it has none */
    uint16_t sensor_fps;          /* frames the sensor delivered in the last full second */
    char sensor[12];              /* us-v4.3.1-13: the sensor the camera found, "OS04C10"; "" unknown */
} ss_image_report_t;

/** Adds "image": {...} to the sitesentry block (docs/PORTAL-CHANGES.md 17). */
void ss_image_report_json(cJSON *st, const ss_image_report_t *r);
/** The log line, the same numbers. Returns its length. */
size_t ss_image_report_log(const ss_image_report_t *r, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* SS_IMAGE_H */
