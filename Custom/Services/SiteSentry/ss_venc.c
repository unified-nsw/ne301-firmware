/**
 * @file ss_venc.c
 * @brief SiteSentry fork (us-v4.3.1-10): live video quality, the pure part. See ss_venc.h.
 */
#include "ss_venc.h"
#include <string.h>
#include <stdio.h>

/* ---------- the setting ---------- */

const char *ss_video_quality_name(ss_video_quality_t q)
{
    return q == SS_VIDEO_HD ? "hd" : "standard";
}

bool ss_video_quality_parse(const char *s, ss_video_quality_t *out)
{
    if (!s || !out) return false;
    if (strcmp(s, "standard") == 0) { *out = SS_VIDEO_STANDARD; return true; }
    if (strcmp(s, "hd") == 0) { *out = SS_VIDEO_HD; return true; }
    return false;
}

static bool fail_with(char *reason, size_t rlen, const char *why)
{
    if (reason && rlen) snprintf(reason, rlen, "%s", why);
    return false;
}

bool ss_parse_video(const cJSON *obj, ss_video_quality_t *out, char *reason, size_t rlen)
{
    if (!out) return false;
    *out = SS_VIDEO_STANDARD;
    if (!cJSON_IsObject(obj)) return fail_with(reason, rlen, "video settings are not an object");
    const cJSON *q = cJSON_GetObjectItemCaseSensitive(obj, "quality");
    ss_video_quality_t v;
    if (!cJSON_IsString(q) || !ss_video_quality_parse(q->valuestring, &v)) {
        return fail_with(reason, rlen, "quality must be standard or hd");
    }
    *out = v;
    return true;
}

/* ---------- the encoder's settings ---------- */

void ss_venc_profile(ss_video_quality_t q, ss_venc_profile_t *out)
{
    if (!out) return;
    out->bitrate = (q == SS_VIDEO_HD) ? SS_VENC_HD_BITRATE : SS_VENC_STD_BITRATE;
    out->qp_min = SS_VENC_QP_MIN;
    out->qp_max = SS_VENC_QP_MAX;
}

uint32_t ss_venc_bitrate_for(const ss_venc_profile_t *p, uint32_t w, uint32_t h, uint32_t fps)
{
    if (!p || w == 0 || h == 0 || fps == 0) return 0;
    uint64_t r = (uint64_t)p->bitrate * w * h * fps /
                 ((uint64_t)SS_VENC_WIDTH * SS_VENC_HEIGHT * SS_VENC_FPS);
    if (r < 10000u) r = 10000u;            /* the library's limits (H264EncSetRateCtrl) */
    if (r > 60000000u) r = 60000000u;
    return (uint32_t)r;
}

uint32_t ss_venc_out_buffer_bytes(uint32_t w, uint32_t h)
{
    return SS_VENC_OUT_BYTES(w, h);
}

/* ---------- the ladder ---------- */

void ss_venc_ladder_init(ss_venc_ladder_t *l, uint8_t base_qp, uint8_t qp_min, uint16_t fps)
{
    if (!l) return;
    memset(l, 0, sizeof(*l));
    l->base_qp = base_qp;
    l->qp_min = qp_min;
    l->fps = fps ? fps : SS_VENC_FPS;
    l->hold_s = SS_VENC_HOLD_S;
}

static uint32_t hold_frames(const ss_venc_ladder_t *l)
{
    return l->hold_s * l->fps;
}

ss_venc_ladder_event_t ss_venc_ladder_frame(ss_venc_ladder_t *l, ss_venc_frame_t r)
{
    if (!l) return SS_VENC_LADDER_SAME;

    if (r == SS_VENC_FRAME_ERROR) {
        /* not a size problem: neither advances nor resets either run (CamThink's rule) */
        l->errors++;
        return SS_VENC_LADDER_SAME;
    }

    if (r == SS_VENC_FRAME_OK) {
        l->fail_run = 0;
        l->ok_run++;
        if (l->ok_run < hold_frames(l)) return SS_VENC_LADDER_SAME;
        /* the floor in force ran clean for the whole hold */
        if (l->probing) {
            l->probing = false;
            /* a probe that held: the next one need not wait as long */
            l->hold_s /= 2;
            if (l->hold_s < SS_VENC_HOLD_S) l->hold_s = SS_VENC_HOLD_S;
        }
        if (l->floor == 0) {
            l->ok_run = 0;     /* nothing to step down from; keep counting afresh */
            return SS_VENC_LADDER_SAME;
        }
        l->good_floor = l->floor;
        int next = (int)l->floor - SS_VENC_LADDER_STEP_DOWN;
        l->floor = (next <= (int)l->qp_min) ? 0 : (uint8_t)next;
        l->probing = true;
        l->ok_run = 0;
        l->probes++;
        return SS_VENC_LADDER_PROBE;
    }

    /* an output-buffer overflow */
    l->overflows++;
    l->ok_run = 0;
    if (l->fail_run < 0xFFFF) l->fail_run++;

    if (l->probing && l->fail_run >= SS_VENC_PROBE_RUN) {
        /* the lower floor does not fit this scene: back to the one that did, and wait longer */
        l->floor = l->good_floor;
        l->probing = false;
        l->fail_run = 0;
        l->failed_probes++;
        l->hold_s *= 2;
        if (l->hold_s > SS_VENC_HOLD_MAX_S) l->hold_s = SS_VENC_HOLD_MAX_S;
        return SS_VENC_LADDER_BACK;
    }
    if (l->fail_run < SS_VENC_LADDER_RUN) return SS_VENC_LADDER_SAME;

    l->fail_run = 0;
    int next = (int)(l->floor ? l->floor : l->base_qp) + SS_VENC_LADDER_STEP_UP;
    if (next > SS_VENC_QP_TOP) next = SS_VENC_QP_TOP;
    if (next <= (int)l->floor) {
        /* at the top already: say so once, as CamThink did */
        if (l->top_said) return SS_VENC_LADDER_SAME;
        l->top_said = true;
        return SS_VENC_LADDER_TOP;
    }
    l->floor = (uint8_t)next;
    l->good_floor = l->floor;
    l->probing = false;
    l->raises++;
    return SS_VENC_LADDER_RAISED;
}

