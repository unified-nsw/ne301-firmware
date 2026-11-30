/* SiteSentry fork, host tests only: the two RTOS calls the RTMP publisher uses. */
#ifndef SS_HOST_SHIM_CMSIS_OS2_H
#define SS_HOST_SHIM_CMSIS_OS2_H
#include <stdint.h>
#include <time.h>
#include <unistd.h>
static inline uint32_t osKernelGetTickCount(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000u);
}
static inline int osDelay(uint32_t ms) { usleep(ms * 1000u); return 0; }
#endif
