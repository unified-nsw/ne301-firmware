/**
 * @file ss_mp4.h
 * @brief SiteSentry fork: alarm clips. Writes H.264 frames from the camera's video encoder
 *        (Annex B byte stream, as the live view uses) into a standard MP4 file.
 *
 * Pure: the C library only, no RTOS and no hardware, so it is unit tested on the build
 * computer (Custom/Services/SiteSentry/test/clip_test.c) and the files it makes are checked
 * with ffprobe and decoded with ffmpeg there.
 *
 * The file is a plain MP4 with the index first ("fast start"): ftyp, moov, then one mdat with
 * every frame. Phones (Safari and Chrome) start playing such a file from a plain <video> tag
 * before it has all arrived, and seek in it. One video track, no audio. The encoder makes only
 * I and P frames (no B frames), so decode order is display order and no composition offsets
 * are needed.
 *
 * Each frame is converted from Annex B (start codes) to the length-prefixed form MP4 uses.
 * The SPS and PPS go into the avcC box (taken from the clip's first key frame) and are left out
 * of the samples, as are access unit delimiters.
 */
#ifndef SS_MP4_H
#define SS_MP4_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *data;   /* one encoded frame, Annex B */
    uint32_t size;
    uint32_t ts_ms;        /* when it was encoded (any clock in milliseconds) */
    bool key;              /* an IDR frame */
} ss_mp4_frame_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint64_t created_unix; /* seconds since 1970 (0 when the clock is not set) */
} ss_mp4_params_t;

typedef struct {
    uint64_t bytes;        /* size of the whole file */
    uint32_t duration_ms;
    uint32_t samples;
    uint32_t keyframes;
    uint8_t profile;       /* from the SPS: 66 baseline, 77 main, 100 high */
    uint8_t level;         /* from the SPS, times ten (31 is level 3.1) */
} ss_mp4_info_t;

/** Writes len bytes. Returns 0, or a negative number to stop the file. */
typedef int (*ss_mp4_write_fn)(void *ctx, const void *buf, size_t len);

#define SS_MP4_OK            0
#define SS_MP4_ERR_ARGS     (-1)
#define SS_MP4_ERR_NO_KEY   (-2)   /* the first frame is not a key frame */
#define SS_MP4_ERR_NO_PARAMS (-3)  /* no SPS and PPS in the first key frame */
#define SS_MP4_ERR_EMPTY    (-4)   /* no frame had any picture data */
#define SS_MP4_ERR_WRITE    (-5)   /* the write function failed */
#define SS_MP4_ERR_TOO_BIG  (-6)   /* over 4 GB (never on the camera) */

#define SS_MP4_TIMESCALE     90000u   /* the track's clock: 90 kHz, as RTP and most cameras */

/**
 * Writes the MP4. frames[0] must be a key frame carrying SPS and PPS (the camera's encoder
 * puts them before every IDR). A frame with no picture data is left out. Durations come from
 * the frames' ts_ms (each lasts until the next one starts; the last as long as the one before).
 * Returns SS_MP4_OK and fills *info (optional), or one of the errors above.
 */
int ss_mp4_write(const ss_mp4_frame_t *frames, uint32_t count, const ss_mp4_params_t *params,
                 ss_mp4_write_fn write, void *ctx, ss_mp4_info_t *info);

/**
 * The next NAL unit of an Annex B buffer from *pos: sets *nal (after the start code) and
 * *nal_len (trailing zero bytes left out) and moves *pos past it. False when there is none.
 */
bool ss_h264_next_nal(const uint8_t *buf, uint32_t len, uint32_t *pos, const uint8_t **nal, uint32_t *nal_len);

/** The bytes a frame takes in the MP4 (4-byte lengths, SPS, PPS and delimiters left out). */
uint32_t ss_mp4_sample_size(const uint8_t *frame, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* SS_MP4_H */
