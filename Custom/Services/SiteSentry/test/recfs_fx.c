/*
 * SiteSentry fork: host-side tests only. See recfs_fx.h. The file calls follow the camera's
 * Custom/Hal/sd_file.c: "w" deletes, creates and opens; every write, delete, rename and mkdir is
 * followed by fx_media_flush.
 */
#include "recfs_fx.h"
#include "fx_fault_tolerant.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VOID _fx_ram_driver(FX_MEDIA *media_ptr);

static void count_or_cut(fxdisk_t *d)
{
    d->sector_writes++;
    if (d->cut_at && !d->cut_done && d->sector_writes == d->cut_at) {
        d->cut_image = (uint8_t *)malloc((size_t)d->sectors * 512u);
        memcpy(d->cut_image, d->disk, (size_t)d->sectors * 512u);
        d->cut_done = true;
    }
}

/* the RAM driver, one sector at a time so a cut can fall inside a multi-sector write */
static VOID cut_driver(FX_MEDIA *m)
{
    fxdisk_t *d = (fxdisk_t *)m->fx_media_reserved_for_user;
    UINT req = m->fx_media_driver_request;
    if (d && d->fail_reads && (req == FX_DRIVER_READ || req == FX_DRIVER_BOOT_READ)) {
        m->fx_media_driver_status = FX_IO_ERROR;
        return;
    }
    if (d && (req == FX_DRIVER_WRITE || req == FX_DRIVER_BOOT_WRITE)) {
        if (d->write_protect) {
            m->fx_media_driver_status = FX_WRITE_PROTECT;
            return;
        }
        if (req == FX_DRIVER_BOOT_WRITE) {
            if (d->cut_done) { m->fx_media_driver_status = FX_SUCCESS; return; }
            _fx_ram_driver(m);
            count_or_cut(d);
            return;
        }
        ULONG first = m->fx_media_driver_logical_sector;
        ULONG n = m->fx_media_driver_sectors;
        UCHAR *buf = m->fx_media_driver_buffer;
        for (ULONG i = 0; i < n; i++) {
            if (!d->cut_done) {
                m->fx_media_driver_logical_sector = first + i;
                m->fx_media_driver_sectors = 1;
                m->fx_media_driver_buffer = buf + (size_t)i * m->fx_media_bytes_per_sector;
                _fx_ram_driver(m);
                count_or_cut(d);
            }
        }
        m->fx_media_driver_logical_sector = first;
        m->fx_media_driver_sectors = n;
        m->fx_media_driver_buffer = buf;
        m->fx_media_driver_status = FX_SUCCESS;
        return;
    }
    _fx_ram_driver(m);
}

static bool open_media(fxdisk_t *d)
{
    memset(&d->media, 0, sizeof(d->media));
    d->media.fx_media_reserved_for_user = (ALIGN_TYPE)(uintptr_t)d;
    UINT s = fx_media_open(&d->media, "SD", cut_driver, d->disk, d->cache, sizeof(d->cache));
    if (s != FX_SUCCESS) return false;
    d->media.fx_media_reserved_for_user = (ALIGN_TYPE)(uintptr_t)d;
    /* as the camera (sd_file.c): FileX's fault tolerance on every card it opens; opening it
     * finishes or undoes whatever change a cut interrupted */
    d->no_fault_tolerance = getenv("RECFS_NO_FT") != NULL;
    if (!d->no_fault_tolerance) {
        if (!d->ft_log) d->ft_log = (uint8_t *)malloc(FX_FAULT_TOLERANT_MINIMAL_BUFFER_SIZE);
        if (!d->ft_log || fx_fault_tolerant_enable(&d->media, d->ft_log, FX_FAULT_TOLERANT_MINIMAL_BUFFER_SIZE) != FX_SUCCESS) return false;
    }
    return true;
}

