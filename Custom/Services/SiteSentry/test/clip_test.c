/*
 * SiteSentry fork: host-side tests for alarm clips (ss_clip.c, ss_mp4.c, set_clips in
 * ss_proto.c). Not part of the firmware.
 *
 *   clip_test                      the recorder, the clip list, the wire, the MP4 boxes
 *   clip_test <stream.h264> <dir>  also feeds a real H.264 stream (Annex B, as the camera's
 *                                  encoder makes) through the recorder at 30 frames a second,
 *                                  triggers a clip, and writes MP4 files into dir for ffprobe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ss_clip.h"
#include "ss_mp4.h"
#include "ss_proto.h"

static int failures = 0, checks = 0;
static const char *current = "";
#define EXPECT(cond) do { checks++; if (!(cond)) { failures++; printf("  FAIL  %s: line %d: %s\n", current, __LINE__, #cond); } } while (0)
#define IT(name) current = name

/* ---------- a fake encoder: frames that look like the camera's ---------- */

static const uint8_t SPS[] = { 0x67, 0x42, 0xc0, 0x33, 0xda, 0x01, 0x40, 0x16, 0xe8 };
static const uint8_t PPS[] = { 0x68, 0xce, 0x3c, 0x80 };

/* a key frame: SPS, PPS, IDR slice; a P frame: one slice. size is the slice payload. */
static uint32_t fake_frame(uint8_t *out, bool key, uint32_t payload, uint8_t fill)
{
    uint32_t n = 0;
    static const uint8_t sc[4] = { 0, 0, 0, 1 };
    if (key) {
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, SPS, sizeof(SPS)); n += sizeof(SPS);
        memcpy(out + n, sc, 4); n += 4; memcpy(out + n, PPS, sizeof(PPS)); n += sizeof(PPS);
    }
    memcpy(out + n, sc, 4); n += 4;
    out[n++] = key ? 0x65 : 0x41;
    for (uint32_t i = 0; i < payload; i++) out[n++] = (uint8_t)(fill | 0x80);   /* never 00 00 01 */
    return n;
}

/* ---------- 1. the recorder ---------- */

#define ARENA (64 * 1024)
#define TAB 256
static uint8_t arena[ARENA];
static ss_rec_entry_t tab[TAB];

static void push_frames(ss_rec_t *r, uint32_t from_ms, uint32_t count, uint32_t gop, uint32_t payload, uint32_t first_index)
{
    uint8_t f[4096];
    for (uint32_t i = 0; i < count; i++) {
        uint32_t k = first_index + i;
        uint32_t n = fake_frame(f, k % gop == 0, payload, (uint8_t)k);
        ss_rec_push(r, f, n, from_ms + i * 100, k % gop == 0);
    }
}

