/**
 * @file ss_super_glue.c
 * @brief SiteSentry fork (us-v4.3.1-13, -14): hang recovery on the camera. See ss_super_glue.h
 *        and ss_super.h.
 *
 * The supervisor task runs once a second at high priority and never takes a lock that another
 * task can hold for long (it reads volatile counters only). While all is well it feeds the IWDG;
 * on a stall it writes the hang report to NVS and restarts the camera the way the reboot command
 * does. 9014: wdgTask also feeds it, as stock for the first 2 minutes and then while the
 * supervisor has passed in the last 30 s, so if the supervisor stops (or a fault stops the
 * processor) the IWDG restarts the camera 30 to 46 s later. Watchdog and fault restarts are
 * counted in NVS at every start; after 2 in a row the camera runs in recovery (see ss_super.h).
 * 9015: the first-pass rule, check-ins never attempted (c), judging in recovery, the slot only
 * confirmed while the SiteSentry task and its check-ins work, "where" for each watched task, the
 * report logged in lines that fit the log, and the breadcrumb in the RTC backup registers.
 */
#include "ss_super_glue.h"
#include "ss_service.h"
#include "ss_version.h"
#include "ss_sdfmt.h"   /* us-v4.3.1-16 */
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
#include "sd_file.h"
#include "device_service.h"
#include "upgrade_manager.h"
#include "ota_header.h"
#include "debug.h"
#include "tx_thread.h"
#include "tx_timer.h"
#include <string.h>
#include <stdio.h>

#define SUP_STACK          (4 * 1024)
#define SUP_NVS_REPORT     "ss_hang"
#define SUP_NVS_ROW        "ss_supk"
#define SUP_NVS_LOOP       "ss_loop"   /* 9014: watchdog and fault restarts in a row */
#define SUP_NVS_ROLLBACK   "ss_rbv"    /* 9014: the version a rollback was last reported for */
#define SUP_PROBE_EVERY_MS 10000u
#define SUP_NVS_FW         "ss_fwv"    /* 9015: the firmware that last started (NVS counts are its own) */
#define SUP_DECIDE_WAIT_MS 3000u       /* 9015: the longest another caller waits for decide() */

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
    uint8_t loop;                        /* 9014: watchdog and fault restarts in a row (NVS) */
    uint32_t loop_from;                  /* uptime the 10 clean minutes are counted from */
    bool start_fault;                    /* this start followed a watchdog or fault restart */
    uint32_t rsr;                        /* 9014: this start's reset flags */
    bool rollback;                       /* 9014: a rollback waiting to be reported */
    uint8_t rb_from[16], rb_to[16];
    bool slot_done;
} g_sup;

/* 9014: decided once, by whichever comes first: the SD task's boot mount or the service start */
static volatile int g_decided;           /* 0 not yet, 1 deciding, 2 done */
static volatile bool g_recovery;
static volatile bool g_supervised;       /* the supervisor rules the watchdog (not in recovery) */
static volatile uint32_t g_last_pass;

static uint8_t sup_stack[SUP_STACK] __attribute__((aligned(32))) IN_PSRAM;

static uint32_t now32(void) { return (uint32_t)rtc_get_uptime_ms(); }

/* 9015: where each watched task is (a string constant), and since when */
static const char *volatile g_where[SS_SUP_TASKS];
static volatile uint32_t g_where_ms[SS_SUP_TASKS];
static char g_crumb_text[400];           /* 9015: what the breadcrumb said at this start ("" none) */
static ss_crumb_t g_crumb;               /* us-v4.3.1-17: the breadcrumb read at this start */
static volatile bool g_web_blocked;      /* us-v4.3.1-17: the last start died from a fault in web_server */
extern volatile uint32_t rtos2_bad_mutex_count, rtos2_bad_mutex_ptr, rtos2_bad_mutex_caller;   /* cmsis_os2.c */

void ss_super_where(ss_sup_task_t t, const char *where)
{
    if (t >= SS_SUP_TASKS || g_where[t] == where) return;
    g_where_ms[t] = now32();
    g_where[t] = where;
}

const char *ss_super_where_now(ss_sup_task_t t, uint32_t *for_s)
{
    if (t >= SS_SUP_TASKS) return NULL;
    const char *w = g_where[t];
    if (for_s) *for_s = (now32() - g_where_ms[t]) / 1000u;
    return w;
}

