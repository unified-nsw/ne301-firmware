/**
 * @file ss_venc.h
 * @brief SiteSentry fork (us-v4.3.1-10): live video quality. The H.264 encoder's settings for
 *        "standard" and "hd", the size of its output buffer, the QP-floor ladder (up and back
 *        down) and the encoder's numbers for the portal (sitesentry.video).
 *
 * Bench, 2026-12-01: a still, dim, indoor scene in the portal's live video showed large flat
 * 16x16 blocks across a plain wall. Two things in CamThink's encoder set-up (Custom/Hal/enc.c) can
 * each give that picture, and the camera could not say which one it was:
 *
 *  1. The QP-floor escape. A frame that does not fit the 292 KB output buffer is thrown away and,
 *     with one reference frame, the encoder library forces the next frame to be a key frame with
 *     the rate control unchanged (H264EncApi.c, "After stream buffer overflow"), so every frame
 *     after it overflows too. After 30 in a row CamThink raises the lowest QP the rate control may
 *     use by 8 (25 + 8 = 33, then 41, 49) and keeps it until the encoder is started again.
 *  2. The bit rate. About 1.84 Mbit/s for 1280x720 at 30 frames a second, with a key frame every
 *     second. A dim picture is noisy, and noise that changes every frame costs bits in every
 *     frame, so the rate control raises QP (to about 30 to 36 for moderate sensor noise, measured
 *     with libx264 on the build computer) and the noise and the wall's detail go together.
 *
 * This module (pure: the C library and cJSON only, so it is tested on the build computer in
 * test/venc_test.c) holds the parts enc.c uses: an output buffer that the encoder's worst frame
 * fits, so (1) cannot start; a ladder that steps the floor back down after a long clean run, so a
 * floor raised by a passing problem does not last the whole session; the "hd" setting for (2);
 * and the numbers that show which of the two the camera is in.
 */
#ifndef SS_VENC_H
#define SS_VENC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- the setting (set_video) ---------- */

typedef enum {
    SS_VIDEO_STANDARD = 0,   /* the default: about 2 Mbit/s, for 4G */
    SS_VIDEO_HD = 1,         /* about 4 Mbit/s, the same 1280x720 (see docs/SITESENTRY.md, "Video quality") */
} ss_video_quality_t;

/** "standard" or "hd" */
const char *ss_video_quality_name(ss_video_quality_t q);
/** "standard" or "hd" (exactly, lower case); false for anything else. */
bool ss_video_quality_parse(const char *s, ss_video_quality_t *out);

/**
 * Reads a set_video payload (also the saved copy): "quality": "standard" or "hd", required.
 * Returns false with a reason ("quality must be standard or hd").
 */
bool ss_parse_video(const cJSON *obj, ss_video_quality_t *out, char *reason, size_t reason_len);

/* ---------- the encoder's settings for each ---------- */

/* the encoded picture: pipe 1 as CamThink sets it, the same in both settings (1080p is not built,
 * see docs/SITESENTRY.md) */
#define SS_VENC_WIDTH            1280
#define SS_VENC_HEIGHT           720
#define SS_VENC_FPS              30
#define SS_VENC_STD_BITRATE      2000000u   /* bits a second at 1280x720, 30 fps */
#define SS_VENC_HD_BITRATE       4000000u
/* DECISION: the lowest QP the rate control may use. CamThink had 10: in a still scene the rate
 * control then lowers QP towards 10 and spends the whole second's bits on one key frame (a still
 * 720p key frame at QP 10 to 15 is 0.2 to 0.8 MB with libx264), which is too big for the RTMP send
 * queue and the web page's live view. QP 18 already looks the same as the camera's picture. */
#define SS_VENC_QP_MIN           18
/* DECISION: the highest. CamThink had 51, where a picture is a few flat blocks. At 40 the
 * encoder's worst frame is far below the output buffer (below), so capping cannot bring an
 * overflow back; in a very noisy scene the rate control may go a little over its bit rate
 * instead of turning the picture into blocks. */
#define SS_VENC_QP_MAX           40

typedef struct {
    uint32_t bitrate;      /* bits a second at SS_VENC_WIDTH x SS_VENC_HEIGHT and SS_VENC_FPS */
    uint8_t qp_min;
    uint8_t qp_max;
} ss_venc_profile_t;

