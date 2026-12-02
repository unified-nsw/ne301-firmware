#ifndef _WDG_H
#define _WDG_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "cmsis_os2.h"
#include "dev_manager.h"

#define WDG_IS_USE_IWDG    1

typedef struct {
    bool is_init;
    device_t *dev;
    osThreadId_t wdg_processId;
} wdg_t;

void wdg_register(void);
void wdg_task_change_priority(osPriority_t priority);
/* SiteSentry fork (us-v4.3.1-13, -14): the supervisor feeds it itself on every good pass, and
 * gives wdgTask the rule it feeds by (NULL: stock, every second) */
void wdg_set_gate(bool (*gate)(void));
void wdg_feed(void);
/* SiteSentry fork (us-v4.3.1-15): uptime (ms, low 32 bits) wdgTask last ran its loop, and the
 * task itself (for the breadcrumb that says what kept it from running before a watchdog restart) */
uint32_t wdg_last_run_ms(void);
osThreadId_t wdg_thread(void);

#endif