void ss_super_beat(ss_sup_task_t t) { ss_sup_beat(&g_beats, t, now32()); }
void ss_super_busy(ss_sup_task_t t, bool busy) { ss_sup_active(&g_beats, t, busy, now32()); }
bool ss_super_test_hold(void) { return g_test == 1; }
bool ss_super_recovery(void) { return g_recovery; }
static bool sup_gate(void) { return ss_wdg_feed_ok(now32(), g_supervised, g_last_pass); }

static void crumb_load(void);   /* us-v4.3.1-17, below */
static void crumb_text(ss_restart_t why);

/* why this start happened, the restart count, the recovery state: once per start */
static void decide(void)
{
    /* us-v4.3.1-17: 9014 to 9016 took the turn with an exchange that wrote 1 over "done" (2), so
     * every call after the first waited (9014 for ever, 9015 and 9016 3 s each, with the warning)
     * and the next caller found 1 again. Done is now final: it returns at once, and only the
     * first caller moves 0 to 1 (ss_decide_turn, tested in super_test). */
    int turn = ss_decide_turn(&g_decided);
    if (turn == SS_DECIDE_DONE) return;
    if (turn == SS_DECIDE_WAIT) {
        /* another caller is deciding: wait a bounded time (9014 waited for ever) */
        for (uint32_t waited = 0; g_decided != 2 && waited < SUP_DECIDE_WAIT_MS; waited += 5) osDelay(5);
        if (g_decided != 2) LOG_SVC_WARN("SiteSentry: the restart count was not read within %u ms", SUP_DECIDE_WAIT_MS);
        return;
    }
    g_sup.rsr = g_rsr_known ? g_rsr : READ_REG(RCC->RSR);   /* main.c clears them only at the end of start-up */
    /* 9015: the counts and the report in NVS belong to the firmware that wrote them. After an
     * update, or a rollback and an update again, an older build's restarts in a row and its report
     * are not this firmware's: they start from 0 (the report is dropped, the flags still count) */
    char fw[16] = {0}, saved[16] = {0};
    strncpy(fw, SITESENTRY_FW_VERSION, sizeof(fw) - 1);
    bool new_fw = storage_nvs_read(NVS_USER, SUP_NVS_FW, saved, sizeof(saved)) != (int)sizeof(saved) ||
                  memcmp(saved, fw, sizeof(fw)) != 0;
    if (new_fw) {
        uint8_t zero = 0;
        static ss_hang_t none;
        memset(&none, 0, sizeof(none));
        (void)storage_nvs_write(NVS_USER, SUP_NVS_ROW, &zero, sizeof(zero));
        (void)storage_nvs_write(NVS_USER, SUP_NVS_LOOP, &zero, sizeof(zero));
        (void)storage_nvs_write(NVS_USER, SUP_NVS_REPORT, &none, sizeof(none));
        (void)storage_nvs_write(NVS_USER, SUP_NVS_FW, fw, sizeof(fw));
    }
    uint8_t k = 0;
    if (storage_nvs_read(NVS_USER, SUP_NVS_ROW, &k, sizeof(k)) == (int)sizeof(k)) g_sup.k = k;
    /* the report from before this start, else an unexpected reset from the flags (main.c clears
     * them only at the end of start-up, so they are still there for the SD task) */
    static ss_hang_t h;
    if (storage_nvs_read(NVS_USER, SUP_NVS_REPORT, &h, sizeof(h)) == (int)sizeof(h) && ss_hang_valid(&h)) {
        g_sup.report = h;
        g_sup.have_report = true;
        g_sup.pending = (ss_restart_t)h.reason;
    } else {
        /* 9014: a power-on sets the brown-out flag too; 9013 called every power-on a brown-out */
        g_sup.pending = ss_restart_from_rsr(g_sup.rsr);
    }
    /* 9014: FSBL went back to this firmware from a newer one that did not stay up */
    uint8_t from[16], to[16], seen[16];
    if (get_rollback_info(FIRMWARE_APP, from, to)) {
        if (storage_nvs_read(NVS_USER, SUP_NVS_ROLLBACK, seen, sizeof(seen)) != (int)sizeof(seen) || memcmp(seen, from, sizeof(seen)) != 0) {
            memcpy(g_sup.rb_from, from, sizeof(from));
            memcpy(g_sup.rb_to, to, sizeof(to));
            g_sup.rollback = true;
        }
    }
    /* us-v4.3.1-17: the fault handlers restart at once (a software reset), so the breadcrumb, not
     * the reset flags, says a fault ended the last start; it counts toward recovery like the
     * watchdog. A fault in web_server also closes the SiteSentry web endpoints for this start. */
    crumb_load();
    if (!g_sup.have_report) g_sup.pending = ss_restart_with_crumb(g_sup.pending, &g_crumb);
    g_web_blocked = g_sup.pending == SS_RESTART_FAULT && ss_crumb_fault_in(&g_crumb, "web_server");
    crumb_text(g_sup.have_report ? SS_RESTART_NONE : g_sup.pending);   /* 9015 */
    uint8_t loop = 0;
    if (storage_nvs_read(NVS_USER, SUP_NVS_LOOP, &loop, sizeof(loop)) != (int)sizeof(loop)) loop = 0;
    uint8_t next = ss_loop_count_after_start(loop, g_sup.pending);
    g_sup.start_fault = next != loop;
    if (next != loop) (void)storage_nvs_write(NVS_USER, SUP_NVS_LOOP, &next, sizeof(next));
    g_sup.loop = next;
    g_recovery = ss_loop_recovery(next);
    __atomic_store_n(&g_decided, 2, __ATOMIC_RELEASE);
}

