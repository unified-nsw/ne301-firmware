/**
 * @file ss_super.h
 * @brief SiteSentry fork (us-v4.3.1-13, -14): hang recovery, the parts that decide things.
 *
 * Bench, 1 Dec: a camera on us-v4.3.1-10 froze after 4156 s of uptime (Wi-Fi at -35 dBm, no command
 * pending, no live video, detect mode on) and stayed frozen for 70 minutes until it was power
 * cycled. CamThink's hardware watchdog (IWDG, 16 s) did not fire because its feeder, wdgTask, feeds
 * it every second whatever the rest of the camera is doing: it only fires when the scheduler itself
 * stops, never when tasks are blocked or deadlocked.
 *
 * The supervisor (ss_super_glue.c) is now the only task that feeds the IWDG. It feeds it only
 * while every key task makes progress, and restarts the camera cleanly, with a hang report kept in
 * NVS, when:
 *  (a) a task it watches stops making progress for longer than its limit (each task reports a
 *      heartbeat; a task waiting for work is not watched, only one that is busy or should be
 *      running), or
 *  (b) check-ins are on, the network says the link is up, and no upload or check-in has been
 *      answered 2xx for 5 minutes.
 * If the supervisor itself stops, the IWDG restarts the camera 16 s later (the last resort).
 *
 * Restarts in a row back off: (b) waits 5, then 15, then 45 minutes and is off after three
 * restarts in a row until the portal answers again; (a)'s limits double after two and quadruple
 * after three. Together with the start-up guard (three starts in a row that did not last 10
 * minutes turn detect mode and check-ins off), a camera cannot restart in a loop.
 *
 * 9014 (bench, 2 Dec: 9013 restarted every 27 s after a brown-out, the IWDG each time, with no
 * report and nothing counted): the supervisor no longer feeds the IWDG alone. wdgTask feeds it as
 * stock for the first 2 minutes of uptime and after that while the supervisor has completed a
 * pass in the last 30 s (ss_wdg_feed_ok). A card being mounted, recovered or formatted gives the
 * watched tasks up to 5 minutes of grace (ss_sup_card). Watchdog and fault restarts are counted
 * in NVS at every start (ss_loop_count_after_start); after 2 in a row the camera starts in
 * recovery: the watchdog fed as before 9013, recording, clips and the card off, check-ins and the
 * web page on, until it has run 10 minutes cleanly. See docs/SITESENTRY.md "Restart loop (9014)".
 *
 * Pure (cJSON and the C library only), tested on the build computer (test/super_test.c).
 */
#ifndef SS_SUPER_H
#define SS_SUPER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SS_SUP_SITESENTRY = 0,       /* the SiteSentry task: detect loop and check-ins */
    SS_SUP_WEBHOOK,              /* the webhook task while it sends an upload or a check-in */
    SS_SUP_VIDEO_CLIPS,          /* frames from the encoder while the clips' pre-roll follows the stream */
    SS_SUP_VIDEO_REC,            /* frames while the recorder follows the stream */
    SS_SUP_NETWORK,              /* lwIP's tcpip thread answers a probe, while the link is up */
    SS_SUP_WAKE,                 /* the instant wake task's loop */
    SS_SUP_TASKS
} ss_sup_task_t;

/* limits, see docs/SITESENTRY.md "Hang recovery (9013)" for why each is what it is */
#define SS_SUP_LIMIT_SITESENTRY_MS  180000u
#define SS_SUP_LIMIT_WEBHOOK_MS     180000u
#define SS_SUP_LIMIT_VIDEO_MS        60000u
#define SS_SUP_LIMIT_NETWORK_MS      60000u
#define SS_SUP_LIMIT_WAKE_MS        120000u
#define SS_SUP_CHECKIN_MS           300000u    /* (b): 5 minutes */
#define SS_SUP_STABLE_MS           1800000u    /* up 30 minutes and answered: restarts in a row back to 0 */

/** "sitesentry", "webhook", "video_clips", "video_recording", "network", "wake" */
const char *ss_sup_task_name(ss_sup_task_t t);
uint32_t ss_sup_limit_ms(ss_sup_task_t t, uint8_t restarts_in_row);
/** (b)'s limit: 5, 15, 45 minutes; 0 (off) after three restarts in a row. */
uint32_t ss_sup_checkin_limit_ms(uint8_t restarts_in_row);

