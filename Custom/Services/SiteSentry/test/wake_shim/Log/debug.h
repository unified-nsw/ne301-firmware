/* SiteSentry fork, host tests only (us-v4.3.1-8): the camera's log calls, to stderr. Everything
 * the MQTT client and its TLS layer log ends up in the test's output, which wake_e2e.sh searches
 * for the wake key. */
#ifndef SS_WAKE_SHIM_DEBUG_H
#define SS_WAKE_SHIM_DEBUG_H
#include <stdio.h>
#include "Hal/mem.h"
#define SS_SHIM_LOG(lvl, fmt, ...) fprintf(stderr, "[cam " lvl "] " fmt "\n", ##__VA_ARGS__)
#define LOG_LIB_ERROR(fmt, ...) SS_SHIM_LOG("E", fmt, ##__VA_ARGS__)
#define LOG_LIB_WARN(fmt, ...)  SS_SHIM_LOG("W", fmt, ##__VA_ARGS__)
#define LOG_LIB_INFO(fmt, ...)  SS_SHIM_LOG("I", fmt, ##__VA_ARGS__)
#define LOG_LIB_DEBUG(fmt, ...) do { } while (0)
#define LOG_DRV_ERROR(fmt, ...) SS_SHIM_LOG("E", fmt, ##__VA_ARGS__)
#define LOG_DRV_WARN(fmt, ...)  SS_SHIM_LOG("W", fmt, ##__VA_ARGS__)
#define LOG_DRV_INFO(fmt, ...)  SS_SHIM_LOG("I", fmt, ##__VA_ARGS__)
#define LOG_DRV_DEBUG(fmt, ...) do { } while (0)
#endif