/* sd_file.c: the card is not mounted in recovery */
bool sd_mount_held(void)
{
    decide();
    return g_recovery;
}

/* sd_file.c: a card mount, its recovery after a cut, or a format */
void sd_card_busy(bool busy) { ss_sup_card(&g_beats, busy, now32()); }

bool ss_super_start_was_fault(void)
{
    decide();
    return g_sup.start_fault;
}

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

/* us-v4.3.1-20: osThreadEnumerate lists tasks in the order they were created and stops at the
 * array's size; 9019's 48 left out the last ones started (ss_play, ss_wake) */
#define SS_THREADS_MAX 128u

static void stacks(ss_hang_t *h)
{
    static const char *const names[SS_HANG_STACKS] = {
        "sitesentry", "webhook_push", "ss_clip", "ss_rec", "ss_recup", "ss_wake", "encTask", "tcpip_thread",
        "web_server"   /* us-v4.3.1-17 */
    };
    static osThreadId_t ids[SS_THREADS_MAX];   /* the supervisor's task only */
    uint32_t n = osThreadEnumerate(ids, SS_THREADS_MAX);
    int k = 0;
    for (int w = 0; w < SS_HANG_STACKS; w++) {
        for (uint32_t i = 0; i < n; i++) {
            const char *nm = osThreadGetName(ids[i]);
            if (!nm || strcmp(nm, names[w]) != 0) continue;
            TX_THREAD *t = (TX_THREAD *)ids[i];
            snprintf(h->stack_name[k], sizeof(h->stack_name[k]), "%.11s", nm);
            h->stack_free[k] = ss_super_stack_free(t);
            k++;
            break;
        }
    }
}

/* us-v4.3.1-17: the least free stack a task has had since it started (its high-water mark): the
 * untouched fill words from the bottom (ThreadX fills a new stack with 0xEF) */
uint32_t ss_super_stack_free(void *thread)
{
    TX_THREAD *t = (TX_THREAD *)thread;
    if (!t || !t->tx_thread_stack_start || !t->tx_thread_stack_size) return 0;
    const ULONG *p = (const ULONG *)t->tx_thread_stack_start;
    ULONG n = t->tx_thread_stack_size / sizeof(ULONG), i = 0;
    while (i < n && p[i] == 0xEFEFEFEFUL) i++;
    return (uint32_t)(i * sizeof(ULONG));
}

uint32_t ss_super_web_stack_free(void)
{
    static osThreadId_t ids[SS_THREADS_MAX];   /* the SiteSentry task only (its check-in) */
    uint32_t n = osThreadEnumerate(ids, SS_THREADS_MAX);
    for (uint32_t i = 0; i < n; i++) {
        const char *nm = osThreadGetName(ids[i]);
        if (nm && strcmp(nm, "web_server") == 0) return ss_super_stack_free(ids[i]);
    }
    return 0;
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
    /* 9015: where the stalled task was (the SiteSentry task's for (c)), who held the SiteSentry
     * lock, and how long since the SiteSentry task last passed */
    ss_sup_task_t wt = r->verdict == SS_SUP_STALLED ? r->task : SS_SUP_SITESENTRY;
    uint32_t wfor = 0;
    const char *w = ss_super_where_now(wt, &wfor);
    if (w) {
        strncpy(h->where, w, sizeof(h->where) - 1);
        h->where_s = wfor;
    }
    ss_service_lock_holder(h->holder, sizeof(h->holder));
    h->holder_s = g_beats.slot[SS_SUP_SITESENTRY].beaten ? (t - g_beats.slot[SS_SUP_SITESENTRY].last_ms) / 1000u : 0xffffffffu;
    ss_hang_seal(h);
}

