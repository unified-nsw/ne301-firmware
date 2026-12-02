#include "wdg.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "main.h"

#include "common_utils.h"
#include "debug.h"
#include "iwdg.h"
#include "wwdg.h"

extern IWDG_HandleTypeDef hiwdg;
extern WWDG_HandleTypeDef hwwdg;
static wdg_t g_wdg = {0};

static int wdg_flag = 0;
/* SiteSentry fork (us-v4.3.1-14): once the SiteSentry supervisor runs, this task feeds only while
 * the supervisor's rule allows it (stock for the first 2 minutes, then only while the supervisor
 * keeps passing; ss_wdg_feed_ok). 9013 stopped this task feeding at once and left the supervisor
 * the only feeder from the middle of start-up: a supervisor held 16 s restarted the camera with no
 * report, every start (bench, 2 Dec). Until the supervisor starts it feeds as stock. */
static bool (*volatile wdg_gate)(void) = NULL;
static volatile uint32_t wdg_ran_ms;   /* us-v4.3.1-15 */

uint32_t wdg_last_run_ms(void) { return wdg_ran_ms; }
osThreadId_t wdg_thread(void) { return g_wdg.wdg_processId; }

void wdg_set_gate(bool (*gate)(void))
{
    wdg_gate = gate;
}

void wdg_feed(void)
{
    if (wdg_flag == 1) {
    #if WDG_IS_USE_IWDG
        HAL_IWDG_Refresh(&hiwdg);
    #else
        HAL_WWDG_Refresh(&hwwdg);
    #endif
    }
}
const osThreadAttr_t wdgTask_attributes = {
    .name = "wdgTask",
    .priority = (osPriority_t) osPriorityRealtime,
    .stack_size = 4096,
};

static int wdg_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        LOG_SIMPLE("Usage: wdg <start|stop>\r\n");
        return -1;
    }
    if (strcmp(argv[1], "start") == 0) {
        wdg_flag = 1;
    } else if (strcmp(argv[1], "stop") == 0) {
        wdg_flag = 0;
    } else {
        LOG_SIMPLE("Unknown command: %s\r\n", argv[1]);
        return -1;
    }
    return 0;
}

debug_cmd_reg_t wdg_cmd_table[] = {
    {"wdg", "wdg", wdg_cmd},
};

static void wdg_cmd_register(void)
{
    debug_cmdline_register(wdg_cmd_table, sizeof(wdg_cmd_table) / sizeof(wdg_cmd_table[0]));
}

static void wdgProcess(void *argument)
{
    wdg_t *wdg = (wdg_t *)argument;
    wdg->is_init = true;
    wdg_flag = 1;
#if WDG_IS_USE_IWDG
    MX_IWDG_Init();
#else
    MX_WWDG_Init();
#endif
    while (wdg->is_init) {
        wdg_ran_ms = osKernelGetTickCount();   /* us-v4.3.1-15: 1 tick = 1 ms */
        if (wdg_ran_ms == 0) wdg_ran_ms = 1;
        bool (*gate)(void) = wdg_gate;
        if (wdg_flag == 1 && (!gate || gate())) {
        #if WDG_IS_USE_IWDG
            HAL_IWDG_Refresh(&hiwdg);
        #else
            HAL_WWDG_Refresh(&hwwdg);
        #endif
        }
        /* osDelay stays outside the flag check: without it `wdg stop` spun
         * this RT7-priority loop with no yield and starved the whole system
         * for the remaining IWDG window. */
        osDelay(1000);
    }
    wdg->wdg_processId = NULL;  // Thread cleans up its own ID
    osThreadExit();
}

static int wdg_init(void *priv)
{
    LOG_DRV_DEBUG("wdg_init \r\n");
    wdg_t *wdg = (wdg_t *)priv;
    wdg->wdg_processId = osThreadNew(wdgProcess, wdg, &wdgTask_attributes);
    return 0;
}

static int wdg_deinit(void *priv)
{
    wdg_t *wdg = (wdg_t *)priv;

    wdg->is_init = false;
    osDelay(100);
    if (wdg->wdg_processId != NULL && osThreadGetId() != wdg->wdg_processId) {
        osThreadTerminate(wdg->wdg_processId);
        wdg->wdg_processId = NULL;
    }

    return 0;
}

void wdg_register(void)
{
    static dev_ops_t wdg_ops = {
        .init = wdg_init,
        .deinit = wdg_deinit, 
    };
    device_t *dev = hal_mem_alloc_fast(sizeof(device_t));
    g_wdg.dev = dev;
    strcpy(dev->name, WDG_DEVICE_NAME);
    dev->type = DEV_TYPE_MISC;
    dev->ops = &wdg_ops;
    dev->priv_data = &g_wdg;

    device_register(g_wdg.dev);

    driver_cmd_register_callback(WDG_DEVICE_NAME, wdg_cmd_register);
}

void wdg_task_change_priority(osPriority_t priority)
{
    if (g_wdg.wdg_processId == NULL) return;
    osThreadSetPriority(g_wdg.wdg_processId, priority);
}

void wdg_unregister(void)
{
    device_unregister(g_wdg.dev);
    hal_mem_free(g_wdg.dev);
}