void ss_venc_profile(ss_video_quality_t q, ss_venc_profile_t *out);

/**
 * The target bit rate for a picture of w x h at fps: the profile's, scaled by the number of
 * pixels a second (CamThink's own rule was w * h * 2 * fps / 30). 1280x720 at 30 gives the
 * profile's rate exactly. Clamped to the library's 10 kbit/s to 60 Mbit/s.
 */
uint32_t ss_venc_bitrate_for(const ss_venc_profile_t *p, uint32_t w, uint32_t h, uint32_t fps);

/* ---------- the output buffer ---------- */

/*
 * The H.264 standard's limit on one macroblock (ITU-T H.264 A.3.1, item i: at most
 * 128 + RawMbBits bits, RawMbBits = 256 * 8 + 2 * 64 * 8 = 3072 for 8-bit 4:2:0) is 3200 bits,
 * 400 bytes. The encoder (VeriSilicon VC8000NanoE, H1 family) has no I_PCM fallback, so it does not
 * enforce that limit itself, but its own integration guide (section 4.2) recommends an output
 * buffer "equal to encoded picture size", 384 bytes a macroblock; 400 a macroblock is that plus the
 * standard's 16 bytes of headroom. The headroom below covers the SPS, PPS, slice headers and the
 * 8-byte alignment pad enc.c adds after them. Measured with libx264 on the build computer: the
 * worst possible picture (uniform random noise, every pixel independent) is 1.36 MB at QP 10,
 * 0.91 MB at QP 20 and 0.25 MB at QP 41 at 1280x720; a real dim scene at QP 18 is under 0.5 MB.
 */
#define SS_VENC_MB_MAX_BYTES     400u
#define SS_VENC_OUT_HEADROOM     2048u
#define SS_VENC_MBS(w, h)        ((((uint32_t)(w) + 15u) / 16u) * (((uint32_t)(h) + 15u) / 16u))
/* a compile-time constant (for a static buffer): rounded up to 4 KB */
#define SS_VENC_OUT_BYTES(w, h)  (((SS_VENC_MBS(w, h) * SS_VENC_MB_MAX_BYTES + SS_VENC_OUT_HEADROOM) + 4095u) & ~4095u)

/** The output buffer a w x h picture's worst frame fits in (SS_VENC_OUT_BYTES). 1280x720: 1,445,888. */
uint32_t ss_venc_out_buffer_bytes(uint32_t w, uint32_t h);

/* ---------- the QP-floor ladder ---------- */

/*
 * Up, as CamThink's escape: 30 output-buffer overflows in a row raise the floor to
 * (the floor, or the configured QP 25 when there is none) + 8, at most 51. Only overflows count:
 * a raised floor makes frames smaller, which cannot fix a hardware timeout or a bus error, so
 * other failures neither advance nor reset the run.
 *
 * Down (new): CamThink made the floor stick for the whole session because lowering it on the
 * first good frame put the encoder straight back into the setting that had just failed, and the
 * camera lost five hours of video (2026-09-03). Here the floor only comes down after a long clean
 * run (SS_VENC_HOLD_S seconds of frames with no overflow), by half a step (4), and each step down is
 * a probe: if 5 overflows in a row follow it (about 170 ms of video; once a frame overflows, the
 * library makes every following frame overflow the same way, so 5 is certain), the floor goes back
 * to the value that ran clean, and the next probe waits twice as long (up to SS_VENC_HOLD_MAX_S). A
 * probe that runs clean for the hold halves the wait again. A floor at or below the configured
 * minimum QP is no floor.
 *
 * In CamThink's case (a scene whose key frames never fit below the raised floor) this loses at
 * most 5 frames per probe, with probes 1, 2, 4, 8, 16 and then every 32 minutes: under 100 frames
 * in five hours (test/venc_test.c), against half of all frames (every key frame failing 30 times
 * before one gets through) with the old "lower on the first success".
 */
#define SS_VENC_LADDER_RUN       30    /* overflows in a row that raise the floor */
#define SS_VENC_LADDER_STEP_UP   8
#define SS_VENC_LADDER_STEP_DOWN 4
#define SS_VENC_PROBE_RUN        5     /* overflows in a row that end a probe */
#define SS_VENC_HOLD_S           60    /* clean seconds before the first step down */
#define SS_VENC_HOLD_MAX_S       1920  /* 32 minutes */
#define SS_VENC_QP_TOP           51