bool fxdisk_new(fxdisk_t *d, uint32_t mb, bool exfat)
{
    static bool sys = false;
    if (!sys) { fx_system_initialize(); sys = true; }
    memset(d, 0, sizeof(*d));
    d->sectors = mb * 2048u;
    d->exfat = exfat;
    d->disk = (uint8_t *)calloc(d->sectors, 512u);
    if (!d->disk) return false;
    FX_MEDIA tmp;
    memset(&tmp, 0, sizeof(tmp));
    UINT s;
    if (exfat) {
        /* as the camera formats a card (sd_format): one FAT, 128 KB clusters, here 32 KB for a small disk */
        s = fx_media_exFAT_format(&tmp, _fx_ram_driver, d->disk, d->cache, sizeof(d->cache), "SD", 1, 0, d->sectors, 512, 64,
                                  0x1234, 0);
    } else {
        /* FAT32 as a card bought formatted; 512 byte clusters so a small disk still has the 65525
         * clusters FAT32 needs (a 32 GB card has 32 KB clusters) */
        s = fx_media_format(&tmp, _fx_ram_driver, d->disk, d->cache, sizeof(d->cache), "SD", 2, 0, 0, d->sectors, 512, 1, 1, 1);
    }
    if (s != FX_SUCCESS) { printf("format failed %u\n", s); return false; }
    return open_media(d);
}

bool fxdisk_open_image(fxdisk_t *d, const uint8_t *image, uint32_t sectors, bool exfat)
{
    memset(d, 0, sizeof(*d));
    d->sectors = sectors;
    d->exfat = exfat;
    d->disk = (uint8_t *)malloc((size_t)sectors * 512u);
    if (!d->disk) return false;
    memcpy(d->disk, image, (size_t)sectors * 512u);
    return open_media(d);
}

void fxdisk_close(fxdisk_t *d)
{
    if (d->media.fx_media_id) fx_media_close(&d->media);
}

unsigned long fxdisk_check(fxdisk_t *d)
{
    static UCHAR scratch[4u * 1024u * 1024u];
    ULONG errors = 0;
    UINT s = fx_media_check(&d->media, scratch, sizeof(scratch), 0, &errors);
    return s == FX_SUCCESS ? (unsigned long)errors : (0x10000ul | s);
}

void fxdisk_free(fxdisk_t *d)
{
    free(d->disk);
    free(d->cut_image);
    free(d->ft_log);
    d->disk = d->cut_image = d->ft_log = NULL;
}

/* ---------- the file calls ---------- */

static void *op_open(void *ctx, const char *path, const char *mode)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    FX_FILE *f = (FX_FILE *)calloc(1, sizeof(FX_FILE));
    UINT s;
    if (strcmp(mode, "r") == 0) {
        s = fx_file_open(&d->media, f, (CHAR *)path, FX_OPEN_FOR_READ);
    } else if (strcmp(mode, "r+") == 0) {
        s = fx_file_open(&d->media, f, (CHAR *)path, FX_OPEN_FOR_READ | FX_OPEN_FOR_WRITE);
    } else if (strcmp(mode, "w") == 0) {
        (void)fx_file_delete(&d->media, (CHAR *)path);
        s = fx_file_create(&d->media, (CHAR *)path);
        if (s == FX_SUCCESS || s == FX_ALREADY_CREATED) s = fx_file_open(&d->media, f, (CHAR *)path, FX_OPEN_FOR_WRITE);
    } else if (strcmp(mode, "a") == 0) {
        s = fx_file_open(&d->media, f, (CHAR *)path, FX_OPEN_FOR_WRITE);
        if (s != FX_SUCCESS) {
            (void)fx_file_create(&d->media, (CHAR *)path);
            s = fx_file_open(&d->media, f, (CHAR *)path, FX_OPEN_FOR_WRITE);
        }
        if (s == FX_SUCCESS) s = fx_file_seek(f, (ULONG)f->fx_file_current_file_size);
    } else {
        s = FX_NOT_FOUND;
    }
    (void)fx_media_flush(&d->media);
    if (s != FX_SUCCESS) {
        if (getenv("RECFS_DEBUG")) printf("  dbg: open %s %s: FileX 0x%02x\n", path, mode, s);
        free(f);
        return NULL;
    }
    return f;
}

