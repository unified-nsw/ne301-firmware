/*
 * SiteSentry fork (us-v4.3.1-16): host-side tests for format_sd. Not part of the firmware.
 *
 * Bench, 2 Dec: the 128 GB card that was in the camera during the 9013 loop reports
 * health.sd_status "error" on 9015, sitesentry.sd is not sent, and Lucas has no card reader or
 * serial cable. These tests cover the command's parse, the format's states and refusals, the
 * card guard's fresh start and the mark that survives a restart during a format, the recorder's
 * index reset and recordings_reset, the supervisor's limit and what sitesentry.sd says.
 */
#include <stdio.h>
#include <string.h>
#include "ss_sdfmt.h"
#include "sd_guard.h"
#include "ss_proto.h"
#include "ss_recindex.h"
#include "cJSON.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

static const ss_fmt_check_t OK_CHECK = { .card_in = true, .recovery = false, .rec_upload = false, .ready = true };

static void test_parse(void)
{
    IT("format_sd parses with no fields, and ignores any");
    ss_command_t c[4];
    const char *b1 = "{\"commands\":[{\"id\":\"f1\",\"type\":\"format_sd\"}]}";
    EXPECT(ss_parse_reply(b1, strlen(b1), c, 4) == 1 && c[0].valid && c[0].type == SS_CMD_FORMAT_SD && strcmp(c[0].id, "f1") == 0);
    const char *b2 = "{\"commands\":[{\"id\":\"f2\",\"type\":\"format_sd\",\"payload\":{},\"fs\":\"fat32\"}]}";
    EXPECT(ss_parse_reply(b2, strlen(b2), c, 4) == 1 && c[0].valid && c[0].type == SS_CMD_FORMAT_SD);
    IT("a misspelt type is still unknown");
    const char *b3 = "{\"commands\":[{\"id\":\"f3\",\"type\":\"format_SD\"}]}";
    EXPECT(ss_parse_reply(b3, strlen(b3), c, 4) == 1 && c[0].type == SS_CMD_UNKNOWN);
}

static void test_refusals(void)
{
    ss_fmt_t f;
    bool dup = true;
    memset(&f, 0, sizeof(f));
    ss_fmt_check_t k = OK_CHECK;
    IT("no card");
    k.card_in = false;
    EXPECT(strcmp(ss_fmt_request(&f, "a", &k, 0, &dup), "no card: there is no SD card in the camera") == 0 && !dup);
    EXPECT(f.state == SS_FMT_IDLE && !f.ran);
    IT("recovery");
    k = OK_CHECK; k.recovery = true;
    EXPECT(strcmp(ss_fmt_request(&f, "a", &k, 0, &dup), "busy: the camera is in recovery, try in 10 minutes") == 0);
    IT("a recording upload running");
    k = OK_CHECK; k.rec_upload = true;
    EXPECT(strcmp(ss_fmt_request(&f, "a", &k, 0, &dup), "busy: a recording upload is running") == 0);
    IT("the recorder not running");
    k = OK_CHECK; k.ready = false;
    EXPECT(strcmp(ss_fmt_request(&f, "a", &k, 0, &dup), "busy: the card is in use, try again") == 0);
    EXPECT(f.state == SS_FMT_IDLE);
    IT("every refusal fits the command's reason (63 characters)");
    const char *all[] = { "no card: there is no SD card in the camera", "busy: a format is already running",
                          "busy: a recording upload is running", "busy: the camera is in recovery, try in 10 minutes",
                          "busy: the card is in use, try again", ss_fmt_restart_reason(true), ss_fmt_restart_reason(false) };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) EXPECT(strlen(all[i]) < SS_FMT_REASON_LEN);
}