/** One heartbeat slot. Each is written by its own task only (32-bit stores, no lock). */
typedef struct {
    volatile uint32_t last_ms;   /* uptime (low 32 bits) of the last progress */
    volatile uint8_t active;     /* busy or should be running */
} ss_sup_slot_t;

typedef struct {
    ss_sup_slot_t slot[SS_SUP_TASKS];
    /* 9014: the SD card being mounted, recovered or formatted (the SD task only) */
    volatile uint32_t card_since, card_end;
    volatile uint8_t card_busy;          /* how many card operations run now */
    volatile uint8_t card_ended;
} ss_sup_beats_t;

void ss_sup_beat(ss_sup_beats_t *b, ss_sup_task_t t, uint32_t now_ms);
/** A task becoming busy (or a stream starting) counts as progress at that moment. */
void ss_sup_active(ss_sup_beats_t *b, ss_sup_task_t t, bool on, uint32_t now_ms);

typedef enum {
    SS_SUP_OK = 0,
    SS_SUP_STALLED,              /* (a) */
    SS_SUP_NO_CHECKIN,           /* (b) */
} ss_sup_verdict_t;

/** (b)'s memory between passes. */
typedef struct {
    bool on_prev, link_prev;
    uint32_t since_ms;
} ss_sup_ci_t;

typedef struct {
    ss_sup_verdict_t verdict;
    ss_sup_task_t task;          /* the stalled one */
    uint32_t stalled_ms;         /* how long without progress, or without an answer */
} ss_sup_result_t;

/* 9014: a card mount, its fault tolerant recovery or a format: tasks waiting on the card are not
 * judged while it runs, for at most this long, and the wait counts as progress up to its end */
#define SS_SUP_CARD_MAX_MS          300000u
void ss_sup_card(ss_sup_beats_t *b, bool busy, uint32_t now_ms);

/**
 * One pass (once a second). checkins_on: check-ins are running; link_up: the network reports a
 * link; contact: an upload or check-in was answered 2xx since the last pass.
 */
ss_sup_result_t ss_sup_check(const ss_sup_beats_t *b, ss_sup_ci_t *ci, uint32_t now_ms, uint8_t restarts_in_row,
                             bool checkins_on, bool link_up, bool contact);

/* ---------- 9014: who feeds the IWDG ---------- */

#define SS_WDG_BOOT_GRACE_MS        120000u    /* start-up: fed as stock (card mount, network, services) */
#define SS_WDG_PASS_MAX_MS           30000u    /* then: while the supervisor completed a pass this recently */

/**
 * wdgTask's rule, checked once a second. supervised: the supervisor has taken the watchdog over
 * (false before it starts, and in recovery: fed as stock). The IWDG (16 s) then fires only when
 * the supervisor has made no pass for 30 s, or the processor stops.
 */
bool ss_wdg_feed_ok(uint32_t now_ms, bool supervised, uint32_t last_pass_ms);

/* ---------- the hang report (kept in NVS across the restart) ---------- */

#define SS_HANG_MAGIC   0x474e4148u   /* "HANG" */
#define SS_HANG_STACKS  8

typedef enum {
    SS_RESTART_NONE = 0,
    SS_RESTART_STALLED,          /* "task_stalled" */
    SS_RESTART_NO_CHECKIN,       /* "no_checkin" */
    SS_RESTART_WATCHDOG,         /* "watchdog": the IWDG (the supervisor stopped, or a fault) */
    SS_RESTART_BROWNOUT,         /* "brownout" */
    SS_RESTART_LOCKUP,           /* "lockup": the CPU locked up */
    SS_RESTART_TEST,             /* "test": the serial console's sitesentry_stall */
} ss_restart_t;

const char *ss_restart_name(ss_restart_t r);

typedef struct {
    uint32_t magic;
    uint8_t version;
    uint8_t reason;              /* ss_restart_t */
    uint8_t task;                /* ss_sup_task_t, 0xff none */
    uint8_t restarts_in_row;     /* including this one */
    uint32_t uptime_s;
    uint32_t stalled_s;
    uint32_t heap_free;          /* bytes free in the internal RAM pool */
    uint32_t psram_free;         /* bytes free in the PSRAM pool */
    char stack_name[SS_HANG_STACKS][12];
    uint32_t stack_free[SS_HANG_STACKS];   /* the least free each ever had (high-water mark), bytes */
    uint8_t checkin_ok;          /* the last check-in: 1 answered, 0 not, 0xff none yet */
    uint8_t enc_running, clips_state, live_state, wake_state, rec_state;
    uint8_t pad[2];
    uint32_t checkin_ago_s;      /* 0xffffffff: none since the start */
    uint32_t crc;
} ss_hang_t;

