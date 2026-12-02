/*
 * SiteSentry fork: host-side tests only. FileX (the camera's own copy, Middlewares/ST/filex) on a
 * RAM disk, formatted FAT32 or exFAT, behind the same file calls the camera gives ss_recfs.c
 * (ss_rec_glue.c, through CamThink's sd_file.c). Each write is followed by fx_media_flush, as
 * sd_filex_fwrite does on the camera.
 *
 * Power cuts: the disk's driver counts sector writes; with cut_at set, the disk as it was after
 * exactly that many sector writes is copied aside (a multi-sector write is cut part way), and
 * every later write is thrown away. Opening the copy is the camera starting after the cut.
 */
#ifndef RECFS_FX_H
#define RECFS_FX_H

#include <stdint.h>
#include <stdbool.h>
#include "fx_api.h"
#include "ss_recfs.h"

typedef struct {
    FX_MEDIA media;
    UCHAR cache[512];
    uint8_t *disk;
    uint32_t sectors;
    bool exfat;
    /* power cut */
    uint64_t sector_writes;
    uint64_t cut_at;             /* 0: no cut */
    uint8_t *cut_image;          /* the disk as it was at the cut */
    bool cut_done;
    /* faults */
    bool write_protect;          /* writes refused (a worn card) */
    bool fail_reads;
    bool no_fault_tolerance;     /* RECFS_NO_FT=1: FileX's fault tolerance left off (why the camera turns it on) */
    uint8_t *ft_log;             /* the fault tolerance's buffer (FX_FAULT_TOLERANT_MINIMAL_BUFFER_SIZE) */
} fxdisk_t;

/** Formats a new disk of `mb` megabytes, FAT32 or exFAT, and opens it. */
bool fxdisk_new(fxdisk_t *d, uint32_t mb, bool exfat);
/** Opens a disk image (the copy made at a cut, or a copy of another disk). */
bool fxdisk_open_image(fxdisk_t *d, const uint8_t *image, uint32_t sectors, bool exfat);
void fxdisk_close(fxdisk_t *d);
void fxdisk_free(fxdisk_t *d);
/** The ss_recfs file calls on this disk. */
void fxdisk_ops(fxdisk_t *d, ss_recfs_ops_t *ops);
/** FileX's media check (no repairs): 0 when the FAT, the directories and every file agree. */
unsigned long fxdisk_check(fxdisk_t *d);
/** Copies a file off the disk to the computer (for ffprobe). */
bool fxdisk_export(fxdisk_t *d, const char *path, const char *host_path);

#endif