static void test_states(void)
{
    ss_fmt_t f;
    bool dup = false, ok = false;
    char id[SS_FMT_ID_LEN], why[SS_FMT_REASON_LEN];
    memset(&f, 0, sizeof(f));
    IT("queued, then the same command again is ignored, another is refused");
    EXPECT(ss_fmt_request(&f, "cmd1", &OK_CHECK, 100, &dup) == NULL && !dup);
    EXPECT(f.state == SS_FMT_QUEUED && ss_fmt_active(&f) && f.ran && !f.by_web);
    EXPECT(ss_fmt_request(&f, "cmd1", &OK_CHECK, 200, &dup) == NULL && dup);
    EXPECT(strcmp(ss_fmt_request(&f, "cmd2", &OK_CHECK, 200, &dup), "busy: a format is already running") == 0 && !dup);
    EXPECT(strcmp(ss_fmt_request(&f, "", &OK_CHECK, 200, &dup), "busy: a format is already running") == 0);
    IT("nothing to collect before it ends");
    EXPECT(!ss_fmt_collect(&f, id, sizeof(id), &ok, why, sizeof(why)));
    IT("the worker takes it once");
    EXPECT(ss_fmt_take(&f, 300) && f.state == SS_FMT_RUNNING && f.since_ms == 300);
    EXPECT(!ss_fmt_take(&f, 400));
    EXPECT(ss_fmt_request(&f, "cmd1", &OK_CHECK, 500, &dup) == NULL && dup);   /* resent while running */
    IT("it ends well, collected once");
    ss_fmt_finish(&f, SD_FMT_OK, 0);
    EXPECT(f.state == SS_FMT_DONE && !ss_fmt_active(&f));
    EXPECT(ss_fmt_request(&f, "cmd1", &OK_CHECK, 600, &dup) == NULL && dup);   /* resent before collected */
    EXPECT(ss_fmt_collect(&f, id, sizeof(id), &ok, why, sizeof(why)) && ok && strcmp(id, "cmd1") == 0 && why[0] == '\0');
    EXPECT(!ss_fmt_collect(&f, id, sizeof(id), &ok, why, sizeof(why)));
    EXPECT(f.state == SS_FMT_IDLE && f.ran);
    IT("from the web page: no id");
    EXPECT(ss_fmt_request(&f, "", &OK_CHECK, 700, &dup) == NULL && !dup && f.by_web);
    EXPECT(ss_fmt_take(&f, 800));
    ss_fmt_finish(&f, SD_FMT_FAILED, 0x90);
    EXPECT(ss_fmt_collect(&f, id, sizeof(id), &ok, why, sizeof(why)) && !ok && id[0] == '\0');
    EXPECT(strcmp(why, "format failed: a write did not take after 3 tries (FileX 0x90)") == 0);
    IT("each result in plain words");
    ss_fmt_reason(SD_FMT_NO_CARD, 0, why, sizeof(why));
    EXPECT(strcmp(why, "no card: there is no SD card in the camera") == 0);
    ss_fmt_reason(SD_FMT_NO_ANSWER, 0, why, sizeof(why));
    EXPECT(strcmp(why, "the card does not answer") == 0);
    ss_fmt_reason(SD_FMT_OPEN_FAILED, 0x8, why, sizeof(why));
    EXPECT(strcmp(why, "formatted, but it could not be opened 0x08") == 0);
    ss_fmt_reason(SD_FMT_BUSY, 0, why, sizeof(why));
    EXPECT(strcmp(why, "busy: the card is in use, try again") == 0);
    ss_fmt_reason(SD_FMT_NOT_READY, 0, why, sizeof(why));
    EXPECT(strcmp(why, "busy: the card is in use, try again") == 0);
    ss_fmt_reason(SD_FMT_OK, 0, why, sizeof(why));
    EXPECT(why[0] == '\0');
    IT("us-v4.3.1-20: a failed format names FileX's status; the card's check names its step");
    ss_fmt_reason(SD_FMT_FAILED, 0x89, why, sizeof(why));
    EXPECT(strcmp(why, "format failed (FileX 0x89)") == 0);
    {
        sd_vfy_t v = { .step = SD_VFY_FILE_WRITE, .pct = 0, .status = 0x90, .sector = 0 };
        ss_fmt_reason(SD_FMT_VERIFY_FAILED, sd_vfy_code(&v), why, sizeof(why));
        EXPECT(strcmp(why, "card failed its check (file write, FileX 0x90): replace it") == 0);
        sd_vfy_t c = { .step = SD_VFY_RAW_COMPARE, .pct = 50, .status = 0, .sector = 0 };
        ss_fmt_reason(SD_FMT_VERIFY_FAILED, sd_vfy_code(&c), why, sizeof(why));
        EXPECT(strcmp(why, "card failed its check (raw read back: wrong data): replace it") == 0);
        sd_vfy_t r = { .step = SD_VFY_FILE_COMPARE, .pct = 0, .status = 0x08, .sector = 0 };
        ss_fmt_reason(SD_FMT_VERIFY_FAILED, sd_vfy_code(&r), why, sizeof(why));
        EXPECT(strcmp(why, "card failed its check (file read back, FileX 0x08): replace it") == 0);
    }
    IT("every reason fits the command's reason (63 characters), whole");
    {
        char big[256];
        for (int st = 0; st < (int)SD_VFY_STEPS; st++) {
            sd_vfy_t v = { .step = (uint8_t)st, .pct = 100, .status = 0xFF, .sector = 0 };
            ss_fmt_reason(SD_FMT_VERIFY_FAILED, sd_vfy_code(&v), big, sizeof(big));
            EXPECT(strlen(big) < SS_FMT_REASON_LEN);
            v.status = 0;
            ss_fmt_reason(SD_FMT_VERIFY_FAILED, sd_vfy_code(&v), big, sizeof(big));
            EXPECT(strlen(big) < SS_FMT_REASON_LEN);
        }
        for (int rc = SD_FMT_OK; rc <= SD_FMT_VERIFY_FAILED; rc++) {
            ss_fmt_reason(rc, 0x90, big, sizeof(big));
            EXPECT(strlen(big) < SS_FMT_REASON_LEN);
            EXPECT(strchr(big, 0xE2) == NULL);   /* no dashes, no other non ASCII */
        }
    }
    IT("a finish without a take changes nothing");
    memset(&f, 0, sizeof(f));
    ss_fmt_finish(&f, SD_FMT_OK, 0);
    EXPECT(f.state == SS_FMT_IDLE);
}