/** Fixed-size encoding with a CRC (what is written to NVS). */
#define SS_HANG_BYTES sizeof(ss_hang_t)
void ss_hang_seal(ss_hang_t *h);
bool ss_hang_valid(const ss_hang_t *h);
/** The detail line for staff ("webhook stalled 182 s; ..."). */
void ss_hang_detail(const ss_hang_t *h, char *out, size_t n);

/**
 * The reset cause from the RCC reset flags when no report was kept: the IWDG, a brown-out or a
 * CPU lock-up (a hard fault shows as the IWDG: the handler waits forever). Power-on, the reset
 * pin, software resets and leaving low power are not unexpected: SS_RESTART_NONE.
 */
ss_restart_t ss_restart_from_flags(bool iwdg, bool wwdg, bool brownout, bool lockup);

/* 9014: the RCC reset status register's flags (STM32N6 RCC_RSR) */
#define SS_RSR_LCKRST   (1u << 17)
#define SS_RSR_BORRST   (1u << 21)
#define SS_RSR_PINRST   (1u << 22)
#define SS_RSR_PORRST   (1u << 23)
#define SS_RSR_SFTRST   (1u << 24)
#define SS_RSR_IWDGRST  (1u << 26)
#define SS_RSR_WWDGRST  (1u << 28)
#define SS_RSR_LPWRRST  (1u << 30)

/**
 * 9014: the unexpected reset from RCC_RSR. A power-on sets the brown-out flag too (RSR 0x00e00000,
 * main.c): 9013 called every power-on a brown-out. A brown-out is the brown-out flag without the
 * power-on flag.
 */
ss_restart_t ss_restart_from_rsr(uint32_t rsr);
/** 9014: every start's cause, for health.reset_cause: "power_on", "brownout", "watchdog",
 *  "lockup", "software", "low_power", "reset_pin" or "unknown". */
const char *ss_reset_cause_name(uint32_t rsr);

/** 9014: when the App's firmware slot is confirmed good (see docs/SITESENTRY.md, "Automatic
 *  rollback"): 10 minutes up with an upload or check-in answered, or 30 minutes up without, never
 *  in recovery, and the supervisor passing (or not running at all). A planned sleep confirms too. */
#define SS_SLOT_CONFIRM_MS          600000u
#define SS_SLOT_CONFIRM_ALONE_MS   1800000u
bool ss_slot_confirm_due(uint32_t up_ms, bool contacted, bool recovery, bool supervisor_ok);
/** 9014: last_restart for a rollback: { "reason": "rolled_back", "from_version", "to_version",
 *  "cause", "at_uptime_s": null, "detail" }. */
cJSON *ss_rollback_json(const char *from_version, const char *to_version, ss_restart_t cause);

/** sitesentry.last_restart: { "reason", "at_uptime_s" (null when not known), "detail" }. */
cJSON *ss_last_restart_json(ss_restart_t reason, const ss_hang_t *h);

/* ---------- 9014: the restart loop counter (NVS) and the recovery state ---------- */

#define SS_LOOP_LIMIT               2          /* watchdog or fault restarts in a row: recovery */
#define SS_LOOP_CLEAN_MS       600000u         /* 10 minutes up: the count goes back to 0 */

/** Watchdog, lock-up and supervisor restarts add one; a brown-out, power-on, reset pin, the
 *  reboot command and a firmware update leave the count as it is. */
uint8_t ss_loop_count_after_start(uint8_t count, ss_restart_t why);
bool ss_loop_recovery(uint8_t count);
/** After 10 minutes without a restart: 0, but leaving recovery only steps down to one short of it
 *  (another 10 minutes take it to 0), so a fault soon after recovery ends goes straight back. */
uint8_t ss_loop_after_clean(uint8_t count);
/** last_restart gains "restarts_in_row" and "recovery". */
void ss_last_restart_add_loop(cJSON *j, uint8_t in_row, bool recovery);
/** sitesentry.recovery while it is on: { "restarts_in_row", "clears_in_s", "detail" }; NULL when off. */
cJSON *ss_recovery_json(uint8_t count, uint32_t up_ms);

#ifdef __cplusplus
}
#endif

#endif /* SS_SUPER_H */