static void restart(ss_restart_t why, const ss_sup_result_t *r)
{
    static ss_hang_t h;
    wdg_feed();   /* 9014: the report, the NVS writes and the U0 get the whole 16 s */
    /* 9014: a card operation stuck when the camera restarts: the card is left alone next start */
    uint32_t stuck = sd_card_stuck_ms();
    if (stuck) {
        sd_leave_alone_next_start();
        LOG_SVC_ERROR("SiteSentry supervisor: an SD card operation has been stuck %lu s; the card is left alone after the restart", (unsigned long)(stuck / 1000u));
    }
    build_report(&h, why, r);
    static char d[600];
    ss_hang_detail(&h, d, sizeof(d));
    /* 9015: the log keeps 256 bytes of a line (debug.c LOG_LINE_MAX): 9014's one line lost the
     * second half of the report, so it goes out in pieces, cut at "; " */
    LOG_SVC_ERROR("SiteSentry supervisor: restarting the camera (%s)", ss_restart_name(why));
    for (size_t at = 0, len = strlen(d); at < len;) {
        size_t take = len - at;
        if (take > 180) {
            take = 180;
            for (size_t i = 180; i > 60; i--) if (d[at + i] == ';') { take = i + 1; break; }
        }
        LOG_SVC_ERROR("SiteSentry supervisor: %.*s", (int)take, d + at);
        at += take;
        while (at < len && d[at] == ' ') at++;
    }
    /* the report first (NVS keeps the old value whole if this is cut), then the count */
    (void)storage_nvs_write(NVS_USER, SUP_NVS_REPORT, &h, sizeof(h));
    uint8_t k = h.restarts_in_row;
    (void)storage_nvs_write(NVS_USER, SUP_NVS_ROW, &k, sizeof(k));
    /* 9015: let the log lines reach the file (2 s at most: never blocks the restart) */
    for (int i = 0; i < 20 && debug_log_pending(); i++) osDelay(100);
    osDelay(100);
#if ENABLE_U0_MODULE
    u0_module_clear_wakeup_flag();
    u0_module_reset_chip_n6();
#endif
    HAL_NVIC_SystemReset();
}

/* ---------- 9015: the breadcrumb in the RTC backup registers (TAMP BKP20R to BKP31R) ----------
 * The IWDG restarts the camera when wdgTask (Normal priority once started) has not run for 16 s,
 * or when a fault handler spins. The log cannot say which: its writer runs at Low priority and
 * loses the last seconds. A ThreadX timer (the timer thread is the highest priority, so it runs
 * while tasks starve) writes once a second what it sees; the fault handlers write what stopped
 * the processor. The backup registers survive the IWDG and software resets. */

static volatile uint32_t *const g_bkp = &TAMP->BKP12R;
/* words 0 to 11 in BKP20R to BKP31R (9015's place), 12 to 19 in BKP12R to BKP19R (us-v4.3.1-17) */
static volatile uint32_t *bkp_word(uint32_t i) { return i < 12u ? &g_bkp[8u + i] : &g_bkp[i - 12u]; }
static TX_TIMER g_crumb_timer;
static volatile uint32_t g_crumb_sup_s;
static volatile bool g_crumb_fault;

static void crumb_put(uint32_t i, uint32_t v) { *bkp_word(i) = v; }

static void crumb_timer_cb(ULONG arg)
{
    (void)arg;
    if (g_crumb_fault) return;   /* a fault handler wrote it: keep that */
    uint32_t now = (uint32_t)tx_time_get();   /* 1 tick = 1 ms */
    uint32_t wdg_ms = wdg_last_run_ms();
    crumb_put(1, now / 1000u);
    crumb_put(2, wdg_ms / 1000u);
    crumb_put(3, g_crumb_sup_s);
    uint32_t late_s = wdg_ms && now - wdg_ms > 2000u ? (now - wdg_ms) / 1000u : 0;
    uint32_t name[4] = {0, 0, 0, 0};
    uint32_t info = 0;
    if (late_s) {
        /* wdgTask is late: the best placed ready task at or above its priority kept it out */
        TX_THREAD *wdg = (TX_THREAD *)wdg_thread();
        TX_THREAD *self = tx_thread_identify();
        UINT wprio = wdg ? wdg->tx_thread_priority : 32u;
        TX_THREAD *best = NULL;
        TX_THREAD *t = _tx_thread_created_ptr;
        for (ULONG i = 0; t && i < _tx_thread_created_count; i++, t = t->tx_thread_created_next) {
            if (t == wdg || t == self || t->tx_thread_state != TX_READY || t->tx_thread_priority > wprio) continue;
            if (!best || t->tx_thread_priority < best->tx_thread_priority) best = t;
        }
        if (best && best->tx_thread_name) strncpy((char *)name, best->tx_thread_name, sizeof(name));
        info = (best ? (best->tx_thread_priority & 0xffu) : 0u) | ((late_s > 255u ? 255u : late_s) << 8);
    }
    for (int i = 0; i < 4; i++) crumb_put(4u + (uint32_t)i, name[i]);
    crumb_put(8, info);
    crumb_put(0, SS_CRUMB_MAGIC);
}

