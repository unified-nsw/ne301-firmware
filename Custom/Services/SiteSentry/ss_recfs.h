/**
 * @file ss_recfs.h
 * @brief SiteSentry fork (us-v4.3.1-13): Recording mode, everything that touches the SD card's
 *        files: writing a recording, recovering one cut short, the journal, making room, the
 *        card check and reading a recording back for upload.
 *
 * It goes through a small table of file calls (ss_recfs_ops_t), so the same code runs on the
 * camera (ss_rec_glue.c: CamThink's generic_file layer on FileX, where every write is followed by
 * fx_media_flush) and on the build computer against FileX itself on a RAM disk formatted FAT32 or
 * exFAT (test/recfs_test.c), where a power cut is simulated by copying the disk at any moment.
 *
 * Writes: a recording's frames are gathered in a staging buffer and written in whole multiples
 * of 32 KB (SS_RECW_ALIGN), so each write starts on a sector boundary and FileX hands whole
 * sectors to the card with no read-modify-write, and each write ends with one flush of the
 * directory entry and allocation tables (one per write, not per frame). The side file's records
 * follow each data write. Nothing is ever rewritten except the 4 byte mdat size at the end.
 */
#ifndef SS_RECFS_H
#define SS_RECFS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "ss_recmp4.h"
#include "ss_recindex.h"
#include "ss_recmode.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    /* "r", "w" (create or empty), "r+" (read and write an existing file), "a" (append, create) */
    void *(*open)(void *ctx, const char *path, const char *mode);
    int (*close)(void *ctx, void *fd);
    int (*write)(void *ctx, void *fd, const void *buf, uint32_t n);   /* n, or < 0 */
    int (*read)(void *ctx, void *fd, void *buf, uint32_t n);          /* bytes read, or < 0 */
    int (*seek)(void *ctx, void *fd, uint32_t offset);                /* from the start; 0 or < 0 */
    int (*remove)(void *ctx, const char *path);
    int (*rename)(void *ctx, const char *from, const char *to);
    int (*size)(void *ctx, const char *path, uint32_t *out);          /* 0, or < 0 when missing */
    int (*mkdir)(void *ctx, const char *path);
    int (*space)(void *ctx, uint64_t *total, uint64_t *free_b);
} ss_recfs_ops_t;

#define SS_RECW_ALIGN          (32u * 1024u)
#define SS_RECW_FLUSH_AT       (256u * 1024u)    /* write once this much is staged */
#define SS_RECW_STAGE_MIN      (SS_RECW_FLUSH_AT + 2u * SS_RECW_ALIGN)
#define SS_REC_FILE_MAX_BYTES  (160u * 1024u * 1024u)   /* the largest recording file (see the doc) */
/* DECISION (found by the power cut test, recfs_test.c): FileX on its own is not safe against a
 * power cut on FAT32. Its flush writes a file's directory entry before the FAT (a size past the
 * cluster chain), and a directory that grows into a new cluster can be left with a long name
 * running past its last cluster (the whole day's folder unreadable, and FileX's own media check
 * could not repair it). The camera therefore turns on FileX's fault tolerance (sd_file.c): every
 * change to the FAT, the allocation bitmap and the directories is logged on the card first and
 * finished or undone when the card is next opened. With it every cut tested left a card FileX's
 * media check finds whole, on FAT32 and exFAT. Data writes are not logged: what was written
 * before the cut is kept, the frames after the last block are lost (the side file says where). */

/* ---------- writing a recording ---------- */

typedef struct {
    const ss_recfs_ops_t *ops;
    ss_reckey_t key;
    void *mp4;
    void *idx;
    uint8_t *stage;
    uint32_t stage_cap;
    uint32_t staged;
    uint64_t written;            /* bytes of the .mp4 on the card */
    ss_rectrack_t *track;
    uint32_t idx_done;           /* samples whose records are in the side file */
    uint64_t idx_payload;        /* their bytes */
    bool det_pending;
    uint8_t det_classes, det_peak;
    bool failed;
    uint32_t writes;             /* data writes made (for the log and the tests) */
    uint32_t idx_bytes;          /* bytes of the side file written */
} ss_recw_t;