static void test_guard(void)
{
    bool hold = true;
    sd_problem_t why = SD_PROBLEM_DEAD;
    IT("a dead card gets a fresh start (the format's guard reset)");
    sd_guard_io_t g;
    sd_guard_io_reset(&g);
    bool died = false;
    for (unsigned i = 0; i < SD_GUARD_FAIL_LIMIT; i++) died = sd_guard_io(&g, false);
    EXPECT(died && g.dead);
    sd_guard_io_reset(&g);
    EXPECT(!g.dead && g.fails == 0);
    IT("after a format the mark is OK: the card is opened at the next start");
    EXPECT(sd_guard_boot(SD_STATE_OK, &hold, &why) == SD_STATE_OK && !hold && why == SD_PROBLEM_NONE);
    IT("left alone before (9014's mark): held until a format or the card is taken out");
    EXPECT(sd_guard_boot(SD_STATE_LEFT_ALONE, &hold, &why) == SD_STATE_LEFT_ALONE && hold && why == SD_PROBLEM_MOUNT_CUT);
    EXPECT(sd_guard_boot(SD_STATE_STUCK, &hold, &why) == SD_STATE_STUCK && hold && why == SD_PROBLEM_STUCK);
    IT("the new reasons");
    EXPECT(strcmp(sd_problem_reason(SD_PROBLEM_FORMAT_CUT),
                  "the camera restarted while formatting the SD card, so it is left alone; format it again") == 0);
    EXPECT(strcmp(sd_problem_reason(SD_PROBLEM_FORMAT_FAILED), "the SD card could not be formatted; replace it") == 0);
}

/* the camera restarts during a format: the NVS byte, the next start, the command, a new command */
static void test_restart_mid_format(void)
{
    IT("a restart during the format leaves the card alone and says why");
    uint8_t nvs = SD_STATE_OK;
    nvs = SD_STATE_FORMATTING;                 /* sd_format_guarded, before the format */
    /* ... restart: nothing after this runs ... */
    bool hold = false;
    sd_problem_t why = SD_PROBLEM_NONE;
    uint8_t keep = sd_guard_boot(nvs, &hold, &why);
    EXPECT(hold && why == SD_PROBLEM_FORMAT_CUT);
    EXPECT(keep == SD_STATE_FORMATTING);       /* the same reason at every start until it is cleared */
    bool hold2 = false;
    EXPECT(sd_guard_boot(keep, &hold2, &why) == SD_STATE_FORMATTING && hold2);
    IT("the command kept in NVS fails with the cut reason");
    EXPECT(strcmp(ss_fmt_restart_reason(why == SD_PROBLEM_FORMAT_CUT), "the camera restarted during the format; card left alone") == 0);
    EXPECT(strcmp(ss_fmt_restart_reason(false), "the camera restarted; the format's result is not known") == 0);
    IT("a new format_sd after the restart is taken (the state starts idle)");
    ss_fmt_t f;
    bool dup = false;
    memset(&f, 0, sizeof(f));
    EXPECT(ss_fmt_request(&f, "cmd-new", &OK_CHECK, 0, &dup) == NULL && !dup);
    IT("the supervisor's limit: 10 minutes");
    EXPECT(!ss_fmt_late(0) && !ss_fmt_late(SS_FMT_MAX_MS) && ss_fmt_late(SS_FMT_MAX_MS + 1));
    EXPECT(SS_FMT_MAX_MS == 600000u);
}

