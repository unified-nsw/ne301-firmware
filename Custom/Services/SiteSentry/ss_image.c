/**
 * @file ss_image.c
 * @brief SiteSentry fork (us-v4.3.1-11): image colour and exposure, the pure part. See ss_image.h.
 */
#include "ss_image.h"
#include <string.h>
#include <stdio.h>

/* ---------- names ---------- */

static const char *const k_wb_names[SS_WB_COUNT] = { "auto", "warm", "office", "neutral", "daylight" };
/* DECISION: the colour temperatures Lucas's brief names for each preset */
static const uint32_t k_wb_target[SS_WB_COUNT] = { 0, 2850, 4000, 5000, 6500 };

const char *ss_wb_name(ss_wb_t wb)
{
    return ((unsigned)wb < SS_WB_COUNT) ? k_wb_names[wb] : "auto";
}

bool ss_wb_parse(const char *s, ss_wb_t *out)
{
    if (!s || !out) return false;
    for (int i = 0; i < SS_WB_COUNT; i++) {
        if (strcmp(s, k_wb_names[i]) == 0) { *out = (ss_wb_t)i; return true; }
    }
    return false;
}

uint32_t ss_wb_target_k(ss_wb_t wb)
{
    return ((unsigned)wb < SS_WB_COUNT) ? k_wb_target[wb] : 0;
}

const char *ss_flicker_name(ss_flicker_t f)
{
    return f == SS_FLICKER_50 ? "50" : f == SS_FLICKER_60 ? "60" : "off";
}

bool ss_flicker_parse(const char *s, ss_flicker_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "off") == 0) { *out = SS_FLICKER_OFF; return true; }
    if (strcmp(s, "50") == 0) { *out = SS_FLICKER_50; return true; }
    if (strcmp(s, "60") == 0) { *out = SS_FLICKER_60; return true; }
    return false;
}

uint32_t ss_flicker_hz(ss_flicker_t f)
{
    return f == SS_FLICKER_50 ? 50u : f == SS_FLICKER_60 ? 60u : 0u;
}

const char *ss_scene_name(ss_scene_t s)
{
    return s == SS_SCENE_INDOOR ? "indoor" : "outdoor";
}

bool ss_scene_parse(const char *s, ss_scene_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "indoor") == 0) { *out = SS_SCENE_INDOOR; return true; }
    if (strcmp(s, "outdoor") == 0) { *out = SS_SCENE_OUTDOOR; return true; }
    return false;
}

const char *ss_isp_mode_name(uint32_t isp_mode)
{
    if (isp_mode == (uint32_t)SS_SCENE_OUTDOOR) return "outdoor";
    if (isp_mode == (uint32_t)SS_SCENE_INDOOR) return "indoor";
    if (isp_mode == SS_ISP_MODE_CUSTOM) return "custom";
    return "unknown";
}

void ss_image_defaults(ss_image_cfg_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->wb = SS_WB_AUTO;
    cfg->flicker = SS_IMAGE_FLICKER_DEFAULT;
}

/* ---------- set_image ---------- */

static bool fail_with(char *reason, size_t rlen, const char *why)
{
    if (reason && rlen) snprintf(reason, rlen, "%s", why);
    return false;
}