/**
 * Creates the day's folder, the .mp4 and the .idx (header from the track: size, time, SPS and
 * PPS must be set). stage is the caller's buffer, at least SS_RECW_STAGE_MIN bytes. The track's
 * samples are cleared. Returns 0 or < 0.
 */
int ss_recw_open(ss_recw_t *w, const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *track,
                 uint8_t *stage, uint32_t stage_cap);
/** One frame (Annex B), ts from the recording's first frame. 0, 1 when it held no picture, < 0 on error. */
int ss_recw_frame(ss_recw_t *w, const uint8_t *frame, uint32_t len, uint32_t ts_ms, bool key);
/** The recording's classes so far (written to the side file with the next block). */
void ss_recw_detection(ss_recw_t *w, uint8_t classes, uint8_t peak_pct);
/** Writes what is staged in whole 32 KB blocks once SS_RECW_FLUSH_AT is reached (force: all of it). */
int ss_recw_flush(ss_recw_t *w, bool force);
/**
 * Writes the whole 32 KB blocks staged now, however few (the camera calls it once a second, so a
 * quiet scene's low bit rate still reaches the card within about a second). 0 or < 0.
 */
int ss_recw_flush_blocks(ss_recw_t *w);
/**
 * Finishes the file: the rest of the frames, the moov at the end, the mdat's size. Fills *out
 * (duration, bytes as uploaded, size, classes). Returns 0 or < 0 (the files are then left as a
 * recording cut short, for ss_recfs_recover).
 */
int ss_recw_close(ss_recw_t *w, ss_recent_t *out);
/** Closes the files without finishing them (the card failed). */
void ss_recw_abort(ss_recw_t *w);

/* ---------- after a power cut ---------- */

typedef enum {
    SS_RECOVER_OK = 0,           /* already whole (closed before the cut) */
    SS_RECOVER_CUT,              /* finished now: plays up to the cut */
    SS_RECOVER_GONE,             /* nothing usable: its files were removed */
    SS_RECOVER_ERROR,            /* the card could not be read or written: try again later */
} ss_recover_t;

/**
 * Finishes a recording left open (its journal says OPEN). The side file says which frames are
 * wholly on the card; the moov for those is appended and the mdat's size set. *out gets the
 * facts. scratch: at least SS_RECW_STAGE_MIN bytes.
 */
ss_recover_t ss_recfs_recover(const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *track,
                              uint8_t *scratch, uint32_t scratch_cap, ss_recent_t *out);

/** Loads a closed recording's frames for upload; false when its files are missing or damaged. */
bool ss_recfs_load_track(const ss_recfs_ops_t *ops, const ss_reckey_t *key, ss_rectrack_t *track,
                         uint8_t *scratch, uint32_t scratch_cap);
/** Removes a recording's two files. */
void ss_recfs_remove(const ss_recfs_ops_t *ops, const ss_reckey_t *key);

/* ---------- the journal ---------- */

typedef struct {
    bool found;                  /* the card has a journal */
    uint32_t records;
    uint32_t bad;                /* damaged records skipped */
    bool rewrite;                /* worth rewriting (damaged, part record, or grown) */
} ss_recj_load_t;

/** Appends n records (one write). */
int ss_recj_append(const ss_recfs_ops_t *ops, const uint8_t *recs, uint32_t n);
/** Reads the card's journal into ix (cleared first). Returns 0, or < 0 when it could not be read. */
int ss_recj_load(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint8_t *scratch, uint32_t scratch_cap, ss_recj_load_t *st);
/** Rewrites the journal from ix (a new file, then renamed over the old one). */
int ss_recj_rewrite(const ss_recfs_ops_t *ops, const ss_recindex_t *ix, uint8_t *scratch, uint32_t scratch_cap);
/** A card with no journal: makes /rec and the journal with the card's id. */
int ss_recj_start(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint32_t card_id);

/* ---------- the flows the camera runs (ss_rec_glue.c) and the tests run ---------- */