static void test_index_reset(void)
{
    IT("the index is emptied: nothing listed, no span");
    static ss_recent_t buf[16];
    ss_recindex_t ix;
    ss_recindex_init(&ix, buf, 16, NULL);
    ix.card_id = 0x1234;
    for (uint16_t i = 0; i < 5; i++) {
        ss_reckey_t k = { .start = 1796100000u + i * 60u, .tag = 7, .seq = i };
        int32_t at = ss_recindex_open(&ix, &k);
        EXPECT(at >= 0);
        if (at >= 0) { ix.e[at].flags = 0; ix.e[at].bytes = 1000; }
    }
    ss_recspan_t sp;
    ss_recindex_span(&ix, &sp);
    EXPECT(sp.count == 5 && sp.unreported == 5);
    ss_recindex_clear(&ix);
    ss_recindex_span(&ix, &sp);
    EXPECT(sp.count == 0 && sp.unreported == 0 && sp.gone_unreported == 0 && ix.card_id == 0);
    cJSON *root = cJSON_CreateObject();
    ss_rec_sent_t sent;
    memset(&sent, 0, sizeof(sent));
    ss_recindex_add_to_upload(&ix, root, &sent);
    EXPECT(cJSON_GetObjectItem(root, "recordings_new") == NULL && cJSON_GetObjectItem(root, "recordings_gone") == NULL);
    cJSON_Delete(root);
    IT("recordings_reset is sent until an upload with it is answered");
    EXPECT(ss_fmt_reset_after_upload(true, false, false));          /* this upload did not carry it */
    EXPECT(!ss_fmt_reset_after_upload(true, true, false));          /* carried and answered: done */
    EXPECT(ss_fmt_reset_after_upload(true, true, true));            /* a new format runs: keep it */
    EXPECT(!ss_fmt_reset_after_upload(false, false, false));
}

static void test_view(void)
{
    const char *why = NULL;
    ss_sdv_in_t in;
    IT("formatting wins");
    in = (ss_sdv_in_t){ .formatting = true, .card_in = true, .open = false, .info_rc = -1, .problem = "x" };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_FORMATTING && strcmp(why, "the SD card is being formatted") == 0);
    EXPECT(strcmp(ss_sdv_name(SS_SDV_FORMATTING), "formatting") == 0);
    IT("the guard's reason, for a card in the slot");
    in = (ss_sdv_in_t){ .card_in = true, .open = false, .info_rc = -1, .problem = sd_problem_reason(SD_PROBLEM_OPEN_FAILED) };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_ERROR && why == sd_problem_reason(SD_PROBLEM_OPEN_FAILED));
    IT("no card: the recorder says missing");
    in = (ss_sdv_in_t){ .card_in = false, .problem = "x" };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_RECORDER && why == NULL && ss_sdv_name(SS_SDV_RECORDER) == NULL);
    IT("in the slot, not open, no reason known (9015 sent nothing here)");
    in = (ss_sdv_in_t){ .card_in = true, .open = false, .info_rc = -1 };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_ERROR && strcmp(why, "the SD card is in the slot but could not be read; format it") == 0);
    IT("open but held by another task: busy (health says error)");
    in = (ss_sdv_in_t){ .card_in = true, .open = true, .info_rc = -3 };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_BUSY && strcmp(ss_sdv_name(SS_SDV_BUSY), "busy") == 0);
    IT("open but its space unreadable (9015 sent nothing here either)");
    in = (ss_sdv_in_t){ .card_in = true, .open = true, .info_rc = -2 };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_ERROR && strcmp(why, "the SD card opened, but its free space could not be read; format it") == 0);
    IT("open and readable: the recorder's view");
    in = (ss_sdv_in_t){ .card_in = true, .open = true, .info_rc = 0 };
    EXPECT(ss_sd_view(&in, &why) == SS_SDV_RECORDER && why == NULL);
}

int main(void)
{
    printf("== Formatting the SD card (format_sd, us-v4.3.1-16) ==\n");
    test_parse();
    test_refusals();
    test_states();
    test_guard();
    test_restart_mid_format();
    test_index_reset();
    test_view();
    if (failures) printf("%d of %d SD format checks FAILED\n", failures, checks);
    else printf("All %d SD format checks passed\n", checks);
    return failures ? 1 : 0;
}