static void test_recorder(void)
{
    ss_rec_t r;
    ss_mp4_frame_t fr[TAB];

    IT("idle keeps nothing");
    ss_rec_init(&r, arena, ARENA, tab, TAB);
    ss_rec_reset(&r, false, 2000);
    push_frames(&r, 0, 20, 10, 100, 0);
    EXPECT(r.state == SS_REC_IDLE && r.count == 0);

    IT("standby waits for a key frame, then keeps the last pre_ms from a key frame");
    ss_rec_reset(&r, true, 2000);
    push_frames(&r, 0, 5, 10, 100, 5);             /* frames 5..9: no key frame yet */
    EXPECT(r.count == 0);
    /* 10 frames a second here (100 ms apart), a key frame every 10 (1 s) */
    push_frames(&r, 1000, 60, 10, 100, 10);        /* 6 seconds, t = 1000 .. 6900 */
    EXPECT(r.state == SS_REC_STANDBY);
    EXPECT(r.tab[r.first].key);
    /* now 6900, pre 2000: keep from the latest key frame at or before 4900, which is 4000 */
    EXPECT(r.tab[r.first].ts_ms == 4000);
    EXPECT(r.count == 30);

    IT("a trigger records from a key frame at least pre_ms before it until post_ms after it");
    EXPECT(ss_rec_trigger(&r, 6950, 2000, 8000));
    EXPECT(r.state == SS_REC_RECORDING);
    EXPECT(r.tab[r.first].ts_ms == 4000);          /* 6950 - 2000 = 4950: the key frame at 4000 */
    EXPECT(!ss_rec_trigger(&r, 7000, 2000, 8000)); /* a second burst shares this clip */
    push_frames(&r, 7000, 100, 10, 100, 70);       /* 7000 .. 16900 */
    EXPECT(r.state == SS_REC_DONE && r.ended == SS_REC_END_TIME);
    uint32_t n = ss_rec_frames(&r, fr, TAB);
    EXPECT(n == r.count);
    EXPECT(fr[0].key && fr[0].ts_ms == 4000);
    EXPECT(fr[n - 1].ts_ms == 14900);              /* the last frame before 6950 + 8000 = 14950 */
    EXPECT(ss_rec_span_ms(&r) == 10900);
    for (uint32_t i = 1; i < n; i++) EXPECT(fr[i].ts_ms == fr[i - 1].ts_ms + 100);

    IT("done: frames are left alone until reset");
    uint32_t before = r.count;
    push_frames(&r, 17000, 10, 10, 100, 0);
    EXPECT(r.count == before && r.state == SS_REC_DONE);
    ss_rec_reset(&r, true, 2000);
    EXPECT(r.state == SS_REC_STANDBY && r.count == 0);

    IT("a trigger with nothing held starts at the next key frame and lasts the whole clip");
    ss_rec_reset(&r, false, 0);
    EXPECT(ss_rec_trigger(&r, 1000, 0, 5000));
    push_frames(&r, 1100, 3, 10, 100, 7);          /* 7, 8, 9: P frames, skipped */
    EXPECT(r.count == 0 && r.state == SS_REC_RECORDING);
    push_frames(&r, 1400, 80, 10, 100, 10);        /* key frame at 1400: until 6400 */
    EXPECT(r.state == SS_REC_DONE && r.ended == SS_REC_END_TIME);
    n = ss_rec_frames(&r, fr, TAB);
    EXPECT(fr[0].ts_ms == 1400 && fr[0].key);
    EXPECT(fr[n - 1].ts_ms == 6300);

    IT("the same from standby before the first key frame arrived (pre_s with no data yet)");
    ss_rec_reset(&r, true, 2000);
    EXPECT(ss_rec_trigger(&r, 500, 2000, 8000));
    push_frames(&r, 600, 200, 10, 100, 0);
    EXPECT(r.state == SS_REC_DONE);
    n = ss_rec_frames(&r, fr, TAB);
    EXPECT(fr[0].ts_ms == 600 && fr[n - 1].ts_ms == 10500);   /* 600 + 10000 */

    IT("standby wraps around the arena and never loses its key frame");
    ss_rec_reset(&r, true, 2000);
    push_frames(&r, 0, 500, 10, 1500, 0);          /* 75 s of 1.5 KB frames through 64 KB */
    EXPECT(r.state == SS_REC_STANDBY && r.count > 0 && r.tab[r.first].key);
    EXPECT(ss_rec_bytes(&r) <= ARENA);
    n = ss_rec_frames(&r, fr, TAB);
    bool ok = true;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t want = (uint8_t)(((fr[i].ts_ms / 100) & 0xff) | 0x80);
        if (fr[i].data[fr[i].key ? 4 + sizeof(SPS) + 4 + sizeof(PPS) + 5 : 5] != want) ok = false;
        if (fr[i].data + fr[i].size > arena + ARENA) ok = false;
    }
    EXPECT(ok);   /* every frame is whole and is the frame pushed at that time */

    IT("a busy stream in standby: whole GOPs are dropped to make room, never the newest");
    ss_rec_reset(&r, true, 3000);
    push_frames(&r, 0, 100, 10, 3000, 0);          /* 3 KB frames: 64 KB holds about 2 GOPs */
    EXPECT(r.count > 0 && r.tab[r.first].key && ss_rec_bytes(&r) <= ARENA);
    EXPECT(r.tab[(r.first + r.count - 1) % TAB].ts_ms == 9900);

    IT("recording stops early when the arena is full: a shorter clip, not a broken one");
    ss_rec_reset(&r, true, 2000);
    push_frames(&r, 0, 30, 10, 1000, 0);
    EXPECT(ss_rec_trigger(&r, 3000, 2000, 20000));
    push_frames(&r, 3000, 200, 10, 1000, 30);
    EXPECT(r.state == SS_REC_DONE && r.ended == SS_REC_END_BYTES);
    EXPECT(ss_rec_bytes(&r) <= ARENA && r.tab[r.first].key);

    IT("recording stops early when the frame table is full");
    ss_rec_reset(&r, true, 2000);
    push_frames(&r, 0, 10, 10, 10, 0);
    EXPECT(ss_rec_trigger(&r, 1000, 2000, 60000));
    push_frames(&r, 1000, 300, 10, 10, 10);
    EXPECT(r.state == SS_REC_DONE && r.ended == SS_REC_END_FRAMES && r.count == TAB);

    IT("the millisecond clock wrapping does not end a clip early");
    ss_rec_reset(&r, true, 2000);
    push_frames(&r, 0xFFFFF000u, 30, 10, 100, 0);
    EXPECT(ss_rec_trigger(&r, 0xFFFFF000u + 3000u, 2000, 3000));
    EXPECT(r.state == SS_REC_RECORDING);
    push_frames(&r, 0xFFFFF000u + 3000u, 10, 10, 100, 30);
    EXPECT(r.state == SS_REC_RECORDING);
    push_frames(&r, 0xFFFFF000u + 4000u, 30, 10, 100, 40);
    EXPECT(r.state == SS_REC_DONE && r.ended == SS_REC_END_TIME);
}

/* ---------- 2. the clip list and the wire ---------- */

static cJSON *upload_json(const ss_clips_t *l, ss_clip_sent_t *sent)
{
    cJSON *root = cJSON_CreateObject();
    ss_clips_add_to_upload(l, root, sent);
    return root;
}

static void written_clip(ss_clips_t *l, int i, uint8_t fs, uint32_t bytes)
{
    l->c[i].fs = fs;
    l->c[i].bytes = bytes;
    l->c[i].duration_ms = 10033;
    l->c[i].width = 1280;
    l->c[i].height = 720;
    memset(l->c[i].sha256, 'a', 64);
    l->c[i].sha256[64] = '\0';
    ss_clips_written(l, i, 0);
}