bool ss_parse_image(const cJSON *obj, ss_image_cmd_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, SS_IMAGE_WHY_NOT_OBJECT);

    /* DECISION: max_exposure ("smooth": cap the exposure so the stream keeps 25 to 30 frames a
     * second) is not built. The OS04C10 runs at a fixed 30 frames a second and the exposure control
     * already stops at 33,266 us, inside one frame, so a cap cannot raise the frame rate; it would
     * only make the picture darker. Refused, with any value, so the portal never thinks it took. */
    if (cJSON_GetObjectItemCaseSensitive(obj, "max_exposure")) {
        return fail_with(reason, rlen, SS_IMAGE_WHY_MAX_EXPOSURE);
    }

    const cJSON *wb = cJSON_GetObjectItemCaseSensitive(obj, "wb");
    if (wb) {
        if (!cJSON_IsString(wb) || !ss_wb_parse(wb->valuestring, &out->wb)) {
            return fail_with(reason, rlen, SS_IMAGE_WHY_WB);
        }
        out->has_wb = true;
    }
    const cJSON *af = cJSON_GetObjectItemCaseSensitive(obj, "anti_flicker");
    if (af) {
        if (!cJSON_IsString(af) || !ss_flicker_parse(af->valuestring, &out->flicker)) {
            return fail_with(reason, rlen, SS_IMAGE_WHY_FLICKER);
        }
        out->has_flicker = true;
    }
    const cJSON *sc = cJSON_GetObjectItemCaseSensitive(obj, "scene");
    if (sc) {
        if (!cJSON_IsString(sc) || !ss_scene_parse(sc->valuestring, &out->scene)) {
            return fail_with(reason, rlen, SS_IMAGE_WHY_SCENE);
        }
        out->has_scene = true;
    }
    if (!out->has_wb && !out->has_flicker && !out->has_scene) {
        return fail_with(reason, rlen, SS_IMAGE_WHY_EMPTY);
    }
    return true;
}

void ss_image_merge(ss_image_cfg_t *cfg, const ss_image_cmd_t *cmd)
{
    if (!cfg || !cmd) return;
    if (cmd->has_wb) { cfg->wb = cmd->wb; cfg->wb_set = true; }
    if (cmd->has_flicker) { cfg->flicker = cmd->flicker; cfg->flicker_set = true; }
}

/* ---------- the copy in NVS ---------- */

size_t ss_image_saved_format(const ss_image_cfg_t *cfg, char *buf, size_t len)
{
    if (!cfg || !buf || len == 0) return 0;
    buf[0] = '\0';
    int n = 0;
    if (cfg->wb_set) {
        n = snprintf(buf, len, "wb=%s", ss_wb_name(cfg->wb));
        if (n < 0 || (size_t)n >= len) { buf[0] = '\0'; return 0; }
    }
    if (cfg->flicker_set) {
        int m = snprintf(buf + n, len - (size_t)n, "%santi_flicker=%s", n ? ";" : "", ss_flicker_name(cfg->flicker));
        if (m < 0 || (size_t)(n + m) >= len) { buf[0] = '\0'; return 0; }
        n += m;
    }
    return (size_t)n;
}