typedef enum {
    SS_VENC_FRAME_OK = 0,
    SS_VENC_FRAME_OVERFLOW,    /* H264ENC_OUTPUT_BUFFER_OVERFLOW */
    SS_VENC_FRAME_ERROR,       /* anything else (a hardware timeout, a bus error, ...) */
} ss_venc_frame_t;

typedef enum {
    SS_VENC_LADDER_SAME = 0,
    SS_VENC_LADDER_RAISED,     /* 30 overflows in a row: floor up by 8 */
    SS_VENC_LADDER_TOP,        /* 30 overflows in a row at 51: nothing left to try (said once) */
    SS_VENC_LADDER_PROBE,      /* a clean hold: floor down by 4 (or off), a probe */
    SS_VENC_LADDER_BACK,       /* the probe failed: back to the floor that ran clean */
} ss_venc_ladder_event_t;

typedef struct {
    uint8_t base_qp;           /* the configured QP: the first rung is base_qp + 8 */
    uint8_t qp_min;            /* the configured minimum: a floor at or below it is none */
    uint16_t fps;
    uint8_t floor;             /* in force, 0 = none */
    uint8_t good_floor;        /* the floor that ran clean, to go back to when a probe fails */
    bool probing;
    bool top_said;
    uint16_t fail_run;
    uint32_t ok_run;
    uint32_t hold_s;           /* clean seconds the next step down waits for */
    uint32_t overflows, errors, raises, probes, failed_probes;
} ss_venc_ladder_t;

void ss_venc_ladder_init(ss_venc_ladder_t *l, uint8_t base_qp, uint8_t qp_min, uint16_t fps);
/** One encoded frame's outcome. On any event but SAME the floor in force is l->floor. */
ss_venc_ladder_event_t ss_venc_ladder_frame(ss_venc_ladder_t *l, ss_venc_frame_t r);
/** The encoder refused a floor: keep the ladder in step with what is really in force. */
void ss_venc_ladder_set(ss_venc_ladder_t *l, uint8_t floor);

/* ---------- the numbers (sitesentry.video and the camera's log) ---------- */

#define SS_VENC_WINDOW_MS        1000u  /* "the last second" */
#define SS_VENC_STALE_MS         3000u  /* no second ended this long: no frames */

/* ---------- the rate control's clock (9021) ---------- */

/* The rate control counts time in ticks of 1/fps second (frameRateNum = fps, denom 1). CamThink
 * gave it one tick a frame, so at 9 real frames a second it believed 30 and allowed a third of
 * the real budget a frame: QP sat at qp_max under the bitrate target. Now each frame gives it the
 * real time since the last one, in those ticks, carrying the remainder. A gap longer than
 * SS_VENC_RC_GAP_MAX_MS (the pipeline stopped, a stall) counts as that long, so a pause does not
 * hand the next frames a burst of saved-up bits. The first frame after a reset gets 0. */
#define SS_VENC_RC_GAP_MAX_MS    250u

typedef struct {
    bool started;
    uint32_t last_ms;
    uint32_t rem;              /* ms x fps not yet a whole tick (below 1000) */
} ss_venc_clock_t;

void ss_venc_clock_reset(ss_venc_clock_t *c);
uint32_t ss_venc_clock_ticks(ss_venc_clock_t *c, uint32_t now_ms, uint16_t fps);

/* one encoded frame, for the numbers below */
typedef struct {
    uint32_t bytes;
    uint8_t qp;                /* the frame's QP (the rate control's start QP) */
    uint16_t qp_blocks_x10;    /* the encoder's own average over its blocks, times 10; 0 = not known */
    bool intra;                /* a key frame */
    uint32_t enc_us;           /* how long the encode took */
} ss_venc_frame_info_t;