static const char *OFFER =
    "{\"ok\":true,\"commands\":[],\"clip_upload\":{\"id\":\"cu-1\",\"image_id\":\"cam01_100_a1\","
    "\"url\":\"https://abc.supabase.co/storage/v1/object/upload/sign/media/s/e/clip.mp4?token=xyz\","
    "\"headers\":{\"x-upsert\":\"true\"},\"expires_at\":1795860000,\"max_bytes\":16777216}}";

static void test_list(void)
{
    ss_clips_t l;
    ss_clip_sent_t sent;
    ss_clip_offer_t off[4];
    char why[SS_REASON_LEN];
    const int64_t now = 1795852931;

    IT("a burst's clip is listed as recording in the first photo's own upload");
    ss_clips_init(&l);
    int a = ss_clips_add_recording(&l, "cam01_100_a1", now);
    EXPECT(a >= 0);
    cJSON *j = upload_json(&l, &sent);
    cJSON *w = cJSON_GetObjectItemCaseSensitive(j, "clips_waiting");
    EXPECT(cJSON_GetArraySize(w) == 1);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "state")->valuestring, "recording") == 0);
    EXPECT(!cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "bytes"));
    EXPECT(!cJSON_GetObjectItemCaseSensitive(j, "clip_done") && !cJSON_GetObjectItemCaseSensitive(j, "clips_lost"));
    cJSON_Delete(j);

    IT("nothing to say: nothing added");
    ss_clips_t empty;
    ss_clips_init(&empty);
    j = upload_json(&empty, &sent);
    EXPECT(cJSON_GetArraySize(j) == 0);
    cJSON_Delete(j);

    IT("the portal's clip_upload is read (one object, or an array)");
    EXPECT(ss_clips_parse_offers(OFFER, strlen(OFFER), off, 4) == 1);
    EXPECT(strcmp(off[0].id, "cu-1") == 0 && strcmp(off[0].image_id, "cam01_100_a1") == 0);
    EXPECT(off[0].header_count == 1 && strcmp(off[0].headers[0].name, "x-upsert") == 0);
    EXPECT(off[0].expires_at == 1795860000 && off[0].max_bytes == 16777216);
    const char *two = "{\"clip_upload\":[{\"id\":\"a\",\"image_id\":\"i1\",\"url\":\"https://h/p\"},"
                      "{\"id\":\"b\",\"image_id\":\"i2\",\"url\":\"https://h/q\"}]}";
    EXPECT(ss_clips_parse_offers(two, strlen(two), off, 4) == 2 && strcmp(off[1].image_id, "i2") == 0);

    IT("an unusable clip_upload is left out (not https, no id, a header the camera sets itself, spaces)");
    const char *bad[] = {
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"http://h/p\"}}",
        "{\"clip_upload\":{\"image_id\":\"i\",\"url\":\"https://h/p\"}}",
        "{\"clip_upload\":{\"id\":\"a\",\"url\":\"https://h/p\"}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p q\"}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p\",\"headers\":{\"Host\":\"x\"}}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p\",\"headers\":{\"Content-Length\":\"1\"}}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p\",\"headers\":{\"x\":\"a\\r\\nb\"}}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p\",\"headers\":{\"x\":1}}}",
        "{\"clip_upload\":{\"id\":\"a\",\"image_id\":\"i\",\"url\":\"https://h/p\",\"headers\":{\"a\":\"1\",\"b\":\"1\",\"c\":\"1\",\"d\":\"1\",\"e\":\"1\"}}}",
        "{\"clip_upload\":\"https://h/p\"}",
        "not json",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) EXPECT(ss_clips_parse_offers(bad[i], strlen(bad[i]), off, 4) == 0);

    IT("an address sent while recording is kept; the PUT starts as soon as the clip is written");
    EXPECT(ss_clips_parse_offers(OFFER, strlen(OFFER), off, 4) == 1);
    EXPECT(ss_clips_apply_offer(&l, &off[0], 1000, now) == SS_OFFER_TAKEN);
    EXPECT(l.c[a].state == SS_CLIP_RECORDING);
    EXPECT(ss_clips_next_put(&l, 1000) == -1);
    l.c[a].fs = 1;
    l.c[a].bytes = 2400000;
    ss_clips_written(&l, a, 9000);
    EXPECT(l.c[a].state == SS_CLIP_HAVE_URL);
    EXPECT(ss_clips_next_put(&l, 9000) == a);
    j = upload_json(&l, &sent);
    w = cJSON_GetObjectItemCaseSensitive(j, "clips_waiting");
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "state")->valuestring, "uploading") == 0);
    EXPECT(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "bytes")->valuedouble == 2400000);
    cJSON_Delete(j);

    IT("the URL is used until shortly before it expires (by the camera's clock)");
    /* expires 1795860000, now 1795852931: 7069 s left, less 30 s margin, capped at 2 hours */
    EXPECT(l.c[a].url_until_ms == 1000 + 7039ull * 1000ull);
    IT("the same address again (a retried reply) changes nothing");
    l.c[a].next_try_ms = 50000;
    EXPECT(ss_clips_apply_offer(&l, &off[0], 2000, now) == SS_OFFER_SAME && l.c[a].next_try_ms == 50000);
    l.c[a].next_try_ms = 9000;

    IT("no answer: the same URL is tried again, less and less often, up to every 5 minutes");
    EXPECT(!ss_clips_put_result(&l, a, 0, 10000, why, sizeof(why)));
    EXPECT(l.c[a].state == SS_CLIP_HAVE_URL && l.c[a].next_try_ms == 10000 + 15000);
    EXPECT(ss_clips_next_put(&l, 20000) == -1 && ss_clips_next_put(&l, 25000) == a);
    for (int k = 0; k < 10; k++) ss_clips_put_result(&l, a, 0, 30000, why, sizeof(why));
    EXPECT(l.c[a].next_try_ms == 30000 + 300000);

    IT("the URL runs out: back to ready, listed so the portal sends a new one");
    EXPECT(ss_clips_next_put(&l, 1000 + 7039ull * 1000ull) == -1);
    EXPECT(l.c[a].state == SS_CLIP_READY && l.c[a].url[0] == '\0');
    j = upload_json(&l, &sent);
    w = cJSON_GetObjectItemCaseSensitive(j, "clips_waiting");
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "state")->valuestring, "ready") == 0);
    cJSON_Delete(j);

    IT("a refused PUT spends the address; five refusals give the clip up");
    for (int k = 1; k <= SS_CLIP_REFUSALS_MAX; k++) {
        EXPECT(ss_clips_apply_offer(&l, &off[0], 100000, now) == SS_OFFER_TAKEN);
        bool gave_up = ss_clips_put_result(&l, a, 403, 100000, why, sizeof(why));
        EXPECT(gave_up == (k == SS_CLIP_REFUSALS_MAX));
        EXPECT(l.c[a].state == SS_CLIP_READY);
    }
    EXPECT(strstr(why, "refused the clip 5 times") != NULL);
    ss_clips_lose(&l, a, why);
    EXPECT(l.c[a].state == SS_CLIP_FREE && l.lost_count == 1);

    IT("a lost clip is reported until an upload carrying it is answered 2xx");
    j = upload_json(&l, &sent);
    cJSON *lost = cJSON_GetObjectItemCaseSensitive(j, "clips_lost");
    EXPECT(cJSON_GetArraySize(lost) == 1 && sent.lost_count == 1);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(lost, 0), "image_id")->valuestring, "cam01_100_a1") == 0);
    cJSON_Delete(j);
    int rm[4];
    EXPECT(ss_clips_confirm(&l, &sent, rm, 4) == 0 && l.lost_count == 0);

    IT("413 gives up at once");
    ss_clips_init(&l);
    a = ss_clips_add_recording(&l, "cam01_100_a1", now);
    written_clip(&l, a, 1, 2000000);
    ss_clips_apply_offer(&l, &off[0], 0, now);
    EXPECT(ss_clips_put_result(&l, a, 413, 0, why, sizeof(why)) && strstr(why, "too big"));

    IT("a clip over the portal's max_bytes is given up");
    ss_clips_init(&l);
    a = ss_clips_add_recording(&l, "cam01_100_a1", now);
    written_clip(&l, a, 1, 17000000);
    EXPECT(ss_clips_apply_offer(&l, &off[0], 0, now) == SS_OFFER_TOO_BIG);

    IT("an address for a clip the camera does not have");
    ss_clips_init(&l);
    EXPECT(ss_clips_apply_offer(&l, &off[0], 0, now) == SS_OFFER_UNKNOWN);

    IT("uploaded: clip_done carries id, image_id, bytes, duration_ms, sha256; confirmed by the 2xx");
    ss_clips_init(&l);
    a = ss_clips_add_recording(&l, "cam01_100_a1", now);
    written_clip(&l, a, 0, 2345678);
    ss_clips_apply_offer(&l, &off[0], 0, now);
    EXPECT(!ss_clips_put_result(&l, a, 200, 0, why, sizeof(why)));
    EXPECT(l.c[a].state == SS_CLIP_UPLOADED && l.c[a].url[0] == '\0' && strcmp(l.c[a].upload_id, "cu-1") == 0);
    j = upload_json(&l, &sent);
    cJSON *done = cJSON_GetObjectItemCaseSensitive(j, "clip_done");
    EXPECT(cJSON_GetArraySize(done) == 1 && sent.done_count == 1);
    cJSON *d0 = cJSON_GetArrayItem(done, 0);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(d0, "id")->valuestring, "cu-1") == 0);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(d0, "image_id")->valuestring, "cam01_100_a1") == 0);
    EXPECT(cJSON_GetObjectItemCaseSensitive(d0, "bytes")->valuedouble == 2345678);
    EXPECT(cJSON_GetObjectItemCaseSensitive(d0, "duration_ms")->valuedouble == 10033);
    EXPECT(strlen(cJSON_GetObjectItemCaseSensitive(d0, "sha256")->valuestring) == 64);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(d0, "content_type")->valuestring, "video/mp4") == 0);
    EXPECT(!cJSON_GetObjectItemCaseSensitive(j, "clips_waiting"));
    cJSON_Delete(j);

    IT("the portal did not find it in Storage and sends a new address: uploaded again, not deleted");
    ss_clip_offer_t again = off[0];
    strcpy(again.id, "cu-2");
    EXPECT(ss_clips_apply_offer(&l, &again, 5000, now) == SS_OFFER_TAKEN && l.c[a].state == SS_CLIP_HAVE_URL);
    EXPECT(ss_clips_confirm(&l, &sent, rm, 4) == 0);
    EXPECT(!ss_clips_put_result(&l, a, 200, 6000, why, sizeof(why)));
    j = upload_json(&l, &sent);
    cJSON_Delete(j);
    EXPECT(ss_clips_confirm(&l, &sent, rm, 4) == 1 && rm[0] == a);
    ss_clips_free(&l, a);
    EXPECT(l.c[a].state == SS_CLIP_FREE);

    IT("newest first in every list, at most four");
    ss_clips_init(&l);
    for (int k = 0; k < 6; k++) {
        char id[32];
        snprintf(id, sizeof(id), "cam01_%d_x", 100 + k);
        int i = ss_clips_add_recording(&l, id, now + k);
        written_clip(&l, i, 1, 1000);
    }
    j = upload_json(&l, &sent);
    w = cJSON_GetObjectItemCaseSensitive(j, "clips_waiting");
    EXPECT(cJSON_GetArraySize(w) == 4);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 0), "image_id")->valuestring, "cam01_105_x") == 0);
    EXPECT(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(w, 3), "image_id")->valuestring, "cam01_102_x") == 0);
    cJSON_Delete(j);

    IT("making room: the oldest written clip on that file system");
    EXPECT(strcmp(l.c[ss_clips_oldest_on(&l, 1)].image_id, "cam01_100_x") == 0);
    EXPECT(ss_clips_oldest_on(&l, 0) == -1);
    uint64_t b = 0;
    EXPECT(ss_clips_count_on(&l, 1, &b) == 6 && b == 6000);

    IT("every slot taken: no new clip (the caller reports it lost)");
    for (int k = 6; k < SS_CLIP_MAX; k++) EXPECT(ss_clips_add_recording(&l, "cam01_200_y", now) >= 0);
    EXPECT(ss_clips_add_recording(&l, "cam01_300_z", now) == -1);

    IT("too old: only a written clip, only with the clock set, after 7 days");
    ss_clip_t c;
    memset(&c, 0, sizeof(c));
    c.state = SS_CLIP_READY;
    c.ts = now;
    EXPECT(!ss_clip_too_old(&c, now + 7 * 86400));
    EXPECT(ss_clip_too_old(&c, now + 7 * 86400 + 1));
    EXPECT(!ss_clip_too_old(&c, 1000));               /* camera clock not set */
    c.state = SS_CLIP_RECORDING;
    EXPECT(!ss_clip_too_old(&c, now + 30 * 86400));

    IT("the lost list keeps the newest eight");
    ss_clips_init(&l);
    for (int k = 0; k < 10; k++) {
        char id[32];
        snprintf(id, sizeof(id), "cam01_%d_l", k);
        ss_clips_lose_id(&l, id, "storage full");
    }
    EXPECT(l.lost_count == SS_CLIP_LOST_MAX && strcmp(l.lost[0].image_id, "cam01_2_l") == 0);

    IT("the record beside the file: round trip, and no URL ever written");
    ss_clips_init(&l);
    a = ss_clips_add_recording(&l, "cam01_100_a1", now);
    written_clip(&l, a, 1, 2345678);
    ss_clips_apply_offer(&l, &off[0], 0, now);
    cJSON *rec = ss_clip_to_json(&l.c[a]);
    char *text = cJSON_PrintUnformatted(rec);
    EXPECT(strstr(text, "token") == NULL && strstr(text, "https") == NULL && strstr(text, "x-upsert") == NULL);
    EXPECT(strstr(text, "\"state\":\"ready\"") != NULL);
    ss_clip_t back;
    EXPECT(ss_clip_from_json(rec, &back));
    EXPECT(back.state == SS_CLIP_READY && back.bytes == 2345678 && back.fs == 1 && back.ts == now && strcmp(back.image_id, "cam01_100_a1") == 0);
    free(text);
    cJSON_Delete(rec);
    ss_clips_put_result(&l, a, 200, 0, why, sizeof(why));
    rec = ss_clip_to_json(&l.c[a]);
    EXPECT(ss_clip_from_json(rec, &back) && back.state == SS_CLIP_UPLOADED && strcmp(back.upload_id, "cu-1") == 0);
    cJSON_Delete(rec);
    EXPECT(!ss_clip_to_json(&(ss_clip_t){ .state = SS_CLIP_RECORDING }));

    IT("a damaged record is not read");
    const char *broken[] = {
        "{}",
        "{\"image_id\":\"x\",\"state\":\"ready\",\"fs\":1,\"ts\":0,\"duration_ms\":10,\"bytes\":10,\"width\":1,\"height\":1,\"sha256\":\"zz\"}",
        "{\"image_id\":\"x\",\"state\":\"uploaded\",\"fs\":1,\"ts\":0,\"duration_ms\":10,\"bytes\":10,\"width\":1,\"height\":1,"
        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",
        "{\"image_id\":\"x\",\"state\":\"ready\",\"fs\":2,\"ts\":0,\"duration_ms\":10,\"bytes\":10,\"width\":1,\"height\":1,"
        "\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",
    };
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); i++) {
        cJSON *bj = cJSON_Parse(broken[i]);
        EXPECT(!ss_clip_from_json(bj, &back));
        cJSON_Delete(bj);
    }

    IT("file names from image ids");
    char nm[48];
    ss_clip_base_name("cam01_1795852931_a3f10042", nm, sizeof(nm));
    EXPECT(strcmp(nm, "cam01_1795852931_a3f10042") == 0);
    ss_clip_base_name("../a b/c", nm, sizeof(nm));
    EXPECT(strcmp(nm, "___a_b_c") == 0);
    ss_clip_base_name("", nm, sizeof(nm));
    EXPECT(strcmp(nm, "clip") == 0);
}