/* stm32n6xx_it.c: the fault handlers call this, then restart the camera at once (us-v4.3.1-17:
 * 9015 and 9016 spun until the IWDG, 16 s) */
void ss_crumb_fault(uint32_t kind, uint32_t exc_return, uint32_t entry_sp)
{
    g_crumb_fault = true;
    uint32_t pc = 0, lr = 0, r[5] = {0, 0, 0, 0, 0};
    uint32_t sp = (exc_return & 4u) ? __get_PSP() : entry_sp;
    bool ram = (sp >= 0x34000000u && sp < 0x34200000u - 32u) || (sp >= 0x90000000u && sp < 0x94000000u - 32u);
    if (ram && (sp & 3u) == 0) {
        const volatile uint32_t *f = (const volatile uint32_t *)sp;
        for (int i = 0; i < 5; i++) r[i] = f[i];   /* r0 r1 r2 r3 r12 */
        lr = f[5];
        pc = f[6];
    }
    uint32_t name[4] = {0, 0, 0, 0};
    TX_THREAD *cur = _tx_thread_current_ptr;
    if (cur && cur->tx_thread_name) strncpy((char *)name, cur->tx_thread_name, sizeof(name));
    crumb_put(1, (uint32_t)tx_time_get() / 1000u);
    crumb_put(2, wdg_last_run_ms() / 1000u);
    crumb_put(3, g_crumb_sup_s);
    for (int i = 0; i < 4; i++) crumb_put(4u + (uint32_t)i, name[i]);
    crumb_put(8, (1u << 24) | ((kind & 0xffu) << 16));
    crumb_put(9, SCB->CFSR);
    crumb_put(10, pc);
    crumb_put(11, lr);
    crumb_put(12, SCB->BFAR);
    crumb_put(13, SCB->MMFAR);
    crumb_put(14, SCB->HFSR);
    for (uint32_t i = 0; i < 5u; i++) crumb_put(15u + i, r[i]);
    crumb_put(0, SS_CRUMB_MAGIC);
    __DSB();
}

/* at the start (decide): what the last start left, kept as text when this start followed a
 * watchdog or lock-up restart; then the registers are cleared for this start */
static void crumb_load(void)
{
    HAL_PWR_EnableBkUpAccess();
    uint32_t w[SS_CRUMB_WORDS];
    for (uint32_t i = 0; i < SS_CRUMB_WORDS; i++) w[i] = *bkp_word(i);
    ss_crumb_from_words(&g_crumb, w);
    /* 9016 and older left BKP12R to BKP19R alone: a 9016 breadcrumb has no registers there */
    for (uint32_t i = 0; i < SS_CRUMB_WORDS; i++) *bkp_word(i) = 0;
}

static void crumb_text(ss_restart_t why)
{
    g_crumb_text[0] = '\0';
    if ((why == SS_RESTART_WATCHDOG || why == SS_RESTART_LOCKUP || why == SS_RESTART_FAULT) && ss_crumb_valid(&g_crumb)) {
        ss_crumb_detail(&g_crumb, g_crumb_text, sizeof(g_crumb_text));
    }
}

static void crumb_start(void)
{
    if (tx_timer_create(&g_crumb_timer, "ss_crumb", crumb_timer_cb, 0, 1000, 1000, TX_AUTO_ACTIVATE) != TX_SUCCESS) {
        LOG_SVC_WARN("SiteSentry: the watchdog breadcrumb timer was not started");
    }
}

/* ---------- the task ---------- */

