/**
 * @file ss_super_glue.c
 * @brief SiteSentry fork (us-v4.3.1-13): hang recovery on the camera. See ss_super_glue.h and
 *        ss_super.h.
 *
 * The supervisor task runs once a second at high priority and never takes a lock that another
 * task can hold for long (it reads volatile counters only). While all is well it feeds the IWDG;
 * on a stall it writes the hang report to NVS and restarts the camera the way the reboot command
 * does. If it stops itself, or a fault stops the processor, nothing feeds the IWDG and the
 * hardware restarts the camera 16 s later.
 */
#include "ss_super_glue.h"
#include "ss_service.h"
#include "ss_rec_glue.h"
#include "ss_live_glue.h"
#include "ss_wake_glue.h"
#include "wdg.h"
#include "storage.h"
#include "drtc.h"
#include "debug.h"
#include "cmsis_os2.h"
#include "tx_api.h"
#include "Hal/mem.h"
#include "common_utils.h"
#include "u0_module.h"
#include "stm32n6xx_hal.h"
#include "lwip/tcpip.h"
#include "lwip/netif.h"
#include "api_ota_module.h"
#include <string.h>
#include <stdio.h>

#define SUP_STACK          (4 * 1024)
#define SUP_NVS_REPORT     "ss_hang"
#define SUP_NVS_ROW        "ss_supk"
#define SUP_PROBE_EVERY_MS 10000u

static ss_sup_beats_t g_beats;
static volatile uint32_t g_rsr;
static volatile bool g_rsr_known;
static volatile uint8_t g_test;          /* 1: hold the SiteSentry task, 2: the supervisor stops feeding */
static volatile bool g_probe_pending;
static struct tcpip_callback_msg *g_probe_msg;

static struct {
    bool started;
    uint8_t k;                           /* supervisor restarts in a row (NVS) */
    bool k_cleared;
    ss_restart_t pending;                /* last_restart waiting to be reported */
    ss_hang_t report;
    bool have_report;
} g_sup;

static uint8_t sup_stack[SUP_STACK] __attribute__((aligned(32))) IN_PSRAM;

static uint32_t now32(void) { return (uint32_t)rtc_get_uptime_ms(); }

void ss_super_beat(ss_sup_task_t t) { ss_sup_beat(&g_beats, t, now32()); }
void ss_super_busy(ss_sup_task_t t, bool busy) { ss_sup_active(&g_beats, t, busy, now32()); }
bool ss_super_test_hold(void) { return g_test == 1; }

void ss_super_note_reset_flags(uint32_t rsr)
{
    g_rsr = rsr;
    g_rsr_known = true;
}

/* the network probe: runs in lwIP's tcpip thread */
static void probe_cb(void *ctx)
{
    (void)ctx;
    g_probe_pending = false;
    ss_sup_beat(&g_beats, SS_SUP_NETWORK, now32());
}

/* ---------- the report ---------- */

static void stacks(ss_hang_t *h)
{
    static const char *const names[SS_HANG_STACKS] = {
        "sitesentry", "webhook_push", "ss_clip", "ss_rec", "ss_recup", "ss_wake", "encTask", "tcpip_thread"
    };
    osThreadId_t ids[48];
    uint32_t n = osThreadEnumerate(ids, 48);
    int k = 0;
    for (int w = 0; w < SS_HANG_STACKS; w++) {
        for (uint32_t i = 0; i < n; i++) {
            const char *nm = osThreadGetName(ids[i]);
            if (!nm || strcmp(nm, names[w]) != 0) continue;
            TX_THREAD *t = (TX_THREAD *)ids[i];
            snprintf(h->stack_name[k], sizeof(h->stack_name[k]), "%.11s", nm);
#ifdef TX_ENABLE_STACK_CHECKING
            h->stack_free[k] = (uint32_t)((CHAR *)t->tx_thread_stack_highest_ptr - (CHAR *)t->tx_thread_stack_start);
#else
            h->stack_free[k] = (uint32_t)((CHAR *)t->tx_thread_stack_ptr - (CHAR *)t->tx_thread_stack_start);
#endif
            k++;
            break;
        }
    }
}

