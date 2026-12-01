/* SiteSentry fork, host tests only (us-v4.3.1-8): the camera's memory pool calls as the C
 * library's (the wake test reads what is held with mallinfo2). */
#ifndef SS_WAKE_SHIM_MEM_H
#define SS_WAKE_SHIM_MEM_H
#include <stdlib.h>
#define hal_mem_alloc_large(n)      malloc(n)
#define hal_mem_calloc_large(n, s)  calloc((n), (s))
#define hal_mem_alloc_fast(n)       malloc(n)
#define hal_mem_calloc_fast(n, s)   calloc((n), (s))
#define hal_mem_realloc_large(p, n) realloc((p), (n))
#define hal_mem_free(p)             free(p)
#endif
