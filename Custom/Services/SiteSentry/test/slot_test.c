/*
 * SiteSentry fork (us-v4.3.1-14): host-side tests only. The firmware slot state machine, with the
 * camera's own upgrade_manager.c (the same file FSBL is built from) on a simulated flash: FSBL's
 * check_and_select_boot_slot at every start, the App's confirmation, an OTA, rollbacks and power
 * cuts. Not part of the firmware.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "upgrade_manager.h"
#include "ss_super.h"

static int failures = 0, checks = 0;
#define EXPECT(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL  "); } else printf("  ok    "); \
                               printf(__VA_ARGS__); printf("\n"); } while (0)

#define FLASH_SIZE (WIFI_FW_BASE + WIFI_FW_SIZE - FLASH_BASE)
static uint8_t *g_flash;
static int fr(uint32_t off, void *d, size_t n) { memcpy(d, g_flash + off, n); return 0; }
static int fw(uint32_t off, void *d, size_t n) { memcpy(g_flash + off, d, n); return 0; }
static int fe(uint32_t off, size_t blk) { memset(g_flash + off, 0xff, blk * FLASH_BLK_SIZE); return 0; }

int ota_header_verify(const ota_header_t *header) { (void)header; return -1; }

/* a power-on: FSBL reads the state from flash and picks the slot (boot.c) */
static int fsbl_boot(void)
{
    init_system_state(fr, fw, fe);
    check_and_select_boot_slot(FIRMWARE_APP);
    return get_system_state()->active_slot[FIRMWARE_APP];
}

/* the App, after FSBL: it reads the state again (storage.c) */
static void app_start(void) { init_system_state(fr, fw, fe); }

/* an OTA of version build `b` into the other slot */
static void ota(uint16_t b)
{
    firmware_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = APP_MAGIC;
    h.file_size = 1000;
    h.version[0] = 4; h.version[1] = 3; h.version[2] = 1; h.version[3] = (uint8_t)(b & 0xff); h.version[4] = (uint8_t)(b >> 8);
    upgrade_handle_t u;
    memset(&u, 0, sizeof(u));
    u.header = &h;
    app_start();
    if (upgrade_begin(&u, FIRMWARE_APP, &h) != 0) { printf("upgrade_begin failed\n"); exit(2); }
    upgrade_finish(&u);
}

static void fresh_camera_on(uint16_t b)
{
    memset(g_flash, 0xff, FLASH_SIZE);
    /* a camera already running a confirmed firmware in slot A */
    init_system_state(fr, fw, fe);
    SystemState *st = get_system_state();
    st->active_slot[FIRMWARE_APP] = SLOT_A;
    st->slot[FIRMWARE_APP][SLOT_A].status = ACTIVE;
    st->slot[FIRMWARE_APP][SLOT_A].version[3] = (uint8_t)(b & 0xff);
    st->slot[FIRMWARE_APP][SLOT_A].version[4] = (uint8_t)(b >> 8);
    st->slot[FIRMWARE_APP][SLOT_B].status = IDLE;
    save_system_state();
}

typedef enum { DIES, HEALTHY, POWER_CUT, SLEEPS } run_t;

/* one start of the App under 9014's rule: confirms only when the run is healthy */
static void app_run_9014(run_t r)
{
    app_start();
    if (r == HEALTHY && ss_slot_confirm_due(SS_SLOT_CONFIRM_MS, true, false, true, true, true, false)) confirm_active_slot(FIRMWARE_APP);
    if (r == SLEEPS) confirm_active_slot(FIRMWARE_APP);   /* a planned sleep */
    /* DIES and POWER_CUT: the run ends before the rule is met */
    if (r == DIES) EXPECT(!ss_slot_confirm_due(60000u, true, false, true, true, true, false), "a run that ends at 60 s never confirms");
}

/* stock and 9013: every start that reaches driver_core_init counts a success */
static void app_run_stock(void)
{
    app_start();
    set_slot_boot_success(FIRMWARE_APP, true);
}