static void build_report(ss_hang_t *h, ss_restart_t why, const ss_sup_result_t *r)
{
    memset(h, 0, sizeof(*h));
    h->reason = (uint8_t)why;
    h->task = r->verdict == SS_SUP_STALLED ? (uint8_t)r->task : 0xff;
    h->restarts_in_row = (uint8_t)(g_sup.k < 254 ? g_sup.k + 1 : 255);
    h->uptime_s = (uint32_t)(rtc_get_uptime_ms() / 1000u);
    h->stalled_s = r->stalled_ms / 1000u;
    uint32_t total = 0, used = 0;
    if (hal_mem_get_info(&total, &used, MEM_FAST) == 0) h->heap_free = total - used;
    if (hal_mem_get_info(&total, &used, MEM_LARGE) == 0) h->psram_free = total - used;
    stacks(h);
    bool ok = false;
    uint32_t ago = 0;
    if (ss_service_checkin_info(&ok, &ago)) { h->checkin_ok = ok ? 1 : 0; h->checkin_ago_s = ago; }
    else { h->checkin_ok = 0xff; h->checkin_ago_s = 0xffffffffu; }
    uint32_t t = now32();
    bool clips = g_beats.slot[SS_SUP_VIDEO_CLIPS].active, rec = g_beats.slot[SS_SUP_VIDEO_REC].active;
    bool frames = (clips && t - g_beats.slot[SS_SUP_VIDEO_CLIPS].last_ms < 5000u) ||
                  (rec && t - g_beats.slot[SS_SUP_VIDEO_REC].last_ms < 5000u);
    h->enc_running = frames ? 1 : 0;
    h->clips_state = clips ? 1 : 0;
    h->live_state = (uint8_t)ss_live_glue_state();
    h->wake_state = (uint8_t)ss_wake_glue_state();
    h->rec_state = ss_rec_state_code();
    ss_hang_seal(h);
}

static void restart(ss_restart_t why, const ss_sup_result_t *r)
{
    static ss_hang_t h;
    build_report(&h, why, r);
    char d[400];
    ss_hang_detail(&h, d, sizeof(d));
    LOG_SVC_ERROR("SiteSentry supervisor: restarting the camera (%s): %s", ss_restart_name(why), d);
    /* the report first (NVS keeps the old value whole if this is cut), then the count */
    (void)storage_nvs_write(NVS_USER, SUP_NVS_REPORT, &h, sizeof(h));
    uint8_t k = h.restarts_in_row;
    (void)storage_nvs_write(NVS_USER, SUP_NVS_ROW, &k, sizeof(k));
    osDelay(300);   /* let the log line out */
#if ENABLE_U0_MODULE
    u0_module_clear_wakeup_flag();
    u0_module_reset_chip_n6();
#endif
    HAL_NVIC_SystemReset();
}

/* ---------- the task ---------- */

static void sup_task(void *arg)
{
    (void)arg;
    uint32_t contacts = ss_service_contacts();
    uint32_t last_probe = 0;
    ss_sup_ci_t ci;
    memset(&ci, 0, sizeof(ci));
    ci.since_ms = now32();
    wdg_take_over();   /* from now on only this task feeds the watchdog */
    LOG_SVC_INFO("SiteSentry supervisor started (%u restarts in a row before this start)", g_sup.k);
    for (;;) {
        osDelay(1000);
        if (g_test == 2) continue;   /* the console test: stop feeding, the IWDG restarts the camera */
        uint32_t now = now32();

        /* DECISION: a firmware update from the web page stops the camera and keeps the processor
         * busy writing flash for a minute or two: nothing is judged while it runs (its own
         * time-out ends it), and every watched task counts as having made progress */
        if (ota_is_upload_in_progress()) {
            for (int t = 0; t < SS_SUP_TASKS; t++) if (g_beats.slot[t].active) ss_sup_beat(&g_beats, (ss_sup_task_t)t, now);
            ci.since_ms = now;
            wdg_feed();
            continue;
        }

        /* DECISION: the link from lwIP's own flags, read without a lock. Not the communication
         * service's communication_get_current_type(): it asks the Wi-Fi driver under sl_net_mutex
         * with no time-out, the very wait that can freeze the uploads, and the supervisor must
         * never block */
        struct netif *nd = netif_default;
        bool link = nd && netif_is_up(nd) && netif_is_link_up(nd);
        if (link && !g_probe_msg) g_probe_msg = tcpip_callbackmsg_new(probe_cb, NULL);
        ss_sup_active(&g_beats, SS_SUP_NETWORK, link, now);
        if (link && g_probe_msg && !g_probe_pending && now - last_probe >= SUP_PROBE_EVERY_MS) {
            last_probe = now;
            g_probe_pending = true;
            if (tcpip_callbackmsg_trycallback(g_probe_msg) != ERR_OK) g_probe_pending = false;
        }

        uint32_t c = ss_service_contacts();
        bool contact = c != contacts;
        contacts = c;
        bool checkins = ss_service_checkins_on();
        ss_sup_result_t r = ss_sup_check(&g_beats, &ci, now, g_sup.k, checkins, link, contact);

        /* up 30 minutes, and the portal answered (or nothing asks it to): restarts in a row back to 0 */
        if (g_sup.k && !g_sup.k_cleared && now >= SS_SUP_STABLE_MS && (c > 0 || !checkins)) {
            uint8_t zero = 0;
            g_sup.k = 0;
            g_sup.k_cleared = true;
            (void)storage_nvs_write(NVS_USER, SUP_NVS_ROW, &zero, sizeof(zero));
            LOG_SVC_INFO("SiteSentry supervisor: stable for 30 minutes, restarts in a row cleared");
        }

        if (r.verdict == SS_SUP_OK) {
            wdg_feed();
            continue;
        }
        restart(r.verdict == SS_SUP_NO_CHECKIN ? SS_RESTART_NO_CHECKIN : g_test == 1 ? SS_RESTART_TEST : SS_RESTART_STALLED, &r);
    }
}