/* ---------- set_clips ---------- */

static void test_set_clips(void)
{
    ss_command_t c[SS_REPLY_MAX_COMMANDS];
    IT("set_clips: defaults, limits and the reasons the portal shows");
    const char *ok = "{\"commands\":[{\"id\":\"k1\",\"type\":\"set_clips\",\"enabled\":true}]}";
    EXPECT(ss_parse_reply(ok, strlen(ok), c, 8) == 1);
    EXPECT(c[0].type == SS_CMD_SET_CLIPS && c[0].valid && c[0].u.clips.enabled);
    EXPECT(c[0].u.clips.duration_s == 10 && c[0].u.clips.pre_s == 2 && c[0].u.clips.max_mb == 4);
    const char *full = "{\"commands\":[{\"id\":\"k2\",\"type\":\"set_clips\",\"enabled\":true,\"duration_s\":15,\"pre_s\":0,\"max_mb\":8}]}";
    EXPECT(ss_parse_reply(full, strlen(full), c, 8) == 1 && c[0].valid);
    EXPECT(c[0].u.clips.duration_s == 15 && c[0].u.clips.pre_s == 0 && c[0].u.clips.max_mb == 8);
    struct { const char *body; const char *reason; } bad[] = {
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\"}]}", "enabled must be true or false" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":1}]}", "enabled must be true or false" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"duration_s\":4}]}", "duration_s must be 5 to 15" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"duration_s\":16}]}", "duration_s must be 5 to 15" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"duration_s\":9.5}]}", "duration_s must be 5 to 15" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"pre_s\":4}]}", "pre_s must be 0 to 3" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"max_mb\":0}]}", "max_mb must be 1 to 8" },
        { "{\"commands\":[{\"id\":\"b\",\"type\":\"set_clips\",\"enabled\":true,\"max_mb\":9}]}", "max_mb must be 1 to 8" },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        EXPECT(ss_parse_reply(bad[i].body, strlen(bad[i].body), c, 8) == 1);
        EXPECT(!c[0].valid && strcmp(c[0].reason, bad[i].reason) == 0);
    }
    const char *off = "{\"commands\":[{\"id\":\"k3\",\"type\":\"set_clips\",\"enabled\":false}]}";
    EXPECT(ss_parse_reply(off, strlen(off), c, 8) == 1 && c[0].valid && !c[0].u.clips.enabled);
}

