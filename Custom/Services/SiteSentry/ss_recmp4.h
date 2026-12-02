/**
 * @file ss_recmp4.h
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, the MP4 file of a recording and its
 *        side file. Pure (the C library only), tested on the build computer (test/rec_test.c,
 *        and the files it makes are checked with ffprobe, ffmpeg and Chrome).
 *
 * DECISION: on the card a recording is written as it happens, so the index (moov) cannot come
 * first: it is not known until the recording ends, and a 5 minute recording (up to 150 MB) is far
 * too big to hold in memory or to rewrite on the card to move the index to the front. So:
 *
 *   on the card:  ftyp, mdat (written as the frames come, its size patched at the end), moov
 *   uploaded:     ftyp, moov, mdat   (index first: "fast start")
 *
 * The upload is made on the fly from the card file: the camera works out the moov for the
 * upload's layout (the same boxes, only the chunk offsets moved by the moov's size), sends ftyp
 * and moov from memory, then the mdat bytes straight from the card. Nothing is rewritten on the
 * card and the upload has the index first, so iPhone Safari and Android Chrome start playing at
 * once and can seek (the same as the 9004 clips). The card file itself also plays on a computer
 * (moov at the end plays once the whole file is read).
 *
 * Crash safety: beside each .mp4 the camera writes a small side file (.idx): a 512 byte header
 * (size, start time, SPS and PPS) and then 8 bytes per frame (its size, key frame flag and time)
 * and per detection (classes, confidence), appended after each block of frames reaches the card.
 * A recording cut short by a power cut or a pulled card has an mdat with size 0 and no moov; at
 * the next start the camera rebuilds the moov from the side file for every frame that is wholly
 * on the card and appends it (ss_recfs.c): the recording plays up to the cut.
 */
#ifndef SS_RECMP4_H
#define SS_RECMP4_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ss_mp4.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_RECMP4_FTYP_BYTES     32u
#define SS_RECMP4_HEAD_BYTES     40u     /* ftyp and the mdat header: where the frames start on the card */
#define SS_RECMP4_PARAM_MAX      128u
#define SS_RECIDX_HEADER_BYTES   512u
#define SS_RECIDX_REC_BYTES      8u
#define SS_RECIDX_MAGIC          0x58525353u   /* "SSRX" */

/** The frames of one recording, as the moov needs them. Arrays are the caller's. */
typedef struct {
    uint16_t width, height;
    uint32_t created_unix;       /* 0: the camera's clock was not set */
    uint8_t sps[SS_RECMP4_PARAM_MAX];
    uint8_t pps[SS_RECMP4_PARAM_MAX];
    uint16_t sps_len, pps_len;
    uint32_t *sample;            /* MP4 sample size | key frame << 31 */
    uint32_t *ts;                /* ms from the first sample */
    uint32_t count, cap;
    uint64_t payload;            /* sum of the sample sizes: the mdat's contents */
    uint8_t classes;             /* from the detection records */
    uint8_t peak_pct;
} ss_rectrack_t;

void ss_rectrack_init(ss_rectrack_t *t, uint32_t *sample_buf, uint32_t *ts_buf, uint32_t cap);
/** Forgets the samples (keeps the arrays). */
void ss_rectrack_clear(ss_rectrack_t *t);
/** Adds a sample; false when the table is full or the size is 0 or too large. */
bool ss_rectrack_add(ss_rectrack_t *t, uint32_t size, uint32_t ts_ms, bool key);
/** Takes the SPS and PPS from an Annex B key frame; false when it has none. */
bool ss_rectrack_set_params(ss_rectrack_t *t, const uint8_t *frame, uint32_t len);
/** Duration in ms (the last frame as long as the one before). */
uint32_t ss_rectrack_duration_ms(const ss_rectrack_t *t);
/**
 * Keeps only the samples whose bytes are wholly within the first `available` bytes of mdat
 * contents. Returns how many were dropped.
 */
uint32_t ss_rectrack_fit(ss_rectrack_t *t, uint64_t available);

/* ---------- the boxes ---------- */

void ss_recmp4_ftyp(uint8_t out[SS_RECMP4_FTYP_BYTES]);
/** An 8 byte mdat header; size 0 means "to the end of the file" (a recording being written). */
void ss_recmp4_mdat_header(uint8_t out[8], uint32_t size);
/** The moov's size in bytes (0 when the track cannot be written: no samples, no SPS/PPS). */
uint32_t ss_recmp4_moov_size(const ss_rectrack_t *t);
/**
 * Writes the moov, with the frames' bytes starting at payload_offset in the file (40 on the card,
 * 32 + moov + 8 in the upload). One chunk per key frame interval. Returns SS_MP4_OK or an error.
 */
int ss_recmp4_write_moov(const ss_rectrack_t *t, uint32_t payload_offset, ss_mp4_write_fn fn, void *ctx);
/** The upload's size: ftyp, moov, mdat. */
uint64_t ss_recmp4_faststart_size(const ss_rectrack_t *t);
/** ftyp, moov and the mdat header of the upload (the frames' bytes follow from the card). */
int ss_recmp4_write_faststart_head(const ss_rectrack_t *t, ss_mp4_write_fn fn, void *ctx);
/** The size of the upload's head (ftyp, moov and mdat header). */
uint32_t ss_recmp4_faststart_head_size(const ss_rectrack_t *t);

/**
 * One Annex B frame as MP4 sample bytes (4 byte lengths; SPS, PPS and delimiters left out),
 * given to fn piece by piece. Returns the bytes given, or a negative number when fn failed.
 */
int64_t ss_recmp4_emit_avcc(const uint8_t *frame, uint32_t len, ss_mp4_write_fn fn, void *ctx);

/* ---------- the side file (.idx) ---------- */

/** The header: the track's size, time and parameter sets, the recording's key (tag, seq). */
void ss_recidx_header(const ss_rectrack_t *t, uint16_t tag, uint16_t seq, uint8_t out[SS_RECIDX_HEADER_BYTES]);
/** Reads a header back into t (keeps its arrays and clears its samples); false when damaged. */
bool ss_recidx_read_header(const uint8_t in[SS_RECIDX_HEADER_BYTES], ss_rectrack_t *t, uint16_t *tag, uint16_t *seq);
void ss_recidx_sample_record(uint8_t out[8], uint32_t size, uint32_t ts_ms, bool key);
void ss_recidx_detection_record(uint8_t out[8], uint8_t classes, uint8_t peak_pct);
/**
 * Adds the records in buf (len bytes, a whole number of records; a part record at the end is
 * left) to t. Returns false at the first record that cannot be right (the rest is ignored).
 */
bool ss_recidx_read_records(ss_rectrack_t *t, const uint8_t *buf, uint32_t len);

/* little endian and CRC-32 (also used by the journal) */
uint32_t ss_rec_crc32(const uint8_t *p, size_t n);
void ss_rec_put32(uint8_t *p, uint32_t v);
uint32_t ss_rec_get32(const uint8_t *p);
void ss_rec_put16(uint8_t *p, uint16_t v);
uint16_t ss_rec_get16(const uint8_t *p);

#ifdef __cplusplus
}
#endif

#endif /* SS_RECMP4_H */
