/*
 * SiteSentry fork (us-v4.3.1-17): host-side reproduction of the 2 Dec web_server hard fault. Not
 * part of the firmware.
 *
 * The recorder's and the clips' contexts (g_rec, g_clip) live in PSRAM, in a NOLOAD section that
 * is never zeroed: after a warm restart they hold the last start's bytes, or another build's, or
 * noise after a power cut. 9016 kept "started" and the lock pointers in those contexts:
 *   - ss_rec_start / ss_clip_start began with "if (started) return;", so after a warm restart
 *     they skipped their init and the old lock pointer stayed;
 *   - ss_clip_status_json took the lock with no "started" check, so a web request that came
 *     before ss_clip_start used whatever pointer PSRAM held;
 *   - the settings page (GET /api/v1/sitesentry/settings, polled by an open browser tab, which
 *     reconnects the moment the web server is up after a restart) reaches both.
 * osMutexAcquire then read mutex_ptr->tx_mutex_id through that pointer (cmsis_os2.c:2775, the
 * decoded pc of both faults): a precise bus fault when it is not RAM.
 *
 * This models those rules with a fake osMutexAcquire that knows which locks were made in this
 * start. Built with -DPSRAM_AS_9016 the 9016 rules must fail (the fault reproduced); built
 * normally the 9017 rules (flags and locks in SRAM, zeroed each start) must pass.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

/* ---------- a fake kernel: the locks made in this start ---------- */
typedef struct { uint32_t id; } fake_mutex_t;
#define FAKE_MUTEX_ID 0x4d555445u
static fake_mutex_t g_made[8];
static int g_made_n;
static int g_stale_uses;      /* a lock pointer not made in this start was dereferenced */

static void *mutex_new(void) { g_made[g_made_n].id = FAKE_MUTEX_ID; return &g_made[g_made_n++]; }
static bool made_now(const void *p)
{
    for (int i = 0; i < g_made_n; i++) if (p == &g_made[i]) return true;
    return false;
}
/* osMutexAcquire: NULL is refused; anything else is read (the fault's instruction) */
static int mutex_acquire(void *p)
{
    if (!p) return -1;
    if (!made_now(p)) { g_stale_uses++; return -1; }   /* on the camera: a bus fault, or another task's lock */
    return 0;
}
static void kernel_restart(void) { memset(g_made, 0, sizeof(g_made)); g_made_n = 0; }

/* ---------- the context as kept in PSRAM ---------- */
typedef struct {
#ifdef PSRAM_AS_9016
    bool started;
    void *mutex;
#endif
    int cfg;
    char last[32];
} ctx_t;
static unsigned char g_psram[sizeof(ctx_t)];        /* never zeroed between starts */
#define CTX ((ctx_t *)g_psram)

#ifdef PSRAM_AS_9016
static bool lock(void) { return CTX->mutex && mutex_acquire(CTX->mutex) == 0; }
static void ctx_start(void)
{
    if (CTX->started) return;
    memset(CTX, 0, sizeof(*CTX));
    CTX->mutex = mutex_new();
    CTX->started = true;
}
static bool ctx_running(void) { return CTX->started; }
static void status_json(void) { if (lock()) CTX->cfg++; }     /* 9016: no started check */
static void sram_restart(void) { }
static void stale_flags(uint32_t noise) { CTX->started = true; CTX->mutex = (void *)(uintptr_t)noise; }
#else
static bool s_started;      /* .bss: zeroed at every start */
static void *s_mx;
static bool lock(void) { return s_mx && mutex_acquire(s_mx) == 0; }
static void ctx_start(void)
{
    if (s_started) return;
    memset(CTX, 0, sizeof(*CTX));
    if (!s_mx) s_mx = mutex_new();
    s_started = true;
}
static bool ctx_running(void) { return s_started; }
static void status_json(void) { if (s_started && lock()) CTX->cfg++; }
static void sram_restart(void) { s_started = false; s_mx = NULL; }
static void stale_flags(uint32_t noise) { (void)noise; }     /* nothing of 9017's is in PSRAM */
#endif

/* a warm restart: the kernel and SRAM start again, PSRAM keeps its bytes */
static void warm_restart(void) { kernel_restart(); sram_restart(); }

static void reset_all(void)
{
    memset(g_psram, 0, sizeof(g_psram));
    kernel_restart();
    sram_restart();
    g_stale_uses = 0;
}

int main(void)
{
    printf("== The web page never takes a lock left in PSRAM by an earlier start (us-v4.3.1-17) ==\n");

    IT("a clean first start: the page works after the service starts");
    reset_all();
    ctx_start();
    status_json();
    EXPECT(g_stale_uses == 0 && ctx_running());

    IT("a warm restart (the watchdog, a fault, an update): the service starts again from clean");
    warm_restart();
    ctx_start();
    EXPECT(ctx_running());
    status_json();
    EXPECT(g_stale_uses == 0);

    IT("the page asks before the service has started (an open tab reconnects at once)");
    warm_restart();
    status_json();                       /* the web server is up, SiteSentry not yet */
    EXPECT(g_stale_uses == 0);
    ctx_start();

    IT("PSRAM holding another build's bytes or noise (an update, a power cut): no stale lock is used");
    reset_all();
    memset(g_psram, 0xa5, sizeof(g_psram));
    stale_flags(0xa5a5a5a5u);
    status_json();
    EXPECT(g_stale_uses == 0);
    ctx_start();
    status_json();
    EXPECT(g_stale_uses == 0);

    IT("after that start the recorder runs (9016 skipped its init for good: started was left on)");
    EXPECT(ctx_running() && CTX->cfg >= 0);
    reset_all();
    memset(g_psram, 0xa5, sizeof(g_psram));
    stale_flags(0xa5a5a5a5u);
    ctx_start();
    EXPECT(CTX->cfg == 0);               /* cleared by this start's init */

    if (failures) { printf("%d of %d PSRAM start-up checks FAILED\n", failures, checks); return 1; }
    printf("All %d PSRAM start-up checks passed\n", checks);
    return 0;
}