static int op_close(void *ctx, void *fd)
{
    UINT s = fx_file_close((FX_FILE *)fd);
    (void)ctx;
    free(fd);
    return s == FX_SUCCESS ? 0 : -1;
}

static int op_write(void *ctx, void *fd, const void *buf, uint32_t n)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    UINT s = fx_file_write((FX_FILE *)fd, (VOID *)buf, n);
    if (s != FX_SUCCESS) { if (getenv("RECFS_DEBUG")) printf("  dbg: write: FileX 0x%02x\n", s); return -(int)s; }
    s = fx_media_flush(&d->media);
    return s == FX_SUCCESS ? (int)n : -(int)s;
}

static int op_read(void *ctx, void *fd, void *buf, uint32_t n)
{
    ULONG got = 0;
    (void)ctx;
    UINT s = fx_file_read((FX_FILE *)fd, buf, n, &got);
    if (s == FX_END_OF_FILE) return 0;
    return s == FX_SUCCESS ? (int)got : -1;
}

static int op_seek(void *ctx, void *fd, uint32_t off)
{
    (void)ctx;
    return fx_file_seek((FX_FILE *)fd, off) == FX_SUCCESS ? 0 : -1;
}

static int op_remove(void *ctx, const char *path)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    UINT s = fx_file_delete(&d->media, (CHAR *)path);
    (void)fx_media_flush(&d->media);
    return s == FX_SUCCESS ? 0 : -1;
}

static int op_rename(void *ctx, const char *from, const char *to)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    UINT s = fx_file_rename(&d->media, (CHAR *)from, (CHAR *)to);
    (void)fx_media_flush(&d->media);
    return s == FX_SUCCESS ? 0 : -1;
}

static int op_size(void *ctx, const char *path, uint32_t *out)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    UINT attr, y, mo, da, h, mi, se;
    ULONG size = 0;
    UINT s = fx_directory_information_get(&d->media, (CHAR *)path, &attr, &size, &y, &mo, &da, &h, &mi, &se);
    if (s != FX_SUCCESS) return -1;
    if (out) *out = (uint32_t)size;
    return 0;
}

static int op_mkdir(void *ctx, const char *path)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    UINT s = fx_directory_create(&d->media, (CHAR *)path);
    if (s != FX_SUCCESS && s != FX_ALREADY_CREATED && getenv("RECFS_DEBUG")) printf("  dbg: mkdir %s: FileX 0x%02x\n", path, s);
    (void)fx_media_flush(&d->media);
    return (s == FX_SUCCESS || s == FX_ALREADY_CREATED) ? 0 : -1;
}

static int op_space(void *ctx, uint64_t *total, uint64_t *free_b)
{
    fxdisk_t *d = (fxdisk_t *)ctx;
    ULONG64 avail = 0;
    if (d->fail_reads) return -1;
    if (fx_media_extended_space_available(&d->media, &avail) != FX_SUCCESS) return -1;
    if (total) *total = (uint64_t)d->media.fx_media_total_clusters * d->media.fx_media_sectors_per_cluster * d->media.fx_media_bytes_per_sector;
    if (free_b) *free_b = avail;
    return 0;
}

void fxdisk_ops(fxdisk_t *d, ss_recfs_ops_t *o)
{
    memset(o, 0, sizeof(*o));
    o->ctx = d;
    o->open = op_open;
    o->close = op_close;
    o->write = op_write;
    o->read = op_read;
    o->seek = op_seek;
    o->remove = op_remove;
    o->rename = op_rename;
    o->size = op_size;
    o->mkdir = op_mkdir;
    o->space = op_space;
}

bool fxdisk_export(fxdisk_t *d, const char *path, const char *host_path)
{
    ss_recfs_ops_t o;
    fxdisk_ops(d, &o);
    void *fd = op_open(d, path, "r");
    if (!fd) return false;
    FILE *out = fopen(host_path, "wb");
    if (!out) { op_close(d, fd); return false; }
    static uint8_t buf[65536];
    int n;
    while ((n = op_read(d, fd, buf, sizeof(buf))) > 0) fwrite(buf, 1, (size_t)n, out);
    fclose(out);
    op_close(d, fd);
    return n == 0;
}