int main(void)
{
    g_flash = malloc(FLASH_SIZE);
    printf("== The firmware slot and automatic rollback (9014) ==\n");

    fresh_camera_on(9013);
    ota(9014);
    for (int i = 0; i < 3; i++) { EXPECT(fsbl_boot() == SLOT_B, "start %d after the update: the new firmware (slot B)", i + 1); app_run_9014(DIES); }
    EXPECT(fsbl_boot() == SLOT_A, "start 4: FSBL went back to the old firmware by itself");
    app_start();
    uint8_t from[16], to[16];
    EXPECT(get_rollback_info(FIRMWARE_APP, from, to) && from[3] == (9014 & 0xff) && to[3] == (9013 & 0xff),
           "the old firmware sees the rollback, from 9014 to 9013");
    cJSON *j = ss_rollback_json("4.3.1.9014", "4.3.1.9013", SS_RESTART_WATCHDOG);
    char *t = cJSON_PrintUnformatted(j);
    printf("        last_restart: %s\n", t);
    EXPECT(strstr(t, "\"reason\":\"rolled_back\"") && strstr(t, "\"from_version\":\"4.3.1.9014\"") && strstr(t, "\"to_version\":\"4.3.1.9013\""),
           "last_restart rolled_back with both versions");
    free(t); cJSON_Delete(j);
    for (int i = 0; i < 5; i++) fsbl_boot();
    EXPECT(fsbl_boot() == SLOT_A, "and it stays on the old firmware");

    printf("== The same dying firmware under the stock rule (9013 and before) ==\n");
    fresh_camera_on(9012);
    ota(9013);
    for (int i = 0; i < 6; i++) { fsbl_boot(); app_run_stock(); }
    EXPECT(fsbl_boot() == SLOT_B, "stock: three starts that reached driver_core_init made it \"active\": never rolled back");

    printf("== A healthy update ==\n");
    fresh_camera_on(9013);
    ota(9014);
    EXPECT(fsbl_boot() == SLOT_B, "start 1: the new firmware");
    app_run_9014(HEALTHY);
    for (int i = 0; i < 10; i++) fsbl_boot();
    EXPECT(fsbl_boot() == SLOT_B && get_system_state()->slot[FIRMWARE_APP][SLOT_B].status == ACTIVE,
           "confirmed after 10 minutes up with a check-in answered: it stays for good");
    app_start();
    EXPECT(!get_rollback_info(FIRMWARE_APP, NULL, NULL), "no rollback reported");

    printf("== Power cuts before the new firmware confirmed itself ==\n");
    fresh_camera_on(9013);
    ota(9014);
    fsbl_boot(); app_run_9014(POWER_CUT);
    EXPECT(fsbl_boot() == SLOT_B, "one power cut: still the new firmware");
    app_run_9014(HEALTHY);
    for (int i = 0; i < 5; i++) fsbl_boot();
    EXPECT(fsbl_boot() == SLOT_B, "then healthy: confirmed, kept");
    fresh_camera_on(9013);
    ota(9014);
    fsbl_boot(); app_run_9014(POWER_CUT);
    fsbl_boot(); app_run_9014(POWER_CUT);
    EXPECT(fsbl_boot() == SLOT_B, "two power cuts in a row: still the new firmware (its third start)");
    app_run_9014(HEALTHY);
    EXPECT(fsbl_boot() == SLOT_B, "healthy on the third start: kept");
    printf("        (three starts in a row that each end before 10 minutes, power cuts included, roll it back: documented)\n");

    printf("== A battery camera ==\n");
    fresh_camera_on(9013);
    ota(9014);
    fsbl_boot(); app_run_9014(SLEEPS);
    for (int i = 0; i < 10; i++) { fsbl_boot(); app_start(); }
    EXPECT(fsbl_boot() == SLOT_B, "a start that ends in a planned sleep confirms it: wakes never roll it back");

    printf("== No other firmware to go back to ==\n");
    memset(g_flash, 0xff, FLASH_SIZE);
    init_system_state(fr, fw, fe);   /* blank: slot A pending, slot B idle (a camera loaded with the full bundle) */
    for (int i = 0; i < 8; i++) { EXPECT(fsbl_boot() == SLOT_A, "start %d: slot A (nothing else to boot, never bricked)", i + 1); app_run_9014(DIES); }
    app_run_9014(HEALTHY);
    EXPECT(get_system_state()->slot[FIRMWARE_APP][SLOT_A].status == ACTIVE, "once healthy it confirms itself again");

    printf("== The confirmation rule ==\n");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_MS - 1, true, false, true, true, true, false), "not before 10 minutes");
    EXPECT(ss_slot_confirm_due(SS_SLOT_CONFIRM_MS, true, false, true, true, true, false), "10 minutes with an answer");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_MS, false, false, true, true, true, false), "no answer: not at 10 minutes");
    EXPECT(ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, false, false, true, true, true, false), "no network: 30 minutes");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, true, true, true, true, true, false), "never in recovery");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, true, false, false, true, true, false), "never with the supervisor not passing");
    printf("== The confirmation rule, 9015 ==\n");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, true, false, true, false, true, true),
           "never while the SiteSentry task is not passing its loop (9014 confirmed a hung task after 30 minutes)");
    EXPECT(!ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, true, false, true, true, false, true),
           "never while due check-ins are not attempted");
    EXPECT(!ss_slot_confirm_due(4u * SS_SLOT_CONFIRM_ALONE_MS, false, false, true, true, true, true),
           "check-ins expected and none answered: never by time alone");
    EXPECT(ss_slot_confirm_due(SS_SLOT_CONFIRM_ALONE_MS, false, false, true, true, true, false),
           "no check-ins expected (not set up yet): 30 minutes alone, as 9014");
    {
        ss_sup_slot_t sl = { 0, 1, 0 };
        EXPECT(!ss_slot_sitesentry_ok(&sl, 1000u), "a task that never passed its loop is not ok");
        sl.beaten = 1; sl.last_ms = 100000u;
        EXPECT(ss_slot_sitesentry_ok(&sl, 100000u + SS_SLOT_SITESENTRY_IDLE_MS), "passed within the last minute: ok");
        EXPECT(!ss_slot_sitesentry_ok(&sl, 100001u + SS_SLOT_SITESENTRY_IDLE_MS), "more than a minute since its last pass: not ok");
    }

    printf("== The reset cause on every start ==\n");
    EXPECT(strcmp(ss_reset_cause_name(0x00e00000u), "power_on") == 0 && ss_restart_from_rsr(0x00e00000u) == SS_RESTART_NONE,
           "a clean power-on (0x00e00000, brown-out flag included) is a power-on, not a brown-out (9013 said brownout)");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_BORRST | SS_RSR_PINRST), "brownout") == 0 &&
           ss_restart_from_rsr(SS_RSR_BORRST | SS_RSR_PINRST) == SS_RESTART_BROWNOUT, "the brown-out flag alone: brownout");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_IWDGRST | SS_RSR_PINRST), "watchdog") == 0 &&
           ss_restart_from_rsr(SS_RSR_IWDGRST | SS_RSR_PINRST) == SS_RESTART_WATCHDOG, "the IWDG: watchdog");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_LCKRST), "lockup") == 0, "lock-up");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_SFTRST | SS_RSR_PINRST), "software") == 0, "software");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_PINRST), "reset_pin") == 0, "the reset pin (the U0's reboot)");
    EXPECT(strcmp(ss_reset_cause_name(SS_RSR_LPWRRST | SS_RSR_PINRST), "low_power") == 0, "leaving low power");

    free(g_flash);
    if (failures) { printf("%d of %d slot checks FAILED\n", failures, checks); return 1; }
    printf("All %d slot checks passed\n", checks);
    return 0;
}