static void sup_task(void *arg)
{
    (void)arg;
    uint32_t contacts = ss_service_contacts();
    uint32_t last_probe = 0;
    uint32_t link_since = now32();   /* 9015: for (c), when the link last came up */
    bool link_prev = false;
    ss_sup_ci_t ci;
    memset(&ci, 0, sizeof(ci));
    ci.since_ms = now32();
    /* 9014: wdgTask keeps feeding by the supervisor's rule (ss_wdg_feed_ok); in recovery, as stock */
    g_last_pass = now32();
    g_supervised = !g_recovery;
    wdg_set_gate(sup_gate);
    LOG_SVC_INFO("SiteSentry supervisor started (%u restarts in a row, %u watchdog or fault restarts in a row%s)",
                 g_sup.k, g_sup.loop, g_recovery ? ": RECOVERY, recording, clips and the SD card off for 10 minutes" : "");
    for (;;) {
        osDelay(1000);
        if (g_test == 2) continue;   /* the console test: no passes, the IWDG restarts the camera (30 to 46 s) */
        uint32_t now = now32();
        g_last_pass = now;
        g_crumb_sup_s = (uint32_t)tx_time_get() / 1000u;   /* 9015: same clock as the breadcrumb */
        /* us-v4.3.1-17: a lock refused because its pointer was not in RAM (it would have faulted) */
        static uint32_t bad_seen;
        if (rtos2_bad_mutex_count != bad_seen) {
            bad_seen = rtos2_bad_mutex_count;
            LOG_SVC_ERROR("SiteSentry: %lu locks refused, pointer not in RAM; first 0x%08lx from 0x%08lx", (unsigned long)bad_seen,
                          (unsigned long)rtos2_bad_mutex_ptr, (unsigned long)rtos2_bad_mutex_caller);
        }

        /* 9014: 10 minutes without a restart: the restart loop count steps down (ss_loop_after_clean),
         * and recovery ends */
        if (g_sup.loop && now - g_sup.loop_from >= SS_LOOP_CLEAN_MS) {
            uint8_t next = ss_loop_after_clean(g_sup.loop);
            g_sup.loop = next;
            g_sup.loop_from = now;
            (void)storage_nvs_write(NVS_USER, SUP_NVS_LOOP, &next, sizeof(next));
            if (g_recovery) {
                g_recovery = false;
                ci.since_ms = now;
                for (int t = 0; t < SS_SUP_TASKS; t++) if (g_beats.slot[t].active) ss_sup_beat(&g_beats, (ss_sup_task_t)t, now);
                g_supervised = true;
                sd_mount_release();
                (void)device_service_image_reapply_isp();   /* a stored white balance preset is used again */
                ss_service_checkin_soon();
                LOG_SVC_INFO("SiteSentry supervisor: 10 minutes without a restart, recovery ended (the SD card, recording and clips back)");
            }
        }
        /* 9014: in recovery the watchdog is fed as before 9013. 9015: but the SiteSentry task and
         * (c) are still judged, with twice the limits: 9014 judged nothing in recovery, so a
         * SiteSentry task stuck from the start stayed stuck */
        if (g_recovery) {
            wdg_feed();
            struct netif *rn = netif_default;
            bool rlink = rn && netif_is_up(rn) && netif_is_link_up(rn);
            if (rlink && !link_prev) link_since = now;
            link_prev = rlink;
            ss_sup_result_t rr = ss_sup_check_recovery(&g_beats, now);
            if (rr.verdict == SS_SUP_OK) {
                ss_sup_attempt_t a;
                ss_service_attempt(&a);
                uint32_t late = ss_sup_attempt_late_ms(&a, link_since, rlink, now);
                if (late && late > 2u * ss_sup_attempt_limit_ms(a.interval_s)) {
                    rr.verdict = SS_SUP_NO_ATTEMPT;
                    rr.stalled_ms = late;
                }
            }
            if (rr.verdict != SS_SUP_OK) restart(rr.verdict == SS_SUP_NO_ATTEMPT ? SS_RESTART_NO_ATTEMPT : SS_RESTART_STALLED, &rr);
            continue;
        }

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
        if (link && !link_prev) link_since = now;
        link_prev = link;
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
        /* 9015: (c) check-ins expected by the settings but none attempted */
        if (r.verdict == SS_SUP_OK) {
            ss_sup_attempt_t a;
            ss_service_attempt(&a);
            uint32_t late = ss_sup_attempt_late_ms(&a, link_since, link, now);
            if (late) {
                r.verdict = SS_SUP_NO_ATTEMPT;
                r.task = SS_SUP_SITESENTRY;
                r.stalled_ms = late;
            }
        }

        /* us-v4.3.1-16: a format of the SD card running 10 minutes is stalled (the card is then left
         * alone at the next start: SD_STATE_FORMATTING) */
        if (r.verdict == SS_SUP_OK && ss_fmt_late(sd_format_running_ms())) {
            r.verdict = SS_SUP_STALLED;
            r.task = SS_SUP_VIDEO_REC;
            r.stalled_ms = sd_format_running_ms();
            ss_super_where(SS_SUP_VIDEO_REC, "SD card format");
        }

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
        restart(r.verdict == SS_SUP_NO_CHECKIN ? SS_RESTART_NO_CHECKIN : r.verdict == SS_SUP_NO_ATTEMPT ? SS_RESTART_NO_ATTEMPT :
                g_test == 1 ? SS_RESTART_TEST : SS_RESTART_STALLED, &r);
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

static void crumb_log_line(const char *line, size_t len, void *ctx)
{
    (void)ctx;
    LOG_SVC_WARN("SiteSentry breadcrumb: %.*s", (int)len, line);
}

bool ss_super_web_blocked(void)
{
    decide();
    return g_web_blocked;
}

void ss_super_start(void)
{
    if (g_sup.started) return;
    g_sup.started = true;
    decide();
    if (g_sup.pending != SS_RESTART_NONE) LOG_SVC_WARN("SiteSentry: the last restart was unexpected (%s)", ss_restart_name(g_sup.pending));
    /* 9015: what the processor was doing before a watchdog restart, in lines that fit the log */
    /* us-v4.3.1-17: short lines cut at "; " (9016's 180 character pieces lost the lr to the
     * log's 256 byte line) */
    if (g_crumb_text[0]) (void)ss_split_lines(g_crumb_text, 100, crumb_log_line, NULL);
    if (g_web_blocked) LOG_SVC_WARN("SiteSentry: the last start ended with a fault in the web server; the SiteSentry web page answers 503 until the next restart");
    crumb_start();
    ss_super_busy(SS_SUP_SITESENTRY, true);
    debug_cmdline_register(g_stall_cmds, 1);
    osThreadAttr_t a = { .name = "ss_super", .stack_size = SUP_STACK, .stack_mem = sup_stack,
                         .priority = osPriorityHigh };
    if (!osThreadNew(sup_task, NULL, &a)) LOG_SVC_ERROR("SiteSentry supervisor not started (wdgTask keeps feeding the watchdog)");
}

void ss_super_add_to_status(cJSON *st, bool *sent)
{
    if (sent) *sent = false;
    if (!st) return;
    /* us-v4.3.1-17: the web server's stack high-water mark (32 KB stack), and any lock refused
     * because its pointer was not in RAM (the first one's pointer and caller) */
    cJSON_AddNumberToObject(st, "web_stack_free", ss_super_web_stack_free());
    /* us-v4.3.1-19 (9017 stopped on a stack overflow in ss_rec): every SiteSentry task's stack
     * high-water mark, so the portal sees each task's margin */
    cJSON *sf = cJSON_AddObjectToObject(st, "stack_free");
    if (sf) {
        static const char *const names[] = {
            "sitesentry", "webhook_push", "ss_super", "ss_clip", "ss_rec", "ss_recup", "ss_wake",
            "ss_live", "ss_play", "web_server", "encTask", "tcpip_thread"
        };
        static osThreadId_t ids[SS_THREADS_MAX];   /* the SiteSentry task only */
        uint32_t n = osThreadEnumerate(ids, SS_THREADS_MAX);
        /* us-v4.3.1-20: how many tasks there are (9019 listed 48 at most and missed ss_play and
         * ss_wake, the last ones started) */
        cJSON_AddNumberToObject(st, "thread_count", n);
        for (size_t w = 0; w < sizeof(names) / sizeof(names[0]); w++) {
            for (uint32_t i = 0; i < n; i++) {
                const char *nm = osThreadGetName(ids[i]);
                if (!nm || strcmp(nm, names[w]) != 0) continue;
                cJSON_AddNumberToObject(sf, names[w], ss_super_stack_free(ids[i]));
                break;
            }
        }
    }
    uint32_t bad = rtos2_bad_mutex_count;
    if (bad) {
        cJSON *b = cJSON_AddObjectToObject(st, "bad_lock");
        if (b) {
            char hex[12];
            cJSON_AddNumberToObject(b, "count", bad);
            snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)rtos2_bad_mutex_ptr);
            cJSON_AddStringToObject(b, "pointer", hex);
            snprintf(hex, sizeof(hex), "0x%08lx", (unsigned long)rtos2_bad_mutex_caller);
            cJSON_AddStringToObject(b, "caller", hex);
        }
    }
    /* 9014: while in recovery, every upload says so */
    cJSON *rj = g_recovery ? ss_recovery_json(g_sup.loop, now32()) : NULL;
    if (rj) cJSON_AddItemToObject(st, "recovery", rj);
    if (g_sup.rollback) {
        char f[24], t[24];
        ota_version_to_string(g_sup.rb_from, f, sizeof(f));
        ota_version_to_string(g_sup.rb_to, t, sizeof(t));
        cJSON *rb = ss_rollback_json(f, t, g_sup.pending);
        if (rb) {
            ss_last_restart_add_loop(rb, g_sup.loop, g_recovery);
            cJSON_AddItemToObject(st, "last_restart", rb);
            if (sent) *sent = true;
        }
        return;
    }
    if (g_sup.pending == SS_RESTART_NONE) return;
    cJSON *j = ss_last_restart_json(g_sup.pending, g_sup.have_report ? &g_sup.report : NULL);
    if (!j) return;
    /* 9015: a watchdog restart says what the breadcrumb saw */
    if (g_crumb_text[0]) {
        cJSON *d = cJSON_GetObjectItemCaseSensitive(j, "detail");
        char buf[800];   /* us-v4.3.1-17: the breadcrumb is longer (registers) */
        snprintf(buf, sizeof(buf), "%s; %s", cJSON_IsString(d) ? d->valuestring : "", g_crumb_text);
        cJSON_ReplaceItemInObjectCaseSensitive(j, "detail", cJSON_CreateString(buf));
        cJSON_AddStringToObject(j, "breadcrumb", g_crumb_text);
    }
    /* us-v4.3.1-17: a fault in the web server: its pages were closed for this start */
    if (g_sup.pending == SS_RESTART_FAULT) cJSON_AddBoolToObject(j, "web_closed", g_web_blocked);
    ss_last_restart_add_loop(j, g_sup.loop, g_recovery);
    cJSON_AddItemToObject(st, "last_restart", j);
    if (sent) *sent = true;
}