void ss_venc_ladder_set(ss_venc_ladder_t *l, uint8_t floor)
{
    if (!l) return;
    l->floor = floor;
    l->good_floor = floor;
    l->probing = false;
    l->ok_run = 0;
    l->fail_run = 0;
}

/* ---------- the numbers ---------- */

void ss_venc_stats_reset(ss_venc_stats_t *s, uint32_t now_ms)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->win_start_ms = now_ms;
}

static bool window_tick(ss_venc_stats_t *s, uint32_t now_ms)
{
    uint32_t el = now_ms - s->win_start_ms;   /* wraps safely */
    if (el < SS_VENC_WINDOW_MS) return false;
    s->kbps = (uint32_t)((s->win_bytes * 8u) / el);           /* bits a millisecond = kbit/s */
    s->fps = (uint16_t)(((uint64_t)s->win_frames * 1000u + el / 2) / el);
    s->qp_avg_x10 = s->win_frames ? (uint16_t)((s->win_qp_sum * 10u + s->win_frames / 2) / s->win_frames) : 0;
    s->have = true;
    s->pub_ms = now_ms;
    s->windows++;
    s->win_start_ms = now_ms;
    s->win_frames = 0;
    s->win_bytes = 0;
    s->win_qp_sum = 0;
    return true;
}

bool ss_venc_stats_frame(ss_venc_stats_t *s, uint32_t now_ms, uint32_t bytes, uint8_t qp)
{
    if (!s) return false;
    s->win_frames++;
    s->win_bytes += bytes;
    s->win_qp_sum += qp;
    s->frames++;
    return window_tick(s, now_ms);
}

bool ss_venc_stats_fail(ss_venc_stats_t *s, uint32_t now_ms)
{
    if (!s) return false;
    return window_tick(s, now_ms);
}

void ss_venc_report_fill(const ss_venc_stats_t *s, uint32_t now_ms, ss_venc_report_t *r)
{
    if (!r) return;
    r->fresh = false;
    r->kbps = 0;
    r->fps = 0;
    r->qp_avg_x10 = 0;
    if (!s || !s->have) return;
    if ((uint32_t)(now_ms - s->pub_ms) > SS_VENC_STALE_MS) return;
    r->kbps = s->kbps;
    r->fps = s->fps;
    r->qp_avg_x10 = s->qp_avg_x10;
    r->fresh = s->fps > 0;
}

void ss_venc_report_json(cJSON *obj, const ss_venc_report_t *r)
{
    if (!obj || !r || !r->running) return;
    cJSON *v = cJSON_CreateObject();
    if (!v) return;
    cJSON_AddStringToObject(v, "quality", ss_video_quality_name(r->quality));
    cJSON_AddNumberToObject(v, "width", r->width);
    cJSON_AddNumberToObject(v, "height", r->height);
    cJSON_AddNumberToObject(v, "fps", r->fresh ? r->fps : 0);
    cJSON_AddNumberToObject(v, "kbps", r->fresh ? r->kbps : 0);
    cJSON_AddNumberToObject(v, "target_kbps", r->target_kbps);
    if (r->fresh) cJSON_AddNumberToObject(v, "qp_avg", r->qp_avg_x10 / 10.0);
    else cJSON_AddNullToObject(v, "qp_avg");
    cJSON_AddNumberToObject(v, "qp_min", r->qp_min);
    cJSON_AddNumberToObject(v, "qp_max", r->qp_max);
    cJSON_AddNumberToObject(v, "qp_floor", r->qp_floor);
    cJSON_AddNumberToObject(v, "overflows", r->overflows);
    cJSON_AddNumberToObject(v, "errors", r->errors);
    cJSON_AddItemToObject(obj, "video", v);
}

int ss_venc_report_line(const ss_venc_report_t *r, char *out, size_t n)
{
    if (!out || n == 0) return 0;
    if (!r || !r->running) return snprintf(out, n, "video off");
    char qp[16];
    if (r->fresh) snprintf(qp, sizeof(qp), "%u.%u", (unsigned)(r->qp_avg_x10 / 10), (unsigned)(r->qp_avg_x10 % 10));
    else snprintf(qp, sizeof(qp), "none");
    return snprintf(out, n, "video %s %ux%u %u fps %lu kbit/s (target %lu) qp avg %s, range %u to %u, floor %u, "
                    "overflows %lu, other errors %lu",
                    ss_video_quality_name(r->quality), (unsigned)r->width, (unsigned)r->height,
                    (unsigned)(r->fresh ? r->fps : 0), (unsigned long)(r->fresh ? r->kbps : 0),
                    (unsigned long)r->target_kbps, qp, (unsigned)r->qp_min, (unsigned)r->qp_max,
                    (unsigned)r->qp_floor, (unsigned long)r->overflows, (unsigned long)r->errors);
}