/* the serial console: sitesentry_stall sitesentry | supervisor (bench test only) */
static int stall_cmd(int argc, char *argv[])
{
    if (argc < 2) { LOG_SIMPLE("Usage: sitesentry_stall <sitesentry|supervisor>\r\n"); return -1; }
    if (strcmp(argv[1], "sitesentry") == 0) g_test = 1;
    else if (strcmp(argv[1], "supervisor") == 0) g_test = 2;
    else { LOG_SIMPLE("Unknown: %s\r\n", argv[1]); return -1; }
    LOG_SIMPLE("SiteSentry: %s test started, the camera restarts by itself\r\n", argv[1]);
    return 0;
}

static debug_cmd_reg_t g_stall_cmds[] = {
    { "sitesentry_stall", "bench test: hold the SiteSentry task, or stop the supervisor", stall_cmd },
};

void ss_super_start(void)
{
    if (g_sup.started) return;
    g_sup.started = true;
    uint8_t k = 0;
    if (storage_nvs_read(NVS_USER, SUP_NVS_ROW, &k, sizeof(k)) == (int)sizeof(k)) g_sup.k = k;
    /* the report from before this start, else an unexpected reset from the flags */
    static ss_hang_t h;
    if (storage_nvs_read(NVS_USER, SUP_NVS_REPORT, &h, sizeof(h)) == (int)sizeof(h) && ss_hang_valid(&h)) {
        g_sup.report = h;
        g_sup.have_report = true;
        g_sup.pending = (ss_restart_t)h.reason;
    } else {
        uint32_t rsr = g_rsr_known ? g_rsr : READ_REG(RCC->RSR);
        g_sup.pending = ss_restart_from_flags((rsr & RCC_RSR_IWDGRSTF) != 0, (rsr & RCC_RSR_WWDGRSTF) != 0,
                                              (rsr & RCC_RSR_BORRSTF) != 0, (rsr & RCC_RSR_LCKRSTF) != 0);
    }
    if (g_sup.pending != SS_RESTART_NONE) LOG_SVC_WARN("SiteSentry: the last restart was unexpected (%s)", ss_restart_name(g_sup.pending));
    ss_super_busy(SS_SUP_SITESENTRY, true);
    debug_cmdline_register(g_stall_cmds, 1);
    osThreadAttr_t a = { .name = "ss_super", .stack_size = SUP_STACK, .stack_mem = sup_stack,
                         .priority = osPriorityHigh };
    if (!osThreadNew(sup_task, NULL, &a)) LOG_SVC_ERROR("SiteSentry supervisor not started (wdgTask keeps feeding the watchdog)");
}

void ss_super_add_to_status(cJSON *st, bool *sent)
{
    if (sent) *sent = false;
    if (!st || g_sup.pending == SS_RESTART_NONE) return;
    cJSON *j = ss_last_restart_json(g_sup.pending, g_sup.have_report ? &g_sup.report : NULL);
    if (!j) return;
    cJSON_AddItemToObject(st, "last_restart", j);
    if (sent) *sent = true;
}

void ss_super_status_done(bool sent)
{
    if (!sent || g_sup.pending == SS_RESTART_NONE) return;
    g_sup.pending = SS_RESTART_NONE;
    if (g_sup.have_report) {
        static ss_hang_t none;
        memset(&none, 0, sizeof(none));
        (void)storage_nvs_write(NVS_USER, SUP_NVS_REPORT, &none, sizeof(none));   /* invalid: cleared */
        g_sup.have_report = false;
    }
}

bool ss_super_has_status(void)
{
    return g_sup.pending != SS_RESTART_NONE;
}