void ss_super_status_done(bool sent)
{
    if (!sent) return;
    if (g_sup.rollback) {
        g_sup.rollback = false;
        (void)storage_nvs_write(NVS_USER, SUP_NVS_ROLLBACK, g_sup.rb_from, sizeof(g_sup.rb_from));
    }
    if (g_sup.pending == SS_RESTART_NONE) return;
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
    return g_sup.pending != SS_RESTART_NONE || g_recovery || g_sup.rollback;
}

uint32_t ss_super_reset_flags(void)
{
    decide();
    return g_sup.rsr;
}

/* 9014: the firmware slot is confirmed good once the camera has proven healthy (main.c, once a
 * second, so it does not depend on the supervisor's own task) */
static void slot_confirm(const char *why)
{
    g_sup.slot_done = true;
    if (confirm_active_slot(FIRMWARE_APP)) LOG_SVC_INFO("SiteSentry: this firmware is confirmed good (%s); it will not be rolled back", why);
}

void ss_super_slot_step(void)
{
    if (g_sup.slot_done) return;
    uint32_t now = now32();
    bool sup_ok = !g_sup.started || g_recovery || (uint32_t)(now - g_last_pass) <= SS_WDG_PASS_MAX_MS;
    /* 9015: the SiteSentry task must be passing its loop and due check-ins must be attempted */
    bool ss_ok = g_sup.started && ss_slot_sitesentry_ok(&g_beats.slot[SS_SUP_SITESENTRY], now);
    ss_sup_attempt_t a;
    ss_service_attempt(&a);
    struct netif *nd = netif_default;
    bool link = nd && netif_is_up(nd) && netif_is_link_up(nd);
    bool tried = !a.expected || a.last_try_ms != 0;
    bool ck_ok = tried && ss_sup_attempt_late_ms(&a, 0, link, now) == 0;
    if (ss_slot_confirm_due(now, ss_service_contacts() > 0, g_recovery, sup_ok, ss_ok, ck_ok, a.expected)) slot_confirm("up and healthy");
}

void ss_super_slot_before_sleep(void)
{
    /* a battery camera's start ends in a planned sleep: a firmware that gets that far is healthy */
    if (!g_sup.slot_done && !g_recovery) slot_confirm("a planned sleep");
}