bool ss_image_saved_parse(const char *text, ss_image_cfg_t *out)
{
    if (!out) return false;
    ss_image_defaults(out);
    if (!text) return true;
    bool clean = true;
    const char *p = text;
    while (*p) {
        const char *end = strchr(p, ';');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        char field[40];
        if (n == 0 || n >= sizeof(field)) {
            if (n) clean = false;
        } else {
            memcpy(field, p, n);
            field[n] = '\0';
            char *eq = strchr(field, '=');
            if (!eq) {
                clean = false;
            } else {
                *eq = '\0';
                const char *val = eq + 1;
                if (strcmp(field, "wb") == 0) {
                    ss_wb_t wb;
                    if (ss_wb_parse(val, &wb)) { out->wb = wb; out->wb_set = true; }
                    else clean = false;
                } else if (strcmp(field, "anti_flicker") == 0) {
                    ss_flicker_t f;
                    if (ss_flicker_parse(val, &f)) { out->flicker = f; out->flicker_set = true; }
                    else clean = false;
                } else {
                    clean = false;
                }
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return clean;
}

/* ---------- the tuning's profiles ---------- */

int ss_image_pick_profile(const uint32_t temps[SS_IMAGE_PROFILES], const uint32_t gain_r[SS_IMAGE_PROFILES],
                          const uint32_t gain_g[SS_IMAGE_PROFILES], const uint32_t gain_b[SS_IMAGE_PROFILES],
                          ss_wb_t wb)
{
    uint32_t want = ss_wb_target_k(wb);
    if (!temps || !gain_r || !gain_g || !gain_b || want == 0) return -1;
    int best = -1;
    uint32_t best_d = 0;
    /* as ST's ISP_ListWBRefModes and AWB: the list ends at the first empty slot */
    for (int i = 0; i < SS_IMAGE_PROFILES && temps[i] != 0; i++) {
        if (gain_r[i] == 0 || gain_g[i] == 0 || gain_b[i] == 0) continue;   /* nothing to apply */
        uint32_t d = temps[i] > want ? temps[i] - want : want - temps[i];
        if (best < 0 || d < best_d) { best = i; best_d = d; }
    }
    return best;
}

bool ss_image_awb_check(const uint32_t temps[SS_IMAGE_PROFILES], const uint8_t rgb[SS_IMAGE_PROFILES][3],
                        const char labels[SS_IMAGE_PROFILES][32], char *why, size_t why_len)
{
    if (why && why_len) why[0] = '\0';
    if (!temps || !rgb) return false;
    uint32_t ratio[SS_IMAGE_PROFILES] = { 0 };
    int n = 0;
    for (; n < SS_IMAGE_PROFILES && temps[n] != 0; n++) {
        if (rgb[n][0] == 0 || rgb[n][1] == 0 || rgb[n][2] == 0) {
            if (why && why_len) {
                char label[32];
                snprintf(label, sizeof(label), "%s", (labels && labels[n][0]) ? labels[n] : "?");
                snprintf(why, why_len, "profile %s (%u K) has no reference colour", label, (unsigned)temps[n]);
            }
            return false;
        }
        ratio[n] = (1000u * rgb[n][0]) / rgb[n][2];   /* as ISP_AWB_Init */
    }
    if (n == 0) {
        if (why && why_len) snprintf(why, why_len, "the tuning has no white balance profiles");
        return false;
    }
    for (int i = 0; i + 1 < n; i++) {
        if (ratio[i] <= ratio[i + 1]) {
            if (why && why_len) {
                snprintf(why, why_len, "profiles %d and %d are not in colour order", i, i + 1);
            }
            return false;
        }
    }
    return true;
}

uint32_t ss_image_gain_in_isp(uint32_t gain)
{
    /* isp_services.c, To_Shift_Multiplier then From_Shift_Multiplier */
    uint64_t v = ((uint64_t)gain * 128u) / 100000000u;
    uint32_t shift = 0;
    while (v >= 256u) { v /= 2u; shift++; }
    return (uint32_t)((((uint64_t)1u << shift) * (uint8_t)v * 100000000u) / 128u);
}

/* ---------- the report ---------- */

bool ss_image_exposure_limits_fps(uint32_t exposure_us, uint32_t fps)
{
    if (fps == 0) return false;
    return (uint64_t)exposure_us * fps > 1000000u;
}

void ss_image_report_json(cJSON *st, const ss_image_report_t *r)
{
    if (!st || !r) return;
    cJSON *o = cJSON_CreateObject();
    if (!o) return;
    cJSON_AddStringToObject(o, "isp_mode", ss_isp_mode_name(r->isp_mode));
    if (r->sensor[0]) cJSON_AddStringToObject(o, "sensor", r->sensor);
    cJSON_AddStringToObject(o, "wb", ss_wb_name(r->cfg.wb));
    cJSON_AddStringToObject(o, "anti_flicker", ss_flicker_name(r->cfg.flicker));
    cJSON_AddBoolToObject(o, "running", r->running);
    if (r->running) {
        cJSON_AddStringToObject(o, "awb", r->awb_enabled ? "auto" : "manual");
        cJSON_AddBoolToObject(o, "awb_enabled", r->awb_enabled);
        if (r->awb_enabled) {
            cJSON_AddBoolToObject(o, "awb_ok", r->awb_ok);
            if (!r->awb_ok && r->awb_problem[0]) cJSON_AddStringToObject(o, "awb_problem", r->awb_problem);
        }
        if (r->profile >= 0) cJSON_AddStringToObject(o, "wb_profile", r->profile_label);
        else cJSON_AddNullToObject(o, "wb_profile");
        if (r->color_temp) cJSON_AddNumberToObject(o, "color_temp", r->color_temp);
        else cJSON_AddNullToObject(o, "color_temp");
        if (r->gain_on) {
            cJSON *g = cJSON_CreateArray();
            if (g) {
                /* x1.0 = 1.00, two decimals */
                uint32_t v[3] = { r->gain_r, r->gain_g, r->gain_b };
                for (int i = 0; i < 3; i++) {
                    cJSON_AddItemToArray(g, cJSON_CreateNumber((double)((v[i] + 500000u) / 1000000u) / 100.0));
                }
                cJSON_AddItemToObject(o, "wb_gains", g);
            }
        } else {
            cJSON_AddNullToObject(o, "wb_gains");
        }
        cJSON_AddBoolToObject(o, "ccm", r->ccm_on);
        cJSON_AddStringToObject(o, "anti_flicker_now",
                                r->flicker_hz == 50 ? "50" : r->flicker_hz == 60 ? "60" : "off");
        cJSON_AddNumberToObject(o, "exposure_us", r->exposure_us);
        cJSON_AddNumberToObject(o, "exposure_max_us", r->exposure_max_us);
        cJSON_AddNumberToObject(o, "gain_db", (double)((r->gain_mdb + 50u) / 100u) / 10.0);
        if (r->lux >= 0) cJSON_AddNumberToObject(o, "lux", r->lux);
        else cJSON_AddNullToObject(o, "lux");
        cJSON_AddNumberToObject(o, "sensor_fps", r->sensor_fps);
        cJSON_AddBoolToObject(o, "exposure_limits_fps",
                              ss_image_exposure_limits_fps(r->exposure_us, SS_IMAGE_SENSOR_FPS));
    }
    cJSON_AddItemToObject(st, "image", o);
}

size_t ss_image_report_log(const ss_image_report_t *r, char *buf, size_t len)
{
    if (!r || !buf || len == 0) return 0;
    int n;
    if (!r->running) {
        n = snprintf(buf, len, "image %s, wb %s, anti_flicker %s (camera not running)",
                     ss_isp_mode_name(r->isp_mode), ss_wb_name(r->cfg.wb), ss_flicker_name(r->cfg.flicker));
    } else {
        char wb[64];
        if (r->profile >= 0) {
            snprintf(wb, sizeof(wb), "%s %u K", r->profile_label, (unsigned)r->color_temp);
        } else if (r->awb_enabled && !r->awb_ok) {
            snprintf(wb, sizeof(wb), "not running");
        } else if (r->color_temp) {
            snprintf(wb, sizeof(wb), "%u K", (unsigned)r->color_temp);
        } else {
            snprintf(wb, sizeof(wb), "none");
        }
        n = snprintf(buf, len,
                     "image %s, wb %s (%s, %s), anti_flicker %s, exposure %u us of %u, gain %u.%u dB, "
                     "lux %ld, sensor %u fps, exposure %s the frame rate",
                     ss_isp_mode_name(r->isp_mode), ss_wb_name(r->cfg.wb), r->awb_enabled ? "auto" : "manual", wb,
                     r->flicker_hz == 50 ? "50" : r->flicker_hz == 60 ? "60" : "off",
                     (unsigned)r->exposure_us, (unsigned)r->exposure_max_us,
                     (unsigned)(r->gain_mdb / 1000u), (unsigned)((r->gain_mdb % 1000u) / 100u),
                     (long)r->lux, (unsigned)r->sensor_fps,
                     ss_image_exposure_limits_fps(r->exposure_us, SS_IMAGE_SENSOR_FPS) ? "limits" : "does not limit");
    }
    if (n < 0) { buf[0] = '\0'; return 0; }
    return (size_t)n < len ? (size_t)n : len - 1;
}