typedef struct {
    ss_recj_load_t load;
    bool new_card;               /* no journal: one was started with new_card_id */
    uint32_t whole;              /* open in the journal but finished before the cut */
    uint32_t recovered;          /* cut short and finished now */
    uint32_t dropped;            /* nothing usable: reported gone */
    uint32_t errors;             /* could not be read or written: left open for next time */
    bool rewritten;
} ss_recboot_t;

/**
 * A card was mounted (at start-up or put in): reads its journal (or starts one with new_card_id),
 * finishes every recording left open by a power cut or a pulled card (journal CLOSE with
 * SS_RECE_CUT, or GONE), and rewrites the journal when it is worth it. Returns 0, or < 0 when the
 * card could not be read.
 */
int ss_recfs_boot(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint32_t new_card_id, ss_rectrack_t *track,
                  uint8_t *scratch, uint32_t scratch_cap, ss_recboot_t *out);
/**
 * Starts a recording: the index entry and the journal's OPEN record first (so a cut from here on
 * is found at the next start), then the files. The track's size, time and parameter sets must be
 * set. Returns 0 or < 0 (the entry is then reported gone).
 */
int ss_recfs_begin(ss_recw_t *w, const ss_recfs_ops_t *ops, ss_recindex_t *ix, const ss_reckey_t *key,
                   ss_rectrack_t *track, uint8_t *stage, uint32_t stage_cap);
/**
 * Ends a recording: finishes the file and appends CLOSE. When the file could not be finished
 * (the card failed), it is recovered as after a power cut, or reported gone (SS_RECGONE_WRITE),
 * or left open for the next mount. *out (optional) gets the entry. Returns 0 when it was kept.
 */
int ss_recfs_end(ss_recw_t *w, ss_recindex_t *ix, ss_recent_t *out);
/** Reports a recording gone (removes its files, journal GONE). */
void ss_recfs_gone(const ss_recfs_ops_t *ops, ss_recindex_t *ix, const ss_reckey_t *key, ss_recgone_t why);

/* ---------- room on the card ---------- */

/** The free space to keep: 5% of the card (DECISION, Lucas's brief), at least 64 MB. */
uint64_t ss_recfs_reserve(uint64_t total);
/**
 * Removes the oldest recordings (not the pinned one, not open ones), each reported gone
 * (journal GONE, SS_RECGONE_OVERWRITTEN), until need_free bytes are free. Returns the number
 * removed, or -1 when there is not enough to remove (the card is full of other files).
 */
int ss_recfs_make_room(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint64_t need_free, const ss_reckey_t *pinned);
/** us-v4.3.1-18: the same with two pins (the upload's and the playback's); either may be NULL. */
int ss_recfs_make_room2(const ss_recfs_ops_t *ops, ss_recindex_t *ix, uint64_t need_free, const ss_reckey_t *pin_a,
                        const ss_reckey_t *pin_b);

/** Checks the card can be written and read back (a 32 KB file in /rec, then removed). */
ss_sd_status_t ss_recfs_probe(const ss_recfs_ops_t *ops, uint8_t *scratch, uint32_t scratch_cap);

/* ---------- reading a recording back for upload (index first) ---------- */

typedef struct {
    const ss_recfs_ops_t *ops;
    void *fd;
    const uint8_t *head;
    uint32_t head_len, head_pos;
    uint64_t payload_left;
    uint64_t total;
} ss_recsrc_t;

/**
 * Opens a loaded track's .mp4 for upload: head (at least ss_recmp4_faststart_head_size bytes)
 * gets ftyp, moov and the mdat header for the upload; the frames follow from the card.
 */
int ss_recsrc_open(ss_recsrc_t *src, const ss_recfs_ops_t *ops, const ss_reckey_t *key, const ss_rectrack_t *track,
                   uint8_t *head, uint32_t head_cap);
/** The next bytes of the upload; 0 at the end, < 0 on a read error. */
int ss_recsrc_read(ss_recsrc_t *src, uint8_t *buf, uint32_t n);
void ss_recsrc_close(ss_recsrc_t *src);

#ifdef __cplusplus
}
#endif

#endif /* SS_RECFS_H */