typedef struct {
    uint32_t win_start_ms;
    uint32_t win_frames;
    uint64_t win_bytes;
    uint32_t win_qp_sum;
    /* 9021: P frames apart, the encode time, the last key frame and the camera's own count */
    uint32_t win_p_frames;
    uint64_t win_p_bytes;
    uint32_t win_p_qp_sum;
    uint32_t win_p_qpb_sum;    /* x10, over win_p_qpb_n frames that had it */
    uint32_t win_p_qpb_n;
    uint64_t win_enc_us;
    uint32_t last_el_ms;       /* the length of the second that ended last */
    uint32_t p_bytes;          /* average P frame that second */
    uint16_t p_qp_x10;
    uint16_t p_qpb_x10;        /* 0 = not known */
    uint16_t p_frames;
    uint16_t enc_ms_x10;       /* average encode time that second */
    bool i_have;               /* a key frame since the reset */
    uint32_t i_bytes;
    uint8_t i_qp;
    uint16_t i_qpb_x10;
    bool cam_snap;             /* a camera count was taken */
    bool cam_have;             /* and a second after it */
    uint32_t cam_prev_frames, cam_prev_lost;
    uint16_t cam_fps;          /* frames from the sensor that second */
    uint16_t cam_lost;         /* written over in the camera before anyone took them */
    bool have;                 /* a second has ended since the reset */
    uint32_t pub_ms;           /* when it ended */
    uint32_t kbps;             /* bits a second / 1000, that second */
    uint16_t fps;              /* frames that second */
    uint16_t qp_avg_x10;       /* average frame QP that second, times 10 */
    uint32_t windows;          /* seconds ended since the reset (the log line every 30) */
    uint32_t frames;           /* frames since the reset */
} ss_venc_stats_t;

void ss_venc_stats_reset(ss_venc_stats_t *s, uint32_t now_ms);
/** A frame came out (bytes with SPS and PPS, its QP). True when a second ended just now. */
bool ss_venc_stats_frame(ss_venc_stats_t *s, uint32_t now_ms, uint32_t bytes, uint8_t qp);
/** A frame failed: the second still ends on time. True when a second ended just now. */
bool ss_venc_stats_fail(ss_venc_stats_t *s, uint32_t now_ms);
/* 9021: the same with the frame's type, block QP and encode time (ss_venc_stats_frame is a P frame) */
bool ss_venc_stats_frame_info(ss_venc_stats_t *s, uint32_t now_ms, const ss_venc_frame_info_t *f);
/* call when a second has ended, with the camera's running totals (camera_pipe1_counts) */
void ss_venc_stats_camera(ss_venc_stats_t *s, uint32_t frames_total, uint32_t lost_total);

typedef struct {
    bool running;              /* the encoder is started; nothing below means anything otherwise */
    ss_video_quality_t quality;
    uint16_t width, height;
    uint32_t target_kbps;
    uint8_t qp_min, qp_max;    /* the configured range (before the floor) */
    uint8_t qp_floor;          /* 0 = none */
    bool fresh;                /* a second ended in the last 3 s */
    uint32_t kbps;
    uint16_t fps;
    uint16_t qp_avg_x10;
    uint32_t overflows;        /* since the encoder was started */
    uint32_t errors;           /* other failed frames since then */
    /* 9021 (only when fresh) */
    uint16_t p_frames;
    uint32_t p_bytes;
    uint16_t p_qp_x10, p_qpb_x10;
    uint16_t enc_ms_x10;
    bool i_have;               /* the last key frame (kept while fresh) */
    uint32_t i_bytes;
    uint8_t i_qp;
    uint16_t i_qpb_x10;
    bool cam_have;
    uint16_t cam_fps, cam_lost;
} ss_venc_report_t;

/** Fills the "the last second" part of r from s (fresh, kbps, fps, qp_avg_x10). */
void ss_venc_report_fill(const ss_venc_stats_t *s, uint32_t now_ms, ss_venc_report_t *r);

/**
 * Adds "video": { "quality", "width", "height", "fps", "kbps", "target_kbps", "qp_avg", "qp_min",
 * "qp_max", "qp_floor", "overflows", "errors" } to obj, only while r->running. qp_avg is a number
 * with one decimal, or null when no frame came out in the last 3 seconds (fps and kbps are then 0).
 */
void ss_venc_report_json(cJSON *obj, const ss_venc_report_t *r);

/** The same in one log line: "video hd 1280x720 30 fps 3950 kbit/s (target 4000) qp avg 27.5 ..." */
int ss_venc_report_line(const ss_venc_report_t *r, char *out, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* SS_VENC_H */
