/* SiteSentry fork, host tests only: the MQTT client can load certificates from the camera's flash
 * (not used by instant wake); here there is no flash. */
#ifndef SS_WAKE_SHIM_STORAGE_H
#define SS_WAKE_SHIM_STORAGE_H
#include <sys/stat.h>
#include <stddef.h>
static inline void *flash_lfs_fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }
static inline int flash_lfs_fclose(void *fd) { (void)fd; return -1; }
static inline int flash_lfs_fread(void *fd, void *b, size_t n) { (void)fd; (void)b; (void)n; return -1; }
static inline int flash_lfs_stat(const char *p, struct stat *st) { (void)p; (void)st; return -1; }
#endif