/* ---------- 3. the MP4 boxes ---------- */

typedef struct { uint8_t *buf; size_t len, cap; int fail_after; } mem_t;

static int mem_write(void *ctx, const void *p, size_t n)
{
    mem_t *m = (mem_t *)ctx;
    if (m->fail_after >= 0 && m->len + n > (size_t)m->fail_after) return -1;
    if (m->len + n > m->cap) {
        m->cap = (m->len + n) * 2;
        m->buf = realloc(m->buf, m->cap);
    }
    memcpy(m->buf + m->len, p, n);
    m->len += n;
    return 0;
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

/* finds a box by path ("moov/trak/mdia/minf/stbl/stsz") and checks every size on the way adds up */
static const uint8_t *find_box(const uint8_t *p, size_t len, const char *path, uint32_t *size_out)
{
    char want[5] = { 0 };
    memcpy(want, path, 4);
    size_t off = 0;
    while (off + 8 <= len) {
        uint32_t sz = be32(p + off);
        if (sz < 8 || off + sz > len) return NULL;
        if (memcmp(p + off + 4, want, 4) == 0) {
            if (path[4] == '\0') { if (size_out) *size_out = sz; return p + off; }
            size_t skip = 8;
            if (memcmp(want, "stsd", 4) == 0) skip = 16;
            if (memcmp(want, "avc1", 4) == 0) skip = 86;
            return find_box(p + off + skip, sz - skip, path + 5, size_out);
        }
        off += sz;
    }
    return NULL;
}

static bool top_level_order(const uint8_t *p, size_t len)
{
    const char *order[] = { "ftyp", "moov", "mdat" };
    size_t off = 0;
    for (int i = 0; i < 3; i++) {
        if (off + 8 > len || memcmp(p + off + 4, order[i], 4) != 0) return false;
        off += be32(p + off);
    }
    return off == len;
}

static void test_mp4_boxes(void)
{
    static uint8_t frames_mem[90][700];
    ss_mp4_frame_t fr[90];
    for (int i = 0; i < 90; i++) {
        bool key = i % 30 == 0;
        fr[i].size = fake_frame(frames_mem[i], key, 200 + (uint32_t)i, (uint8_t)i);
        fr[i].data = frames_mem[i];
        fr[i].ts_ms = 1000u + (uint32_t)i * 33u + (i % 3 == 2 ? 1u : 0u);   /* 30 fps, as ms ticks land */
        fr[i].key = key;
    }
    ss_mp4_params_t p = { 1280, 720, 1795852931 };
    ss_mp4_info_t info;
    mem_t m = { NULL, 0, 0, -1 };

    IT("a fast start MP4: ftyp, moov, mdat, with sizes that add up");
    EXPECT(ss_mp4_write(fr, 90, &p, mem_write, &m, &info) == SS_MP4_OK);
    EXPECT(info.bytes == m.len && top_level_order(m.buf, m.len));
    EXPECT(info.samples == 90 && info.keyframes == 3);
    EXPECT(info.profile == 0x42 && info.level == 0x33);
    uint32_t sz;
    const uint8_t *stsz = find_box(m.buf, m.len, "moov/trak/mdia/minf/stbl/stsz", &sz);
    EXPECT(stsz && be32(stsz + 16) == 90);
    /* a P frame: 4-byte length + header byte + payload; a key frame drops SPS and PPS */
    EXPECT(stsz && be32(stsz + 20) == 4 + 1 + 200 && be32(stsz + 24) == 4 + 1 + 201);
    const uint8_t *stss = find_box(m.buf, m.len, "moov/trak/mdia/minf/stbl/stss", &sz);
    EXPECT(stss && be32(stss + 12) == 3 && be32(stss + 16) == 1 && be32(stss + 20) == 31 && be32(stss + 24) == 61);
    const uint8_t *avcc = find_box(m.buf, m.len, "moov/trak/mdia/minf/stbl/stsd/avc1/avcC", &sz);
    EXPECT(avcc && avcc[8] == 1 && avcc[9] == 0x42 && avcc[11] == 0x33 && avcc[12] == 0xff && avcc[13] == 0xe1);
    EXPECT(avcc && be32(avcc) == 8 + 11 + sizeof(SPS) + sizeof(PPS));
    const uint8_t *stco = find_box(m.buf, m.len, "moov/trak/mdia/minf/stbl/stco", &sz);
    const uint8_t *mdat = find_box(m.buf, m.len, "mdat", &sz);
    EXPECT(stco && mdat && be32(stco + 16) == (uint32_t)(mdat - m.buf) + 8);
    EXPECT(mdat && be32(mdat + 8) == 1 + 200 && mdat[12] == 0x65);   /* first sample: the IDR, no SPS */
    const uint8_t *mvhd = find_box(m.buf, m.len, "moov/mvhd", &sz);
    EXPECT(mvhd && be32(mvhd + 20) == 1000 && be32(mvhd + 24) >= 2960 && be32(mvhd + 24) <= 3000);
    const uint8_t *stts = find_box(m.buf, m.len, "moov/trak/mdia/minf/stbl/stts", &sz);
    uint32_t total = 0, entries = stts ? be32(stts + 12) : 0;
    for (uint32_t e = 0; e < entries; e++) total += be32(stts + 16 + e * 8);
    EXPECT(stts && total == 90);
    const uint8_t *tkhd = find_box(m.buf, m.len, "moov/trak/tkhd", &sz);
    EXPECT(tkhd && be32(tkhd + 84) == (1280u << 16) && be32(tkhd + 88) == (720u << 16));
    free(m.buf);

    IT("refuses a clip that does not start on a key frame, or has no SPS/PPS");
    m = (mem_t){ NULL, 0, 0, -1 };
    EXPECT(ss_mp4_write(fr + 1, 10, &p, mem_write, &m, &info) == SS_MP4_ERR_NO_KEY);
    uint8_t idr_only[64];
    ss_mp4_frame_t lone = { idr_only, 0, 0, true };
    static const uint8_t idr[] = { 0, 0, 0, 1, 0x65, 0x88, 0x84 };
    memcpy(idr_only, idr, sizeof(idr));
    lone.size = sizeof(idr);
    EXPECT(ss_mp4_write(&lone, 1, &p, mem_write, &m, &info) == SS_MP4_ERR_NO_PARAMS);
    EXPECT(ss_mp4_write(fr, 0, &p, mem_write, &m, &info) == SS_MP4_ERR_ARGS);
    free(m.buf);

    IT("a write that fails stops the file with an error");
    m = (mem_t){ NULL, 0, 0, 5000 };
    EXPECT(ss_mp4_write(fr, 90, &p, mem_write, &m, &info) == SS_MP4_ERR_WRITE);
    free(m.buf);

    IT("three-byte start codes and trailing zero bytes are read as the encoder means them");
    static const uint8_t mixed[] = { 0, 0, 1, 0x67, 0x42, 0x00, 0x1f, 0x99, 0, 0, 1, 0x68, 0xce, 0x38, 0x80, 0, 0,
                                     0, 0, 0, 1, 0x65, 0x11, 0x22, 0x00, 0x00 };
    uint32_t pos = 0, nl = 0;
    const uint8_t *nal;
    int seen = 0;
    while (ss_h264_next_nal(mixed, sizeof(mixed), &pos, &nal, &nl)) {
        seen++;
        if (seen == 1) EXPECT(nal[0] == 0x67 && nl == 5);
        if (seen == 2) EXPECT(nal[0] == 0x68 && nl == 4);
        if (seen == 3) EXPECT(nal[0] == 0x65 && nl == 3);
    }
    EXPECT(seen == 3);
    EXPECT(ss_mp4_sample_size(mixed, sizeof(mixed)) == 4 + 3);
}

/* ---------- a real H.264 stream through the recorder into MP4 files ---------- */

typedef struct { const uint8_t *p; uint32_t n; bool key; } au_t;

/* splits an Annex B stream into frames: a slice with first_mb_in_slice 0 (or anything that is
 * not a slice) after a slice starts a new one, and the SPS, PPS and SEI before a slice belong to
 * it (as the camera's encoder hands them over) */
static int split_frames(const uint8_t *s, uint32_t len, au_t *out, int max)
{
    int n = 0;
    uint32_t i = 0, cur = 0;
    bool open = false, has_vcl = false, key = false;
    for (;;) {
        uint32_t j = i;
        while (j + 4 <= len && !(s[j] == 0 && s[j + 1] == 0 && s[j + 2] == 1)) j++;
        bool end = j + 4 > len;
        uint32_t sc = end ? len : ((j > 0 && s[j - 1] == 0) ? j - 1 : j);
        uint8_t t = end ? 0 : (s[j + 3] & 0x1f);
        bool vcl = !end && (t == 1 || t == 5);
        bool mb0 = vcl && (s[j + 4] & 0x80);   /* ue(v) 0 is the single bit 1 */
        if (has_vcl && (end || !vcl || mb0)) {
            if (n < max) { out[n].p = s + cur; out[n].n = sc - cur; out[n].key = key; n++; }
            open = has_vcl = key = false;
        }
        if (end) break;
        if (!open) { cur = sc; open = true; }
        if (vcl) { has_vcl = true; if (t == 5) key = true; }
        i = j + 3;
    }
    return n;
}

typedef struct { FILE *f; } file_w_t;
static int file_write(void *ctx, const void *p, size_t n) { return fwrite(p, 1, n, ((file_w_t *)ctx)->f) == n ? 0 : -1; }

static int stream_clip(const char *path, const char *dir, uint32_t pre_ms, uint32_t post_ms, uint32_t trigger_frame,
                       uint32_t arena_mb, const char *name)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("  cannot open %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *s = malloc((size_t)len);
    if (fread(s, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(s); return -1; }
    fclose(f);
    static au_t au[4000];
    int n = split_frames(s, (uint32_t)len, au, 4000);

    uint32_t cap = arena_mb * 1024u * 1024u;
    uint8_t *big = malloc(cap);
    static ss_rec_entry_t t[512];
    ss_rec_t r;
    ss_rec_init(&r, big, cap, t, 512);
    ss_rec_reset(&r, pre_ms > 0, pre_ms);
    /* 30 frames a second on a millisecond clock, as the hub callback stamps them */
    for (int i = 0; i < n && r.state != SS_REC_DONE; i++) {
        uint32_t ts = 5000u + (uint32_t)((uint64_t)i * 1000u / 30u);
        if ((uint32_t)i == trigger_frame) ss_rec_trigger(&r, ts, pre_ms, post_ms);
        ss_rec_push(&r, au[i].p, au[i].n, ts, au[i].key);
    }
    static ss_mp4_frame_t fr[512];
    uint32_t count = ss_rec_frames(&r, fr, 512);
    char out[512];
    snprintf(out, sizeof(out), "%s/%s.mp4", dir, name);
    file_w_t fw = { fopen(out, "wb") };
    ss_mp4_params_t p = { 1280, 720, 1795852931 };
    ss_mp4_info_t info;
    int rc = fw.f ? ss_mp4_write(fr, count, &p, file_write, &fw, &info) : -1;
    if (fw.f) fclose(fw.f);
    printf("  %s: %d frames in the stream, clip of %u frames, %u key frames, %.2f s, %.2f MB (%s)%s\n",
           name, n, info.samples, info.keyframes, info.duration_ms / 1000.0, info.bytes / 1048576.0,
           r.ended == SS_REC_END_TIME ? "full length" : r.ended == SS_REC_END_BYTES ? "size limit reached" : "other end",
           rc == 0 ? "" : " FAILED");
    free(big);
    free(s);
    return rc;
}

int main(int argc, char **argv)
{
    printf("== Alarm clips: recorder, clip list, set_clips, MP4 ==\n");
    test_recorder();
    test_list();
    test_set_clips();
    test_mp4_boxes();
    if (argc >= 3) {
        IT("a real H.264 stream: 2 s lead-in, 8 s after (the defaults)");
        EXPECT(stream_clip(argv[1], argv[2], 2000, 8000, 120, 4, "clip_default") == 0);
        IT("no lead-in (pre_s 0): starts at the next key frame, 10 s");
        EXPECT(stream_clip(argv[1], argv[2], 0, 10000, 125, 4, "clip_no_lead_in") == 0);
        IT("the longest: 3 s lead-in, 12 s after");
        EXPECT(stream_clip(argv[1], argv[2], 3000, 12000, 150, 8, "clip_15s") == 0);
        IT("a 1 MB limit: ends early, still a whole MP4");
        EXPECT(stream_clip(argv[1], argv[2], 2000, 8000, 120, 1, "clip_1mb") == 0);
    }
    if (failures) printf("%d of %d clip checks FAILED\n", failures, checks);
    else printf("All %d clip checks passed\n", checks);
    return failures ? 1 : 0;
}
