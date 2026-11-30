/* SiteSentry fork, host tests only: the camera's memory pool functions as the C library's. */
#ifndef SS_HOST_SHIM_MEM_H
#define SS_HOST_SHIM_MEM_H
#include <stdlib.h>
#define hal_mem_alloc_large(n)      malloc(n)
#define hal_mem_calloc_large(n, s)  calloc((n), (s))
#define hal_mem_realloc_large(p, n) realloc((p), (n))
#define hal_mem_free(p)             free(p)
#endif
