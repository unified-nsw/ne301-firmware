# SiteSentry firmware for the NE301

Unified Security's fork of CamThink's NE301 firmware v4.3.1, for SiteSentry, Unified Security's
camera alert portal. This page says what the fork changes, every new setting and reply command,
the exact JSON the camera now sends, how to build it, how to load it onto the bench camera, how
to recover a camera that will not start, and how to test it on the bench.

**Only one camera runs this firmware: the bench camera** (build 4.3.1.9002 tested by Lucas on
30 Nov: detection works and the label is on every photo; build 9003, release `us-v4.3.1-3`, is on
it now: detect mode on mains with the photo label and check-ins every 10 seconds; build 9004,
release `us-v4.3.1-4`, adds alarm clips, build 9005, release `us-v4.3.1-5`, adds the
Solar power setting, and build 9006, release `us-v4.3.1-6`, adds live video on demand; build 9007,
release `us-v4.3.1-7`, fixes its certificate checks; build 9008, release `us-v4.3.1-8`, adds
instant wake, and build 9009, release `us-v4.3.1-9`, makes it read NanoMQ's refusals; build 9010,
release `us-v4.3.1-10`, fixes live video quality and adds `set_video`; build 9011, release
`us-v4.3.1-11`, adds `set_image` and reports the ISP; build 9012, release `us-v4.3.1-12`, fixes
automatic white balance; build 9013, release `us-v4.3.1-13`, adds Recording mode and hang recovery
and restarted in a loop on the bench after a brown-out; build 9014, release `us-v4.3.1-14`, fixes that
loop and guards against a damaged SD card; none of 9008 to 9012 or 9014 has run on a camera yet).
Everything was compiled with CamThink's own toolchain and the parts that do not need hardware
were tested on a computer. Every item in the bench test plan below must pass before a second
camera gets this firmware.

Related: `CHANGES.md` (every change, file by file), `docs/SITESENTRY-BUILD.md` (building),
`docs/PORTAL-CHANGES.md` (what the portal must change to match).

## Contents

1. [What the fork does](#what-the-fork-does)
2. [What changes on a camera with nothing set up](#what-changes-on-a-camera-with-nothing-set-up)
3. [Reply commands](#reply-commands)
4. [What the camera sends](#what-the-camera-sends)
5. [Patch 5: the schedule on the camera](#patch-5-the-schedule-on-the-camera)
6. [Patch 6: detect mode](#patch-6-detect-mode)
7. [Check-ins, report_health and live snapshots](#check-ins-report_health-and-live-snapshots)
8. [The photo label (OSD)](#the-photo-label-osd)
9. [The power source setting](#the-power-source-setting)
10. [Alarm clips](#alarm-clips)
11. [Live video on demand (9006)](#live-video-on-demand-9006)
12. [Instant wake (9008)](#instant-wake-9008)
13. [Live video quality (9010)](#live-video-quality-9010)
14. [Image colour and exposure (9011)](#image-colour-and-exposure-9011)
15. [Automatic white balance fixed (9012)](#automatic-white-balance-fixed-9012)
16. [Automatic white balance on the OS04C10 (9013)](#automatic-white-balance-on-the-os04c10-9013)
17. [Recording mode (9013)](#recording-mode-9013)
18. [The label on top of the AI boxes (9013)](#the-label-on-top-of-the-ai-boxes-9013)
19. [Hang recovery (9013)](#hang-recovery-9013)
20. [The restart loop and the damaged card (9014)](#the-restart-loop-and-the-damaged-card-9014)
21. [The service that hung from the start (9015)](#the-service-that-hung-from-the-start-9015)
22. [Formatting the SD card (9016)](#formatting-the-sd-card-9016)
23. [The web server fault after 9016 (9017)](#the-web-server-fault-after-9016-9017)
24. [Playing a recording (9018)](#playing-a-recording-9018)
25. [The stack overflow in the format (9019)](#the-stack-overflow-in-the-format-9019)
26. [The format that was not checked (9020)](#the-format-that-was-not-checked-9020)
27. [What the camera stores](#what-the-camera-stores)
28. [Building](#building)
29. [Loading it onto the bench camera](#loading-it-onto-the-bench-camera)
30. [Recovering a camera that will not start](#recovering-a-camera-that-will-not-start)
31. [Bench test plan](#bench-test-plan)
32. [Known limits and what is not built](#known-limits-and-what-is-not-built)
33. [Licence](#licence)

## What the fork does

| Patch | What | State |
|---|---|---|
| Upload fix | A failed webhook POST is now retried (stock counted it as sent). INSTANT webhook uploads now carry the AI result (stock sent `"ai_result": null`) | Built, compiled |
| 1 | `health` in every upload: power source, battery, network and signal, firmware, SD card, uptime | Built, compiled |
| 2 | Reply commands: the camera reads the JSON body of the portal's 2xx reply and acts on allowlisted commands, reporting back in its next upload | Built, compiled, host tested |
| 3 | TLS: the webhook checks the server's certificate and host name | Built, compiled, host tested |
| 4 | SD archive and `upload_original` | **Not built.** `upload_original` is answered "not supported yet" |
| 5 | The site's arming schedule on the camera (`set_schedule`), with the portal's arming rule ported to C | Built, compiled, host tested against the portal's own test cases |
| 6 | Detect mode: upload a burst only when the site is armed and a person or vehicle is seen; check-ins with no photo | Built, compiled (the gate and rules host tested) |
| Lucas, 30 Nov | `report_health`, `set_checkin_interval`, `live_snapshots` | Built, compiled, host tested (parsing) |
| Branding | The camera's own web pages say SiteSentry, with the Unified Security logo | Built, screenshots taken |
| Lucas, 30 Nov | Photo label (OSD) burned into every photo by the camera; `set_osd`; a SiteSentry tab on the camera's Capture settings page | Built (9002), compiled, host tested, sample images checked |
| Lucas, 30 Nov | Power source setting (`set_power`, web page): auto, mains or battery | Built (9002), compiled, host tested |
| Bench, 30 Nov | Check-ins follow a change of power source, override or interval at once (9002 kept the old interval); a check-in after every web page change; "Check in now" on the web page | Built (9003), compiled, host tested |
| Lucas, 30 Nov | Smaller photo label (small, medium, large; small by default), the band only behind the text, and the same label on the camera's live video stream (`set_osd` `size` and `live_view`, web page) | Built (9003), compiled, host tested, sample images checked |
| Lucas, 30 Nov | Alarm clips: a 10 second H.264 clip of each detect burst (2 s before, 8 s after), kept on the SD card or flash, uploaded straight to Storage through a one-time address from the portal (`set_clips`, `clip_upload`, `clips_waiting`, `clip_done`, `clips_lost`; web page switch) | Built (9004), compiled, host tested, MP4s made from a real H.264 stream checked with ffprobe and played in Chrome |
| Lucas, 30 Nov | Solar power setting (`set_power` `solar`, web page): detect mode and clips keep running at night, the battery is reported, check-ins at the battery interval, clips pause below 30% battery until 40% (`sitesentry.clips_state`) | Built (9005), compiled, host tested |
| Lucas, 30 Nov | Live video on demand (`live_stream`): the camera's RTMP push to an address the portal gives, only while someone watches, stopping by itself; `rtmps://` with the webhook's certificate checks (`sitesentry.live_stream`) | Built (9006), compiled, host tested (the camera's own RTMP code published a real H.264 stream over `rtmp://` and `rtmps://` to an RTMP server on the build computer) |
| Bench, 1 Dec | Live video quality: an encoder output buffer the worst frame fits, QP 18 to 40, a QP-floor ladder that comes back down, `set_video` `standard` (2 Mbit/s) or `hd` (4 Mbit/s), and the encoder's numbers in `sitesentry.video` and the log | Built (9010), compiled, host tested (with a simulated encoder) |
| Bench, 2 Dec | Automatic white balance on the OS04C10, the bench camera's real sensor (9011 and 9012 worked on CamThink's IMX335 table, unused in this build): `auto` turns ST's algorithm on with the profiles warmest first; presets mix neighbouring profiles by mired; `wb_profile` named; `sitesentry.image.sensor` | Built (9013), compiled, host tested (ST's algorithm frame by frame on the OS04C10 tuning) |
| Bench, 1 Dec | Image colour (corrected in 9013: the analysis below was of the IMX335 table, not the bench camera's OS04C10): the cause of the warm cast found (the IMX335 tuning stops ST's automatic white balance from starting, so no white balance is applied), white balance presets on the tuning's own profiles, anti-flicker 50 Hz by default, Indoor or Outdoor, all through `set_image`; the ISP's numbers and the sensor's frame rate in `sitesentry.image` and the log | Built (9011), compiled, host tested (ST's own white balance and exposure code on the camera's own tuning) |
| Bench, 1 Dec | (Corrected in 9013: not the bench camera's sensor) Automatic white balance works on the IMX335: the profile without a reference colour (D65) is left out of the list the automatic white balance is given (wb auto, built-in tunings only), so ST's code starts; presets and the custom tuning unchanged; `awb_ok` true, a plain log line if it ever fails | Built (9012), compiled, host tested (ST's own white balance run frame by frame on the camera's tuning) |
| Lucas, 2 Dec | Recording mode (`set_record_mode`, `upload_recording`): on a detection the camera records to its SD card from 2 s before until 5 s after the last detection, at most 5 minutes a file, kept in a crash-safe index on the card with the oldest overwritten when full; a recording is uploaded (index first, plays on phones) only when someone plays it; `recordings_new`, `recordings_gone`, `sitesentry.sd`; and a check-in at once when mains power goes or comes back (decision 229) | Built (9013), compiled, host tested (FileX itself, FAT32 and exFAT, with power cuts at every sector write; recordings from a real H.264 stream checked with ffprobe and ffmpeg frame by frame and played in Chrome) |
| Lucas, 2 Dec | Playing a recording quickly (`play_recording`, `stop_playback`): the camera streams a recording from its SD card through the live video push, one frame at a time at its own pace, so it starts about as fast as live view; dragging to another event switches without a reconnect; detect bursts pause it; the 17 pure modules built for size to make room | Built (9018), compiled, host tested (FileX, a recording read while it is written, seek, pacing, the burst rule, the shared push); not yet on the bench |
| Lucas, 2 Dec | The photo label is drawn on top of everything: the live stream's AI boxes stop at the top of the label's rows on every path (the camera draws no zone or grid); the band's size for the portal | Built (9013), compiled, host tested (the draw order on a synthetic frame) |
| Bench, 1 Dec | Hang recovery: a supervisor, the only feeder of the hardware watchdog, restarts the camera cleanly when a key task stops making progress or no check-in is answered for 5 minutes with the network up, backing off so it cannot loop; a hang report in NVS sent once as `sitesentry.last_restart`, with unexpected resets (watchdog, brown-out, lock-up) from the reset flags; the ISP hot-swap no longer races the ISP's own algorithms | Built (9013), compiled, host tested (the rules, the back-off, the report) |
| Lucas, 1 Dec | Instant wake (`set_wake`): a mains or solar camera keeps an MQTT-over-TLS connection to the portal's wake server; a message on its own topic means "check in now" and nothing else (`sitesentry.wake`) | Built (9008), compiled, host tested (the camera's own MQTT client and TLS code against mosquitto over TLS on the build computer) |

The code is in `Custom/Services/SiteSentry/` (new files) with small, marked hooks in the webhook
service, the capture path (`system_service.c`), the upload queue and the service list.

## What changes on a camera with nothing set up

"Nothing set up" means the portal has never sent `set_schedule`, `set_detect` or
`set_checkin_interval`. Such a camera behaves like stock firmware, with these differences:

- **Every upload carries `health`** (and, after a command, `ack_command_ids` /
  `failed_command_ids`). The portal already reads these and ignores what it does not know.
- **`image_id` is longer**: `cam01_<seconds>_<boot tag><sequence>`, for example
  `cam01_1795852931_a3f10042`, so two photos in the same second never share an id.
- **The webhook refuses a server certificate it cannot trust** (patch 3). If the portal's
  certificate does not lead to one of the built-in roots (Let's Encrypt ISRG X1, X2, YR and YE,
  GlobalSign R3, DigiCert G2, GTS R1 and R4; see "Certificates and roots (9007)"), or is for a
  different host name, uploads stop until that is
  fixed. Vercel's certificates come from Let's Encrypt, so this should pass; it is the first
  thing to check on the bench.
- **A failed upload is retried** instead of being marked sent.
- **The portal's reply is read.** Stock firmware ignored the body; the fork acts on commands in
  it (only the allowlist below).
- **The web pages are rebranded**, and Capture settings has a SiteSentry tab (photo label and
  power source).
- **Alarm clips are off** (9004) until the portal sends `set_clips`: nothing is recorded, the
  video stream is not started for them and uploads carry no clip fields.
- **Every photo carries the photo label** (build 9002, smaller from 9003): along the bottom,
  the logo, the device name (until the portal sends the site and camera names) and the time.
  Lucas decided the camera draws it, so it is on by default; `set_osd` or the web page turns it
  off. From 9003 the camera's live view (and RTSP and RTMP) carries the same label.
- **The camera's own RTMP setting** (Application Management, RTMP) works as before, and from
  9006 also accepts `rtmps://` (stock firmware refused it), with the webhook's certificate checks.
  Its log line "Connecting to ..." now hides the stream key.

- **Instant wake is off** (9008) until the portal sends `set_wake`: no connection is made.
- **Recording mode is off** (9013) until the portal sends `set_record_mode`: nothing is written to
  the SD card and no `/rec` folder is made. A camera that had clips on is in mode `clips`.
- **FileX's fault tolerance is on for every SD card** (9013): each change to the card's FAT and
  folders is logged on the card first, so a power cut cannot leave the card unreadable (photos and
  clips stored on the card included). The card gains one small log cluster; see "Recording mode
  (9013)", writing.
- **A check-in follows a power source change** (9013, decision 229), but only on a camera that
  checks in at all (something turned on).
- **Hang recovery is always on** (9013): a camera whose SiteSentry task, uploads, video stream,
  network stack or wake loop stops making progress restarts itself (see "Hang recovery (9013)");
  the 5 minute no-answer rule applies only once check-ins are on. After an unexpected restart the
  next upload carries `sitesentry.last_restart`.
- **The colours are white balanced** (9013 on the OS04C10, the bench camera's sensor; 9012 did this
  only for the IMX335, which this build does not use): `wb` stays `auto`, and the automatic
  white balance now runs (CamThink ship the OS04C10 tuning with it off and fixed daylight gains, so
  indoor pictures came out warm); anti-flicker is 50 Hz (9011). See "Automatic white balance on the OS04C10 (9013)".

No detect loop, no check-ins, no live view, no live video and no wake connection run until the
portal turns them on.

## Reply commands

The portal answers every upload with `200` and

```json
{ "ok": true, "commands": [ { "id": "6f1c...", "type": "capture", "count": 2 } ] }
```

Rules the camera keeps:

- At most 8 commands are read from one reply; the rest wait for the next reply. A reply body
  over 8 KB is not read at all.
- A command needs an `id` of 1 to 63 printable characters; one without is ignored (it could not
  be acknowledged).
- **Each id is acted on at most once.** The camera remembers the last 32 ids. When the portal
  sends an id again (it resends until it sees the ack), the camera does not do it again; it
  just reports the result again.
- The result goes in the next upload or check-in (see below) and keeps being sent until an
  upload carrying it is answered 2xx.
- Settings commands are carried out inside the upload that received them, so even a battery
  camera applies them before it sleeps. Taking photos and rebooting are done just after.
- Anything not on the list is refused with the reason `unknown command`.

| Command | Fields | What the camera does | Refused when |
|---|---|---|---|
| `capture` | `count` 1 to 3 | Takes that many photos about 1 second apart (plus upload time), with AI, uploaded as `trigger_type: "remote"`. Done when at least one photo was taken | count not a whole number 1 to 3 |
| `set_check_time` | `time` `"HH:MM"` | Sets the camera's timer to one photo a day at that time (the daily check photo, `trigger_type: "rtc"`) | time not HH:MM; or the camera's timer is set up for something else (an interval or several times a day), so an installer's setting is never silently replaced |
| `set_confidence` | `confidence` 0.30 to 0.90 | Sets the camera's AI confidence threshold (rounded to a whole percent) | outside 0.30 to 0.90 |
| `reboot` | none | Saves the ack first, waits for a running capture, then restarts. Never restarts if the ack could not be saved, so it can never repeat | the state file cannot be written |
| `upload_original` | | Not built (needs patch 4) | always: "not supported yet" |
| `set_schedule` | see [patch 5](#patch-5-the-schedule-on-the-camera) | Stores the site's arming schedule | the payload cannot be read (the reason says which part) |
| `set_detect` | `enabled` (required), `record_while_disarmed`, `interval_ms` 500 to 10000 (1000), `burst` 1 to 5 (3), `burst_gap_ms` 500 to 5000 (1000), `cooldown_s` 5 to 600 (30) | Turns detect mode on or off. A field left out takes its default, shown in brackets | a value outside its range |
| `report_health` | none | Sends a check-in with fresh health straight away (carrying this command's ack) | never |
| `set_checkin_interval` | `enabled` (default true), `mains_s` 5 to 3600 (10), `battery_s` 300 to 86400 (1800) | Sets how often the camera checks in | a value outside its range |
| `live_snapshots` | `interval_s` 1 to 10 (2), `duration_s` 0 to 120 (60); 0 stops a running one | Uploads a frame every `interval_s` for `duration_s` | the camera is on battery (solar is allowed, 9005), or in Low power mode |
| `set_osd` | `enabled` (true), `site_name` (""), `camera_name` (""), `show_logo` (true), `show_time` (true), `size` (`small`, `medium`, `large`; 9003), `live_view` (true; 9003) | Sets the photo label, see [below](#the-photo-label-osd). Each `set_osd` replaces the whole label setting, except `size` and `live_view`, which keep the camera's value when left out | a switch that is not true or false; a name that is not text or is over 200 bytes; a size that is not small, medium or large |
| `set_power` | `power`: `"auto"`, `"mains"`, `"battery"` or (9005) `"solar"` (required) | Sets the power source the camera acts on, see [below](#the-power-source-setting) | any other value: "power must be auto, mains, battery or solar" (9002 to 9004 refuse `solar` with "power must be auto, mains or battery") |
| `set_clips` | `enabled` (required), `duration_s` 5 to 15 (10), `pre_s` 0 to 3 (2), `max_mb` 1 to 8 (4) (9004) | Turns alarm clips on or off, see [below](#alarm-clips). A field left out takes its default | a value outside its range; turning clips on while the camera acts on battery power ("the camera is on battery power, clips need mains power"); accepted on solar (9005), even with the battery low (clips then wait for 40%) |
| `live_stream` | start: `url` (`rtmp://` or `rtmps://`, host and app), `key` (1 to 255 characters), `duration_s` 30 to 600 (120); or `stop: true` (9006) | Streams the camera's live video to that address until `duration_s` runs out or a stop arrives, see [below](#live-video-on-demand-9006). A new start replaces a running one and restarts the timer | the camera acts on battery, or is in Low power mode; the installer's own RTMP stream is running; a field outside its limits |
| `set_image` | `wb` (`auto`, `warm`, `office`, `neutral`, `daylight`), `anti_flicker` (`off`, `50`, `60`), `scene` (`indoor`, `outdoor`), each optional, at least one (9011) | Sets the white balance preset, anti-flicker and the stock Indoor or Outdoor ISP mode, kept and applied live, see [below](#image-colour-and-exposure-9011). A field left out keeps the camera's value | a value not in its list; `max_exposure` (not built); `wb` or `anti_flicker` without `scene` while the installer's custom tuning is in use |
| `set_record_mode` | `mode` (`off`, `clips`, `recording`; required), `pre_s` 0 to 3 (2), `post_s` 2 to 30 (5), `max_s` 30 to 600 (300) (9013) | Sets the mode, see [Recording mode](#recording-mode-9013). Recording turns clips off and back; kept across restarts | a value outside its range; clips or recording on battery; recording in Low power mode; recording with no card ("no SD card") or one that cannot be written ("no SD card: the card in the camera cannot be written") |
| `upload_recording` | `recording_id` (required), `url` (https, required), `headers`, `expires_at`, `max_bytes` (9013) | Sends that recording from the SD card to the address, index first; the outcome is `recording_done` or `recording_failed` | a field that cannot be read; 4 uploads already waiting |
| `play_recording` | `recording_id` (required), `offset_ms` (0), `url` and `key` (as `live_stream`), `duration_s` 30 to 600 (300), `speed` 1 (9018) | Streams that recording from the SD card through the live video push, from the key frame at or before `offset_ms`; a new one replaces it (same address: no reconnect). See [Playing a recording](#playing-a-recording-9018) | a field that cannot be read; the same refusals as `live_stream`; recovery or safe mode; no card, card error, recording gone, a format running; `speed` other than 1 |
| `stop_playback` | none (9018) | Stops playback (live view is not touched) | none |
| `set_wake` | `enabled` (required); with true: `host`, `port`, `username`, `password`, `topic` (9008) | Keeps the wake server's settings (the key in NVS) and holds an MQTT-over-TLS connection to it while on mains or solar in Full speed; a message on the topic means "check in now", see [below](#instant-wake-9008). `enabled: false` disconnects and forgets them | a field outside its limits; the key could not be saved. Accepted on battery (it then does not connect) |

Examples, as the portal would send them:

```json
{ "ok": true, "commands": [
  { "id": "c-1", "type": "capture", "count": 2 },
  { "id": "c-2", "type": "set_check_time", "time": "06:00" },
  { "id": "c-3", "type": "set_confidence", "confidence": 0.5 },
  { "id": "c-4", "type": "reboot" },
  { "id": "c-5", "type": "set_detect", "enabled": true, "record_while_disarmed": false },
  { "id": "c-6", "type": "report_health" },
  { "id": "c-7", "type": "set_checkin_interval", "mains_s": 10, "battery_s": 1800 },
  { "id": "c-8", "type": "live_snapshots", "interval_s": 2, "duration_s": 60 },
  { "id": "c-9", "type": "set_osd", "site_name": "Test Yard", "camera_name": "Sim Camera" },
  { "id": "c-10", "type": "set_power", "power": "mains" },
  { "id": "c-11", "type": "set_clips", "enabled": true, "duration_s": 10, "pre_s": 2 },
  { "id": "c-12", "type": "live_stream", "url": "rtmps://video.unifiedsec.com.au:1936/live",
    "key": "cam-7f3a?user=cam&pass=<one-time token>", "duration_s": 120 },
  { "id": "c-13", "type": "set_wake", "enabled": true, "host": "video.unifiedsec.com.au",
    "port": 8883, "username": "<camera_id>", "password": "<wake key>", "topic": "ss/<camera_id>/wake" },
  { "id": "c-14", "type": "set_image", "wb": "office", "anti_flicker": "50", "scene": "indoor" },
  { "id": "c-15", "type": "set_record_mode", "mode": "recording", "pre_s": 2, "post_s": 5, "max_s": 300 },
  { "id": "c-16", "type": "upload_recording", "recording_id": "20261202T031522Z_a3f10007",
    "url": "https://<project>.supabase.co/storage/v1/object/upload/sign/recordings/...?token=...",
    "headers": { "x-upsert": "true" }, "expires_at": 1796184922, "max_bytes": 167772160 }
] }
```

## What the camera sends

Every POST goes to the Webhook URL set on the camera, `multipart/form-data` with boundary
`----NE301WebhookBoundary`, `Authorization: Bearer <the camera's secret>`. The `metadata` part is
one JSON object. All fork fields are at the top level, beside `device_info`.

### A detection (detect mode, site armed)

Parts: `metadata` (below) and `image` (the JPEG). One upload per photo of the burst.

```json
{
  "metadata": { "image_id": "cam01_1795852931_a3f10042", "timestamp": 1795852931, "format": "jpeg",
                "width": 1280, "height": 720, "size": 118642, "quality": 60, "trigger_type": "detect" },
  "device_info": { "device_name": "NE301-278C51", "serial_number": "SN202500001" },
  "ai_result": { "model_name": "...", "model_version": "...", "inference_time_ms": 48,
                 "confidence_threshold": 0.5, "nms_threshold": 0.5,
                 "ai_result": { "type": 1, "type_name": "object_detection", "detection_count": 1,
                                "detections": [ { "index": 0, "class_name": "person", "confidence": 0.87,
                                                  "x": 0.41, "y": 0.23, "width": 0.15, "height": 0.54 } ],
                                "poses": [], "pose_count": 0 } },
  "health": { "power_source": "mains", "network": "lte", "rssi_dbm": -77, "csq": 18,
              "fw_version": "us-v4.3.1-1", "sd_status": "missing", "uptime_s": 86412 },
  "ack_command_ids": [ "c-5" ],
  "sitesentry": { "armed": true, "schedule": "ok", "detect": true, "record_while_disarmed": false,
                  "power_mode": "full_speed" }
}
```

The second and third photos of a burst carry the same `trigger_type: "detect"` and their own
`image_id`; their `ai_result` may or may not list the person (they are taken regardless, as
evidence). The burst is the photos with `trigger_type` `detect` from one camera a few seconds
apart.

### A check-in (no photo)

Parts: `metadata` only. There is **no `image` part**.

```json
{
  "metadata": { "image_id": "cam01_1795852941_a3f10043", "timestamp": 1795852941, "trigger_type": "checkin" },
  "device_info": { "device_name": "NE301-278C51", "serial_number": "SN202500001" },
  "ai_result": null,
  "health": { "power_source": "mains", "network": "wifi", "rssi_dbm": -61,
              "fw_version": "us-v4.3.1-1", "sd_status": "ok", "sd_free_mb": 28110, "uptime_s": 86422 },
  "ack_command_ids": [ "c-6" ],
  "failed_command_ids": [ { "id": "c-9", "reason": "not supported yet" } ],
  "sitesentry": { "armed": false, "schedule": "ok", "detect": true, "record_while_disarmed": false,
                  "power_mode": "full_speed" }
}
```

### The daily check photo (unchanged, plus the fork fields)

Exactly as stock (`trigger_type: "rtc"` when the timer woke a sleeping camera, `"schedule"`
when it was awake), with `health` added. On a battery camera:

```json
{
  "metadata": { "image_id": "cam01_1795824000_51c20001", "timestamp": 1795824000, "format": "jpeg",
                "width": 1280, "height": 720, "size": 96211, "quality": 60, "trigger_type": "rtc" },
  "device_info": { "device_name": "NE301-278C51", "serial_number": "SN202500001" },
  "ai_result": { "...": "as stock" },
  "health": { "power_source": "battery", "battery_pct": 82, "battery_mv": 5568, "network": "lte",
              "rssi_dbm": -87, "csq": 13, "fw_version": "us-v4.3.1-1", "sd_status": "missing", "uptime_s": 41 }
}
```

### A live snapshot and a portal capture

Live: `metadata` and `image`, `trigger_type: "live"`, `ai_result: null` (no AI, for speed), sent
once and not stored on the camera. A `capture` command's photos: `trigger_type: "remote"`, with AI.

### The `health` fields

Each field is left out when the hardware cannot report it. Never zero-filled.

| Field | From | Notes |
|---|---|---|
| `power_source` | the power source the camera acts on | `power_detected`, unless `power_override` says `mains`, `battery` or `solar`. `solar` only ever comes from the override (9005) |
| `power_detected` | U0 "USB in" flag, then the battery ADC | `mains` when external power is present (USB-C or the DC input). The board cannot tell a mains adaptor from a solar regulator on that input. `battery` otherwise, including a camera with no batteries fed through the battery module's input (Lucas's bench camera). Left out when it cannot be read |
| `power_override` | `set_power` or the web page | `auto` (the hardware decides), `mains`, `battery` or (9005) `solar`. Always sent (9002 on) |
| `battery_pct` | battery ADC | Only when the hardware reads a battery and the override is not `mains`; on `solar` (9005) always, by day and night, read from the battery driver itself (left out only when no believable reading: no battery, or a voltage outside 3000 to 6500 mV). CamThink's straight line from 3.6 V (0%) to 6.0 V (100%) |
| `battery_mv` | battery ADC (new ioctl returning the value already measured) | As `battery_pct`; held between 3600 and 6000 by the driver |
| `network` | the active link | `lte`, `3g`, `2g`, `5g`, `cellular` (type not known), `wifi`, `halow`, `ethernet` |
| `rssi_dbm` | the 4G interface while up, or the Wi-Fi link | Left out for Ethernet and when not reported |
| `csq` | the modem, from its last refresh (when the link came up) | 0 to 31, cellular only |
| `fw_version` | `Custom/Services/SiteSentry/ss_version.h` | `us-v4.3.1-1`; the portal treats `us-v...` as fork firmware |
| `sd_status`, `sd_free_mb` | FileX | `ok` (with free MB), `missing`, `error`; left out while formatting |
| `uptime_s` | seconds since the camera started | Small on a battery camera (it starts at every wake) |

### The `sitesentry` block

Sent only once the portal has turned something on. `armed` (true, false, or null with no
schedule), `schedule` (`none`, `ok`, `expired`, `clock_not_set`), `detect`,
`record_while_disarmed`, `power_mode` (`full_speed` or `low_power`), `osd` (the photo label is
on; 9002 on), `osd_size` and `osd_live_view` (9003 on), `clips` (alarm clips are on; 9004 on),
`clips_state` (9005 on: `off`, `on`, `paused_on_battery` or `paused_low_battery`, see
[Solar](#solar-9005)), `live_stream` (9006 on: `off`, `starting`, `on` or `failed`) with
`live_stream_reason` when failed (see [Live video on demand](#live-video-on-demand-9006)), and
`wake` (9008 on: `off`, `connecting`, `connected` or `failed`) with `wake_reason` when failed (see
[Instant wake](#instant-wake-9008)), `video_quality` and `video` (9010, see [Live video
quality](#live-video-quality-9010)), `image` (9011, see [Image colour and
exposure](#image-colour-and-exposure-9011)), `record_mode`, `recording`, `sd` and `recording_upload`
(9013, see [Recording mode](#recording-mode-9013)), `last_restart` once after an unexpected restart
(9013, see [Hang recovery](#hang-recovery-9013)), `live` when it applies, and (9014) `safe_mode` (true or
false), `guard_starts` (the start-up guard's count), `safe_mode_reason` (`unstable_starts`,
`restart_loop` or null) and `safe_mode_detail` (a plain sentence, while it is on) in every upload and
check-in. The block is
also sent while `live_stream` or `wake` is not `off`, while the camera runs (9010 and 9011), and once
`set_video` or `set_image` changed a setting.
For staff screens and the ingest log; nothing depends on it.

## Patch 5: the schedule on the camera

The camera answers "is the site armed now?" with exactly the portal's rule
(`src/rules/arming.ts`), ported to C in `ss_arming.c`. The port is tested case for case
against `arming.test.ts` (211 checks, including both daylight saving changeovers in Sydney,
Lord Howe, New York and Perth). The server still judges every photo that arrives; the camera
only uses its copy to stay quiet while the site is disarmed.

### The payload

```json
{
  "id": "s-1", "type": "set_schedule",
  "hours_enabled": true,
  "days": [
    { "day": 0, "open": true,  "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" },
    { "day": 1, "open": true,  "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" },
    { "day": 2, "open": true,  "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" },
    { "day": 3, "open": true,  "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" },
    { "day": 4, "open": true,  "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" },
    { "day": 5, "open": false, "opens": "08:00", "closes": "17:00", "rearm_at": "17:00" },
    { "day": 6, "open": false, "opens": "08:00", "closes": "17:00", "rearm_at": null }
  ],
  "pressed": { "armed": false, "at": 1795852931 },
  "tz": {
    "zone": "Australia/Sydney",
    "offsets": [ { "from": 1791043200, "offset_min": 660 }, { "from": 1806768000, "offset_min": 600 } ],
    "valid_until": 1797000000
  }
}
```

- `days`: `day` 0 is Monday to 6 Sunday (the portal's `site_hours.day`), `open`, `opens`,
  `closes` and `rearm_at` exactly as the portal stores them (`site_hours`). A day left out is
  closed. Times are read with the portal's own `minutesOfDay`: a time that cannot be read makes
  that day closed, as on the server.
- `hours_enabled`: the Business hours switch.
- `pressed`: the latest Arm or Disarm press (or the state recorded when the switch was flipped,
  which the database stores as a press), `at` in seconds since 1970 UTC (fractions allowed).
  `null` when nothing was ever pressed.
- `{ "type": "set_schedule", "clear": true }` forgets the schedule: the camera goes back to
  counting the site as armed (stock behaviour).

### The time zone, without a time zone database

The camera has no IANA time zone data, and does not need any: the portal sends **the UTC
offsets that apply from now on**, as a list of rules.

- `offsets`: rules in time order. From `from` (seconds since 1970 UTC) on, the site's clock is
  `offset_min` minutes ahead of UTC (600 for Sydney in winter, 660 in summer, 630 for Lord Howe in
  winter). Before the first rule, the first rule's offset applies.
- `valid_until`: the instant after which the camera should not trust the list.
- **How the portal makes it** (in `src/gateway/ne301/`, where the NE301 format belongs): start
  with the offset now (`from` = now, rounded down to the minute), then walk forward to
  `valid_until` and add a rule at every instant the offset changes. The `offsetMinutes` and
  `clockChanges` helpers in `src/rules/site-time.ts` and `arming.ts` already do this. 1 to 32
  rules are accepted; a year holds two changes.
- **When to resend:** whenever the hours, a re-arm time, the switch or a press changes, and at
  least once a week so `valid_until` (suggested: now plus 60 days) never passes. Sending it in
  every reply is safe (it is small, and a repeat of the same id is not redone).
- **Fail safe:** if `valid_until` has passed, or the camera's own clock was never set (before
  2024), the camera counts the site as **armed** and keeps uploading detections, rather than
  trust an offset that might be an hour out. The `sitesentry.schedule` field then says
  `expired` or `clock_not_set`.

The camera's clock: `rtc_get_timeStamp()` (seconds, UTC), which the camera sets itself over the
network (SNTP, `pool.ntp.org`, in `netif_manager.c`). The camera's own time zone setting is not used for arming.

## Patch 6: detect mode

**Lucas, 30 Nov:** "site is armed, human, vehicle etc is detected, camera sends images." The
NE301 has no PIR: on stock firmware it only captures on its timer, button, web page, MQTT or a
GPIO signal, and uploads every capture. Detect mode makes the camera watch with its own AI.

Turned on with `set_detect` (`"enabled": true`). It runs only when **all** of these hold:

- the camera is on **mains** power (it pauses on battery or during a power cut),
- the camera's **Power mode is "Full speed"** (in Low power mode the camera sleeps after every
  wake, and the fork never starts captures as it goes to sleep),
- no live snapshots are running,
- the start-up guard has not tripped (below).

What it does:

1. **Every `interval_ms` (default 1 second) it looks once:** one photo and one AI run, through
   the same capture path as every stock capture, with `trigger_type: "detect"`.
2. **Gate** (`ss_capture_gate`, called by `system_service.c` before anything is stored): the
   look is dropped (not stored, not uploaded, freed at once) unless the AI saw a `person`,
   `car`, `truck`, `bus`, `motorcycle` or `bicycle` at or above the camera's confidence
   threshold (the portal's intruder class map).
3. **On a detection** the look itself is uploaded and `burst - 1` more photos follow,
   `burst_gap_ms` apart (default 3 photos, 1 second apart). In the camera's INSTANT upload mode
   each photo is stored and uploaded before the next is taken, so the real gap is 1 second plus
   the upload time (typically 1 to 3 seconds on 4G). DECISION: the first photo reaches the
   portal as fast as possible, rather than waiting for all three.
4. Then it waits `cooldown_s` (default 30 seconds) before looking again, so one person in view
   gives one burst every 30 seconds, not a stream.
5. **While the site is DISARMED it does not look at all** (no photo, no AI, no upload), unless
   `record_while_disarmed` is true (the portal's per-camera "Record during business hours"),
   in which case detections upload as above and the server records them quietly.
6. **With no schedule ever received** the site is counted as armed: every detection uploads.
   A camera is never silently deaf.

Every other capture is untouched: the daily check photo, the button, the web page and a
portal `capture` command upload exactly as before, armed or not.

**Why one look a second.** Each look is one JPEG encode (hardware encoder) and one run of the
stock YOLOv8 Nano model at 256 x 256 on the NPU (tens of milliseconds; the AI result reports
`inference_time_ms`). The camera's own live preview runs the same model continuously at video
frame rate, so one look a second is a small fraction of the load the hardware is built for,
while still catching a person walking through the frame (several seconds in view) and most
vehicles. The setting accepts 0.5 to 10 seconds. If the bench shows the camera running hot or
the AI falling behind, raise `interval_ms` from the portal; no new firmware is needed.

**If looking fails** (camera or AI error), it looks less often, doubling the wait up to once a
minute, so a fault cannot spin or fill the log.

**Start-up guard.** On a mains camera with detect mode or a schedule on, each start is counted;
the count is cleared once the camera has stayed up 10 minutes. After 3 starts in a row that did
not last 10 minutes, the camera starts in safe mode (`"safe_mode": true`, `safe_mode_reason`
`unstable_starts` in uploads): detect mode, Recording mode, clips and instant wake are off, so a
fault in the new code cannot keep a camera on a pole restarting forever. **Check-ins are never
turned off by safe mode (9014)**: they are how the portal reaches the camera to fix it, so they
carry on at the normal interval, and the web page and live view keep working. Safe mode ends by
itself once that start has stayed up 10 minutes (9014; 9013 waited for the portal), or at once on
the portal's next `set_detect` or `set_schedule`. The first start of a new firmware version clears
the count (9014). On the bench, three quick power cycles in a row will trip it: that is expected.

**An NE303 with a PIR** (not in this repository's hardware list; nothing built for it): the
same gate fits. A PIR wake would take a photo with AI as stock does, and the gate would drop it
unless the site is armed (or `record_while_disarmed`) and a person or vehicle is seen, before
the modem is woken to upload. That is patch 5's battery saving. It needs the NE303's PIR wake
path to call the gate with `trigger_type: "pir"`, and a decision on how long the camera stays
awake for the AI on battery. Today the gate leaves `pir` captures alone.

## Check-ins, report_health and live snapshots

**Check-ins** are uploads with no photo (`trigger_type: "checkin"`). They carry `health` and the
command acks, and the reply brings new commands and schedules.

- They start only once the portal has sent `set_schedule`, `set_detect` (on) or
  `set_checkin_interval`. DECISION: a camera not yet set up in the portal sends nothing extra.
  `set_checkin_interval` with `"enabled": false` turns them off even with a schedule.
- Every `mains_s` (default 10 seconds) on mains power, every `battery_s` (default 30 minutes)
  on battery and on solar (9005), and only while the camera stays awake (Power mode Full speed). Any upload answered
  2xx counts as a check-in, so a camera that just sent a photo waits a full interval.
- A check-in that fails is retried less and less often, up to every 5 minutes. An upload that
  gets through (a photo, say) starts the normal pace again.
- **Changes apply at once (9003 fix).** Bench, 30 Nov, build 9002: the camera started on battery
  (interval 30 minutes), Lucas set Power source to Mains and the portal sent
  `set_checkin_interval` (mains 10 s, battery 86400 s); detect bursts worked but no check-in
  came for minutes. The 9002 loop stored an absolute "next check-in" time worked out with the
  interval of that moment and never recomputed it. Now the due time is worked out on every
  pass of the loop (5 times a second) from the last check-in, the last upload the portal
  answered, and the interval in force now (`ss_checkin.c`, host tested through that sequence,
  interval changes, detect mode on and off, and an hour disarmed with nothing seen). So a change
  of power source, override or interval takes effect within a second, with no restart.
- **Check-ins never depend on arming or on detect mode being quiet**: they are how an Arm
  press, a schedule change or any other command reaches the camera.
- **On the camera's web page** (Capture settings, SiteSentry): any change made there sends a
  check-in within a second or two, so the portal sees it. **Check in now** sends one straight
  away (even in Low power mode or safe mode, as long as the webhook is set up) and shows the
  result: "Check-ins run every 10 seconds. Last check-in 4 seconds ago: the portal answered."
  API: `POST /api/v1/sitesentry/checkin`; `GET /api/v1/sitesentry/settings` has a `checkin`
  block (`webhook`, `running`, `interval_s`, `pending`, `last_s_ago`, `last_ok`).
- **So on mains, a "Take a photo" request reaches the camera within about 10 seconds**, and the
  photo follows a second or two later.
- **Battery cameras**: a timed wake every 30 minutes for a check-in is **not built** (it needs a
  change to the U0 wake scheduler that cannot be tested here). A battery NE301 picks up
  commands at its existing wakes (the daily check photo, the button). See Known limits.
- **Data**: each check-in is a new HTTPS connection: about 6 to 8 KB with the TLS handshake.
  Every 10 seconds that is roughly 50 to 70 MB a day, 1.5 to 2 GB a month, on a 4G SIM. Every
  60 seconds it is about a sixth of that. **Lucas to decide the interval for 4G sites**; the
  portal can change it per camera at any time with `set_checkin_interval`.
- Memory and sockets: every check-in goes through the same code path as every stock upload,
  which allocates and frees everything per request (HTTP client, TLS context, socket, JSON,
  buffers). The fork's additions to that path were checked to free on every exit; the one
  shared block (the waiter between the caller and the push task) is reference counted, so a
  caller that gives up on a timeout never leaves the task writing to freed memory. This was
  checked by reading the code, not by a soak test: the bench plan includes a 24 hour run.

**`report_health`** sends a check-in straight away with fresh health (and the command's ack),
on mains or on a battery camera's wake.

**Live snapshots** (`live_snapshots`): real video needs a media server (DESIGN.md "Later
phases"), so this is a live-ish view instead. A frame every `interval_s` (1 to 10, default 2)
for `duration_s` (up to 120, default 60), each sent once as `trigger_type: "live"` with no AI,
straight to the webhook: not stored on the camera, not retried (a lost frame is replaced by the
next). It stops by itself; `duration_s: 0` stops it early; a new command restarts the timer.
Refused on battery ("the camera is on battery power, live view needs mains power") and in Low
power mode; allowed on solar (9005). The detect loop waits while it runs. Frames are the camera's normal JPEG (about 50 to
150 KB), so 60 seconds at 2 seconds is about 3 to 4 MB of data. DECISION: frames are not made
smaller; the camera's JPEG size is set inside CamThink's capture code and changing it is a
separate, riskier patch.

## The photo label (OSD)

**Lucas, 30 Nov:** the overlay is drawn by the camera, not added by the portal. Every photo the
camera encodes carries a label along the bottom:

- **Left:** the red U logo and "SiteSentry".
- **Middle:** "Site name, Camera name" (just one when only one is set). Until the portal sends
  them, the camera's device name (Device information) stands in, for example `NE301-278C51`.
- **Right:** the date and time the photo was taken, in the site's time, with seconds:
  `Mon 30 Nov 2026 10:31:45`. The site's time comes from the offset rules in `set_schedule`
  (so daylight saving changes on the right second). With no schedule, the camera's own time
  zone (System settings; whole hours on the NE301). If the camera's clock was never set (before
  2024), it prints `Time not set` rather than a wrong date. DECISION: the offset rules are used
  even after their `valid_until` has passed (the last known offset beats the camera's own
  zone); arming is what fails safe on expiry.

**Look (9003).** White bold text and the logo in brand red (#E8192C) on pieces of a 75% navy
(#0F1F3D) band. DECISION (9003): the band is drawn only behind each part (logo and SiteSentry
from the left edge, the names in the middle, the time to the right edge), with a third of the
text height of band either side, instead of across the full width. At the small size it covers
about half the width of the bottom 3.6% of the photo, so less of the picture is hidden, and it
stays readable on a bright, a dark or a busy picture (checked on day, night and burnt-out
samples). A long middle fills the space between, and pieces that would touch are joined.

**Sizes (Lucas, 30 Nov: "we need to make the OSD smaller").** The text is a share of the
photo's height, so it reads the same at every resolution:

| Size | Text | 1280x720 (photos, live view) | 1920x1080 | 2688x1520 |
|---|---|---|---|---|
| `small` (default) | about 2.75% | 20 px, band 26 px | 30 px, band 40 px | 42 px, band 56 px |
| `medium` | about 3.75% | 27 px, band 35 px | 42 px, band 56 px | 54 px, band 72 px |
| `large` (the 9002 size) | 5% | 36 px, band 48 px | 54 px, band 72 px | 72 px, band 96 px |

Readability on a phone: on a 1280x720 photo shown full width on a 390 point phone screen, the
small text is about 6 points tall. In a 390 pixel wide render (`-phone.png`) every word and
digit can still be read, day and night, but it is at the limit and a little soft; medium reads
cleanly there. A phone actually shows it at 3 times that (1170 pixels, `-phone3x.png`), where
small is clearly readable. DECISION: small stays the default; if Lucas finds it too small on
his phone, choose medium on the camera page (or the portal sends `"size": "medium"`).

The picture is not moved or cropped: the label covers part of its bottom rows, so `width`,
`height` and the AI boxes in the upload metadata are unchanged. A long middle is cut to fit
with "..."; on a narrow photo the middle goes first, then the logo, then the time.

**Where it is drawn.** On the raw frame (RGB565, DCMIPP pipe 1), just before the encoder reads
it, in each of the places a frame is encoded:

| Path | Used for | File |
|---|---|---|
| `device_service_camera_capture()` | every capture on an awake camera: web, portal `capture`, button, GPIO, detect looks and bursts, live snapshots, the timer while awake | `Custom/Services/Device/device_service.c` |
| `device_service_camera_capture_fast()` | a timed or PIR wake when the quick snapshot is not running | same file |
| the quick snapshot thread | a timed, PIR or button wake from sleep (battery cameras) | `Custom/Hal/Quick_Bootstrap/quick_snapshot.c` |
| the camera node of the video pipeline (9003) | every frame of the live video stream, before the H.264 encoder: the camera's web page live view, and RTSP and RTMP, which share the same stream | `Custom/Core/Video/video_camera_node.c` |

So the stored photo, the uploaded JPEG, the copy with AI boxes (which is made from the same
frame), MQTT uploads and the live stream all carry it. The quick snapshot runs before the
services start, so the settings and the site's offset rules are also kept in a small binary
copy, `/sitesentry_osd.bin` (written only when they change, read without parsing); a missing or
damaged copy, or one from 9002 (version 1), means the defaults until the service starts.

**The AI never sees the label.** The AI reads DCMIPP pipe 2, a separate 256 x 256 buffer the ISP
fills from the same sensor frame, in image mode (`device_service_camera_capture`) and in video
mode (`video_ai_node.c`, `CAM_CMD_GET_PIPE2_BUFFER_WITH_FRAME_ID`); the label is drawn into
pipe 1 only. A host test (`osd_sites.sh`, part of `make test`) fails if the label is ever drawn
anywhere but the four pipe 1 call sites above, or the live camera node reads pipe 2. Detection
boxes stay in the clean frame's coordinates and the portal draws them on top as before. In video
mode with CamThink's "overlay results" on, the AI boxes are drawn on the stream first and the
label on top.

**The live view (9003).** Lucas, 30 Nov: "shown on the camera's web page live view", so an
installer standing at the camera sees it. Same settings and size as the photos, the time ticking
every second, from the first frame. RTSP and RTMP share that stream, so they carry it too; that
is expected. "Show label on live view" (`live_view`, default on) turns it off on the stream
only; it applies only while the photo label is on. Cost per frame is kept small by a cached
strip: the label's ink (which pixel gets how much white or red) is drawn once into a map of the
band's rows (32.5 KB at 1280x720 small, from the camera's memory pool); each frame then only
blends the band pieces and writes the ink pixels, with no font decoding. When the time text
changes (once a second) only the time's columns of the map are redrawn; the digits all have one
width, so the layout does not move as the time ticks. Any settings change rebuilds the map.
The host tests check that a frame labelled from the strip is exactly the same, pixel for pixel,
as a full redraw, at every size and resolution and across two minutes of ticking.

**A photo is never labelled twice.** The camera hands its latest pipe 1 frame to everyone who
asks, so a photo and the live stream can hold the same buffer at once. Both draw the same label,
so the first to claim the frame (by buffer and frame id) draws it, the other waits until it is
drawn (at most 100 ms) and leaves it. DECISION: this replaces 9002's reasoning about the stream
showing the photo's bar for one frame: with the label on the live view both carry the same
label anyway. The capture still locks its frame when it is the only user (unchanged), which
matters only when the label is off on the live view: then a shared frame can show the photo's
label on the stream for one frame, as in 9002.

**Cost.** Measured on the build computer with the camera's code (`osd_test`):

| | small | medium | large |
|---|---|---|---|
| Photo, full redraw, 1280x720 | 0.05 ms | 0.09 ms | 0.13 ms |
| Photo, full redraw, 2688x1520 | 0.21 ms | 0.18 ms | 0.26 ms |
| Live view, a frame from the strip, 1280x720 | 0.020 ms | 0.047 ms | 0.074 ms |
| Live view, the time redrawn (once a second) | 0.011 ms | 0.032 ms | 0.051 ms |

The camera's Cortex-M55 at 800 MHz, writing to PSRAM, is estimated at 10 to 20 times slower:
about 0.2 to 0.4 ms a live frame at small, against 33 ms between frames at 30 frames a second
(about 1% of the processor), and 1 to 4 ms a photo. The camera logs the real numbers: for
photos as in 9002 ("SiteSentry OSD: drawn on 1280x720 in N ms", first photo after a start and
any photo taking 20 ms or more); for the live view, once 300 frames into each live view
session: "SiteSentry OSD: live view 1280x720 (small), label N us a frame on average, M us at
most, over 300 frames (...)", measured with the processor's cycle counter, and any frame
taking 5 ms or more.

**Font.** Bitmaps rendered once on a computer from Inter Bold (SIL Open Font License 1.1, text
in `Custom/Services/SiteSentry/OSD-FONT-LICENCE.txt`) by `test/gen_osd_assets.py`, at five
sizes (20, 27, 30, 36 and 42 px; 9002 had 27 and 36), 2 bits per pixel, characters 32 to 126,
digits all one width, scaled by whole numbers where needed (a size drawn at its own height is
preferred). No font renderer on the camera. A character the font cannot draw is shown as `?`
(one per character). Names are trimmed and cut at 40 characters with "...". Bitmaps are 79 KB
(9002: 32 KB).

**Control.**

```json
{ "id": "o-1", "type": "set_osd", "enabled": true, "site_name": "Test Yard",
  "camera_name": "Sim Camera", "show_logo": true, "show_time": true,
  "size": "small", "live_view": true }
```

- Every field is optional; a field left out takes its default (`enabled` true, `show_logo` true,
  `show_time` true, names empty). Each `set_osd` replaces the whole setting, **except `size`
  and `live_view`: left out, they keep the camera's current value** (DECISION: an installer
  often sets them on the camera's own page, and the portal's usual `set_osd` with only the
  names must not undo that).
- `size`: `small` (default), `medium` or `large`; anything else is refused: "size must be small,
  medium or large". `live_view`: true or false (default true).
- `show_logo` false leaves out the logo and the word SiteSentry (DECISION: the brand block goes
  together), which gives the names more room.
- Names are UTF-8; anything over 200 bytes is refused, otherwise they are made drawable and cut
  as above, never refused for their content.
- Kept in `/sitesentry.json` (`"osd"`, with `size` and `live_view` always written out), so it
  survives a restart or a sleep. A 9002 file without them reads as small, on the live view.
- **On the camera:** Capture settings, tab **SiteSentry**: "Photo label" on or off, with a
  preview of the text the next photo will carry; **Label size** (Small, Medium, Large); **Show
  label on live view** ("Shows the same label on the live view, so you can check it while you
  stand at the camera. RTSP and RTMP streams carry it too."). Changing them there keeps the names
  the portal sent, and sends a check-in so the portal sees it. API:
  `GET /api/v1/sitesentry/settings`, `POST` with any of `{ "osd_enabled": true|false }`,
  `{ "osd_size": "small"|"medium"|"large" }`, `{ "osd_live_view": true|false }`.

## The power source setting

**Lucas, 30 Nov (bench):** an NE301 with no batteries, powered by a USB-C cable into the
**battery module's** input (not the main board's USB-C), reads as `battery`: the U0 "USB in"
flag is off and the battery ADC still gives a level. So detect mode, check-ins every 10 seconds
and live snapshots stayed off. The hardware cannot tell, so there is a setting.

- `power_override`: `auto` (default: the hardware decides, as before), `mains` or `battery`.
- Set by the reply command `{ "type": "set_power", "power": "auto" | "mains" | "battery" }`, or on
  the camera's web page: Capture settings, SiteSentry, **Power source**: Automatic / Mains or
  USB power / Battery, with "Choose Mains if this camera has no battery or is always plugged in.
  Choosing Mains on a battery camera will drain the battery." under it.
- Everything that depends on the power source follows the effective value: detect mode, the
  check-in interval (`mains_s` or `battery_s`), live snapshots and the start-up guard. The rules
  are in `ss_power.c` and tested for every hardware reading and every override.
- Health keeps both: `power_source` (effective), `power_detected` (hardware), `power_override`.
  With the override on `mains` no `battery_pct` or `battery_mv` is sent (with no batteries they
  mean nothing).
- Kept in `/sitesentry.json` (`"power"`). It takes effect at once (no restart).
- Setting `mains` on a camera that really runs on its battery keeps it awake and looking, and
  drains the battery. Power mode on the camera must still be "Full speed" for detect mode.

### Solar (9005)

**Lucas, 30 Nov:** the board cannot tell a solar regulator from mains either. A solar camera
reads `mains` while the panel charges and `battery` at night, so on `auto` detect mode and alarm
clips stopped at night, exactly when the site is armed. On clips' 2 second lead-in (the video
pipeline running while armed), Lucas: it "is fine for solar / mains powered devices. and this
is whats wanted." So there is a fourth value, `solar`:

```json
{ "id": "<new uuid>", "type": "set_power", "power": "solar" }
```

| | `auto` (as before) | `mains` | `battery` | `solar` (9005) |
|---|---|---|---|---|
| `power_source` reported | what the hardware reads | `mains` | `battery` | `solar` |
| Detect mode | on mains only | yes | no | yes, day and night |
| Alarm clips | on mains only | yes | no | yes, paused while the battery is low |
| Live snapshots | on mains only | yes | no | yes |
| `battery_pct`, `battery_mv` | when the hardware reads a battery | never | when the hardware reads a battery | always (when readable), charging or not |
| Check-in interval | `mains_s` on mains, else `battery_s` | `mains_s` | `battery_s` | `battery_s` |
| Start-up guard counts starts | on mains only | yes | no | yes |

- **Battery reading.** On solar the camera reads the level and voltage from the battery driver
  itself, whose task measures every 15 seconds whether external power is in or not. CamThink's
  own device information says 0% whenever its "USB in" flag is on (as with a charging panel),
  so it cannot be used. While the panel charges, the reading includes the charging voltage and
  runs a little high. A reading of no battery (the driver's 255), or a voltage outside 3000 to
  6500 mV (for example in the first half second after a start), counts as "cannot be read":
  then nothing is sent.
- **Low battery protection (clips only).** DECISION (brief): clips pause when `battery_pct` is
  below 30 and start again at 40 or more; between 30 and 39 nothing changes, so a level hovering
  near a line does not switch clips on and off. While paused, the rolling buffer is given back
  (the video pipeline stops following the stream) and a detection makes no clip; **detect mode
  carries on** and the burst's photos are sent as always. Clips already on the camera still
  upload (DECISION: they are the evidence of an alarm already raised; a clip is about 2.2 MB).
  DECISION (brief): if the battery cannot be read, clips are never paused (and a pause is
  lifted). The level is looked at every 10 seconds, with the power source. Only `solar` has
  this pause; leaving solar lifts it.
- **What the portal sees.** `sitesentry.clips_state`: `off` (clips not on), `on`,
  `paused_on_battery` (clips on, but the camera acts on battery: `auto` reading battery, or
  `battery`) or `paused_low_battery` (solar, battery low). DECISION: a pause or a resume sends a
  check-in at once (when clips are on), because a solar camera otherwise checks in only every
  `battery_s`. The log says "SiteSentry: solar battery at 28%, alarm clips paused until it is
  back to 40% (detect mode carries on)" and "SiteSentry: solar battery at 41%, alarm clips
  running again".
- **Check-ins.** DECISION (brief): the battery interval (`battery_s`, 30 minutes by default),
  to save power. The camera applies the site's schedule itself, and every photo upload also
  collects commands, so only an Arm or Disarm press outside the schedule (and other commands)
  waits up to `battery_s`. The portal can send a shorter `battery_s` for a solar camera with a
  big panel.
- **Live snapshots** are allowed on solar. DECISION: a staff press, at most 2 minutes, small
  beside detect mode running all night. **Start-up guard**: counts starts on solar as on mains
  (DECISION: detect mode runs all the time, so a restart loop must be caught).
- **Kept** in `/sitesentry.json` as `"power": { "power": "solar" }`, read back with the same
  code at start-up; `auto`, `mains` and `battery` are read exactly as before. An older App
  (9004 or earlier) loaded over it does not know `solar` and falls back to `auto`.
- **Web page**: Power source has a fourth choice, **Solar panel and battery**, with "Choose Solar
  for a camera with a solar panel and a battery. Detect mode and alarm clips keep running at
  night, the battery level is sent to the SiteSentry portal, and check-ins happen less often to
  save power. Clips pause when the battery drops below 30% and start again at 40%." The line
  under it says "It is acting on: Solar panel and battery". API: `POST
  /api/v1/sitesentry/settings` `{ "power_override": "solar" }`; `GET` `power.effective` can be
  `solar`.
- Power mode on the camera must still be "Full speed" for detect mode, as on mains.

## Alarm clips

**Lucas, 30 Nov:** "playback of events". When the camera raises a detect burst it also records
a short video clip and sends it after the photos; the portal plays it on the event (DESIGN.md
"Later phases", "Alarm clips"). Clips are bigger than Vercel's 4.5 MB request limit, so they do
not go through the webhook: the portal gives the camera a one-time Supabase Storage upload
address in a reply, and the camera sends the clip straight there.

**Off by default.** `set_clips` (or the camera's SiteSentry tab) turns it on. DECISION (Lucas's
brief): mains power only for now; from 9005 also solar (Lucas: the lead-in "is fine for solar /
mains powered devices"). Turning clips on is refused while the camera acts on battery (after the
power override), and recording pauses whenever detect mode pauses (battery, Low power mode, safe
mode, live snapshots running) and, on solar, while the battery is low (below 30% until it is
back to 40%, see [Solar](#solar-9005)). Clips are only made by detect mode bursts, not by the
daily photo, the button or a portal `capture`.

### What is recorded

- **The live view's own stream.** The camera has one H.264 encoder, and the live view (web page,
  RTSP, RTMP) already uses it, with the photo label drawn on (9003). The clip task subscribes to
  the same stream (the video hub, as a "record" subscriber), so a clip shows exactly what the
  live view shows, label and ticking time included. Nothing about the stream changes.
- **Resolution and size.** 1280x720 at 30 frames a second, CamThink's own rate control
  (variable bit rate, aiming at about 1.8 Mbit/s, a key frame every second). That makes a 10
  second clip about 2.2 MB (2.17 MB measured on the build computer from a stream with the same
  settings; 15 seconds was 3.3 MB). DECISION: the stream is used as it is. A second encoder does
  not exist, and lowering the stream's bit rate would make the installer's live view worse; if
  the bench shows clips well over 3 MB at night (noise costs bits), the bit rate can be lowered
  later for both together. `max_mb` (default 4) caps a clip: a busier scene gives a shorter clip,
  never a broken one.
- **The lead-in.** While detect mode is looking (armed, or "Record during business hours"),
  the camera keeps the last few seconds of the stream in memory, always from a key frame. When
  the capture gate sees a person or vehicle (the moment the burst starts), the clip begins at
  the latest key frame at least `pre_s` (2) seconds earlier and ends `duration_s - pre_s` (8)
  seconds after the detection. With key frames every second the lead-in is 2 to 3 seconds and
  the clip 10 to 11 seconds; measured: exactly 10.0 s when the detection falls on a key frame.
  With `pre_s` 0 the stream is not kept running while the camera waits; the clip starts at the
  first key frame after the detection (up to a second late) and lasts `duration_s`.
- **One clip per burst.** A second burst while a clip is still being recorded or written (only
  possible with `cooldown_s` under about 15) shares the first clip and gets none of its own.
- **Detection keeps running.** The recorder only copies frames the encoder already makes; the
  detect loop, the burst and the photos are untouched, and the clip is written and uploaded by
  its own low priority task.

### The file

A standard MP4, H.264 only, no audio, with the index first ("fast start": `ftyp`, `moov`, then
`mdat`). DECISION: fast start rather than fragmented MP4: it is the form every phone browser plays
from a plain `<video>` tag and can seek in as it downloads, and since the whole clip is in memory
before it is written, the index can go first at no cost. The muxer is our own, about 5 KB of code
(`ss_mp4.c`): no new library. SPS and PPS (from the clip's first key frame) go into the `avcC`
box, every frame becomes one sample with 4-byte lengths, frame times come from when each frame
arrived (90 kHz track clock), and key frames are listed so players can seek. The camera's
encoder makes I and P frames only, so no reordering is needed.

**Checked on the build computer** (`make -C Custom/Services/SiteSentry/test`): a real H.264
stream with the camera's settings (1280x720, 30 fps, baseline, one reference frame, an IDR with
SPS and PPS every second, about 1.8 Mbit/s) goes through the camera's own recorder and muxer at
30 frames a second; ffprobe reads each MP4 as h264 1280x720 with the right frame count and
length and the index first, ffmpeg decodes each with no errors, and the default clip's 300
frames decode to exactly the source's frames. The clips were also played to the end in Chrome
(headless, from a plain `<video>` tag). Not checked: Safari (needs an Apple device) and output
from the camera's own encoder (no camera here). Both are in the bench plan.

### Kept on the camera first

The clip is written to the SD card if one is in, else the camera's flash, in `/clips/`:
`<image id>.mp4` and `<image id>.json` (its record: image id, time, length, size, SHA-256,
"ready" or "uploaded", the portal's upload id once uploaded, refusals). Both are written to a
temporary name and renamed, so a power cut leaves a whole clip or none. At every start the camera
reads them back, removes leftovers, and carries on. The upload address is never written to
flash (it is a short-lived secret); after a restart the camera simply asks for a new one.

**Limits.** At most 8 clips held; at most 3 on the flash, which must keep 8 MB free for photos;
the SD card keeps 256 MB free. When a new clip needs room, the oldest clip on that card or flash
is removed and reported lost ("removed to make room for a newer clip"), as DESIGN.md's SD rule
(oldest overwritten first); the newest alarm matters most. A clip not uploaded within 7 days
(camera clock set) is given up and reported. Once the portal has confirmed a clip, the camera
deletes its files. DECISION: confirmed clips are not kept on the SD card for now; an SD archive
of clips comes with patch 4.

### Upload

1. **The first photo of the burst says a clip is coming.** Its upload (the same POST that
   raises the alert) lists the clip as `recording`, named by that photo's `image_id`. The photo
   is not delayed: recording runs alongside.
2. **The portal answers with an address**, in the reply to that photo or any later upload or
   check-in, as a new top-level field beside `commands`:

   ```json
   { "ok": true, "commands": [],
     "clip_upload": { "id": "6c0e...", "image_id": "cam01_1795852931_a3f10042",
       "url": "https://<project>.supabase.co/storage/v1/object/upload/sign/media/cameras/<camera>/2026-11-30/cam01_1795852931_a3f10042.mp4?token=...",
       "headers": { "x-upsert": "true" }, "expires_at": 1795860131, "max_bytes": 16777216 } }
   ```

   `clip_upload` may be one object or an array (the camera reads two per reply). `id` and
   `image_id` are 1 to 63 printable characters; `url` must be `https://`; `headers` (optional) at
   most 4, each a name of letters, digits and `-` and a printable value, never `Host`,
   `Content-Length`, `Content-Type`, `Connection`, `Transfer-Encoding` or `User-Agent` (the camera
   sets those). An entry that breaks these rules is ignored. An address for an image id the
   camera does not hold is answered in `clips_lost` ("the camera does not have this clip").
3. **The camera PUTs the file** to `url` with `Content-Type: video/mp4`, the given headers, and
   nothing else: never the camera's webhook secret. HTTPS with the same checks as the webhook
   (patch 3: a trusted root and a certificate for the URL's host), always with the built-in
   roots; GTS Root R1 and R4 (Google Trust Services) were added because Supabase is served
   through Cloudflare, which issues from Let's Encrypt or Google Trust Services. The file is
   read from the card 8 KB at a time while it is sent, so a 4 MB clip needs no 4 MB of memory.
4. **Photos first.** The clip waits while a burst's photos are being taken and uploaded, and
   pauses mid-upload when a new burst starts (the connection is held open; after 30 seconds it
   gives up and tries again later). Only one clip uploads at a time, the newest first.
5. **The result.**
   - 2xx: done. The next upload or check-in (one is sent within a second or two) carries
     `clip_done`, repeated until an upload carrying it is answered 2xx. Before reporting, the
     camera checks the bytes it sent hash to the SHA-256 it recorded when writing the file.
   - No answer (network down, time-out): the same address is tried again after 15 s, 30 s, 1, 2,
     4 and then every 5 minutes, until 30 seconds before `expires_at` (by the camera's clock; at
     least a minute, at most 2 hours; 10 minutes when the clock is not set). Then the camera
     lists the clip as `ready` again and the portal sends a new address.
   - Refused (any other status): that address is spent; the clip goes back to `ready` for a new
     one. After 5 refusals, or a 413 (too big), the clip is given up and reported lost.
6. **Confirmation.** The 2xx answer to an upload carrying `clip_done` confirms it, and the
   camera deletes the clip, unless the same reply holds a new `clip_upload` for that clip (the
   portal could not find it in Storage): then it is uploaded again.

### What uploads and check-ins carry (top level, beside `ack_command_ids`)

Only when there is something to say; at most 4 in each list, newest first.

```json
"clips_waiting": [
  { "image_id": "cam01_1795852931_a3f10042", "state": "recording", "ts": 1795852931 },
  { "image_id": "cam01_1795851000_a3f10031", "state": "ready", "ts": 1795851000, "bytes": 2275127, "duration_ms": 10000 },
  { "image_id": "cam01_1795849000_a3f10020", "state": "uploading", "ts": 1795849000, "bytes": 2201544, "duration_ms": 10000 }
],
"clip_done": [
  { "id": "6c0e...", "image_id": "cam01_1795848000_a3f10011", "bytes": 2275127, "duration_ms": 10000,
    "sha256": "5f1c...64 hex...", "width": 1280, "height": 720, "content_type": "video/mp4" }
],
"clips_lost": [ { "image_id": "cam01_1795840000_a3f10002", "reason": "removed to make room for a newer clip" } ]
```

- `recording`: being recorded, no file yet (no size). `ready`: on the camera, **needs an
  address**. `uploading`: has an address and is being (or will be) sent: send nothing.
- `ts`: when the burst started (seconds since 1970; left out when the camera's clock is not set).
- `clip_done.id` is the portal's own `clip_upload.id`.
- `clips_lost` reasons: "removed to make room for a newer clip", "no room for the clip on the SD
  card" (or "... on the camera's flash"), "too many clips waiting on the camera", "not uploaded
  within 7 days", "the server refused the clip 5 times (last 403)", "the server said the clip is
  too big (413)", "the clip is bigger than the portal allows", "the clip file is missing (SD card
  removed?)", "the clip file on the camera is damaged", "the camera's video stream did not
  start", "no video was recorded", "could not save the clip on the SD card (-5)", "the camera does
  not have this clip". Each is reported until an upload carrying it is answered 2xx.
- A clip that was `recording` and is never listed again (the camera restarted while recording)
  will not come; the portal should time it out (`docs/PORTAL-CHANGES.md`).
- The `sitesentry` block has `clips` (true when clips are on).

### Memory and cost

- While clips are on and detect mode is looking: a rolling buffer of `max_mb` (4 MB) and a 512
  frame table (8 KB) from the camera's 52 MB PSRAM pool (halved down to 1 MB if the pool cannot
  spare it; the log says how much it got and how full the pool is). Given back 10 seconds after
  detect mode stops looking (disarmed, battery, Low power mode). About 61 KB of fixed buffers in
  PSRAM (the clip list with room for 8 upload addresses, the task stack, write and read buffers).
- **The video pipeline runs all the time the site is armed** (to keep the lead-in), as it does
  while someone watches the live view: the sensor stream, the H.264 encoder and CamThink's own
  AI node, which runs the model on every frame while the stream is up. That is more heat and
  power than detect mode alone (mains only, so no battery is drained). `pre_s: 0` avoids it: the
  stream then starts only when a burst starts. Bench step 88 measures it.
- Code: about 34 KB (the recorder and clip rules 10 KB, the muxer 5 KB, the firmware side 13 KB,
  the two roots 3 KB).
- Data: about 2.2 MB of 4G data per alarm, on top of the photos.

### On the camera's web page

Capture settings, SiteSentry, **Alarm clips** on or off ("Records a short video clip of each
detection and sends it to the SiteSentry portal after the photos. Needs mains or solar power."), with a
status line: "10 second clips, starting 2 seconds before the detection. Ready. 1 clip is waiting
to upload. Clip recorded: 10.0 s, 2221 KB, on the SD card." Switching it here keeps the length,
lead-in and size the portal set, and sends a check-in. Turning it on while the camera acts on
battery is refused with "Could not change clips. Clips need mains or solar power: if this camera
has no battery, set Power source to Mains first." On solar with a low battery the line says
"Clips are paused: the battery is low (27%). They start again when it reaches 40%. Detect mode
carries on." API: `POST /api/v1/sitesentry/settings` with `{ "clips_enabled": true|false }`;
`GET` has a `clips` block (`enabled`, `duration_s`, `pre_s`, `max_mb`, `ready`, `recording`,
`waiting`, `recorded`, `uploaded`, `last`, `mains` (true on mains or solar), `detect`, and from
9005 `low_battery` and, on solar when readable, `battery_pct`).

### The camera's log

- "SiteSentry clips: 4096 KB kept for the rolling buffer (PSRAM pool N KB used of M KB)"
- "SiteSentry clips: following the live stream" / "stopped following the live stream" /
  "rolling buffer given back"
- "SiteSentry clip cam01_...: 300 frames, 10000 ms, 2275127 bytes (full length), profile 66 level
  51, written to the SD card in N ms"
- "SiteSentry clip cam01_...: upload address received", "... uploaded (N bytes in N ms)",
  "... the portal has it, removed from the camera", "... Storage answered 403: ...",
  "... upload not answered (-3), gave way to a detect burst", "... given up: <reason>"

## Live video on demand (9006)

**Lucas, 30 Nov:** the camera's stock RTMP push (Application Management, RTMP on the camera's web
page) streams all the time once switched on. On the bench it streamed to our MediaMTX server,
`video.unifiedsec.com.au`, and WebRTC playback had about 1 second of delay. `live_stream` lets the
portal start that stream only while someone is watching, to an address it gives each time, and
the camera stops it by itself when the time runs out.

### The command

```json
{ "id": "<new uuid>", "type": "live_stream",
  "url": "rtmps://video.unifiedsec.com.au:1936/live",
  "key": "cam-7f3a?user=cam&pass=<one-time token>",
  "duration_s": 120 }

{ "id": "<new uuid>", "type": "live_stream", "stop": true }
```

| Field | Rule | Refused with |
|---|---|---|
| `url` | `rtmp://` or `rtmps://` (lower case), a host name (or IP address), an optional port 1 to 65535, then one application name (letters, digits, `.`, `_`, `-`; an optional `/` after it) and nothing else: no path, query or `user@`. At most 200 bytes | "url must be rtmp:// or rtmps://, host and app only" |
| `key` | the stream name with its query, 1 to 255 bytes of printable ASCII, no space and no `/` (librtmp would read a `/` as part of the application name) | "key must be 1 to 255 printable characters, no space or /" |
| `duration_s` | whole number 30 to 600; left out: 120 | "duration_s must be 30 to 600" |
| `stop` | `true` stops a running stream (url and key are not read); `false` or left out is a start | "stop must be true or false" |

The camera publishes to `url + "/" + key`, for example
`rtmps://video.unifiedsec.com.au:1936/live/cam-7f3a?user=cam&pass=...`: MediaMTX reads that as the
path `live/cam-7f3a` with the credentials in the query.

- **Acked when accepted.** The command is answered in `ack_command_ids` as soon as the camera has
  taken it on; whether the stream then connects is reported in `sitesentry.live_stream`. It is
  refused at once (`failed_command_ids`) when the camera acts on battery power ("the camera is on
  battery power, live video needs mains power"), is in Low power mode ("the camera is in low power
  mode, set Power mode to Full speed"), or the installer's own RTMP stream is running ("the
  installer's RTMP stream is on, switch it off on the camera").
- **DECISION (brief): the same power gate as detect mode**: mains, or solar from the override
  (`set_power`), never battery. DECISION: also Power mode Full speed, as live snapshots (in Low
  power mode the camera sleeps once its wake-up task is done). The gate is checked again four
  times a second while streaming: a camera that goes on battery stops the stream (`failed`, with
  the battery reason).
- **The timer.** The stream stops `duration_s` after the command was accepted (DECISION: the time
  spent connecting counts, so the end is predictable for the portal). Then `live_stream` is `off`
  (not `failed`), and no check-in is sent for it (the portal knows the duration it asked for).
- **A new start while one runs** replaces the URL and key and restarts the timer: the camera
  disconnects and connects to the new address. DECISION: when the URL and key are exactly the same
  as the running stream's, only the timer restarts and the stream is not interrupted. So the
  portal keeps a stream going while the viewer stays by sending the same command again (with a new
  `id`) before it runs out.
- **Stop** ends it at once (when the reply carrying it arrives). A stop when nothing runs is acked.
- **Each command id is acted on at most once**, as every command: a resent start does not
  reconnect and does not restart the timer (send a new id for that).

### What the portal sees

`sitesentry.live_stream` in every upload and check-in (the block is sent while it is not `off`, and
whenever it is sent anyway):

| Value | Meaning |
|---|---|
| `off` | no stream (also when the `sitesentry` block or the field is missing) |
| `starting` | connecting, or reconnecting after the link dropped |
| `on` | streaming |
| `failed` | given up; `live_stream_reason` says why. Stays until the next `live_stream` |

**A check-in is sent at once when the stream goes `on` or `failed`** (brief), so the portal knows
within a second or two, whatever the check-in interval.

`live_stream_reason` values: "could not reach the video server", "the video server's certificate
was refused", "the video server refused the stream, check the stream key", "the connection to the
video server was lost" (after the RTMP push's own reconnects, 10 tries 5 seconds apart), "not
enough memory on the camera for the stream", "the camera's video stream did not start", "the
stream was stopped on the camera's web page", "the installer's RTMP stream is on, switch it off on
the camera", the two power reasons above, and "the stream could not be started" for anything else.

### How it runs on the camera

- **The same stream as everything else.** The camera has one H.264 encoder (1280x720, about 30
  frames a second, a key frame every second, about 1.8 Mbit/s). The web page live view, RTSP,
  RTMP and alarm clips all follow it through the video hub, so the portal's stream shows exactly
  what the live view shows, **photo label included** (9003). The hub has room for all four at once
  (web live view, RTMP, RTSP, clips).
- **Clips and detect mode carry on.** DECISION: unlike live snapshots (which pause the detect loop),
  a live stream does not stop detection: detect looks are photos through the normal capture path,
  and alarm clips copy frames from the same stream the RTMP push sends. While a stream runs the
  video pipeline is on (as for clips or a web live view).
- **It is CamThink's own RTMP push** (`rtmp_service`), with one addition: a stream for the portal.
  It connects, sends SPS and PPS and every frame, and reconnects after a drop (10 tries 5 seconds
  apart), exactly as the installer's stream does. Connecting runs in its own small task, so the
  uploads, check-ins and the detect loop never wait for the video server.
- **The installer's RTMP settings are never touched.** The portal's address is held in memory only:
  it is never written to flash, never replaces the URL, stream key or switch an installer set on
  the camera's web page, and is wiped from memory when the stream ends. DECISION: the installer's
  own stream wins: while it runs, `live_stream` is refused. If the installer's switch is on but its
  stream is still waiting to start (no network yet), it waits for the portal's stream to end and
  then starts. While the portal's stream runs, the camera's RTMP page shows it as streaming, and
  pressing stop there ends it (reported `failed`, "the stream was stopped on the camera's web page").
- **Never logged in full.** Every log line shows the address with the key's query values hidden
  except `user`: `rtmps://video.unifiedsec.com.au:1936/live/cam-7f3a?user=cam&pass=***`. A key with
  no query (a stock style stream key) is hidden whole. The stock RTMP push's own "Connecting to ..."
  line is masked the same way, and CamThink's publisher no longer logs the URL.

### rtmps:// (TLS)

**Supported, with the same certificate checks as the webhook.** CamThink's RTMP client is librtmp
(rtmpdump), whose TLS support needs PolarSSL, GnuTLS or OpenSSL; it is built with `NO_CRYPTO`, so
stock firmware refused `rtmps://` ("no SSL/TLS support"). The camera already links mbedTLS 3.6 for
the webhook and the clip upload, so the fork adds:

- a small hook in librtmp (`RTMP_SetTLSOps` in `rtmp.h`): after librtmp opens the TCP connection
  for an `rtmps://` URL, the handshake and every read and write go through the hook;
- `ss_rtmps.c`, which fills the hook with mbedTLS: `MBEDTLS_SSL_VERIFY_REQUIRED`, the URL's host
  name for SNI and the name check, and the built-in root bundle (ISRG X1, X2, YR and YE for Let's
  Encrypt, GlobalSign R3, DigiCert G2, GTS R1 and R4), the webhook's exact settings. DECISION: the built-in
  roots only, as the clip upload: a custom CA loaded for the portal's own host would not cover the
  video server. A refused certificate is logged as the webhook's is, with the reason in words from
  9007: "RTMPS: server certificate refused for video.unifiedsec.com.au: not from a trusted root
  (verify flags 0x8)".

Cost: about 2 KB of code (no new library); the whole feature added 10,600 bytes to the App. Let's
Encrypt issues for `video.unifiedsec.com.au`, which the bundle covers. **MediaMTX must serve the full
chain** (`fullchain.pem`, not `cert.pem`): the camera holds only the roots. As for the webhook, an
expired certificate is not refused (mbedTLS is built without date checks). TLS 1.2, as the
camera's mbedTLS configuration allows.

**Checked on the build computer** (`make -C Custom/Services/SiteSentry/test`, `rtmps_e2e.sh`): the
camera's own librtmp, CamThink's publisher (the code `rtmp_service` uses) and `ss_rtmps.c`, built
for the computer, published a real H.264 stream shaped like the camera's, with a portal style key,
at real time: over `rtmp://` to ffmpeg as an RTMP server, and over `rtmps://` through a TLS front
(as MediaMTX's rtmps listener is) with an ECDSA certificate under an RSA root (like Let's
Encrypt's). Both times the server received all 150 frames, each decoding to exactly the source's
frame. A wrong host name, the server's IP address instead of its name, an unknown root and
unreadable roots were refused; the stream password appeared in no output. Not checked here: the
camera's own network stack and encoder, and MediaMTX itself (bench steps below).

Also: the installer's own RTMP setting now accepts `rtmps://` too, with the same checks.

### Certificates and roots (9007)

**The 9006 bench failure.** `live_stream` to `rtmps://video.unifiedsec.com.au:1936` failed with "the
video server's certificate was refused" (verify flags 0x8, "not trusted"). The cause was in the
camera's elliptic curve code, not its hash list:

- SHA-384 and SHA-512 were already on in the camera's build: `Appli/Makefile` passes
  `-DMBEDTLS_SHA384_C -DMBEDTLS_SHA512_C`, Morse's `mm_mbedtls_config.h` (included at the end of
  `config-ccm-psk-tls1_2.h`) turns them on too, and the 9006 link map holds
  `mbedtls_sha512_finish`. 9007 also writes them in `config-ccm-psk-tls1_2.h` itself (guarded), so
  the file alone gives the camera's feature set. The configuration has no `MBEDTLS_HAVE_TIME`, so
  the clock was not the cause.
- CamThink's port sends ECDSA to the STM32N6 PKA unit (`MBEDTLS_ECDSA_VERIFY_ALT`,
  `port/ecdsa_alt.c`), which in their code handles **P-256 only**; for any other curve
  `mbedtls_ecdsa_verify()` returned "bad input", and with the switch on mbedTLS's own software
  verify is not compiled. Let's Encrypt's ECDSA intermediates (E5 to E9, YE1 to YE3) and roots
  (X2, YE) are **P-384**, so every signature they make (on the server's certificate, and the root
  on the intermediate) could not be checked: mbedTLS reports that as "not trusted". GTS Root R4
  (Cloudflare's WE1) is P-384 too. The same was true of the key exchange (`MBEDTLS_ECDH_*_ALT`)
  if a server picked P-384.
- The webhook to Supabase worked because its chain is RSA all the way (RSA keys go to the PKA's
  modular exponentiation, which takes up to 4160 bits, so RSA 4096 roots such as ISRG X1 work).
- The 9006 host tests passed because they built mbedTLS with its default configuration, which
  has software ECDSA for every curve.

**The fix.** `port/ecdsa_alt.c` and `port/ecdh_alt.c` keep P-256 on the PKA and do every other
curve (P-384, P-521) in software: the same steps as mbedTLS's own `ecdsa.c` and `ecdh.c`, on its
public big number and curve functions. DECISION: software fallback for the other curves rather
than turning the PKA switches off (which would slow every P-256 handshake) or extending CamThink's
PKA code to P-384 (more code, needs a camera to test). Signing is unchanged (P-256 only): the
camera never signs as a TLS client. A software P-384 check takes longer than the PKA's P-256;
measure "live video on (connected in N ms)" on the bench (step 112).

**Let's Encrypt Generation Y.** Since 2026 Let's Encrypt issues from new intermediates under two
new roots: **YR1 and YR2 (RSA 2048) under ISRG Root YR (RSA 4096)** and **YE1 and YE2 (P-384) under
ISRG Root YE (P-384)**. Those roots are not yet in the big trust stores, so Let's Encrypt's default
chains end with a cross-sign: YR2, then Root YR signed by ISRG Root X1; YE2, then Root YE signed
by ISRG Root X2, then X2 signed by X1. 9007 adds **Root YR and Root YE** to the built-in roots
(keeping X1 and X2), so a server that sends only the short chain (leaf and YR2 or YE2) also
verifies. Fingerprints, checked on the certificate files and against two ISRG sources (the
certificates page, `letsencrypt.org/certificates`, from its source `github.com/letsencrypt/website`
at `23b5b77`, and ISRG's CP/CPS 6.0, `github.com/letsencrypt/cp-cps` at `9b6d0da`; crt.sh and the
CCADB could not be reached from the build sandbox, and the roots are not in Mozilla's or Chrome's
lists yet):

| Root | Key | SHA-256 fingerprint |
|---|---|---|
| ISRG Root YR | RSA 4096 | `E5:7B:7E:6F:15:0C:41:91:02:E8:D5:C0:55:72:9F:F9:67:B9:D1:A8:29:BF:00:CE:C8:9C:A6:04:EB:F4:A8:6F` |
| ISRG Root YE | ECDSA P-384 | `E1:4F:FC:AD:5B:00:25:73:10:06:CA:A4:3A:12:1A:22:D8:E9:70:0F:4F:B9:CF:85:2F:02:A7:08:AA:5D:56:66` |

Cost: 2,550 bytes more PEM text in flash (10,479 bytes for the eight roots), and about 5 KB more
memory while a TLS connection is set up (the roots are parsed for each webhook, clip and live video
connection and freed after; measured on the build computer: 20.7 KB for eight, was 15.3 KB).

**Which chain works with which build** (all checked on the build computer with the camera's
configuration):

| Server sends | 9006 | 9007 |
|---|---|---|
| RSA leaf, R10 to R14 (to X1) | works | works |
| RSA leaf, YR2, Root YR by X1 (Let's Encrypt's default RSA chain) | works | works |
| RSA leaf, YR2 only | refused, not trusted | works (Root YR built in) |
| ECDSA leaf, E5 to E9 (with or without X2 by X1) | refused, not trusted | works |
| ECDSA leaf, YE2, Root YE by X2, X2 by X1 (default ECDSA chain) | refused, not trusted | works |
| ECDSA leaf, YE2 only | refused, not trusted | works (Root YE built in) |
| a P-384 key exchange (server prefers secp384r1) | handshake fails | works |

So with Lucas's new RSA certificate from YR2, 9006 already works **if MediaMTX serves the full
chain** (`fullchain.pem`, which holds the Root YR cross-sign); with only the leaf and YR2 it was
refused. With 9007 both work, and so does an ECDSA certificate.

**Why a certificate was refused, in words.** From 9007 the webhook, clip upload and live video log
lines carry the reason in words before the flags ("not from a trusted root", "wrong host name",
"expired or not yet valid", "unsupported signature or key", "not for a server", "revoked", "no
certificate sent", "other problem"), and live video's `live_stream_reason` carries the first two:
"the video server's certificate was refused (not from a trusted root)" (at most 99 characters).
"Not from a trusted root" also covers a signature the camera could not check, as in 9006, and an
intermediate missing from the chain the server sends.

**Checked on the build computer** (`make -C Custom/Services/SiteSentry/test chains`): test copies
of every CA above with fresh keys (never real private keys) and the real key types and signature
hashes, each chain checked offline and in a TLS handshake by the camera's live video TLS code
against `openssl s_server`; and the real public intermediates and cross-signs (E7 and E7 by X1,
R11, YR2, YE2, Root YR by X1, Root YE by X2, X2 by X1, in `test/public/`) checked with their real
signatures against the real built-in roots. Built with 9006's `ecdsa_alt.c` and `ecdh_alt.c`, 26
of these checks fail exactly as the bench camera did; with 9007's, all pass.

### Speed: how fast a stream starts

The camera only hears commands in the replies to its own uploads and check-ins, so a `live_stream`
waits for the next one: on mains with check-ins every `mains_s` (10 seconds by default, 5 at the
least), the stream starts within about 1 to 12 seconds of the press (connecting takes about a
quarter of a second on the build computer and is expected to take a second or two over 4G with
TLS; the first picture follows at the next key frame, within a second).
On solar, check-ins are every `battery_s` (30 minutes by default), so **a Live video button is of
little use on a solar camera** unless it already checks in often.

**A faster path: built in 9008 as [Instant wake](#instant-wake-9008).** With the wake connected, a
`live_stream` reaches a mains camera within about a second of the press. The 9006 note, kept for
the record: the stock firmware has an MQTT client (Application Management,
MQTT): it connects to a broker, subscribes to a control topic and acts on `capture`, `sleep` and
`task_completed`, answering on an "up" topic. The fork does not use it (patch 2 replaced it with
reply commands). On a mains camera in Full speed the client stays connected, so a message from a
broker reaches the camera in well under a second: the portal could publish "check in now" and the
camera would fetch its commands at once. The web page's **Remote Control** ("wake up device via
MQTT") is a different thing: on a battery camera in Low power mode the Wi-Fi module keeps the MQTT
connection while the camera sleeps and wakes it on a message; CamThink's note says it works only
over the built-in Wi-Fi, not 4G or PoE, and it cannot send photos while the camera is woken that
way. Building the MQTT path needs a broker, a "check in now" message in the fork and its handling
in the portal: a decision for Lucas.

### Data and memory

- **Data:** the stream is about 1.8 Mbit/s, about 13.5 MB a minute on 4G: about 27 MB for the
  default 2 minutes, 135 MB for the 10 minute limit. **Lucas to decide the longest `duration_s`
  the portal offers on 4G sites.**
- **Memory while streaming:** CamThink's RTMP push keeps a send queue of 8 frames of up to 512 KB
  (6 MB from 9010, 4 MB before, from the 52 MB PSRAM pool), freed when the stream ends; with clips on, their rolling
  buffer (4 MB) is beside it. If the pool cannot spare it, the start fails with "not enough
  memory on the camera for the stream". The connecting task's stack (16 KB) and, DECISION, the
  RTMP push's send and auto-start tasks' stacks (8 KB to 16 KB each, for the TLS handshake during a
  reconnect) are fixed in PSRAM: no flash, nothing from the pool.

### The camera's log

- "SiteSentry: live video asked for, rtmps://video.unifiedsec.com.au:1936/live/cam-7f3a?user=cam&pass=*** for 120 s"
- "SiteSentry: live video connecting to ...", "Starting RTMP stream (async mode) for the SiteSentry
  portal", "SiteSentry: live video on (connected in N ms)"
- "SiteSentry: live video to ... failed: could not reach the video server"
- "SiteSentry: live video off" (time up or stop), "SiteSentry: live video stopped: <reason>"

## Instant wake (9008)

**Lucas, 1 Dec (the shared contract, `docs/PORTAL-CHANGES.md` section 15):** a mains or solar
camera hears "check in now" in under a second when the portal queues anything for it, so live
video starts in about 3 to 4 seconds instead of about 10, and Arm, Disarm, photo requests and
settings reach it at once. The portal can then slow the mains check-in from 10 to 60 seconds,
about a sixth of today's check-in traffic.

The camera keeps one MQTT-over-TLS connection to the portal's wake server (on
`video.unifiedsec.com.au`, port 8883) and subscribes to its own topic, `ss/<camera_id>/wake`. A
message there **carries no command and no data**: it only means "check in now", and the camera
checks in through its normal check-in (the authenticated HTTPS upload), where every command
still arrives. A forged wake can at worst cause one extra check-in.

### The command

```json
{ "id": "<new uuid>", "type": "set_wake", "enabled": true,
  "host": "video.unifiedsec.com.au", "port": 8883,
  "username": "<camera_id>", "password": "<wake key>", "topic": "ss/<camera_id>/wake" }

{ "id": "<new uuid>", "type": "set_wake", "enabled": false }
```

| Field | Rule | Refused with |
|---|---|---|
| `enabled` | `true` or `false`, required. With `false` nothing else is read | "enabled must be true or false" |
| `host` | a lower case DNS name: labels of `a-z`, `0-9` and `-` (not first or last), joined by `.`, each 1 to 63, at most 100 bytes in all. DECISION: an IP address (a last label of digits only) is refused, as the certificate is checked against a name | "host must be a lower case DNS name, at most 100 bytes" |
| `port` | whole number 1 to 65535 | "port must be 1 to 65535" |
| `username` | 1 to 128 bytes of printable ASCII (0x21 to 0x7E: no space) | "username must be 1 to 128 printable characters, no space" |
| `password` | 16 to 128 bytes of URL safe characters: `A-Z a-z 0-9 - _ . ~` (RFC 3986 unreserved; hex and base64url both fit) | "password must be 16 to 128 URL safe characters" |
| `topic` | as `username`, and no `+` or `#` | "topic must be 1 to 128 printable characters, no space, + or #" |

With `enabled: true` every field is required. Also "could not save the wake key" (NVS full or
failing; nothing changes on the camera).

- **Acked when the settings are kept** (`ack_command_ids`). Whether the connection comes up is
  reported in `sitesentry.wake` (below), not in the ack.
- **DECISION: accepted on any power source** and kept, but the camera connects only while it acts on
  mains or solar power (after the power override) and is in Power mode Full speed. So a camera whose
  power setting changes later needs no new `set_wake`; on battery it reports `failed` with "the
  camera is on battery power, instant wake needs mains or solar power" and makes no connection. The
  contract allows refusing on battery only if the camera could not keep a connection on battery;
  it could (the connection is ordinary TCP over Wi-Fi, 4G or Ethernet), but contract principle 3
  says battery cameras do not use it, so it simply does not connect.
- **The same settings again** (a reissue with a new `id`) change nothing and do not reconnect. New
  settings (a rotated key, another server) reconnect at once with them.
- `enabled: false` disconnects and forgets the settings and the key.
- As every command, an `id` is acted on once.

### What the portal sees

`sitesentry.wake` in every upload and check-in that carries the `sitesentry` block (the block is now
also sent whenever `wake` is not `off`):

| Value | Meaning |
|---|---|
| `off` | not set up, or `set_wake` `enabled: false` (also when the field or block is missing) |
| `connecting` | the first try after it was set up, after a start, or after the gate below opened |
| `connected` | connected over TLS, logged in, and the subscription to its topic accepted |
| `failed` | not connected; `wake_reason` says why. The camera keeps retrying in the background (below) and stays `failed`, with the last reason, until a try succeeds |

`wake_reason` (at most 100 characters): "the camera is on battery power, instant wake needs mains or
solar power", "the camera is in low power mode, set Power mode to Full speed", "the camera is in safe
mode after restarting several times", "the camera's webhook is not set up", "the wake key is missing
on the camera, send set_wake again", "could not reach the wake server", "the wake server's
certificate was refused" (with a hint in brackets, as section 14 of the portal changes: "(not from a
trusted root)", "(wrong host name)", ...), "the wake server refused the camera's login" (CONNACK 4
or 5), "the wake server refused the connection" (any other refusal, a TLS alert, or a server that
closes the connection instead of answering: NanoMQ 0.25.7 does that for a wrong key, so with
NanoMQ a wrong key shows as this reason), "the wake server refused the camera's topic" (any SUBACK
return code of 0x80 or above: 0x80 is MQTT 3.1.1's failure, and NanoMQ 0.25.7 answers 0x87, "not
authorized", even on 3.1.1; 9009 on, 9008 read only 0x80 as a refusal), "the wake server did not
answer" (no SUBACK within 30
seconds), "the connection to the wake server was lost", "not enough memory on the camera for
instant wake", "instant wake could not start".

**A check-in is sent straight away** when the state changes to `connected` or `failed` (or a
`failed` reason changes), as the contract asks, **and also when it leaves `connected`** (DECISION:
the portal holds a connected camera at the 60 second check-in, so it must hear at once when that
stops; leaving `connected` is always to `failed` or `off`, so this only adds the check-in for
`set_wake` off). While retrying with the same reason no further check-ins are sent for it.

### How it runs on the camera

- **A second MQTT connection, made with CamThink's own client.** DECISION (asked of the firmware
  in the brief): the stock MQTT service is left exactly as it is, and the wake uses a separate
  instance of the same client library (`Custom/Hal/Network/mqtt_client/ms_mqtt_client.c` and its
  TLS layer `ms_network.c`), owned by the SiteSentry service (`ss_wake_mqtt.c`). Why:
  - **The installer's MQTT setting keeps working**, to any broker with any topics, at the same
    time. Reusing the stock service would mean replacing the installer's broker and credentials
    with the portal's, or dropping the wake whenever an installer uses MQTT.
  - **4G and Ethernet as well as Wi-Fi.** The stock service switches to the Wi-Fi module's own
    MQTT client for Remote Control in Low power mode, which works only over Wi-Fi. The client used
    here runs over lwIP like the webhook, so it works on every network the camera has. (Remote
    Control, waking a sleeping battery camera, is a different thing and is not used: battery
    cameras do not use instant wake.)
  - **Memory.** The stock service sizes its buffers for photo uploads (1.5 MB to send, 100 KB to
    receive, allocated on every pass). The wake client uses 512 bytes each way: a wake message is
    about 50 bytes. See "Memory, size and data" below.
  - The hardware has room for both: the camera's lwIP allows 16 TCP connections
    (`MEMP_NUM_TCP_PCB`) and 12 sockets (`MEMP_NUM_NETCONN`); the wake takes one socket while
    connected and none between tries.
  - If an installer points the stock MQTT setting at the portal's wake server with the camera's id
    as client id, the two would push each other off (MQTT allows one connection per client id).
    The installer has no reason to, and has neither the wake key nor permission there.
- **TLS exactly as the webhook, clip upload and RTMPS**: TLS 1.2, `MBEDTLS_SSL_VERIFY_REQUIRED`,
  the camera's built-in roots (ISRG X1, X2, YR and YE, GlobalSign R3, DigiCert G2, GTS R1 and R4)
  and the server's host name for SNI and the name check. Let's Encrypt's RSA chain (the contract
  asks for the same RSA full chain as MediaMTX) is fine for every fork build, and an ECDSA one for
  9007 on.
- **MQTT 3.1.1, clean session, keepalive 60 seconds** (the client pings every 30 seconds), client
  id and user name the camera's id, the wake key as password, one subscription at QoS 0, and
  nothing ever published (no last will).
- **Reconnects** (contract): after a drop or a failed try the camera tries again after 5 s, then
  10 s, 30 s, then every 60 s. DECISIONS: the steps start again only once a connection has stayed
  up a minute, so a server that accepts and drops at once is not called every 5 seconds; a try
  that is not subscribed within 30 seconds is given up; the first try after a start waits 15
  seconds, as the first check-in does, for the network to come up. Each try is a fresh client,
  stopped (its memory freed) when the try ends. The client's own reconnect is off.
- **The power gate** (`ss_wake_gate`): mains or solar after the override, Power mode Full speed,
  not in safe mode (the start-up guard turns new work off), the webhook set up, and the key present.
  It is looked at four times a second; when it closes the connection is dropped at once
  (`failed`, with the reason), and when it opens again the camera connects at once.
- **A wake** (any message on the camera's own topic; DECISION: the payload is not read at all, so
  `{"v":1}`, empty or anything else are the same) is counted by the MQTT client's task and puts a
  marker on the SiteSentry task's queue, which wakes it at once. The SiteSentry task then checks
  in through its normal check-in, `webhook_service_push_checkin_wait`, ahead of the detect loop's
  next look:
  - **coalesced** (contract): at most one check-in every 2 seconds for wakes; a burst of wakes
    heard together is one check-in; a wake that arrives while a check-in is being sent gets one more
    check-in after it, 2 seconds after the first one started. Any check-in counts, a regular one
    too: it fetches whatever the portal had queued when it was sent;
  - a wake check-in is sent even when regular check-ins are off (like "Check in now");
  - DECISION: wake check-ins are not counted against the regular interval and do not change it.
- **Never in the log.** The wake key is never logged: log lines show
  `mqtts://<camera_id>:***@video.unifiedsec.com.au:8883 topic ss/<camera_id>/wake`. The key is
  wiped from the command, the copies the wake task makes and the MQTT client's own copy after use.
  (CamThink's client also builds the CONNECT packet, with the key in it, in a buffer it frees
  without wiping, as for the installer's MQTT password; the fork does not change CamThink's client.)

### What the camera stores

- `/sitesentry.json` gets `"wake": { "enabled": true, "host", "port", "username", "topic" }`:
  everything **except the key**.
- **The key is stored in the camera's NVS** (`NVS_USER`, key `ss_wake_key`), beside the webhook
  secret (`wh_secret`): the same protection. Unlike the webhook secret it is never returned by any
  camera API, and NVS is not shown by the web page's file browser (which shows `/sitesentry.json`).
- With `enabled: false`, the settings leave the file first, then the key is deleted from NVS. When
  the camera starts with no wake settings in the file (never set up, or the file was deleted on the
  web page), any key left in NVS is deleted.
- If the settings are in the file but the key cannot be read back, the camera reports `failed`,
  "the wake key is missing on the camera, send set_wake again", and makes no connection.

### Memory, size and data

- **App size**: 10,656 bytes more than 9007 (the rules in `ss_wake.c` 4.7 KB, the task 2.7 KB, the
  connection 1.8 KB, the rest the command and the hooks in `ss_service.c`), so 138,988 bytes (about
  136 KB) are left of the App's 4,193,280. No new library: CamThink's MQTT client and TLS layer were
  already in the App for the stock MQTT service. Fixed memory: about 0.9 KB of internal RAM (the
  settings and the connection's state) and the wake task's 8 KB stack in PSRAM.
- **Memory while connected**, measured on the build computer with the camera's TLS configuration
  and its eight built-in roots (`wake_e2e`, 64-bit, so a little more than on the camera): about
  **125 KB** of heap, from the camera's 52 MB PSRAM pool (`hal_mem_*`): the TLS session (mbedTLS's
  16 KB in and out record buffers), the parsed roots (about 21 KB) and a copy of their text (10.5
  KB), the client. Plus the MQTT client task's **16 KB stack**, from the 256 KB FreeRTOS
  compatibility heap in PSRAM (the stock MQTT client takes the same when an installer uses it).
  All of it is freed while the connection is down
  (between tries, on battery, off), checked with valgrind: nothing lost over 6 rounds of on and off.
- **Data**: a ping and its answer every 30 seconds, about 250 bytes with TLS, TCP and IP: under
  1 MB a day; each reconnect costs a TLS handshake, about 6 KB. Against that, a check-in every 60
  seconds instead of 10 saves roughly 40 to 60 MB a day on a 4G camera, and each wake costs one
  check-in (6 to 8 KB).

### Speed: from a wake to the check-in

**Measured on the build computer** (`make -C Custom/Services/SiteSentry/test wakee2e`): the camera's
own MQTT client and TLS code (mbedTLS with the camera's configuration), `ss_wake_mqtt.c` and the
coalescing in `ss_wake.c`, against mosquitto over TLS on the same computer, with the SiteSentry
task's queue and timings: from the portal's publish to the start of the check-in, 20 wakes a run,
**under 1 ms** every time (medians 0.3 to 0.6 ms, slowest 0.8 ms, over two runs). That is the
camera's part; on a camera add:

- the network from the server to the camera: tens of milliseconds on Wi-Fi or Ethernet; on 4G, if
  the modem has gone idle, the network must page it first, which can add up to about a second or
  two (it depends on the carrier's settings);
- the camera's own scheduling, and a detect look or a photo being taken at that moment (a look is a
  photo and one AI run, well under a second; a burst's photo uploads bring the commands
  themselves);
- the check-in itself: an HTTPS POST, about 0.3 to 1 second.

**On the camera**: every wake check-in logs "SiteSentry: wake check-in started N ms after the wake
was heard, answered in M ms". For the whole path, compare the wake server's publish time with the
portal's ingest time for the check-in (bench step 122).

### On the camera's web page

`GET /api/v1/sitesentry/settings` has a `wake` block: `wake` (the state), `wake_reason` when failed,
and `server` (`host:port`); never the key or the user name. The web pages themselves are unchanged
in 9008 (nothing shows it yet).

### The camera's log

- "SiteSentry: instant wake set to mqtts://<id>:***@video.unifiedsec.com.au:8883 topic ss/<id>/wake"
- "SiteSentry: instant wake connecting to ...", "SiteSentry: instant wake connected"
- "SiteSentry: instant wake not connected: could not reach the wake server" (once per change of
  reason); "SiteSentry: instant wake off"
- "SiteSentry: wake check-in started 12 ms after the wake was heard, answered in 640 ms"
- From CamThink's client and TLS layer, as for the stock MQTT service: "MQTT connect failed,
  connect_rsp_code: 5", "TLS server certificate refused for ...: wrong host name (verify flags 0x4)".

### Checked on the build computer

`make -C Custom/Services/SiteSentry/test wake` (the pure part, `test/wake_test.c`): reading
`set_wake` and every limit, in a portal reply; the key never in a log line or the saved copy; the
power gate for every power source, mode and setting; the states, notices and first delay; turned
off, new settings, the gate; the back-off (5, 10, 30, then 60 s; reset after a minute up); the
coalescing (one per burst, one after a check-in, never two within 2 seconds).

`make -C Custom/Services/SiteSentry/test wakee2e` (`test/wake_e2e.c`, `wake_e2e.sh`; needs
mosquitto, skipped without it): CamThink's MQTT client (`ms_mqtt_client.c`, `mqtt_outbox.c`), its
TLS layer (`ms_network.c`) and the Paho packet code, built for the computer with mbedTLS in the
camera's configuration, the fork's `ss_wake_mqtt.c` and `ss_wake.c`, and the camera's eight built-in
roots plus a test CA; only the RTOS calls are stand-ins (`test/wake_shim/`, pthreads, with
recursive mutexes as ThreadX's are). Against mosquitto 2.0 set up as the contract asks (a password
per camera, `pattern read ss/%u/wake`, the portal allowed to publish): connected, and the server saw
MQTT 3.1.1, clean session, keepalive 60, client id and user the camera's id; a wrong key, a server
refusing the topic (SUBACK 0x80, 0x87 and 0x8F; 0x00, 0x01 and 0x02 granted, 9009), a certificate from an unknown root or for another name, and no server, each
with its reason; another camera's topic gets nothing (mosquitto's access list grants the
subscription and delivers nothing, so the camera cannot tell: see Known limits); the timing above;
bursts; a wake during a check-in; four payloads; set_wake off; under valgrind no memory lost and no
memory errors; the server stopped and started again (lost, a check-in, back after the 5 s step);
and no part of any key in the camera's output or the server's log; and (9009) a refused login with the
camera's client id, after which the camera is connected again.

**Against NanoMQ 0.25.7 too (9009)**, the portal's wake server (`test/wake_nanomq.sh`, run by the same
`make ... wakee2e NANOMQ=<path to nanomq>`; skipped without it). The pinned release package
`nanomq-0.25.7-linux-amd64.deb` (sha256 `eb2ecf53c7f95474b8e82c5ae69802f39361a9b7b421c571d205611c98e83d50`,
checked) was unpacked with `dpkg-deb -x` and its `bin/nanomq` run from there, set up as the portal
does: a password per camera, an access list allowing each user to subscribe to `ss/${username}/wake`
only, the portal allowed to publish. Connected; a wrong key ("the wake server refused the
connection": NanoMQ closes the connection without a CONNACK); another camera's topic (NanoMQ answered
SUBACK 0x87 and logged "acl deny subscribe": "the wake server refused the camera's topic"); the same
wake timings (under 1 ms median, slowest 12 ms in one run), bursts, payloads and set_wake off;
valgrind; the server stopped and started; a refused login with the camera's client id (NanoMQ drops
the camera's connection for it, see Known limits; the camera is connected again after its 5 second
step); no key in any output or NanoMQ's log.

## Live video quality (9010)

**Bench, 1 Dec:** a still, dim, indoor scene in the portal's live video (RTMPS from the camera's
own H.264 stream, 1280x720 at 30 frames a second) showed very large flat 16x16 blocks across a
plain wall, while the burned-in label stayed fairly legible. The network was not the limit (Wi-Fi;
the video server passes the H.264 through to WebRTC untouched). 9010 makes the camera say what its
encoder is doing, removes the cause that the code can prove, and adds a setting for more bits.

### What causes the blocks

The question was whether CamThink's "QP-floor escape" is the cause: after 30 output buffer
overflows in a row it raises the lowest QP (quantiser: higher is coarser) the rate control may use,
by 8, and keeps it until the encoder is started again. **From the code: the mechanism is real and
it does latch, but the code alone cannot show that it is what the bench saw.** The bit rate on its
own gives the same picture in a dim, noisy scene. The new numbers (below) tell the two apart on
the camera.

What the code shows, step by step (`Custom/Hal/enc.c` and the VeriSilicon library in
`Middlewares/Third_Party/VideoEncoder/source/h264/`):

1. The encoder's output buffer was 292 KB (`VENC_OUT_BUFFER_SIZE`).
2. A frame that does not fit is thrown away (`H264EncApi.c`, "After stream buffer overflow discard
   the coded frame"). The camera uses one reference frame, so the library also sets
   `H264ENCSTAT_START_STREAM`: the next frame must be a key frame (`enc.c` also asks for one).
3. The rate control's update (`H264AfterPicRc`) is skipped for a thrown-away frame, and enc.c gives
   a key frame a time increment of 0, so nothing in the rate control moves: the next key frame gets
   the same QP, is the same size and overflows again. **Once one key frame overflows, every frame
   after it does,** with no picture, until something changes the QP.
4. After 30 (one second) the escape sets the floor to 25 + 8 = 33 (25 is `VENC_DEFAULT_RATE_CTRL_QP`),
   then 41 and 49 if overflows go on. The floor stays until `enc_start` runs. That happens when the
   video hub starts the camera pipeline for its first subscriber (live video, a clip's lead-in, the
   web page's live view, RTSP, the installer's RTMP or MQTT telemetry), so a floor raised while
   clips keep a lead-in running lasts into every later live stream until all of them stop.
5. When does a key frame not fit 292 KB? The key frame's QP is not aimed at a size: it is the
   average of the last P frame's QP and the average P frame QP of the last second
   (`H264RateControl.c`, `PicQuant`). In a still scene P frames cost almost nothing, so the rate
   control lowers their QP, down to CamThink's minimum of 10, and the next key frame follows.

What we measured on the build computer instead of a camera: libx264, set as close to this encoder
as it goes (main profile, CABAC, no 8x8 transform, simple search), on a synthetic dim wall (luma
about 45 with a gentle gradient, sensor noise of standard deviation 3 to 16, through RGB565 as pipe
1 delivers it). The VC8000NanoE is less efficient than libx264, so its frames are bigger than these.

| Key frame, 1280x720 | QP 10 | QP 15 | QP 20 | QP 25 | QP 30 | QP 33 | QP 41 |
|---|---|---|---|---|---|---|---|
| dim wall, noise 3 | 360 KB | 190 KB | 65 KB | 6 KB | 1 KB | 1 KB | 1 KB |
| dim wall, noise 6 | 508 KB | 337 KB | 186 KB | 67 KB | 4 KB | 1 KB | 1 KB |
| dim wall, noise 10 | 641 KB | 470 KB | 310 KB | 168 KB | 45 KB | 10 KB | 1 KB |
| dim wall, noise 16 | 772 KB | 602 KB | 435 KB | 285 KB | 134 KB | 65 KB | 1 KB |
| uniform random noise (the worst picture) | 1362 KB | 1105 KB | 908 KB | 748 KB | 578 KB | 486 KB | 250 KB |

| Bits for one second (30 frames, a key frame first) | QP 25 | QP 28 | QP 30 | QP 33 | QP 36 |
|---|---|---|---|---|---|
| dim wall, noise 6 | 15.8 Mbit | 4.1 Mbit | 0.9 Mbit | 0.2 Mbit | 0.1 Mbit |
| dim wall, noise 10 | 40.2 Mbit | 21.4 Mbit | 10.8 Mbit | 2.2 Mbit | 0.2 Mbit |
| dim wall, noise 16 | 68.3 Mbit | 46.2 Mbit | 32.0 Mbit | 15.5 Mbit | 4.1 Mbit |

So:

- **The latch is possible on this scene.** A noisy dim key frame at QP 10 to 20 is over 292 KB;
  with the encoder's lower efficiency even QP 25 (the first frame) can be.
- **The first rung (33) is enough for a natural dim scene,** and at QP 33 the wall's noise and its
  gentle gradient are quantised away, leaving each 16x16 block flat: the bench picture. Rungs 41 and
  49 need key frames over 292 KB at QP 33, which only something like pure random noise gives. If
  the bench camera shows a floor of 41 or 49, something else is going on and the log will say.
- **The bit rate alone gives the same picture.** Noise that changes every frame costs bits in every
  P frame too. To fit about 1.84 Mbit/s the rate control needs QP of about 30 (noise 6), 33 (noise
  10) or 36 (noise 16), the same flat blocks with no overflow and no floor at all. Doubling the bit
  rate lowers that by only 1 to 2 QP; it helps less than taking the noise out of the picture would
  (see Known limits).

Two more things found on the way:

- **A buffer overrun.** enc.c put the stream after a 64 byte header but told the encoder it had the
  whole buffer, so the largest frames could be written up to 64 bytes past its end (into the next
  PSRAM variable). Fixed: the encoder is given the buffer less the header.
- **Colour steps.** Pipe 1 is RGB565: red and blue have 32 levels. At the brightness of a dim wall
  that is a few levels across the whole wall, so a smooth gradient is drawn in steps; noise hides
  them until the encoder quantises the noise away. See "YUV instead of RGB565" below.

### What changed in 9010

- **An output buffer the encoder's worst frame fits** (`ss_venc_out_buffer_bytes`, `enc.h`):
  400 bytes a macroblock plus 2 KB for the SPS, PPS, slice headers and alignment pad, rounded up to
  4 KB: **1,445,888 bytes at 1280x720** (3600 macroblocks), in PSRAM, replacing 292 KB. Why 400: the
  H.264 standard limits a macroblock to 128 + 3072 bits (Annex A.3.1), and the encoder's own
  integration guide (`Middlewares/Third_Party/VideoEncoder/doc`, section 4.2) recommends a buffer
  "equal to encoded picture size", 384 bytes a macroblock. This encoder has no I_PCM mode, so the
  standard's limit is not enforced by the hardware; the measured worst picture (uniform random
  noise) is 1.36 MB at QP 10 with libx264 and 0.91 MB at QP 20, and the new range starts at 18. With
  this buffer the latch cannot start in any real scene, so the ladder below should never move.
- **The QP range for live video and clips: 18 to 40** (CamThink: 10 to 51). DECISION:
  - 18: below it the rate control only spends bits on noise, and in a still scene it makes key
    frames of most of a second's bits (0.2 to 0.8 MB at QP 10 to 15 above), which are too big for
    the RTMP send queue and the web page's live view to pass on.
  - 40: at 51 a picture is a few flat blocks. Capping cannot bring the overflow back: the worst
    picture at QP 40 is about 0.28 MB, a fifth of the buffer. In a very noisy scene the rate control
    may go over its bit rate rather than above QP 40 (noise 16 at QP 36 is 4.1 Mbit/s above, so a
    small overshoot at worst; pure noise could reach tens of Mbit/s, which the send queue would
    drop).
  - The first frame's QP stays 25.
- **The ladder comes back down** (`ss_venc_ladder_frame`, `ss_venc.h`). Up exactly as CamThink's
  (30 overflows in a row, +8, at most 51, only overflows count). New: after 60 seconds with no
  overflow the floor comes down by 4 (33, 29, 25, 21, then none: a floor at or below 18 is none),
  each step a probe. If 5 overflows in a row follow a probe (once one overflows every following frame
  does, so 5 is certain; about 170 ms of video), the floor goes back to the value that ran clean and
  the next probe waits twice as long (2, 4, 8, 16, then every 32 minutes); a probe that holds halves
  the wait again. Why CamThink made it stick: their #46 lowered the floor on the first good frame,
  which put the encoder straight back into the setting that had just failed, and lost five hours of
  capture on 2026-09-03. The host test runs that scene for five hours with a simulated encoder: the
  old rule loses half of all frames (every key frame fails 30 times before one gets through), the
  sticky rule loses 30, this ladder loses 95 (30, then 5 per failed probe, 13 probes).
- **`set_video`** (below): `standard` (2 Mbit/s) or `hd` (4 Mbit/s).
- **Bit rate**: standard is now 2,000,000 bit/s (CamThink's rule gave 1,843,200 at 720p30), scaled
  by pixels a second for any other picture size.
- **Frame limits downstream**: the RTMP send queue's slots (`rtmp_service.c`) and the web page's
  live view (`websocket_stream_server.c`) passed frames of at most 512 KB and dropped bigger ones.
  At 4 Mbit/s with a key frame every second, a still scene's key frame can reach about 500 KB, and a
  dropped key frame breaks the picture until the next one, so both now take up to 768 KB. The RTMP
  queue is 8 slots, so it now takes 6 MB from the PSRAM pool while a stream runs (was 4 MB); the
  web page's limit is a check only (frames are sent from the encoder's buffer).
- **The numbers**: `sitesentry.video` in uploads while the encoder runs, and the same in the
  camera's log every 30 seconds (below).

### The command

```json
{ "id": "<new uuid>", "type": "set_video", "quality": "hd" }
{ "id": "<new uuid>", "type": "set_video", "quality": "standard" }
```

- `quality` is required: exactly `standard` or `hd` (lower case). Anything else is refused,
  "quality must be standard or hd". An older fork camera answers "unknown command".
- Kept in `/sitesentry.json` (`"video": { "quality": "hd" }`); **standard by default** and after the
  file is deleted.
- Acked at once (`ack_command_ids`). DECISION: accepted on any power source and any network, and
  never refused on 4G. There is no technical reason on the camera: `hd` is the same picture size, so
  the same memory, the same encoder load and the same power as `standard`; only the bits differ.
  The 4G module is LTE category 1 (`cat1.c`), whose upload tops out at about 5 Mbit/s in theory and
  is often 1 to 2 Mbit/s in practice, so 4 Mbit/s will often stutter there. **The portal decides**
  (offer `hd` on Wi-Fi and Ethernet; `health.network` says which).
- **The one encoder serves everything**: the portal's live video, alarm clips, the web page's live
  view, RTSP and the installer's RTMP push all use the setting.
- **While the encoder runs**, the change restarts it cleanly before its next frame (the codec is
  released and started again with the hardware held): the next frame is a key frame with the SPS and
  PPS, at the same picture size, so the portal's stream, a clip being recorded and the web page's
  live view carry on with no reconnect (one frame time of gap). Its floor, counts and numbers start
  again. The log says "encoder restarted for video quality hd (4000000 bit/s, qp 18 to 40)".
- **Clips in hd** are about twice the size: about 5 MB for 10 seconds at 4 Mbit/s, over the
  default `max_mb` of 4, so a clip stops early at 4 MB (about 8 seconds, never broken). Send
  `set_clips` with `max_mb` 6 (or up to 8) when a camera with clips is set to `hd`. The rolling
  buffer kept for the lead-in is `max_mb`, so that is 2 to 4 MB more PSRAM while armed.

### What the portal sees

In the upload's `sitesentry` block (from 9010 the block is also sent while the encoder runs, or
when the setting is `hd`):

```json
"sitesentry": { "...": "...", "video_quality": "hd",
  "video": { "quality": "hd", "width": 1280, "height": 720, "fps": 30, "kbps": 3950,
             "target_kbps": 4000, "qp_avg": 27.5, "qp_min": 18, "qp_max": 40, "qp_floor": 0,
             "overflows": 0, "errors": 0 } }
```

| Field | Meaning |
|---|---|
| `video_quality` | the setting kept on the camera, `standard` or `hd`; always in the block |
| `video` | only while the encoder is running (live video, a clip lead-in, the web page's live view, ...); missing otherwise |
| `quality` | the setting the encoder is running with now (differs from `video_quality` only for the frame or two after a `set_video`) |
| `width`, `height` | the encoded picture (1280 and 720 in both settings) |
| `fps` | frames that came out in the last full second (30 when healthy) |
| `kbps` | the bits that came out in the last full second, in kbit/s (what the camera actually sent to its encoder output; the network may drop some) |
| `target_kbps` | the rate control's target (2000 or 4000) |
| `qp_avg` | the average frame QP over the last second, one decimal. About 20 to 28 is a good picture, 30 to 34 is soft with blocks on flat areas, 35 to 40 is blocky. `null` when no frame came out in the last 3 seconds (`fps` and `kbps` are then 0: the encoder is starved or failing) |
| `qp_min`, `qp_max` | the configured range (18 and 40) |
| `qp_floor` | the QP-floor in force, 0 = none. Anything above 0 means overflows happened in this encoder session |
| `overflows` | output buffer overflows since the encoder started (should stay 0 from 9010) |
| `errors` | other failed frames since then (mostly the VENC hardware timeout of ST errata ES0620 2.7.1, which CamThink's comments in enc.c say is common on still scenes; each is one dropped frame) |

How to read it: `qp_floor` above 0 means the ladder raised the floor (the hypothesis); `qp_floor` 0
with `qp_avg` 30 or more in a still dim scene means the bit rate is spent on noise (try `hd`, or
more light); `fps` well under 30 means frames are failing or the encoder is falling behind.

### HD: why not 1920x1080

**Not in 9010. `hd` is 1280x720 at 4 Mbit/s with the new QP range.** What the repository shows:

- **The encoder can take it on paper**: the VC8000NanoE supports up to 4080x4080, "60 fps at
  1920 x 1080 for H.264", and "actual maximum frame rate will depend on the logic clock frequency and
  the system bus performance" (integration guide, section 2.2). Its own memory for 1080p is about
  4.2 MB of reference frames plus 0.4 MB (guide, tables 11 and 13), from the PSRAM pool.
- **DCMIPP pipe 1 can give it**: CamThink's fast capture already sets pipe 1 to 1920x1080 and
  2688x1520 (`device_service.c`, `fast_capture_resolution`).
- **Memory is not the problem**: the build uses the 64 MB PSRAM layout, with a 52 MB pool. 1080p
  would add about 6.9 MB of pipe 1 buffers (three RGB565 frames of 4.1 MB instead of 1.8 MB), 2.5
  MB more encoder reference frames and 1.8 MB more output buffer: about 11 MB more, beside the 4 MB
  of clip lead-in and the 6 MB send queue.
- **Speed is the problem**: CamThink's own measurements in enc.c say a healthy 720p frame takes 14
  to 19 ms in the encoder. The encoder reads its input, reference frames and writes its output in
  PSRAM, so its time grows with the pixels: 2.25 times the pixels is about 32 to 43 ms a frame,
  against 33 ms for 30 frames a second, while pipe 1 writes 124 MB/s of 1080p RGB565 into the same
  PSRAM and detect mode runs the AI on pipe 2. It would most likely run below 30 frames a second
  (about 23 to 30), and the slower encode makes the ST VENC timeout errata (ES0620 2.7.1) more
  exposed, not less. This cannot be measured without a camera.
- **And pipe 1 is shared**: changing its size needs the camera stopped and started again (the
  driver refuses new pipe 1 settings while it runs, `CAM_CMD_SET_PIPE1_PARAM`), which stops detect
  mode's pipe 2 too; every photo (detect bursts, `capture`, the daily photo) would become 1920x1080
  (bigger uploads, about twice the size); the RTMP and web limits above would need about 1.5 MB
  slots; and a clip would be twice `hd`'s size again.
- DECISION: 1080p is left for a later build, tried on the bench first with a test build that sets
  pipe 1 and the encoder to 1920x1080 and reports `fps` and `errors` (the numbers above). `hd` now
  buys the part of the quality that is a matter of bits.

### What else uses pipe 1

Nothing about pipe 1 changes in 9010 (still 1280x720 RGB565), so photos, the photo and live view
label (it scales by picture size, `ss_osd.c`), the AI boxes, clips' picture size, the web page's
live view and quick snapshots are as they were. What changes: the stream's bit rate and QP range
(for every viewer of the one encoder), the frame limits above, and clip sizes in `hd` (above).

### YUV instead of RGB565 (not done)

Checked whether pipe 1 could hand the encoder YUV directly, which would remove the RGB565 colour
steps:

- **It can, at no memory cost.** DCMIPP's pixel packer has `YUV422_1` (YUYV, one plane, 2 bytes a
  pixel like RGB565), and the encoder takes `H264ENC_YUV422_INTERLEAVED_YUYV` with only the luma
  address (enc.c: "In both N6_VENC_INPUT_YUV2 and N6_VENC_INPUT_RGB565 only busLuma is used").
  `pixel_format_map.c` already maps the two. Semi-planar YUV420 (NV12) would need two planes and
  more driver changes.
- **But pipe 1's frames are also drawn on and photographed as RGB565:** the label on the live view
  and photos (`ss_osd_draw_rgb565`), the AI boxes (`ai_draw.c`, `blend_rgb565_pixel`), the photo
  JPEG path (`jpegc.c` and DMA2D, which has no YUV422 input mapping in `pixel_format_map.c`) and
  quick snapshots. Each would need a YUYV version, tested on a camera.
- DECISION: not in 9010. It is a change to every picture the camera makes, not only video, and
  cannot be checked without a camera. Worth doing later if the bench shows steps on walls once QP
  is down where it should be.

### Memory and size

| | standard | hd |
|---|---|---|
| Encoder output buffer (fixed, PSRAM, outside the pool) | 1,445,952 bytes (was 299,008) | the same |
| Encoder reference frames and tables (pool, while running) | about 2.0 MB (guide tables 11 and 13, single buffer mode) | the same |
| Pipe 1 frames (pool, unchanged) | 3 x 1,843,200 bytes | the same |
| RTMP send queue (pool, while a stream runs) | 6 MB (was 4 MB) | the same |
| Clip lead-in (pool, while armed with clips on) | `max_mb`, 4 MB by default | `max_mb`; 6 MB suggested |

The App grew by 6,184 bytes over 9009 (4,060,508 bytes); see `docs/SITESENTRY-BUILD.md`. The
fixed PSRAM section grew by 1,146,944 bytes to 58,541,824 of its 60 MB. The 52 MB pool itself is
unchanged.

### The camera's log

- At every encoder start: "encoder started: 1280x720, video quality standard (2000000 bit/s, qp 18
  to 40)".
- Every 30 seconds while it runs: "video standard 1280x720 30 fps 1912 kbit/s (target 2000) qp avg
  28.4, range 18 to 40, floor 0, overflows 0, other errors 0", the same numbers as
  `sitesentry.video`.
- `set_video`: "SiteSentry: video quality hd", then, if the encoder runs, "encoder restarted for
  video quality hd (4000000 bit/s, qp 18 to 40)".
- The ladder: "encoder failed 30 consecutive frames (enc ret -8); QP floor raised to 33" (as
  CamThink's), "encoder clean for 60 s; QP floor lowered from 33 to 29 (a probe)", "encoder
  overflowed at QP floor 29; back to 33, next probe in 120 s".

### Checked on the build computer

`make -C Custom/Services/SiteSentry/test venc` (`test/venc_test.c`, 156 checks): `set_video` and
every refusal (missing, null, upper case, spaces, empty, other words, numbers, booleans, arrays), in
a reply, the saved copy; the two profiles and the bit rate scaling and clamps; the buffer size for
1280x720 (1,445,888), 1920x1080 and other sizes, against the standard's limit, the picture size and
the libx264 measurements; the ladder up (33, 41, 49, 51, exhausted said once; hardware timeouts
never raise it and do not break a run), down (33, 29, 25, 21, none after a minute each), a failed
probe (back, wait doubled, capped at 32 minutes, halved by a probe that holds); with a simulated
encoder: CamThink's five-hour scene under the old rule, the sticky rule and this ladder, the same
scene with the new buffer (nothing overflows), a heavy scene that turns light (no floor again within
about 19 minutes), a scene that fits from QP 29 for 24 hours, timeouts on top; and the numbers: one
second's fps, kbit/s and QP average, failures, 3 seconds stale, the tick wrapping, the exact JSON and
log line. The encoder itself, the restart and the real frame sizes need a camera (bench section U).

## Image colour and exposure (9011)

> **Correction (9013): the bench camera and this build use the OmniVision OS04C10 sensor, not the
> IMX335.** `Appli/Makefile` defines `USE_OS04C10_SENSOR`, so the tuning in force is CamThink's
> `ISP_IQParamCacheInit_OS04C10` (`Appli/Core/Inc/isp_param_conf.h`, lines 260 to 342); the IMX335
> table this section analyses is in the build but unused. The section is kept as written for the
> record; what really happens on the bench camera, and the fix, are in "Automatic white balance on
> the OS04C10 (9013)" below.

**Bench, 1 Dec (9010, OS04C10 (9011 said IMX335, see the correction), an office under white LED panels, Image Management ISP mode
"Indoor"):** the live video and photos have a strong warm yellow-orange cast ("the colour looks
off", Lucas); the stream runs at 16 to 17 frames a second instead of 30 (`sitesentry.video.fps`);
the corners are dark; "Outdoor" looks blurrier. 9011 reports what the ISP is doing, adds
`set_image` (a white balance preset, anti-flicker, indoor or outdoor) and sets anti-flicker to
50 Hz on cameras where it was never set.

### What causes the cast

**From the code, proven on the build computer with ST's own code: the automatic white balance never
runs on this camera, so no white balance is applied at all.** It is not the automatic white
balance choosing the wrong profile.

1. The tuning this build uses for the IMX335 is CamThink's `ISP_IQParamCacheInit_IMX335` in
   `Appli/Core/Inc/isp_param_conf.h` (the `-ICore/Inc` copy; the build's dependency files show it
   for both `camera.c` and `cmw_imx335.c`). `camera_fill_isp_iq_scene` copies it for both Indoor and
   Outdoor. (The copies in `BSP/STM32N6570-DK/` and ST's `isp_param_conf/` folder are not used.)
2. Its white balance has four profiles: **A 2856 K, TL84 4000 K, D50 5000 K, D65 6500 K** (labels
   and reference colour temperatures as in the file), with white balance gains and a colour matrix
   for each. But it has reference colours (`referenceRGB`, the red, green and blue the sensor sees
   under that light) for only the first three; D65's are `{ 0, 0, 0 }`. The three it has are ST's
   MiniLBox values (`imx335_MiniLBox_isp_param_conf.h`), where the third was ST's "D65, 6140 K";
   CamThink relabelled it D50 5000 K and added a D65 without a reference colour. D50 and D65 also
   share one colour matrix (only their gains differ).
3. How ST's automatic white balance chooses (`Middlewares/ST/STM32_ISP_Library/isp/Src/isp_awb_algo.c`):
   it takes the average red, green and blue of the statistics area (before the ISP's own gains),
   works out red divided by blue, and places that between the profiles' reference red to blue
   ratios (A 2259, TL84 1441, D50 928, in thousandths). Within 5% of a profile it uses that profile
   exactly; between two it blends their gains and matrices. The statistics area is the middle of
   the sensor (`statAreaStatic` 648, 486, 1296 x 972 of 2592 x 1944), inside the picture.
4. Before it starts, `ISP_AWB_Init` checks every profile up to the first free slot: **a profile with
   a colour temperature and a zero reference colour is refused with `ISP_ERR_AWB`**. D65 is such a
   profile, so `ISP_AWB_Init` fails. `ISP_Algo_AWB_Process` (`isp_algo.c`) returns the error before
   asking for statistics, and tries again the next frame, and fails again, for as long as the camera
   runs. `CMW_CAMERA_Run`'s error is ignored by `camera.c`, so nothing is logged.
5. With the automatic white balance "on" in the tuning, `ISP_Start` (`isp_core.c`) does not apply
   the fixed gains or matrix either (it leaves them to the algorithm). **So the ISP's white balance
   gain stage and colour matrix stay off: the picture is the sensor's own colours.** Under 4000 K
   light the IMX335 sees about red 49, green 65, blue 34 for white (the TL84 reference colour, before
   black level): after black level and gamma that is about 85% red and 67% blue against green, a
   strong yellow-orange. That is the bench picture.

`make -C Custom/Services/SiteSentry/test image` runs ST's own `ISP_AWB_Init` (compiled for the
computer, unchanged) on the camera's own table, cut out of `isp_param_conf.h` by the Makefile: it
returns `ISP_ERR_AWB` (210). With the list ended at D50 it returns `ISP_OK`, and a scene lit like
the TL84 reference then gets 4000 K, not A.

The same holds for every IMX335 NE301 on CamThink's v4.3.1, Indoor and Outdoor alike (the scene
changes only the contrast curve). The bench can confirm it in one look: with `wb` `auto`, ST's
`GET /api/v1/isp/awb` on the camera shows `"enable": true` but `current_gains` that are not any
profile's (zero, or whatever the hardware starts with) and `"current_ccm": { "enable": false }`;
from 9011 `sitesentry.image` says the same: `"awb_ok": false`, `"awb_problem": "profile D65 (6500 K)
has no reference colour"`, `"wb_gains": null`, `"ccm": false`.

### The fix: presets now, a fixed automatic white balance proposed

- **Now (9011): the manual presets** (`set_image` `wb`). Each fixes the white balance on one of the
  tuning's own profiles, with CamThink's own gains and matrix, exactly as ST's `ISP_SetWBRefMode` does
  (the same call the camera's `PUT /api/v1/isp/awb` makes). No tuning number is changed.

  | `wb` | Looks for | Profile on this camera's IMX335 tuning | Gains R, G, B |
  |---|---|---|---|
  | `auto` | | the tuning's automatic white balance (stock; does not start on this tuning, see above) | |
  | `warm` | about 2850 K | A, 2856 K | 1.40, 1.00, 2.75 |
  | `office` | about 4000 K | TL84, 4000 K | 1.77, 1.00, 2.35 |
  | `neutral` | about 5000 K | D50, 5000 K | 2.20, 1.00, 1.80 |
  | `daylight` | about 6500 K | D65, 6500 K | 2.45, 1.00, 1.55 (D50's matrix) |

  The mapping is worked out on the camera from the tuning in use: the profile with the nearest
  reference colour temperature (the first on a tie) among those before the first free slot that
  have gains. On this tuning every preset lands exactly on one profile. On ST's three-profile IMX335
  tunings, for comparison (tested): JudgeII gives `neutral` TL84 4015 K (nearer 5000 than 6650),
  MiniLBox gives `neutral` its 6140 K profile. The profile used is in the log and in
  `sitesentry.image.wb_profile`.
- **Proposed in 9011, built in 9012 (see "Automatic white balance fixed (9012)" below): let the
  automatic white balance start.** The safe, evidence-based change is to end the profile list the automatic white balance
  sees at D50 (set D65's `referenceColorTemp` to 0 in the copy given to the algorithm, or give D65 a
  measured reference colour). Every number it then uses is CamThink's own; it would blend between
  A, TL84 and D50, and daylight scenes would sit on D50 (a little warm in shade). It is not in 9011:
  it changes what `auto` does on every camera, and whether CamThink's A, TL84 and D50 reference
  colours suit this lens and sensor batch can only be judged on the bench (step 148). The statistics
  area needs no change.

### What causes the 16 to 17 frames a second

**Not the exposure.** From the code:

- The sensor runs at a fixed 30 frames a second: `CAMERA_FPS` 30. On the bench camera's OS04C10 the
  frame length (VTS) is set once to 3150 lines (`0x380E` and `0x380F` = `0x0C4E`, marked "30fps" in
  `os04c10.c`), and `OS04C10_SetFramerate` does nothing (its body is commented out), so nothing changes
  it afterwards. (9011 wrote this for the IMX335: 4500 lines, `imx335.c`; the conclusion is the same.)
- ST's exposure control (`isp_ae_algo.c`) caps the exposure at the sensor's `exposure_max`, which
  is **33,266 us** for the OS04C10 at 30 fps (`OS04C10_EXPOSURE_MAX`, `os04c10_reg.h`, reported by
  `cmw_os04c10.c`; the IMX335's is the same figure), inside one frame of 33,333 us; above that it raises
  the gain instead (up to 72 dB, `OS04C10_GAIN_MAX`).
- **There is no frame-rate floor or "slow shutter" setting** in this ISP library: no setting lets the
  exposure control lengthen the frame, and none caps the exposure below `exposure_max` (the
  tuning's `sensorExposureStatic` only applies with exposure control off).
- Anti-flicker (`isp_ae_compute_antiflcker`) can only shorten an exposure to a whole number of
  flicker periods (10 ms at 50 Hz) and add gain to make up; it never lengthens it.
- The host test runs ST's exposure control (unchanged) on the camera's tuning for 1,716 scenes from
  dark to bright, with anti-flicker off, 50 and 60: the longest exposure it ever sets is 33,266 us
  (30,000 us at 50 Hz).

So the sensor delivers 30 frames a second in any light, and the frames are lost after it. What the
code shows of the path after it: pipe 1's newest frame is taken by the video pipeline's camera node
(`video_camera_node.c`), the AI boxes and the photo label are drawn on it, then the H.264 encoder
reads it (14 to 19 ms a frame by CamThink's own measurements in `enc.c`), all from PSRAM shared with
pipe 1's writes and the AI on pipe 2. If that chain takes a little over one frame time, the next
frame is skipped and the rate settles near half of 30, which is what the bench saw. Why it would be
over 33 ms in that scene cannot be shown without a camera. **9011 reports `sensor_fps`** (the
frames the sensor delivered in the last second, counted in the camera's own thread) beside 9010's
`video.fps` (the frames the encoder produced): 30 and 16 means frames are lost in the pipeline, not
at the sensor; `exposure_limits_fps` says whether the exposure could not fit one frame (it should
always be false on this camera).

DECISION: **`max_exposure` (`smooth`) is not built.** The library could cap the exposure (by
lowering the sensor's `exposure_max` in the ISP handle), but the exposure never goes past one frame,
so a cap cannot raise the frame rate: it would only make the picture darker and noisier for no
gain. A `set_image` carrying `max_exposure` is refused, "max_exposure is not supported on this
camera", so the portal never thinks it took.

### The dark corners and "Outdoor looks blurrier"

- **Corners**: lens vignetting. ST's ISP on the STM32N6 has no lens shading correction (no such block
  in the DCMIPP driver or the ISP library), so the firmware cannot even it out. A lens with less
  falloff, or cropping (not built), are the only cures.
- **Outdoor**: for the IMX335 the two scenes differ only in the contrast curve. Indoor turns
  CamThink's contrast curve on (shadows at 0.5, mid tones at 1.0, highlights up to 1.2,
  `camera_fill_isp_iq_scene`); Outdoor leaves it off. Demosaicing and edge settings are the same,
  so Outdoor is not less sharp, it has less contrast, which looks softer. White balance and exposure
  are the same in both.

### What changed in 9011

- **`set_image`** (below): `wb`, `anti_flicker`, `scene`, every one optional.
- **Anti-flicker 50 Hz by default** on the built-in Indoor and Outdoor tunings, when `set_image` has
  never set it (CamThink's tuning has none). Mains lighting flickers at 100 Hz in Australia; with
  anti-flicker on, ST's exposure control keeps exposures over 10 ms to whole multiples of 10 ms (in
  the office: 30 ms and about 0.9 dB more gain instead of 33.3 ms), which removes rolling bands under
  some LED and fluorescent lights. Exposures under 10 ms (daylight) are unchanged. An installer's
  custom tuning keeps its own value. Nothing else changes by default: `wb` stays `auto`.
- **Where it is applied**: `camera_fill_isp_iq_scene` (`camera.c`) puts the setting into the tuning
  that every camera start uses (detect mode, live video, photos, the quick snapshot path), so a preset
  is in force from the first frame. A change while the camera runs is hot-swapped the way the
  camera's web page swaps Indoor and Outdoor (`device_service_image_reapply_isp`, `CAM_CMD_APPLY_ISP_IQ`),
  with no restart.
- **CamThink's hot-swap fixed** (`camera_apply_isp_iq_runtime`): it did not carry anti-flicker; it
  never turned the automatic white balance back on (a preset back to `auto`, or Grayscale turned off,
  kept the old fixed colours, or grey, until the next restart); and after the automatic white
  balance had run it could skip writing a preset's gains. Now: anti-flicker is carried; back to auto
  turns the gain stage and matrix off (as a fresh start has them) and restarts the algorithm
  (ST's `ISP_AWB_ENABLE_RECONFIGURE`); a preset's gains and matrix are always written when coming from
  auto; and the preset's colour temperature is noted as `ISP_SetWBRefMode` does, so ST's
  `GET /api/v1/isp/awb` shows `"mode": "manual"` and the right `current_color_temp`.
- **The numbers**: `sitesentry.image` in uploads (below) and a log line every 60 seconds while the
  camera runs.

### The command

```json
{ "id": "<new uuid>", "type": "set_image", "wb": "office" }
{ "id": "<new uuid>", "type": "set_image", "anti_flicker": "50" }
{ "id": "<new uuid>", "type": "set_image", "scene": "indoor" }
{ "id": "<new uuid>", "type": "set_image", "wb": "office", "anti_flicker": "50", "scene": "indoor" }
```

| Field | Values | Default on a camera never sent it | Refused |
|---|---|---|---|
| `wb` | `"auto"`, `"warm"`, `"office"`, `"neutral"`, `"daylight"` | `auto` | "wb must be auto, warm, office, neutral or daylight" |
| `anti_flicker` | `"off"`, `"50"`, `"60"` (strings) | `50` | "anti_flicker must be off, 50 or 60" |
| `scene` | `"indoor"`, `"outdoor"` | as set on the camera (stock default outdoor) | "scene must be indoor or outdoor" |
| `max_exposure` | not built | | any value: "max_exposure is not supported on this camera" |

- **A partial update**: a field left out keeps the camera's value. At least one of the three must be
  there ("set_image needs wb, anti_flicker or scene"). Unknown other fields are ignored. One bad field
  refuses the whole command, and nothing is changed.
- **`scene` is the stock ISP mode** (`image_config.isp_mode`, 1 indoor, 0 outdoor), set through the
  same device service call as the camera's Image Management page, so the page shows it and it is kept
  in the stock configuration.
- **`wb` and `anti_flicker` are kept in NVS** (`ss_image`, for example `wb=office;anti_flicker=50`,
  only the fields ever set). DECISION: the stock firmware keeps neither outside a custom tuning (its
  page's anti-flicker and exposure controls are commented out in `graphics.tsx`, and
  `PUT /api/v1/isp/awb` and `/aec` change only the running camera), so there is no stock setting to
  reuse. NVS (the store the stock configuration uses) and not `/sitesentry.json`, because the quick
  snapshot path starts the camera before the file system and reads only NVS. ST's
  `GET /api/v1/isp/awb` and `GET /api/v1/isp/aec` show the values in force.
- **The installer's custom tuning** (ISP mode Custom, 255) is never touched unless `scene` is sent.
  DECISION: `wb` or `anti_flicker` without `scene` on such a camera is refused, "custom ISP tuning in
  use: send scene to replace it". With `scene` the camera goes to the built-in tuning, as choosing
  Indoor or Outdoor on the page does; the custom tuning stays saved on the camera.
- **Applied live**, no restart: the next frame or two have the new colours. While Grayscale is on
  (Image Management), it wins; the preset applies when Grayscale is turned off.
- Acked at once (`ack_command_ids`) on any power source. Audit: the camera's log has "SiteSentry:
  image indoor (set_image c-14): wb office (TL84), anti_flicker 50", "white balance fixed on profile
  TL84, 4000 K" and "command c-14 done", and the next upload's `sitesentry.image` shows the result.
  An older fork camera answers "unknown command".
- Other refusals: "the camera's image settings could not be read" (the device service is not up),
  "the tuning has no white balance profile for this" (a sensor tuning without profiles), "the image
  settings could not be saved" (NVS), "the scene could not be set".

### What the portal sees

In the upload's `sitesentry` block (sent from 9011 also while the camera runs, or once `set_image`
has set `wb` or `anti_flicker`):

```json
"image": { "isp_mode": "indoor", "wb": "office", "anti_flicker": "50", "running": true,
           "awb": "manual", "awb_enabled": false, "wb_profile": "TL84", "color_temp": 4000,
           "wb_gains": [1.77, 1, 2.35], "ccm": true, "anti_flicker_now": "50",
           "exposure_us": 30000, "exposure_max_us": 33266, "gain_db": 12.3, "lux": 85,
           "sensor_fps": 30, "exposure_limits_fps": false }
```

and on the bench camera before any `set_image` (the cause above):

```json
"image": { "isp_mode": "indoor", "wb": "auto", "anti_flicker": "50", "running": true,
           "awb": "auto", "awb_enabled": true, "awb_ok": false,
           "awb_problem": "profile D65 (6500 K) has no reference colour",
           "wb_profile": null, "color_temp": null, "wb_gains": null, "ccm": false, ... }
```

| Field | Meaning |
|---|---|
| `isp_mode` | `indoor`, `outdoor` or `custom` (the stock setting) |
| `wb`, `anti_flicker` | the kept `set_image` setting (`auto` and `50` when never set) |
| `running` | the camera delivered a frame in the last 2 seconds. The fields below are only there when true |
| `awb` | `auto` or `manual`: what the ISP is doing now |
| `awb_enabled` | the tuning in force has its automatic white balance on |
| `awb_ok`, `awb_problem` | with `awb` auto only: whether it can start (the same check as ST's `ISP_AWB_Init`), and why not |
| `wb_profile`, `color_temp` | the profile in force and its colour temperature (manual), or the automatic white balance's estimate (auto, when it runs); `null` for none |
| `wb_gains` | the ISP's white balance gains now, red, green, blue (1 = x1.0); `null` when the gain stage is off |
| `ccm` | the colour matrix is on |
| `anti_flicker_now` | the anti-flicker the exposure control is using (a custom tuning's own) |
| `exposure_us`, `exposure_max_us` | the sensor's exposure now, and its longest (33,266 us) |
| `gain_db` | the sensor's gain, one decimal |
| `lux` | ST's estimate of the light on the scene, `null` when it has none |
| `sensor_fps` | frames the sensor delivered in the last full second (30 when healthy) |
| `exposure_limits_fps` | the exposure could not fit one frame at 30 fps (expected always false) |

The same numbers go to the camera's log every 60 seconds while the camera runs: "image indoor, wb
office (manual, TL84 4000 K), anti_flicker 50, exposure 30000 us of 33266, gain 12.3 dB, lux 85,
sensor 30 fps, exposure does not limit the frame rate".

### Memory and size

No new buffers: a few dozen bytes of static state, and two 668 byte tuning copies for a moment
during `set_image` (one in the heap, one on the webhook task's stack in the device service's
hot-swap, as the camera's page uses). The App grew by 9,400 bytes over 9010 (4,069,908 bytes); see
`docs/SITESENTRY-BUILD.md`.

### Checked on the build computer

`make -C Custom/Services/SiteSentry/test image` (`test/image_test.c`): `set_image` and every refusal
(each field alone and together, null, case, spaces, numbers for `anti_flicker`, `max_exposure` with
any value, empty, one bad field refusing the lot, in a reply, reasons under the ledger's 63
characters); partial updates; the NVS copy for all 24 combinations and damaged copies; the presets on
the camera's own IMX335 table and ST's two (cut out of the repository's headers by the Makefile); ST's
`ISP_AWB_Init` and the fork's check on all three tables and changed copies; what ST's automatic white
balance would choose with the list ended at D50; the setting applied to the tuning for every preset
and anti-flicker (nothing else in the tuning changes; grayscale is not read as a preset); ST's
exposure control on the camera's tuning (never past one frame, whole flicker periods); the exact
`sitesentry.image` JSON and log line. The ISP itself, the hot-swap and the colours need a camera
(bench section V).

## Automatic white balance fixed (9012)

> **Correction (9013): the bench camera and this build use the OmniVision OS04C10 sensor, not the
> IMX335.** `Appli/Makefile` defines `USE_OS04C10_SENSOR`, so the tuning in force is CamThink's
> `ISP_IQParamCacheInit_OS04C10` (`Appli/Core/Inc/isp_param_conf.h`, lines 260 to 342); the IMX335
> table this section analyses is in the build but unused. The section is kept as written for the
> record; what really happens on the bench camera, and the fix, are in "Automatic white balance on
> the OS04C10 (9013)" below.

**9012 lets the automatic white balance start, with no new colour numbers.** It is the change 9011
proposed (above, "The fix"), and the default stays `wb` `auto`: with the fix, auto is the right
default for new cameras. The manual presets are exactly as in 9011.

### The cause, in short

CamThink's IMX335 tuning lists four white balance profiles, A 2856 K, TL84 4000 K, D50 5000 K and
D65 6500 K, but D65 was never measured: its reference colour is `{ 0, 0, 0 }`. ST's `ISP_AWB_Init`
(`isp_awb_algo.c`) refuses a whole tuning with such a profile (`ISP_ERR_AWB`, 210), every frame, so
the automatic white balance never ran: no gains, no colour matrix, the sensor's own warm colours.
`camera.c` does not read the error, so it was silent.

### The fix

- **The list the automatic white balance is given leaves out unmeasured profiles.** For `wb` `auto`
  on the built-in Indoor and Outdoor tunings, `camera_fill_isp_iq_scene` (through the fork's
  `ss_image_overlay_iq`, `ss_image_iq_awb_drop_unreferenced`) takes out of the profile list every
  profile whose reference colour is all zero, and moves any later ones up. On this tuning that is D65,
  the last: the list ends at D50, and A, TL84 and D50 keep every one of CamThink's numbers (reference
  colour, gains, matrix, label). ST's code then starts, and its own rules do the rest. A reference
  colour with only one zero is not "unmeasured" (it is damaged): it is kept, and still reported.
  Nothing is done when no profile is unmeasured (ST's own tunings) or when none would be left.
- **Only the copy given to the algorithm**: the camera's table in `isp_param_conf.h` is not edited.
  The installer's custom tuning never goes through `camera_fill_isp_iq_scene` (the device service and
  the quick snapshot build it from the saved profile), so it is used exactly as saved; the host check
  `test/image_sites.sh` proves the code has it that way.
- **The presets keep every profile**: `daylight` is still D65 (gains 2.45, 1.00, 1.55, D50's matrix),
  as in 9011. Choosing a preset's profile now reads the sensor's built-in tuning as it is
  (`camera_fill_isp_iq_builtin`), so a camera in auto does not pick from the shortened list.
- **The hot-swap keeps the list in step** (`camera_apply_isp_iq_runtime`): going to a preset copies
  the preset tuning's whole profile list into the ISP's cache (unused while the algorithm is off, but
  read by `sitesentry.image` and `GET /api/v1/isp/awb`); going back to auto copies the shortened list
  and restarts the algorithm (as 9011); and, new, when auto stays auto but the list changes (a custom
  tuning replaced by Indoor or Outdoor with `scene`, or the page's ISP mode), the algorithm is
  restarted with the new list straight away. CamThink kept the old list until the next restart. The
  gains are left as they are in that case: ST's algorithm undoes them when it reads the statistics.
- **If it still fails**: ST's error is now read every frame (`ISP_GetStatus`). The first time, the
  log says "SiteSentry: automatic white balance could not start (profile ... has no reference
  colour), so the picture has the sensor's own colours. A set_image wb preset fixes the colours",
  once, and again only if it fails again after having run. `sitesentry.image` reports it as 9011
  does: `"awb_ok": false` and `awb_problem`, now also "the ISP refused its tuning" if ST's code
  refuses a tuning the fork's check passes (not expected). The log also says once a boot which
  profiles were left out: "SiteSentry: automatic white balance leaves out D65 (6500 K): it has no
  reference colour".

### What it does with each light

ST's automatic white balance places the scene's red to blue ratio (from the statistics, before the
ISP's gains, black level included) between the profiles' reference ratios: A 2259, TL84 1441, D50 928
(thousandths). Within 5% of a profile it uses that profile exactly; between two it blends their gains
and matrices; past the last (bluer than D50) it stays on D50.

Run on the build computer (`make -C Custom/Services/SiteSentry/test awb`): ST's own
`ISP_Algo_AWB_Process`, `ISP_AWB_Init`, `ISP_AWB_GetConfig` and `ISP_SVC_Stats_EvaluateUp`,
unchanged, frame by frame on the camera's tuning as 9012 gives it for auto, with the ISP's gain stage,
matrix, black level and statistics simulated. The scenes are white as the sensor sees it under each
light: the tuning's own reference colours for A, TL84 and D50, and for D65 (which the tuning has no
reference for) ST's measured IMX335 daylight white (JudgeII "DAY", 6650 K). ST's JudgeII A and TL84
whites (a second module) are run too. From a camera start in auto (gains and matrix off):

| Light | Sensor white R, G, B (R/B) | Settles on | By frame | Gains R, G, B | Matrix rows |
|---|---|---|---|---|---|
| A (tuning) | 61, 66, 27 (2259) | **2856 K**, A | 6 | 1.40, 1.00, 2.75 | 1.515 -1.023 0.509; -0.860 2.110 -0.250; 0.250 -2.610 3.410 |
| TL84 (tuning) | 49, 65, 34 (1441) | **4000 K**, TL84 | 6 | 1.77, 1.00, 2.35 | 1.551 -0.694 0.131; -0.387 1.677 -0.339; 0.055 -0.668 1.599 |
| D50 (tuning) | 39, 66, 42 (928) | **5000 K**, D50 | 6 | 2.20, 1.00, 1.80 | 1.801 -0.648 -0.152; -0.355 1.699 -0.344; 0.098 -0.957 1.859 |
| D65 (ST JudgeII DAY) | 38, 68, 49 (775) | **5000 K**, D50 | 6 | 2.20, 1.00, 1.80 | D50's |
| A (ST JudgeII) | 61, 65, 30 (2033) | 3172 K, blend | 6 | 1.50, 1.00, 2.64 | 1.525 -0.932 0.405; -0.729 1.990 -0.275; 0.196 -2.073 2.910 |
| TL84 (ST JudgeII) | 46, 68, 37 (1243) | 4385 K, blend | 6 | 1.94, 1.00, 2.14 | 1.648 -0.676 0.022; -0.375 1.677 -0.341; 0.072 -0.779 1.700 |

- **It converges and stays**: each run settles by frame 6 (ST asks for statistics 5 frames after a
  change, `ALGO_ISP_LATENCY` plus 3) and then writes nothing more for 300 frames (its own
  anti-oscillation). Under the office's TL84-like light it settles on TL84, 4000 K, CamThink's own
  `office` numbers, not A.
- **The light changing while it runs** (office, lamp, daylight, D50, office again): each change is
  followed within one statistics cycle; back to the office from D50 it settles on 4058 K, not 4000 K,
  because ST's `EvaluateUp` undoes the D50 gains in whole numbers (a red value of 48.8 becomes 48),
  which moves the ratio just past the 5% "sticky" band. That is ST's code, within 60 K.
- **Back to auto from any preset** (the hot-swap's restart): under A light it settles on A by
  frame 6 from each of the four presets. Restarted with the list while TL84's gains are still on, it
  stays at TL84 (4058 K, the same rounding).
- **Darker or brighter**: the TL84 white 20% darker gives 4079 K, 20% brighter 4000 K; the D50 white
  gives 5000 K either way. (The black level of 12 is in ST's ratio, so a dark scene reads a little
  bluer; the exposure control keeps scenes near its target, so this stays small.)
- **9011, the same scene**: `ISP_ERR_AWB` on all 300 frames, no gains or matrix ever written.

What this cannot show: whether CamThink's (ST's MiniLBox) reference colours match this camera's lens
and sensor, and how the colour matrix looks on real objects. That is the bench (steps 157 to 166).
Daylight and shade sit on D50 (the list has nothing bluer), a little warm; `daylight` stays
available as a preset.

### What the portal sees

No new field. On a 9012 camera in auto, while running:

```json
"image": { "isp_mode": "indoor", "wb": "auto", "anti_flicker": "50", "running": true,
           "awb": "auto", "awb_enabled": true, "awb_ok": true, "wb_profile": "TL84",
           "color_temp": 4000, "wb_gains": [1.77, 1, 2.35], "ccm": true, ... }
```

`awb_ok` true and `wb_gains` not `null` mean it works. `wb_profile` is the profile it sits on
exactly (`A`, `TL84` or `D50`), `null` while it blends two (then `color_temp` is between, for
example 4385). `color_temp` in auto is never above 5000 on this tuning. The log line reads "image
indoor, wb auto (auto, 4000 K), ...". See `docs/PORTAL-CHANGES.md` section 18.

### Memory and size

No new buffers. The list is shortened in the tuning copy `camera_fill_isp_iq_scene` already fills (a
440 byte copy of the profile list on the stack for a moment); the hot-swap compares the lists field by
field. The App grew by 2,200 bytes over 9011 (4,072,108 bytes); see `docs/SITESENTRY-BUILD.md`,
build 9012.

### Checked on the build computer

`make -C Custom/Services/SiteSentry/test awb` (`test/awb_test.c`, new, 56 checks): the table and
runs above. `make ... image` (`test/image_test.c`, 288 checks, 27 new): the list auto is given (A,
TL84 and D50 with every number unchanged, D65's slot free, the fifth as it was, nothing else in the
tuning changed, ST's `ISP_AWB_Init` accepts it and the fork's check agrees); the function on ST's
tunings (untouched), with an unmeasured profile in the middle (the later ones move up), a damaged
reference (kept and still reported), none measured (left alone), a short buffer; every preset keeps
every profile and `daylight` is still D65; a custom tuning as saved is still refused and reported.
`make ... imagesites` (`test/image_sites.sh`, new): the list is changed only inside
`camera_fill_isp_iq_scene`, and both custom tuning paths (device service and quick snapshot) build
their tuning without it. The ISP itself, the hot-swap and the colours need a camera (bench section W).

## Automatic white balance on the OS04C10 (9013)

**The bench camera's sensor is the OmniVision OS04C10, not the IMX335.** `Appli/Makefile` defines
`USE_OS04C10_SENSOR`; the tuning in force is CamThink's `ISP_IQParamCacheInit_OS04C10`
(`Appli/Core/Inc/isp_param_conf.h`, lines 260 to 342). 9011 and 9012 analysed and fixed CamThink's
IMX335 table, which is in the build but unused, so on the bench they changed nothing for `auto`. From
9013 `sitesentry.image.sensor` says which sensor the camera found.

### What really happened on the bench (9010 to 9012)

- **The automatic white balance is off in CamThink's OS04C10 tuning** (`AWBAlgo.enable` 0) and the
  fixed gains are daylight's, D65: red 2.19, green 1.00, blue 1.45. Under the office's 4000 K LED panels
  that gives the warm yellow-orange cast Lucas saw. 9011's `wb` `auto` changed nothing (the fork never
  turned the algorithm on: `ss_image_overlay_iq` left it as the tuning had it), and 9012's fix (taking an
  unmeasured profile out of the list) did not apply: the OS04C10 profiles all have reference colours.
- **Even turned on, ST's `ISP_AWB_Init` would refuse the list**: CamThink lists the profiles coolest
  first (D65 6500 K, TL84 3800 K, A 2500 K), so their red to blue ratios rise along the list; ST's code
  needs them falling (warmest first).
- **`sitesentry.image.wb_profile` was always null**: the gains read back from the ISP have been through
  its registers (1/128 steps) and were compared with the tuning's exactly, so they never matched.
- The host test reproduces the bench numbers on 9012's code: `wb` `auto` reported `"awb_enabled":
  false`, `"wb_profile": null`, `"color_temp": 6500`, `"wb_gains": [2.19, 1, 1.45]`; `office` and
  `neutral` both landed on TL84 (3800 K), the same white balance.

### The fix (9013)

- **`wb` `auto`** (built-in Indoor and Outdoor tunings only, as 9012): the unmeasured profiles are left
  out (none on the OS04C10), the rest are put warmest first, the list is checked with ST's own
  `ISP_AWB_Init` rules, and the automatic white balance is turned on (`ss_image_iq_awb_auto`). If the
  list would still fail, nothing is changed and the reason is reported. The installer's custom tuning
  is never touched (`test/image_sites.sh`). CamThink's own numbers are used as they are.
- **The presets mix neighbouring profiles by mired** (the reciprocal colour temperature), gains and
  matrix alike, so each preset is its own white balance: `warm` A+TL84 2850 K, `office` TL84+D65
  4000 K, `neutral` TL84+D65 5000 K, `daylight` D65 6500 K.
- **The report** compares the gains as the registers hold them, so `wb_profile` is named, for example
  `TL84`, or `TL84+D65` for a mixed preset (in auto: the profile it sits on, `null` while it blends).

Checked on the build computer (`awb`, 154 checks: ST's own `ISP_Algo_AWB_Process` frame by frame on
the OS04C10 tuning with the ISP simulated): under the tuning's A, TL84 and D65 whites auto settles by
frame 6 on 2500 K (gains 1.18, 1.00, 2.34), 3800 K (1.80, 1.00, 1.90) and 6500 K (2.19, 1.00, 1.45),
with CamThink's own matrices; from every preset back to auto it settles by frame 6. The presets:

| `wb` | Profiles | K | Gains R, G, B (as reported) |
|---|---|---|---|
| `warm` | A+TL84 | 2850 | 1.40, 1.00, 2.19 |
| `office` | TL84+D65 | 4000 | 1.85, 1.00, 1.84 |
| `neutral` | TL84+D65 | 5000 | 2.03, 1.00, 1.63 |
| `daylight` | D65 | 6500 | 2.19, 1.00, 1.45 |

Not checked without a camera: the colours themselves, ST's algorithm on the real statistics, and the
hot-swap on the running ISP (bench section AA).

## Recording mode (9013)

**Lucas, 2 Dec** (the shared contract, `docs/PORTAL-CHANGES.md` section 19): each camera has a mode
set by staff. **Clips** is 9004's alarm clip per detection, uploaded at once. **Recording** is new:
on a detection of a person or vehicle the camera records to its SD card, from 2 s before, while
anything is still detected, until a few seconds after, at most 5 minutes a file; nothing is
uploaded unless someone asks to play a recording in the portal. **Off** is photos only. Alarms are
the same in every mode: while armed, the burst's photos upload at once.

### The command

`set_record_mode` `{ "mode": "off" | "clips" | "recording", "pre_s": 0 to 3 (2), "post_s": 2 to 30
(5), "max_s": 30 to 600 (300) }`, kept across restarts. `recording` turns clips off and `clips`
turns recording off (the clip length and lead-in `set_clips` gave are kept). `set_clips`
`enabled: true` (from the portal or the web page) also means mode `clips`; `enabled: false` sets
`off` only from `clips`. A camera updated from 9012 with clips on starts in mode `clips`.

Refused, with these words: on battery (after the power override; solar is fine) "the camera is on
battery power, recording needs mains power"; in Low power mode "the camera is in low power mode, set
Power mode to Full speed"; with no card "no SD card"; with a card that failed the camera's write check
"no SD card: the card in the camera cannot be written". `off` is never refused. Once accepted the
mode stays; if the power or the card changes later the camera pauses and says why
(`sitesentry.recording.state`).

### When it records

The recorder follows detect mode's own results, so detect mode must be on (`set_detect`). It keeps
recording **while armed** (no schedule counts as armed), or while disarmed when `record_while_disarmed`
("Record during business hours") is ticked; on mains or solar, Full speed, not in safe mode, not
while live snapshots run, not while a solar battery is low (the 9005 clips rule), and with a card
that works.

1. **Pre-roll.** While recording is wanted the camera follows the live view's H.264 stream (the video
   hub, as clips do, label included) and keeps the last `pre_s` seconds in memory, always from a key
   frame (one a second).
2. **Start.** Every look of detect mode (a photo and an AI run, once a second) that sees a `person`,
   `car`, `truck`, `bus`, `motorcycle` or `bicycle` at or above the confidence threshold is a
   detection (`person`, or `vehicle` for the other five). The first one starts a recording at the
   latest key frame at least `pre_s` before it: 2 to 3 s of lead-in.
3. **Extend.** Every later detection moves the end. **During the cooldown after an alarm burst**
   (`cooldown_s`, 30 s by default) detect mode does not look for alarms; in Recording mode it now
   keeps looking every `interval_ms` anyway, but those looks are only for the recording: their
   photos are never kept or uploaded (`PROBE_WATCH`), and the alarms' timing is unchanged.
   DECISION: without them a person standing in view would be recorded for `post_s` after the first
   burst and then not again until the cooldown ends.
4. **Stop** with the first frame `post_s` after the last detection.
5. **Cap and roll.** A file never passes `max_s`: at a key frame, when one more second would pass it,
   the file is closed and the next one starts with that very frame (no gap, every file starts with a
   key frame). The new file carries on the classes being seen. A file is also rolled before it
   would pass 159 MB (never at 5 minutes and 4 Mbit/s), and when the encoder restarts with new
   settings (`set_video`), since its parameter sets change.
6. While the card is missing or failing, nothing is recorded (`no_card`, `card_error`).

### The file on the card, and the upload

DECISION: **on the card, the moov (index) goes at the end; the upload is made index first on the
fly.** The ways to write a growing MP4 that were weighed:

- **Index first on the card**: needs the whole index before the first byte, which only exists once
  the recording ends. Writing it first means either holding the whole recording in memory (5 minutes
  at 4 Mbit/s is 150 MB; the PSRAM pool is 52 MB) or rewriting the whole file on the card after it
  ends to move the index to the front (150 MB read and written again per recording: card wear, a
  minute of card time, and a second copy's worth of free space). Not done.
- **Fragmented MP4** (moof and mdat every second): survives a power cut by itself, but a plain
  `<video>` tag on iPhone Safari does not know the length or seek well in a progressive fragmented
  file without an index of the fragments, and Chrome shows no duration until the end. Not done.
- **Index at the end on the card, index first in the upload** (built): the card file is a standard
  MP4 (`ftyp`, `mdat` written as frames come, `moov` appended when it closes) that plays on any
  computer from the card. For playback the camera works out the moov for the upload's layout (the
  same boxes; only the chunk offsets move by the moov's size), sends `ftyp` and `moov` from memory,
  then the `mdat` bytes straight from the card, 8 KB at a time. Nothing is rewritten, the upload is
  the card file's exact size, and phones get the index first, so they play at once and seek as it
  downloads. Checked: Chrome seeks at once in the upload; in the card file it could not seek until
  the whole file was loaded (moov at the end), which is why the upload is reordered.

The muxer is 9004's (`ss_mp4.c`'s NAL parsing; new `ss_recmp4.c` for the growing file): H.264
only, 4-byte NAL lengths, SPS and PPS in `avcC` (from the file's first key frame), frame times from
when each frame arrived (90 kHz), every key frame listed for seeking, one chunk per second (per key
frame). Files: `/rec/<UTC day>/<id>.mp4` and `<id>.idx` on the SD card, `id` as in the index
(below). One file per recording, never split (the contract allowed splitting over about 60 MB;
DECISION: not needed, one PUT streams any size, and one file per recording keeps playback simple);
the most a file can be is 160 MiB, so the portal's `max_bytes` and its bucket limit must allow
167,772,160 bytes.

### Writing

- **A bounded queue and a writer task.** The encoder's thread only copies each frame into the
  recorder's queue (8 MB of PSRAM: the pre-roll and the frames waiting for the card) and returns;
  the gate only notes a detection. A writer task at low priority (above uploads and clips, below the
  SiteSentry task, detection and the encoder) takes the frames, converts them to MP4 samples into a
  384 KB staging buffer and writes. 8 MB is 32 s at `standard` and 16 s at `hd` of slack for a card
  that stalls (SD cards pause for their own housekeeping, sometimes for hundreds of milliseconds).
  If the queue is full anyway, new frames are dropped up to the next key frame (so the file stays
  decodable; the picture holds still across the gap), counted in `sitesentry.recording.dropped_frames`.
  Neither the encoder nor detection ever waits for the card (`test/rec_sites.sh` checks the code).
- **Large aligned writes.** Writes are whole multiples of 32 KB (sector aligned from the start of
  the file), at least once 256 KB is staged and also once a second (so a quiet scene's low bit rate
  reaches the card within a second). FileX hands whole sectors to the card with no read-modify-write,
  and CamThink's SD layer flushes the file system once per write, not per frame: about one write a
  second at `standard`. Measured on the build computer: a 30 s recording in 30 writes.
- **The card's own structure survives a power cut: FileX's fault tolerance (new in 9013, for
  every file on the card).** The power cut test found that FileX as CamThink ships it is not safe
  on FAT32: its flush writes a file's directory entry before the FAT (a cut between the two left a
  size running past the cluster chain), and a directory growing into a new cluster could be left
  with a long file name running past its last cluster, so the whole day's folder could no longer be
  read (FileX's own media check could not repair it, and the camera would have shown the card as
  failing until it was formatted). With nothing changed, FileX's media check found the card damaged
  after almost every cut on exFAT too (lost clusters, wrong sizes), harmless to a recording but
  space lost each time. DECISION: the camera turns on FileX's fault tolerance
  (`FX_ENABLE_FAULT_TOLERANT`, `sd_file.c`) on every card it opens: each change to the FAT, the
  exFAT bitmap and the directories is written to a small log on the card first (one cluster, noted
  in the boot sector, the exFAT boot checksum kept right) and opening the card finishes or undoes
  whichever change a cut interrupted. With it, a cut at every single sector write of a recording
  (4,821 on FAT32, 4,364 on exFAT) always left a card FileX's media check finds whole, except 17
  exFAT cuts that each left one cluster marked used by no file (128 KB of space on the camera's
  cards, nothing else: the recording, the index and later recordings were right). File data is not logged (the side file says what reached the
  card). The cost is a few more small writes per file change: a 30 s recording takes 9,556 sector
  writes on FAT32 where it took about 10,500 with the cluster reservation it replaces, and 8,712 on
  exFAT. A computer reading the card sees one cluster in use by no file (the log); its disk check
  may offer to free it, which is harmless (the camera makes a new one).
- **A bug in FileX fixed.** With the fault tolerance on, FileX 6.4.0 lost one cluster on every
  delete of a contiguous exFAT file (`fx_file_delete.c` gave the end of the cluster run one short;
  `fx_file_extended_truncate_release.c` has it right): 200 deletes lost 200 clusters, and on a
  128 GB card (128 KB clusters) the ring overwrite would have lost 256 KB per recording removed.
  Fixed in the fork's copy of FileX (marked SiteSentry fork); the test makes and removes a file 200
  times and checks every byte comes back, and fails without the fix.
- **Crash safety.** Beside each .mp4 the side file (.idx) gets a 512 byte header (size, start, SPS,
  PPS) and 8 bytes per frame (size, key frame, time) and per change of classes, appended after each
  data write, describing only frames already wholly on the card. While recording, the .mp4's `mdat`
  has size 0 ("to the end of the file") and no moov. At the next start, or when the card is put back,
  the camera finishes every recording its journal says is still open: it reads the side file, keeps
  every frame wholly on the card, appends the moov and sets the `mdat` size (a part frame at the cut
  stays inside the `mdat`, unused). The recording then plays up to the cut and is reported with
  `cut_short: true`. A recording cut before any frame reached the card is removed and reported gone.
  A cut while it was being closed is found whole or finished the same way.

**Power cuts, checked on the build computer** (`test/recfs_test.c`): the camera's own FileX on a RAM
disk formatted FAT32 and exFAT, a power cut simulated by copying the disk as it was after exactly N
sector writes (part way through a multi-sector write too), then the camera starting on that copy.
241 cuts spread over a 15 s recording on each file system (and one run with a cut at every single
sector write: see "Checked on the build computer"): FileX's own media check finds the card whole
(on exFAT, about one cut in 250 leaves one cluster used by no file, counted and allowed),
the recording is either whole, recovered with every frame byte-for-byte as recorded, or reported
gone, never left half done; a second start finds nothing more to do; and the card takes new
recordings, after which the media check again finds it whole.
At most 40 frames (1.3 s) of what the camera had handed to the writer were lost at a cut, at the
test's bit rate; at the camera's 2 Mbit/s about a second.

### The index on the card

DECISION: the card holds its own index, `/rec/index.log`, a journal of 64 byte records with a CRC
each, only appended: OPEN (before a recording's first byte), CLOSE (its facts), GONE, and the
portal's acknowledgements. Read back at every start and whenever a card is put in; a damaged
record is skipped; rewritten in one go (to `index.tmp`, then renamed over the old one) when it holds
twice what it describes or was damaged. A cut while rewriting leaves the old journal or the new one:
tested at every sector write of a rewrite. In memory each recording takes 24 bytes (32,768 at most,
768 KB; past that the oldest is overwritten). A recording's id is its start and a counter:
`20261202T031522Z_a3f10007` (start in UTC, a random 4 hex tag per camera start-up, a 4 digit counter),
or `00000000T000000Z_...` with `start` null when the camera's clock was not set.

**Card swaps.** Each card has its own random id (the journal's first record). When the camera sees
another card than the one in it before, every recording of the old card is reported gone (from
memory: not kept across a restart), and when a card is not the one the camera used last (kept on
flash, `/ssrec.json`), all its recordings are listed new again (the portal upserts by id). Put the
first card back and its recordings come back. A card from another camera is used as it is
(Known limits).

### When the card is full

DECISION: keep 5% of the card free (Lucas's brief; at least 64 MB) plus room for one more file
(160 MB). Before each file starts, and every 16 MB while it is written, the oldest recordings are
removed until that much is free, never the one being uploaded and never an open one; each is
reported in `recordings_gone`. Then `sd.status` reads `full_cycling` ("The card is full. The oldest
recordings are being replaced by new ones."). If nothing of the camera's own is left to remove (the
card is full of other files), recording stops with `error` and says so. On a 128 GB card that leaves
about 121 GB for recordings: about 134 hours of recording at `standard`, so on a site where someone
is in view an hour a day, four months.

### FAT32 and exFAT on the 128 GB card

The file system is Microsoft's FileX 6.4.0 (`Middlewares/ST/filex`), built **with exFAT**
(`-DFX_ENABLE_EXFAT=1` in `Appli/Makefile`). The camera mounts FAT12, FAT16, FAT32 and exFAT;
formatting from the camera's web page always makes exFAT (one FAT, 128 KB clusters). A 128 GB
card is SDXC and comes formatted exFAT, so it works as it is.

| | FAT32 | exFAT |
|---|---|---|
| Largest file | 4 GiB less one byte (FileX refuses a write past it, `fx_file_write.c`; the directory entry holds 32 bits) | no practical limit (64-bit sizes) |
| Largest card | 2 TiB (FileX's FAT32 format takes a 32-bit sector count; the camera's card info adds up in 32-bit KB, 4 TiB) | 2 TiB on this camera (the SD driver's 32-bit block count), the SDXC limit |
| A recording (160 MiB at most) | fits | fits |

Both were tested on the build computer (above). The camera reports which one in `sd.fs`.

### The card's health (`sitesentry.sd`)

`status`: `ok`; `missing` (no card); `error` (it cannot be read, a write failed, or it is full of
other files); `read_only` (it reads but a 32 KB file cannot be written and read back: a worn out card
goes read only at the end of its life); `full_cycling` (above). The camera writes and reads back a
32 KB probe file in `/rec` when a card is mounted in Recording mode (or has recordings), and again
once a minute while it is in `error` or `read_only`, so a card that recovers is used again. Plain
words for staff in `reason`. `size_mb`, `free_mb`, `fs`, `oldest`, `newest` (the span kept:
"from Mon 3pm to now") and `count`. A card that never held recordings and a camera not in Recording
mode is left alone: no `/rec` folder is made.

### Playback (`upload_recording`)

From 9018 the quick way to watch a recording is `play_recording`, which streams it through the live
video push (see [Playing a recording](#playing-a-recording-9018)); `upload_recording` stays for
downloads and evidence.

The portal gives a one-time Storage upload address, as for clips. **The recording goes in
`recording_id`**, not `id` (in the commands list `id` is the command's own id). The command is
acknowledged when taken, and always ends in one `recording_done` or `recording_failed` for that
recording and command. Up to 4 wait at a time, sent one at a time in order. The PUT, TLS, header
rules and the pause for an alarm burst are the clips' (9004). The upload's SHA-256 is worked out as
it is sent. No answer: the same address again from the start (DECISION: simpler than resuming part
way, and Storage keeps nothing of a PUT that did not finish) after 15 s, 30 s, 1, 2, 4, then every
5 minutes, until 30 s before `expires_at`. Refused by Storage: `refused` (or `too_big` for 413), and
the portal asks again. A recording overwritten, lost or on a card that is not in: `gone` (or
`no_card`). Progress: a check-in as it starts, then `sitesentry.recording_upload` (`sent_bytes`,
`total_bytes`) in every check-in.

### What uploads and check-ins carry

`recordings_new` (closed recordings not yet acknowledged, newest first, 50 at most, until an upload
carrying them is answered 2xx), `recordings_gone` (ids, the same rules), `recording_done` and
`recording_failed` (up to 4), and in `sitesentry`: `record_mode`, `recording` (`state`, `pre_s`,
`post_s`, `max_s`, `dropped_frames`, `recorded`, `memory_kb`), `sd` and `recording_upload`. The exact
fields are in `docs/PORTAL-CHANGES.md` section 19. **A check-in is sent within a second when a
recording closes**, at most one every 10 s for this reason, and when a card is put in or taken out.

### Power source check-in (decision 229)

Every 2 seconds the SiteSentry task reads the hardware's power source (`power_detected`: the U0
"USB in" flag). When it changes between mains and battery, and the next reading agrees, the camera
checks in at once (at most once every 30 s for this reason), so the portal sees a mains cut within
about 5 s instead of at the next battery-interval check-in (up to 30 minutes). Detect mode, clips and
recording follow the change at once. It needs the camera awake (Full speed), which a mains camera
is; a camera with no battery simply goes off.

### Memory, heat and the card

| What | Where | Size |
|---|---|---|
| The queue (pre-roll and frames waiting for the card) | PSRAM pool, only in Recording mode | 8 MB (halved down to 2 MB if the pool cannot spare it; `memory_kb`) |
| Its frame table, the staging buffer, the open file's frame list | PSRAM pool, only in Recording mode | 32 KB, 384 KB, `max_s` x 40 x 8 bytes (96 KB at 300 s) |
| The index | PSRAM pool, grown as needed | 24 bytes a recording, 768 KB at most |
| An upload | PSRAM pool, while it runs | about 16 bytes a frame (150 KB for 5 minutes) |
| Task stacks, scratch, the 4 upload requests and results | fixed, PSRAM | 77 KB (with the supervisor's 4 KB stack the PSRAM section is 58,624,576 bytes, was 58,541,824 in 9012) |
| FileX's fault tolerance log buffer (every card, any mode) | fixed, internal RAM | 3 KB |

The clips' 4 MB rolling buffer is not taken in Recording mode (the modes are exclusive), so Recording
mode costs about 4.6 MB more of the 52 MB pool than clips, alongside the encoder (about 2 MB), pipe
1's frames (5.5 MB) and, while live video runs, the RTMP queue (6 MB). Everything goes back 10 s after
the mode is turned off and the queue is written. Heat and power: the video pipeline runs while the
site is armed, as with clips' lead-in, and the AI looks continue through the cooldown (the same as
looking for alarms the rest of the time); the card adds about 0.25 MB/s of writes while recording
(0.5 at `hd`). Bench step 178 is a 24 hour soak. Card wear: at `standard` about 0.9 GB an hour of
recording, one write a second; a 128 GB high endurance card is rated for tens of thousands of hours
of continuous recording.

### On the camera's web page

Read only for now: `GET /api/v1/sitesentry/settings` has a `record` block (the same as
`sitesentry`'s `record_mode`, `recording` and `sd`). The page itself is unchanged (no new web
package). The Alarm clips switch still works: on switches to clips mode.

### The camera's log

- "SiteSentry: record mode recording (2s before, 5s after, files up to 300s)"
- "SiteSentry recording: SD card known 5b0c21a7, 412 recordings (9830 MB); 1 finished after a cut, 0 whole, 0 dropped"
- "SiteSentry recording: 8192 KB for the pre-roll and write queue, 512 KB for the writer (PSRAM pool N KB used of M KB)"
- "SiteSentry recording: detection, recording from the pre-roll", "SiteSentry recording 20261202T031522Z_a3f10007 started"
- "SiteSentry recording 20261202T031522Z_a3f10007: 1261 frames, 42033 ms, 10511622 bytes, 43 writes, closed in N ms"
- "SiteSentry recording: 3 oldest recordings overwritten to make room", "... no SD card", "... the SD card failed its check (read_only)", "... the SD card works again"
- "SiteSentry recording 2026...: upload asked for", "...: N bytes in N ms", "... not uploaded: gone (the camera no longer has this recording)"
- "SiteSentry: power now battery, checking in at once"

### Checked on the build computer

`make -C Custom/Services/SiteSentry/test` runs `rec`, `recfs`, `recmp4` and `recsites`:

- **`rec`** (1264 checks): `set_record_mode` and `upload_recording` (fields, limits, every refusal's
  words, in a reply), mode switching (clips, recording, off, `set_clips`, start-up), when recording
  is wanted and every `state`; the recorder: pre-roll from a key frame, start, extend, stop `post_s`
  after the last detection, the cap and roll with no gap, the size limit, new parameter sets, no
  pre-roll, a writer that falls behind (frames dropped to the next key frame, counted, the file goes
  on), not wanted any more, the stream stopping, a second recording behind an unwritten first; the
  check-in rules (a closed recording, the power watch with its confirmation and rate limit); the moov
  in both layouts, the side file and damage to it; ids, paths, the journal records, `recordings_new`
  and `recordings_gone` and their confirmation, the index's limit.
- **`recfs`** (164 checks) on FileX itself (built with the fault tolerance on, as the camera; `RECFS_NO_FT=1` leaves it off to show why it is on), FAT32 and exFAT: a 30 s recording (whole 32 KB writes,
  the card file `ftyp mdat moov` holding exactly the frames, the side file, the upload `ftyp moov
  mdat` with the same frames, the journal); the power cuts above; the journal surviving restarts,
  its rewrite, a cut at every sector write of the rewrite, a damaged record; the card full (60
  recordings on a 64 MB card: the oldest go first, the free space is kept, the one being uploaded is
  never removed, a card full of other files is said so, FileX's media check finds no cluster lost,
  and a file made and removed 200 times gives every cluster back); the card check (good, read only, failing);
  a write failing mid-recording (what reached the card is kept); card swaps.
- **`recmp4`**: a 60 s H.264 stream shaped like the camera's (1280x720, 30 fps, baseline, an IDR
  every second, 2 Mbit/s) through the camera's recorder and writer onto exFAT: someone in view from
  8 s to 44 s with a 30 s cap gives a 30.0 s file (900 frames) and a 12.5 s file (375 frames, the
  roll with no frame lost), and a third recording cut by a power cut 4 s in is recovered with 3.0 s.
  ffprobe reads all six files (card and upload of each) as h264 1280x720 with the right frame count,
  length and box order, ffmpeg decodes each with no errors, and every frame of each is exactly the
  source's frame. They were also played to the end in Chrome (headless, plain `<video>` tag), with
  seeks to 60% and 25%: every upload seeked at once.
- **`recsites`**: the encoder's callback and the gate's calls never touch the card, the index lock
  or the network, and wait at most 20 and 50 ms for the queue.

Not checked without a camera: the camera's own encoder output in the recorder, the real card's speed
and stalls, the video hub with the recorder subscribed for hours, the PSRAM pool's real headroom,
heat, Safari on an iPhone, the real Supabase PUT of a big file over 4G, and the hardware's power
reading on a mains cut. All are in bench section X.

## The label on top of the AI boxes (9013)

**Lucas, 2 Dec:** "configure so the OSD overlay sits on top of everything, e.g. person detected box,
intrusion zone grid."

- **What draws on a frame.** The photo label (the fork's, `ss_osd_*`), and the stock AI boxes and
  their captions (`ai_draw_service.c`, through the DMA2D), which the camera node draws on the live
  stream when the AI and "overlay results" are on. **The camera draws no zone or grid** (nothing in
  the stock or fork code draws one). Photos get no boxes (the capture path draws only the label, and
  holds the frame while it encodes); the AI's own frames (pipe 2) get neither.
- **What was wrong.** On the live stream (and so the web page's live view, RTSP, RTMP, clips and
  recordings, which all take that stream) the label was already drawn after the boxes. But a frame a
  photo had labelled first is not labelled again (the label is blended, so twice would darken it:
  the frame-id rule of 9003), and the boxes were then drawn over that photo's label.
- **The fix.** Just before the boxes, the camera keeps a copy of the label's rows (from `bar_y` to the
  bottom, the whole width), and puts them back just after; then the label is drawn as before (or
  skipped when a photo drew it). The boxes stop at the top of the label's rows and the label is
  exactly as drawn, on every path. DECISION: rows rather than clipping the boxes, because CamThink's
  drawer has no clip and the boxes are drawn by the DMA2D; the cost is one copy each way of the band
  (26 to 48 rows at 1280 x 720: 67 to 123 KB), only on frames with boxes, in the camera node's
  thread; the frame-id rules are unchanged.
- **The band**: at 1280 x 720 rows 694 to 719 (`small`), 685 to 719 (`medium`), 672 to 719 (`large`);
  the other sizes are in `docs/PORTAL-CHANGES.md` section 21, so the portal stops its own boxes and
  zones there too.
- **Checked on the build computer** (`osdorder`, 24 checks): on a synthetic 1280 x 720 frame with the
  camera's own label code at each size, boxes overlapping the band (one through the bottom, one
  straddling its top) leave the band's pixels exactly as the label drew them, on a frame the live
  path labels and on one a photo labelled first; the boxes remain above the band; and without the
  copy the boxes do cover a photo's label (the old behaviour).

## Hang recovery (9013)

**Bench, 1 Dec**: the camera, on us-v4.3.1-10, froze after 4156 s of uptime (last check-in
21:56:53 UTC). Wi-Fi was strong (-35 dBm) to the end, no command was pending, no live video ran,
detect mode was on and the clips' pre-roll probably running. It never checked in again and never
restarted by itself; Lucas power cycled it about 70 minutes later.

### What was there, and why it did not fire

- **The hardware watchdog (IWDG)** is on: CamThink's `wdgTask` (`Custom/Hal/wdg.c`) starts it at
  boot with a 16 s timeout (`Appli/Core/Src/iwdg.c`: 32 kHz / 256, reload 2048) and refreshes it
  **every second, unconditionally**, at real-time priority during start-up and Normal afterwards
  (`main.c`). The flash erase loop (`storage.c`) also refreshes it.
- So the IWDG only fires when the scheduler itself stops (a hard fault, whose handler waits
  forever; interrupts off for 16 s; a higher priority task spinning). A task that is blocked for
  ever (a deadlock, a wait with no time-out, a driver that never answers) leaves `wdgTask` running
  and feeding: the camera stays "alive" and useless. That is what the bench saw: nothing supervised
  whether the camera was doing its job. There was no other software supervision (the start-up guard
  only counts restarts).

### What 9013 adds

A **supervisor task** (`ss_super_glue.c`, high priority, once a second). From the moment the
SiteSentry service starts it is the only feeder of the IWDG (`wdgTask` keeps feeding only during
start-up, and its console `wdg stop` still works). It feeds only while every watched task makes
progress, and restarts the camera cleanly (as the `reboot` command does: through the U0, then a
system reset) with a hang report kept in NVS when:

**(a) a watched task stops making progress.** Each task reports a heartbeat (a 32-bit store, no
lock); a task that is idle, waiting for work, is not watched; a busy one, or a stream that should be
running, is.

| Watched | Progress is | Watched while | Limit | Why that long |
|---|---|---|---|---|
| `sitesentry` (detect loop, check-ins) | each pass of its loop | always | 180 s | its longest legal wait is a capture command (3 photos, up to about 50 s) or a check-in (30 s time-out) plus a burst; 180 s leaves a wide margin |
| `webhook` (uploads and check-ins) | an upload or check-in finishing | one is being sent | 180 s | HTTP time-out 15 s per step, a 10 s wait for the network, a TLS handshake over 4G; the clips and recordings PUTs are their own tasks and not limited |
| `video_clips`, `video_recording` (the camera and encoder) | an encoded frame arriving | the clips' pre-roll or the recorder follows the stream | 60 s | 30 frames a second; a `set_video` restart takes well under a second and a stream start a few seconds |
| `network` (lwIP's tcpip thread) | a probe posted to the tcpip thread every 10 s is run | the link is up | 60 s | a stuck network stack or a driver holding the lwIP core lock; six missed probes |
| `wake` (instant wake loop) | each pass of its loop (every 250 ms) | the wake task runs | 120 s | CamThink's MQTT client waits without a time-out for its task to stop (`ms_mqtt_client_stop`, below); a connect try takes at most about 30 s |

**(b) no answer for 5 minutes.** Check-ins on, the network reporting a link (Wi-Fi, 4G or
Ethernet up), and no upload or check-in answered 2xx for 5 minutes (counted from the later of: the
start, check-ins coming on, the link coming up, the last answer). A camera whose link is down is
never restarted for this: the fault is the network's.

**No restart loop.** The supervisor counts its restarts in a row (in NVS): (b) waits 5, then 15, then
45 minutes, and after three restarts in a row it is off until the portal answers again; (a)'s limits
double after two and are four times as long after three. The count goes back to 0 once the camera
has been up 30 minutes and the portal has answered (or nothing asks it to). The start-up guard works
alongside: three starts in a row that did not last 10 minutes turn detect mode off (`safe_mode`;
in 9013 check-ins too, and with check-ins off (b) did not apply; from 9014 check-ins carry on). Checked on the build computer: a portal
that stays down a whole day gives exactly three restarts.

**Firmware updates.** While the web page's firmware update runs (`ota_is_upload_in_progress`),
nothing is judged: it stops the camera and keeps the processor busy writing flash.

**The last resort.** If the supervisor itself stops (or the processor stops in a fault), nothing
feeds the IWDG and the hardware restarts the camera 16 s later. The flash erase loop's own refresh
is kept: an erase holds the processor with preemption off and is bounded by the erase itself.

### The hang report

Written to NVS (`ss_hang`, 168 bytes with a CRC; NVS keeps the old value whole if the write is cut)
just before the restart: the reason, which task stalled and for how long, the uptime, the free
internal RAM and PSRAM pool, the lowest free stack ever (ThreadX's high-water mark) of
`sitesentry`, `webhook_push`, `ss_clip`, `ss_rec`, `ss_recup`, `ss_wake`, `encTask` and
`tcpip_thread`, the last check-in's result and age, and whether the encoder was delivering, clips,
live video, instant wake and the recorder's states. It is sent once, in the first upload or check-in
after the start, as `sitesentry.last_restart` (`reason`, `at_uptime_s`, `detail`), and cleared once
an upload carrying it is answered 2xx:

```json
"last_restart": { "reason": "task_stalled", "at_uptime_s": 4337,
  "detail": "webhook made no progress for 181 s; restart 1 in a row; free: RAM 123 KB, PSRAM 31744 KB; stack free low marks: sitesentry 9300 webhook_push 1200; last check-in not answered 190 s before; encoder running, clips on, live off, wake connected, recorder off" }
```

With no report, an **unexpected reset** is reported from the processor's reset flags (`main.c` now
hands them over and clears them at every start, so each start shows only its own cause; stock
cleared them only after a watchdog reset): `watchdog` (the IWDG: the supervisor stopped, or a hard
fault, whose handler waits for the IWDG), `brownout`, `lockup` (CPU lock-up), with `at_uptime_s`
null. A power cut, the reset pin, the `reboot` command and waking from low power are not reported.
Reasons from the supervisor: `task_stalled`, `no_checkin`, and `test` (the bench's console command).

### Looking for the cause of the 1 Dec freeze

There is no log from the frozen camera, so the cause is not proven. The paths changed in 9008 to
9012 were read for anything that can block forever:

- **A real bug, fixed: the ISP hot-swap raced the ISP's own algorithms.** CamThink's
  `CAM_CMD_APPLY_ISP_IQ` (`camera.c`) says "Mutex is already held, serializing against
  cameraProcess/ISP background processing", but `cameraProcess` never takes that mutex (the lock
  around `CMW_CAMERA_Run` is commented out). So a change of anti-flicker or ISP mode on the stock
  web page, or `set_image` (9011, 9012: which also replaces the white balance profile list and
  restarts the automatic white balance), rewrote the tuning cache and the ISP's blocks while ST's
  automatic white balance and exposure were part way through a frame on another thread. 9013 adds
  an ISP lock taken around `CMW_CAMERA_Run` (and the 9011 frame hook) and around the hot-swap; the
  order is always the camera mutex, then the ISP lock (`cameraProcess` takes only the ISP lock), so
  it cannot deadlock. Whether this caused the freeze is not known: Lucas may have changed
  anti-flicker or the ISP mode on the stock page around then, which fits.
- **Instant wake (9008):** CamThink's `ms_mqtt_client_stop` closes the TLS connection under the
  client's own task and then waits for that task with no time-out (`portMAX_DELAY`). If the client
  task is stuck, the wake task stops with it. The wake task holds no lock anyone else needs, so this
  would not stop check-ins; it is now watched (120 s). Not changed in CamThink's client.
- **The encoder (9010):** the encode runs under `hw_mtx` with the hardware's own time-out
  (`H264ENC_HW_TIMEOUT`); `sitesentry.video` waits at most 200 ms for it; the quality restart and
  the QP ladder run inside the same lock. Two failed restarts leave the encoder failing every frame
  (no frames, no hang): now the video heartbeat restarts the camera after 60 s.
- **Lock order `hw_mtx` and `state_mtx`:** never nested (each is released before the other is
  taken), in `encProcess`, `enc_start`, `enc_stop` and the report. No inversion.
- **The clips' pre-roll (9004):** the encoder's callback waits at most 20 ms for the clip lock; the
  clip task never holds it across file or network calls; the webhook task takes it with no other
  lock held. No inversion found.
- **Reads without a lock:** `sitesentry.image` (9011) reads the ISP's state from the webhook task
  with no lock: torn numbers are possible, a hang is not.

### Memory and size

The supervisor's stack is 4 KB in PSRAM; the report and its buffers about 1 KB. Code: about 7 KB.
The whole of 9013 (recording mode about 55 KB of code, the supervisor, the white balance and the
label changes, FileX's fault tolerance about 6 KB plus its hooks across FileX) makes the App
4,161,668 bytes, 89,560 more than 9012, leaving 31,612 of its 4,193,280: the next feature of this
size will need room made (see `docs/SITESENTRY-BUILD.md`).

### Checked on the build computer

`super` (51 checks): each watched task and its limit, idle tasks not watched, a stream starting,
the clock wrapping, the bench freeze replayed (the SiteSentry task stops at 4156 s: a restart at
4337 s); (b) with the link up and down, check-ins off, the back-off (5, 15, 45 minutes, then off; a
day without the portal gives three restarts); the report written and read back, a damaged or
cleared one refused, the detail line, `last_restart` and the reset flags. Not checked without a
camera: the IWDG, the restart through the U0, NVS, ThreadX's stack marks, the tcpip probe (bench
section Y).

## The restart loop and the damaged card (9014)

**Bench, 2 Dec.** 9013 ran normally for 481 s. At 00:50:13 UTC it reported `last_restart`
`brownout` (the 1 A supply dipped), at 8 s of uptime. From then on it restarted about every 27 s:
each start sent one upload at 8 s of uptime with `last_restart` `watchdog` and `at_uptime_s` null,
then the hardware watchdog (IWDG) restarted it. The camera's web page stayed on "Loading the
SiteSentry settings...". Lucas then loaded 9012 back and moved to a 2.4 A supply: **9012 also
stopped**, 11 to 18 s after every start, **with the SD card taken out too** (`sd_status`
"missing"). In each of those starts the camera stopped right after carrying out a portal `capture`
(`count` 1) sent soon after the start (01:03:40, photo uploaded at 14 s of uptime, then silence;
01:07:03, photo at 18 s, then silence; 01:17:27 at 11 s, no photo, then silence). The same camera on
9012 took portal photos without trouble earlier that day; since then a white balance preset was
set (`set_image` `wb` `neutral`, then `office`, kept in NVS), 9013 ran, and the supply changed.
Then **the capture was ruled out too**: at about 01:24:50 the camera got one check-in at 11 s of
uptime with an empty reply (no command at all) and then went silent. So 9012 stops 10 to 18 s after
every start whatever it is sent, with no card. The same 9012 ran for about 56 minutes that morning
with instant wake connected; instant wake has reported `failed` since 00:55. Its first try after a
start is 15 s after the SiteSentry service starts (`ss_wake.h:179`), which fits the timing, so the
wake connection is now the leading suspect. The coordinator queued `set_wake` `enabled` false to
test that on the bench. With wake turned back on by the portal, 9012 (card out, a 2.4 A USB supply
that ran the camera for days) then reset about every 35 s, checking in at 8 to 11 s of uptime each
time. That fits the wake's first connect (about 20 s of uptime) stopping the processor or the
watchdog's feeder, and the IWDG firing 16 s later.

**The 00:50:13 "brownout" was most likely a plain power-on.** A clean power-on sets the brown-out
flag too (RCC_RSR 0x00e00000, `main.c:421`), and 9013 named any start with that flag a brown-out
(`ss_super.c:175`, from `ss_super_glue.c:244`). So that report says only that the camera lost power
or was power cycled at 00:50; 9014 tells them apart (`health.reset_cause`, below).

**Nothing 9013 left on the camera explains a loop on 9012** (checked because the loop survived
reflashing and unplugging):
- *The U0.* 9013 sends the U0 only what the stock `reboot` command sends (clear the wake flag, then
  reset the main processor: `ss_super_glue.c:144`, as `ss_service.c:870`), and only when the
  supervisor itself restarts the camera, which never happened on the bench (every report was the
  IWDG or a power-on). It sets no sleep mode, timer, alarm or power switch; those are only in
  CamThink's low power code (`system_service.c`), unchanged.
- *NVS.* 9013 wrote `ss_hang` and `ss_supk`. NVS keys are whole names (up to 24 characters,
  compared in full, `nvs.c`), so they cannot collide with a stock key, and 9012 never reads them.
- *Files.* The state file's `record` key and `/ssrec.json`: 9012 ignores both. `ss_image` has the
  same format in 9012 and 9013.
- *RTC backup registers, backup SRAM.* 9013 writes none (only CamThink's own RTC flag in `drtc.c`).
- *The firmware slots (OTA info).* 9013 did not change them. 9012's slot became "active" after three
  starts that reached `driver_core_init`, the stock rule; FSBL then boots it every time.
What does persist across a reflash and an unplug, and differs from the morning, is the instant wake
setting (kept in `/sitesentry.json` and sent again by the portal) and the wake server's behaviour
since 00:55.

**Steps for Lucas, keeping the AI model:**
1. In the portal, turn instant wake off for this camera and make sure the portal does not turn it
   back on (it re-sends `set_wake` by itself). The camera takes it at its first check-in (8 to 11 s),
   before the wake's first try (about 20 s).
2. Power the camera on and wait 2 minutes: it should stay up. Open its web page and load
   `ne301_App_signed_v4.3.1.9014_pkg.bin` (a firmware update keeps the AI model).
3. If it does not stay up long enough for step 2, connect the serial console and type
   `flashfile` and then `rm /sitesentry.json` (the SiteSentry settings file on the internal flash,
   wake included; the portal sends the settings again), then restart. A factory reset (button held 10 s) also clears it but clears the AI model too.
4. On 9014 this cannot loop again: a start after a crash during the wake's first connect does not
   connect at all, two crashes in a row start recovery (wake off), and a firmware that does not stay
   up rolls itself back.

### The cause

What the code proves (line numbers are 9013's, commit `3f3e127`, unless 9012's `3a9b378` is named):

1. **9013's watchdog hand-over had no slack.** Once the supervisor started, `wdgTask` stopped
   feeding the IWDG (`Custom/Hal/wdg.c:80`, set by `ss_super_glue.c:160`); only the supervisor's own
   passes fed it (`ss_super_glue.c:173`, `:207`). The supervisor starts inside the SiteSentry
   service's start (`ss_service.c:1598`), part way through start-up, while `wdgTask` still ran at
   real-time priority (`main.c:411` lowers it only afterwards). So any 16 s in which the supervisor
   made no pass restarted the camera with no report; the supervisor runs at high priority
   (`ss_super_glue.c:250`), below the camera's thread, the encoder, the U0 and the system threads
   (real-time) and the codec (high 7). On 9012 the same freeze leaves `wdgTask` feeding, so the
   camera sits frozen instead of restarting: the two builds' different symptoms.
2. **Nothing counted those restarts.** The restarts-in-a-row count is written only by the
   supervisor's own restart (`ss_super_glue.c:141`); a start after the IWDG reads it
   (`ss_super_glue.c:234`) but never adds to it. The start-up guard counts a start only when the
   power source already reads mains or solar (`ss_service.c:1122`) and is cleared by any
   `set_schedule` or `set_detect` (`ss_service.c:486`, `:498`). So a watchdog loop never ended.
3. **The supervisor's own rules did not fire** (its shortest limit is 60 s, it writes its report
   first at `ss_super_glue.c:139`, and the bench saw `at_uptime_s` null), and **the card is ruled
   out** (9012 stops with no card in). The first hypothesis, FileX's fault tolerant recovery
   blocking a task the supervisor waits on, is wrong: the supervisor waits on no task and no lock.
4. **The instant wake path could hold a task for ever, in 9012 and 9013** (the leading suspect):
   - stopping the wake client waits for the MQTT client's task with no time-out
     (`ms_mqtt_client.c:1119`, called from `ss_wake_mqtt.c:143`), and every new try stops the
     last one first (`ss_wake_glue.c:139`, `:145`);
   - that task's TLS handshake loop (`ms_network.c:465`) had no overall limit: each read waits at
     most 10 s, but a server (or a proxy, or a half-open path) that sends a byte now and then keeps
     the handshake, the client's task and so the wake task going for ever. On the build computer
     (`wakestall`, below) a server sending one byte every 4 s held the old handshake past every
     limit and the client had to be abandoned;
   - every upload and check-in asks the Wi-Fi driver for the network type
     (`device_service.c:1218`, `:1264`, through `communication_get_current_type`), and the driver
     answers only under `sl_net_mutex` with no time-out (`sl_net_netif.c:3402`), the lock a
     connect or a stuck Wi-Fi module call holds: if the Wi-Fi side stalls, uploads, check-ins and
     the web page all wait behind it.
   None of this is proven to be what stopped the bench camera (no serial log); the bench test with
   wake off will say. 9014 bounds all of it.
5. **The capture path races the ISP, in 9012 and 9013** (ruled out as the trigger on the bench by
   the empty-reply start, but a real race, fixed). A capture stops and restarts the camera's
   pipes and the sensor (`camera_stop` and `camera_start`, `camera.c:1408`, `:1359`, through
   `CMW_CAMERA_Stop` and `CMW_CAMERA_Start`, which stop and start the OS04C10 over I2C), from the
   capture's thread, under the camera mutex only. At the same time the camera's own real-time
   thread runs ST's ISP algorithms (`CMW_CAMERA_Run`, `camera.c:1487` in 9012, with no lock at
   all; `camera.c:1494` in 9013, under an ISP lock that `camera_start` and `camera_stop` never
   take). Those algorithms read the statistics of the pipe being stopped and write the sensor's
   exposure and gain over the same I2C bus; the board's I2C lock is compiled out
   (`BSP_USE_CMSIS_OS` is not defined, `BSP/STM32N6570-DK/stm32n6570_discovery_bus.c:152`). With a
   preset stored, every start goes through the 9011 white balance overlay (`camera_fill_isp_iq_scene`)
   and the ISP starts with the automatic white balance off and fixed gains. In 9013 every wait for
   the ISP lock was without a time-out (`camera.c:1494`, `:1984`), and the 9011 frame hook wrote
   its once-a-minute log line from inside the camera's real-time thread while holding that lock
   (`ss_image_glue.c:176` in 9012, then inside the lock in 9013): a thread that must never wait could
   wait for ever on the console's lock or the ISP lock.

**Not proven:** what exactly stopped the bench camera. There is no serial log from those starts,
and the card and the capture have been ruled out on the bench. The instant wake path fits the
timing best and is being tested; the ISP race and the SD driver faults are real and fixed too. 9014
bounds every wait found in these paths and, whatever the cause, stops a loop after 2 restarts and
then runs with instant wake, recording, clips, the card and a stored white balance preset off.

**The SD card.** Before the card was ruled out, the SD driver was examined too, and three faults
were found that would freeze or stop a camera on a failing card (they are fixed in 9014 as well):
the driver spins without yielding for up to 1 s per request while the card is busy
(`fx_stm32_sd_driver.c:40`); the SD error interrupt prints (`sd_file.c:217`; CamThink's own note at
`camera.c:1139` says printf in an interrupt can fault); every failing request waits 1 s with the
card's lock (`sd_file.c:222`, no time-out) and FileX's lock held, so uploads, check-ins and the web
page queue behind a dying card. FileX itself does not loop on a damaged card: on the build computer
FileX as 9013 and 9014 build it and as 9012 builds it opened and used cards with 14 kinds of damage
on FAT32 and exFAT (a chain looping, a cluster pointing to itself, cross-linked files, a folder
pointing past the end of the FAT, a looping folder or root, exFAT bitmap mismatches, a fault
tolerant log left by a cut, a log cut mid-write, a damaged log pointer or size), as the camera uses
a card: no hang and no crash in 94 cases; at worst it refuses the card.

**Settings 9013 left behind** (checked for 9012 misreading them): NVS `ss_hang` and `ss_supk` (9012
never reads them), the state file's `record` key and `/ssrec.json` (9012 reads its state file by
name and ignores the rest), the `ss_image` key (the same format in 9012 and 9013), and nothing for
FileX (its fault tolerance lives on the card). None is misread.

### The fix

**The watchdog (never during start-up or a long legitimate job).** `wdgTask` keeps running and feeds
the IWDG by the supervisor's rule (`ss_wdg_feed_ok`): as stock for the first 2 minutes of uptime,
then while the supervisor has completed a pass in the last 30 s. The supervisor also feeds it on each
good pass, and once more as it starts a restart (so the report, NVS and the U0 get the full 16 s).
If the supervisor stops, the IWDG fires 30 to 46 s later instead of 16. A card being opened (with
its fault tolerant log replayed), formatted, or its recordings index replayed is "card work": tasks
waiting on the card are not judged while it runs, for at most 5 minutes (`ss_sup_card`), and their
wait counts as progress up to its end. The card's own work runs in the SD task (low priority) and
the recorder's writer (low priority 2), never in a task anything else waits for.

**Instant wake and the network (the leading suspect).**
- The TLS layer (`ms_network.c`, used by the wake, MQTT and the other TLS clients) ends a whole
  handshake within 30 s however the server paces it (`MS_NETWORK_HANDSHAKE_MAX_MS`).
- Stopping the wake client waits at most 45 s for its task (`ms_mqtt_client_stop_wait`, new; the
  stock `ms_mqtt_client_stop` is unchanged for the stock MQTT service). If the task has still not
  stopped, the client is left to it (a little memory) and the wake task carries on.
- The wake task shares no lock with check-ins or the web server (its own lock is never held across a
  network call); the supervisor still watches it (120 s).
- A question to the Wi-Fi driver (state, info), which every upload, check-in and the web page asks,
  waits at most 2 s for `sl_net_mutex` and otherwise answers busy (the network type then reads as
  not known for that upload); changes (connect, scan) wait as before.
- In recovery instant wake is off ("off while the camera recovers after restarting in a loop"), so a
  camera whose wake connection is what kills it recovers, checks in and can be updated.

**Every start says why it happened.** `health.reset_cause` on every upload: `power_on`, `brownout`
(the brown-out flag without the power-on flag), `watchdog`, `lockup`, `software`, `low_power` or
`reset_pin` (the U0's reset, as `reboot`), with the raw `reset_flags`. `last_restart` uses the same
rule, so a power-on is no longer reported as a brown-out. `health.supply_mv` is the voltage the
battery input reads now, and `supply_min_mv` the lowest seen since the start (every 2 s). On a
camera powered through the battery module's input (as the bench camera is, USB through the battery
socket) that is the supply; with batteries fitted it is the battery.

**Instant wake after a crash.** The first connect of each start is marked in NVS (`ss_wakeb`)
until it settles. A start after a watchdog or fault restart that finds the mark does not connect at
all that start (`wake_reason` "off for this start: the camera restarted while connecting instant
wake last time"), so one crash costs one restart, not a loop.

**Automatic rollback.** CamThink's FSBL already rolls back: a slot waiting for verification is
counted at every start (`check_and_select_boot_slot`, `upgrade_manager.c`, run by FSBL `boot.c:115`)
and after 3 starts (`MAX_BOOT_TRY`) it is marked unbootable and the other slot is booted, if that one
is bootable; if not, the same slot keeps booting (FSBL ignores the result), so it cannot brick. But
the App counted its slot good a few seconds into every start (`set_slot_boot_success` at the end of
`driver_core_init`, `driver_core.c:90`): three starts made any firmware "active", so one that dies
10 to 60 s after starting never rolled back. 9014 removes that call. Its slot is confirmed
(`confirm_active_slot`, new) only when the camera has proven healthy, checked once a second from
the main loop (`ss_super_slot_step`):
- 10 minutes up with an upload or check-in answered, or 30 minutes up without (no network), never
  in recovery and only while the supervisor is passing; or
- a start that ends in a planned sleep (a battery camera's normal cycle), so wakes never roll back.
So a new firmware that cannot stay up 10 minutes rolls back by itself on its fourth start. A single
power cut, or two, before it confirms does not roll it back; three starts in a row that each end
within 10 minutes (power cuts included) do. Once confirmed, it is never rolled back. After a
rollback the older firmware, if it is 9014 or later, reports it once as `last_restart`
`{ "reason": "rolled_back", "from_version", "to_version", "cause", ... }` (NVS `ss_rbv` keeps
which one it reported). A rollback to 9012 or 9013 is not reported (they do not know how). FSBL is
not changed.

**The capture and the ISP.** The ISP lock is now also taken by the
camera's start and stop and by the pipe start and stop commands (a capture's restart), as well as by
the hot-swap and the camera's thread (`camera.c`), always after the camera mutex, so ST's algorithms
never run while a pipe or the sensor is being stopped or started. Every wait for it is bounded: the
camera's thread waits at most 200 ms and otherwise skips that frame's algorithms (the next frame
runs them); a start or stop waits at most 2 s and then goes ahead (counted,
`camera_isp_lock_missed`); a hot-swap waits at most 2 s and then says busy. The once-a-minute image
log line is written after the lock is let go. A capture runs in the SiteSentry task, which the
supervisor watches (180 s): a capture that never ends restarts the camera with a report naming it,
and two in a row start recovery. In recovery a stored white balance preset is not used (the
tuning's automatic white balance is, the setting is kept) until the camera has run 10 minutes
cleanly; it is put back by a hot-swap when recovery ends.

**Restart loop protection.** Every start, before the card is opened, works out why the last start
ended (the supervisor's report, else the reset flags) and keeps a count in NVS (`ss_loop`, one
byte; NVS keeps it through the IWDG, brown-outs and power cuts). Watchdog, lock-up and supervisor
restarts add one; a brown-out, a power cut, the reset pin, `reboot` and a firmware update change
nothing. **After 2 in a row the camera starts in recovery:**
- the IWDG is fed as before 9013 and the supervisor judges nothing;
- the SD card is not opened, recording, clips and instant wake are off, and a stored white balance
  preset is not used;
- detect mode, uploads, check-ins and the web page work, so a firmware update can be loaded;
- every upload says so (`sitesentry.recovery`, and `last_restart` gains `restarts_in_row` and
  `recovery`; see `docs/PORTAL-CHANGES.md` section 23);
- after 10 minutes without a restart it ends on its own (the card is opened, recording and clips
  come back) and the count steps down to 1; another 10 minutes and it is 0. A fault soon after
  recovery ends goes straight back into recovery, so a camera that keeps failing restarts at most
  about once every 11 minutes, never every 27 s.

The start-up guard (`safe_mode`) now also counts every start that followed a watchdog, lock-up or
supervisor restart, whatever the power source reads that early. Neither it nor recovery turns
check-ins off (see "Safe mode left the bench camera silent" below).

**Safe mode left the bench camera silent (field finding, 2 Dec).** After the loop, the bench camera
(back on 9012) was left in the start-up guard's safe mode by the 9013 restarts plus Lucas's power
cycles. In safe mode 9012 and 9013 forced regular check-ins off (`checkin_wanted` needed
`!guard_tripped`, `ss_service.c` `checkin_step`, and `ss_checkin_due` returned false for
`guard_tripped`, `ss_checkin.c`), so the camera checked in once at start-up and then went silent to
the portal for good, while its web page and live view kept working. Staff saw it as "frozen". The
guard's count was also kept in `/sitesentry.json` across a firmware change, so a count left by
9013's loop could carry over. 9014:
- **Safe mode and recovery never turn check-ins off.** `ss_checkin_due` has no safe mode input any
  more; check-ins carry on at the normal interval (10 s on mains by default). Only detect mode,
  Recording mode, clips and instant wake are off.
- **It is reported in every upload and check-in**: `sitesentry.safe_mode` (true or false),
  `guard_starts`, `safe_mode_reason` (`unstable_starts` for the start-up guard, `restart_loop` for
  recovery, null when off) and `safe_mode_detail` (a plain sentence). See `docs/PORTAL-CHANGES.md`
  section 25.
- **It ends by itself**: once the start has stayed up 10 minutes, safe mode is over for that start
  (detect, recording and clips come back) and the count goes to 0, with no restart and no portal
  command. `set_detect` or `set_schedule` still end it at once.
- **A new firmware starts with a clean count**: the state file now says which firmware wrote it
  (`"fw"`). At the first start of a different version (or of 9014 over 9013 or 9012, which did not
  write it) the count is set to 0 and saved, so a count left by 9013 cannot trap a camera after the
  update. The other state 9013 left (NVS `ss_hang` and `ss_supk`, a one-off report) is read once and
  cannot hold a camera back; nothing else 9013 kept is used by 9014.
- **For Lucas**: if a camera on 9012 is in this state now, loading 9014 from its web page ends it at
  the first start; until then, sending detect mode again from the portal (or one press of "Check in
  now" followed by turning detect off and on) ends it for that start.

**The card's guard** (`Custom/Hal/sd_guard.c`, used by `sd_file.c` and the driver):
- the busy wait yields every millisecond, and its time-out counts against the card;
- the error interrupt no longer prints: it notes the error and ends the wait at once with an error;
- after 8 failed requests in a row the card counts as dead and every later request fails at once,
  so a card that stops answering costs at most about 8 s in all, not 1 s per sector for ever;
- the card is marked in NVS (`sd_state`) while it is opened; a start that finds the mark (the last
  one was cut during the open) leaves the card alone;
- if the supervisor restarts the camera while a card operation has held the card more than 20 s,
  the card is left alone at the next start;
- the health report and the web page never wait more than 2 s for a card another task holds;
- a card left alone is reported as `sitesentry.sd` `status` `error` with a plain `reason`, on every
  camera (not only in Recording mode). Taking it out and putting it back **while the camera is
  on**, or a format, tries it again (corrected in 9016: with the camera off the mark stays, so a
  card re-seated with the power off is still left alone; see "Formatting the SD card (9016)"). Without the card, photos are kept on the camera's flash as stock does, check-ins carry on
  and the web page works.

**Brown-out.** Still reported (`last_restart` `brownout`), and not counted as a loop. A brown-out
during a card write is finished or undone by FileX's fault tolerance when the card is next opened,
in the SD task, under the 2 minute start-up feed and the card's 5 minute grace, with nothing
waiting for it (the card is only used once it is open). If the camera restarts during that open,
the card is left alone next time and reported.

**For Lucas:** load 9014 (card in or out). If the camera ever restarts in a loop again it settles in
recovery within a minute and can be updated from its web page. If the card is reported `error`,
format it as exFAT on a computer (or with `sdformat` on the serial console) and put it back.

### Memory and size

About 9 KB more code than 9013 (about 21 KB left); no new buffers (the counts and marks are a few bytes; NVS gains
`ss_loop` and `sd_state`, one byte each). See `docs/SITESENTRY-BUILD.md` for the exact size.

### Checked on the build computer

- `super` (81 checks, 30 new): the 2 Dec loop replayed on a simulated clock with a simulated IWDG
  (16 s), `wdgTask`, the supervisor and a long card job after the cut holding the supervisor: 9013's
  rule gives a restart every 26 s for ever (138 in an hour); 9014's gives none for a 20 s or 100 s
  hold, none for a 20 s hold after start-up, and for a supervisor that never passes again 2
  restarts, then recovery, then at most one restart every 10 minutes and more; the IWDG still fires
  within 46 s when the supervisor stops after start-up; the feed rule; the card's grace and its 5
  minute limit; the count kept in NVS (each kind of restart, recovery at 2, the step down) and
  `sitesentry.recovery`.
- `super9013`: the same checks with 9013's rule must fail, and do (9 of them): the loop is reproduced.
- `cardfault` (110 checks): the damaged cards above, each used in a child process with a time limit,
  with FileX as 9013 and 9014 build it and as 9012 builds it (cards with a fault tolerant log made
  by the first, opened by the second); the guard's rules; and a card that stops answering part way:
  100 uses cost 102 to 152 s of time-outs as stock, 8 s with the guard.
- `imagesites`: the white balance overlay is still only in `camera_fill_isp_iq_scene`.
- `wakestall` (8 checks): the camera's own MQTT client, TLS layer and wake code against a server
  that accepts and says nothing (failed after 10.5 s), and one that sends a byte every 4 s (failed
  after 30.3 s, the handshake's limit); a stop during the stalled try returns in 8 and 28 s, and no
  client is left behind. With the old TLS layer the trickling server held the handshake until the
  45 s stop limit gave up on the client (and the stock stop would have waited for ever).
- `wakee2e` against mosquitto and NanoMQ, as before (the wake still connects, refuses and recovers).
- `checkin` (91 checks, safe mode ones new): three unstable starts trip safe mode, and over the next 10 minutes
  a camera in safe mode still checks in every 10 s (9013 sent one and then none); the reason and
  sentence; safe mode ends after 10 clean minutes and the count goes to 0; a battery camera's wakes
  are not counted; a count saved by another firmware (or by 9013 and before, which wrote no version)
  is cleared at the first start, and the same build keeps it.
- `slot` (49 checks): CamThink's own `upgrade_manager.c` (the file FSBL is built from) on a
  simulated flash: an update that dies at 60 s rolls back on its fourth start and the old firmware
  sees it (`rolled_back`, both versions); under the stock rule the same firmware was never rolled
  back; a healthy update confirms and stays; one or two power cuts before it confirms do not roll
  it back; a battery camera confirms at its first planned sleep; with no other slot the same slot
  keeps booting; the confirmation rule; the reset cause for each set of flags (a power-on is not a
  brown-out).
- Not checked without a camera: the IWDG itself, the ISP, DCMIPP and sensor (the capture race cannot
  be run on a computer), the SD hardware, NVS.

## The service that hung from the start (9015)

**Bench, 2 Dec.** 9014 was loaded on the bench camera at about 13:26. From its first start the
SiteSentry service sent no photo and no check-in, and the SiteSentry tab of the camera's web page
stayed on "Loading the SiteSentry settings..." (the settings GET never answered). The log export
showed the first check-in's push to the portal starting at about 13:26:47 and not finishing for 180
s, while the SiteSentry task itself kept looping. The supervisor then restarted the camera
(`task_stalled`, webhook), its report line cut short in the log. After three starts that did not
confirm the slot, FSBL rolled back to 9012, which started in safe mode at 13:31:31 (9014 had left
the start-up guard's count at 3 in the state file), sent no check-in, kept the settings tab hanging
and was restarted by the IWDG at 13:43:15 (`RSR=0x04400000 PINRST IWDGRST`). Since that restart 9012
has checked in every 10 s. Lucas did not power cycle it. Earlier starts on 9014 had also ended in an
IWDG reset 24 to 35 s after a start.

### What is proven and what is not

Proven from the code (line numbers are 9014's, commit `3c70b41`, unless 9015 is named):

1. **9014 did not restart quickly for a SiteSentry task that hangs from the start.** The "no
   check-in" rule is armed only by `checkin_wanted`, which is set inside `checkin_step`
   (`ss_service.c:1055`, read by `ss_service_checkins_on`, `:1320`); a task that never reaches its
   first check-in never arms it. Each task's limit was scaled by the restart count (`ss_super.c:33`),
   so a third start waited four times as long. In recovery nothing was judged at all
   (`ss_super_glue.c:277`). And the slot was confirmed after 30 minutes up whatever the SiteSentry
   task was doing (`ss_super.c:294`), so a hung firmware could still be kept.
2. **The 9012 safe mode after the rollback came from 9014.** 9014 wrote `guard_starts` 3 to
   `/sitesentry.json`; 9012 reads the same key and at 3 turns check-ins off.
3. **The supervisor's report line was cut short by the log, not by the supervisor.** Every log line
   is cut at 256 bytes (`Custom/Core/Log/debug.c:85`, `:977`), and the log writer runs at low
   priority, so the last lines before a restart can be lost.
4. **Who starts the IWDG, and its period.** FSBL starts it on every start, whatever path follows
   (`FSBL/Core/Src/main.c:102`; prescaler 256, reload 2048, `FSBL/Core/Src/iwdg.c:41`, `:43`: about
   16.4 s) and refreshes it once before jumping to the App (`main.c:130`). It cannot be stopped. In
   the App only `wdgTask` refreshes it, once a second (`Custom/Hal/wdg.c:92`), at real-time priority
   until start-up ends and then at normal priority (`Appli/Core/Src/main.c:411`). The processor's
   fault handlers print and then spin, so a fault also ends in an IWDG reset about 16 s later. A
   reset 24 to 35 s after a start therefore means `wdgTask` stopped running about 8 to 19 s into
   the start: something at normal priority or above ran without stopping, the scheduler or the
   interrupts stopped, or the processor faulted.
5. **The camera's web server is one task at real-time priority** (`Custom/Services/Web/web_server.c:66`).
   One handler that waits blocks every page. On 9012, 9013 and 9014 the settings GET waited for the
   SiteSentry lock with no time limit (`ss_service.c:183`, `osWaitForever`, taken at `:1712`) and also
   read the power hardware. So while the SiteSentry task held its lock (for example through a stalled
   upload build) the settings tab hung, and every other page with it. The page does not poll: it
   loads once, and after "Check in now" reloads at 3 s and 10 s. Requests time out in the browser
   after 30 s (`Web/src/services/request.ts:134`); each "Try again" adds one more request behind the
   blocked one, so requests do not pile up by themselves.

Not proven: **where the 13:26:47 push stalled, what held the SiteSentry lock, and what kept `wdgTask`
from running in the 24 to 35 s resets and at 13:43:15.** The logs end before the answer (the log
writer is starved first). 9015 names each one:

- The supervisor's report now says where the stalled task was and for how long, who held the
  SiteSentry lock and when the SiteSentry task last passed: `at "http: waiting for the answer" for
  170 s; SiteSentry lock held by ss_task; SiteSentry task last passed 2 s before`. It is logged in
  pieces of 180 characters or fewer (`SiteSentry supervisor: ...`), and the restart waits up to 2 s
  for the log to be written.
- The settings API answers 503 within 2 s with `SiteSentry is busy (settings page): its lock
  is held by X; the SiteSentry task is at "Y" for N s`, and logs the same line.
- **The watchdog breadcrumb.** A 1 s timer (highest priority) notes in the RTC backup registers
  (`TAMP BKP20R` to `BKP31R`, which survive the IWDG) when `wdgTask` last ran, when the supervisor
  last passed, and, when `wdgTask` is more than 2 s late, the name and priority of the task that is
  running instead. The fault handlers add the fault kind, CFSR, PC and LR. After an IWDG or lockup
  restart the next start logs `SiteSentry watchdog breadcrumb: before the restart: up N s; wdgTask
  last ran at X s, the supervisor last passed at Y s; ...` and sends it as
  `last_restart.breadcrumb`. Either a task ("wdgTask kept from running for N s while `<name>` (priority P) was
  ready above it"), a fault ("a bus fault stopped the processor in `<name>` at pc 0x..., lr 0x...,
  cfsr 0x...") or "no task was seen above wdgTask: interrupts or the scheduler stopped" is the proof
  that is missing now.

### The fix

- **The supervisor judges a task that has never passed at the plain limit** (not scaled by the
  restart count), so a SiteSentry task that hangs from its first pass is restarted within its normal
  limit (`ss_sup_task_limit_ms`, 9015 `ss_super.c:64`).
- **New rule: check-ins due but not attempted** (`checkin_not_attempted`). The SiteSentry task
  publishes whether check-ins are expected (from the settings it holds, before its first check-in)
  and stamps each attempt just before the push. When check-ins have been expected, with the link up,
  for 2 x max(interval, 300 s) + 120 s (12 minutes at a 10 s interval) and none was attempted, the
  camera restarts (`ss_sup_attempt_late_ms`, 9015 `ss_super.c:97`). This catches a task that loops
  but never reaches its check-in, which the "no answer" rule cannot.
- **Recovery is judged too.** In recovery the SiteSentry task and the attempt rule are judged at
  twice their limits (`ss_sup_check_recovery`); before, recovery fed the watchdog whatever happened.
- **The slot is never confirmed while the SiteSentry task is not passing** (it must have passed and
  be idle 60 s or less) **or while due check-ins are not being attempted**, and never on time alone
  when check-ins are expected but none was answered (`ss_slot_confirm_due`, 9015 `ss_super.c:359`).
  So a firmware that hangs like 9014 keeps restarting unconfirmed, and FSBL rolls it back after
  three starts.
- **Bounded locks.** Web handlers wait at most 2 s for the SiteSentry lock and the recorder's lock,
  then answer 503 with the busy text (the page shows "Could not load the SiteSentry settings." with
  Try again; the detail is at `/api/v1/sitesentry/settings`). The upload build waits at most 5 s and,
  if busy, sends `sitesentry_busy` and no SiteSentry block. The settings GET and the clips setting
  use the last power reading instead of reading the hardware. Every `osWaitForever` and open-ended
  loop added in 9013 and 9014 was checked. The recorder's status, settings and upload calls now wait
  at most 2 s; the waits left without a limit are taken only by the recorder's own writer and upload
  threads, which the supervisor watches. Other callers of the supervisor's start-up decision now wait
  at most 3 s. Older waits kept as they were: the upload's handling of the portal's answer (acks and
  commands, from patch 2) still waits for the SiteSentry lock, because skipping it could act on a
  command twice; it runs on the upload thread, which the supervisor watches, and its report names
  the place ("acting on the answer").
- **Immune to what an older build left behind, and cleaning it up.**
  - The start-up guard's count is now `guard_n`; 9015 writes `guard_starts` 0 beside it, so an older
    build (9012 to 9014) that is rolled back to reads 0 and does not start in safe mode.
  - The first start of a new firmware clears the supervisor's NVS counts (`ss_supk`, `ss_loop`) and
    any saved hang report (`ss_fwv` records the version).
  - A saved hang report from 9013 or 9014 (version 1) is ignored.
- **Note for a rollback from 9015 to 9014:** `ss_loop` is shared, so 9014 may start in recovery;
  recovery keeps check-ins on.

### "upload: flash record cap reached (32/32)"

With no SD card, captures are kept on the camera's internal flash, at most 32 records
(`upload_coordinator.c:1493`). When the 32nd is reached each new capture first deletes the oldest,
sent ones first, then local, failed and only then unsent (`upload_coordinator.c:3442`, `:1757`), within a
time limit. So the line is normal on a camera with no card that has taken 32 photos: it says the
store is full and the oldest sent photo is being dropped. It matters only if all 32 are unsent (the
portal unreachable for a long time); then the oldest unsent one is lost. It did not cause the hang.

### Memory and size

About 8 KB more code than 9014 (about 13 KB left). The breadcrumb uses 12 RTC backup registers and a
1 s timer; the hang report gains 40 bytes in NVS. See `docs/SITESENTRY-BUILD.md`.

### Checked on the build computer

- `super` (110 checks, 29 new): the hang from the start replayed on a simulated clock: 9015 restarts
  a SiteSentry task that never passes at its plain limit, restarts a task that loops but never
  attempts a due check-in within 12 minutes, judges recovery, and the IWDG still fires; the attempt
  rule's limits and the link; the report's new fields and wording; the breadcrumb's words and its
  round trip through the registers.
- `super9014`: the same checks with 9014's rules must fail, and do (7 of them): the hang is
  reproduced. `super9013` still fails 9.
- `slot` (56 checks): the slot is never confirmed while the SiteSentry task is not passing or due
  check-ins are not attempted; a hung update rolls back on its fourth start.
- Every other suite as before: check-ins, damaged cards (card out, good card and damaged card), the
  wake against mosquitto and NanoMQ, recording, clips, TLS.
- Not checked without a camera: the IWDG itself, the RTC backup registers, the real cause of the
  stall.

**For Lucas:** load `ne301_App_signed_v4.3.1.9015_pkg.bin` from the camera's web page. If the
SiteSentry tab shows "Could not load the SiteSentry settings.", or the camera restarts by itself,
export the log and send it: the lines starting `SiteSentry supervisor:`, `SiteSentry is busy` and
`SiteSentry watchdog breadcrumb:` name the cause.

## Formatting the SD card (9016)

**Bench, 2 Dec.** 9015 ran 18 minutes clean with no card. Lucas then put back the 128 GB card that
was in the camera during the 9013 loop. The camera stays up and checks in, `health.sd_status` says
`"error"`, and no `sitesentry.sd` is sent (Recording mode was never set), so the portal cannot say
why. Lucas has no card reader and no serial cable, so he cannot format it. 9016 adds a format the
portal (or an installer on the camera's own page) can start, and sends the card's state on every
upload.

### Why this card is "error" now (from 9015's code, commit `68437d0`)

`health.sd_status` is `error` when the card's mode is "unknown" (the open failed) or when the card
is open but its size could not be read (`ss_health.c:234`). 9015 sends `sitesentry.sd` whenever the
card's guard has a reason (`ss_rec_glue.c:1090`, used at `ss_service.c:1468`). So "error" with no
`sitesentry.sd` means the guard had **no** reason. That rules out:

- **The NVS "left alone" mark.** A card left alone at start-up is never opened, so its mode stays
  "unplugged" (`sd_file.c:1610`) and health says `missing`, not `error` (`ss_health.c:229`); the
  guard's reason would also have sent `sitesentry.sd`. The start-up log says `SD card left alone:
  <reason>` (`sd_file.c:1623`) when this happens.
- **A card that stopped answering** (8 failures in a row): it sets a reason too.

What fits, most likely first:

1. **The card opened but was held by another task** at every upload: the size read gives up after
   2 s (`sd_file.c:1851`), health says `error`, the guard has no reason. A card damaged by the 9013
   cuts that answers some reads slowly or with retries (each block waits up to 1 s; fewer than 8
   failures in a row never mark it dead) fits this. Its free space unreadable (`sd_file.c:1856`) is
   the same picture and is much less likely for exFAT.
2. **The open failed** (`sd_init error 0xNN` in the log, `sd_file.c:1633` or `:1674`) and the
   guard's reason was then cleared by a "card taken out" pass (`sd_file.c:1697`) while the
   contacts bounced as the card went in, leaving the mode "unknown" with no reason.

The log tells them apart: `sd_init error 0xNN` means the mount failed (the code says how: for
example `0x02`, not a FAT or exFAT file system); `SD card left alone: ...` means the NVS mark; neither
means case 1. From 9016 the camera also logs `SiteSentry: SD card <status>: <reason>` whenever the
state changes, and `sitesentry.sd` says which (`busy`, or `error` with "the SD card is in the slot but
could not be read; format it", or "the SD card opened, but its free space could not be read; format
it"). A format clears every one of these.

**Would 9015 have tried it again after re-seating?** Yes, **if the camera was on**: taking the card
out clears the guard and its NVS mark (`sd_file.c:1697`, `:1710`) and putting it in opens it again
(`sd_file.c:1666`). **With the camera off** an NVS mark stays (`sd_guard_boot` keeps it), so a card
re-seated with the power off is still left alone; a card whose open simply failed has no mark and is
tried again at every start. The 9014 section said re-seating always tries again; that is corrected.

### The format

- **Command `format_sd`** (`{ "id", "type": "format_sd" }`, no fields) and **`POST
  /api/v1/sitesentry/sd/format`** on the camera (signed in). Both only ask; neither formats in the
  reply path or the web task. Refused at once, with a plain reason, when: there is no card, a format
  is already running, a recording upload is running, or the camera is in recovery.
- **The worker is the recorder's writer task** (`ss_rec_glue.c`, `run_format`), the task that
  already uses the card. It stops any recording in progress, then calls `sd_format_guarded`
  (`sd_file.c`), which:
  - waits at most 10 s for the card's lock, then holds it for the whole format, so no other task
    touches the card while it is closed and rewritten;
  - gives the card a fresh start in the guard (the "left alone" mark and the failure count
    cleared) and writes the new NVS mark `SD_STATE_FORMATTING` (4);
  - tells the supervisor the card is busy (its grace for card work);
  - reads the card's size, starting the card first when it was never opened since start-up (stock
    read a size of 0 for such a card and the format could not work);
  - formats exFAT (as stock: one FAT, 128 KB clusters), opens it, tells the recorder it is a new
    file system, and clears the mark.
  On a failure the card is left alone until it is taken out or formatted again, with "the SD card
  could not be formatted; replace it".
- **Its result** reaches the portal as the command's ack, or `failed_command_ids` with `the card does
  not answer`, `format failed 0xNN`, `formatted, but it could not be opened 0xNN` or `busy: the card
  is in use, try again`. The SiteSentry task records it when the worker is done (`format_step`).
  The same command sent again while it runs is ignored.
- **A restart during the format.** The NVS mark makes the next start leave the card alone with "the
  camera restarted while formatting the SD card, so it is left alone; format it again". The command's
  id is kept in NVS (`ss_fmtid`) while the format runs, so after the restart the command fails with
  `the camera restarted during the format; card left alone` (also when the portal sends it again),
  instead of formatting again by itself. A new `format_sd` tries again.
- **Supervised.** A format running more than 10 minutes makes the supervisor restart the camera
  (`task_stalled`, where "SD card format"); the card is then left alone as above. The writer task
  holds nothing the rest of the camera needs, so check-ins, photos (to flash) and the web page carry
  on during a format.
- **Recordings.** The recorder's index is emptied. Rather than list every old recording in
  `recordings_gone` (a damaged card's index often cannot be read), uploads carry
  `"recordings_reset": true` until one with it is answered 2xx; the flag is kept in NVS
  (`ss_recrst`) across a restart. The portal marks every recording of the camera gone.
- **`sitesentry.sd` on every upload and check-in**, card or not: `status` (adds `formatting` and
  `busy`), `reason`, `size_mb`, `free_mb`, `fs` (also with Recording mode off), and `format` after a
  format. `record_mode` is always sent too. See `docs/PORTAL-CHANGES.md` section 27.
- **The camera's page**: the SiteSentry tab of Capture settings shows the SD card's state and a
  "Format SD card" button with a confirmation ("Everything on it is deleted"). Web package
  1.5.0.9006.

### Memory and size

About 5.5 KB more code than 9015; **8,228 bytes are left** in the App. No new buffers (the format's
state is about 140 bytes in PSRAM; NVS gains `ss_fmtid`, 64 bytes, and `ss_recrst`, one byte). The
web package grew 529 bytes (the slot holds 1 MB). See `docs/SITESENTRY-BUILD.md`.

### Checked on the build computer

- `sdfmt` (76 checks, new): `format_sd` parses (extra fields ignored); every refusal and its wording
  (all fit the 63 character reason); queued, running, done and collected once; the same command again
  ignored while it runs, another refused; from the web page; each result in plain words; the guard's
  fresh start (a dead card is alive again); the format mark across a restart (the card left alone,
  the reason kept at every start, the command failed with the cut reason, a new command taken); the
  supervisor's 10 minute limit; the index emptied (nothing listed, no span) and `recordings_reset`
  kept until an upload with it is answered; every branch of what `sitesentry.sd` says.
- `proto` (122 checks): `format_sd` is now a known command (it was the example of an unknown one).
- The web page's SD card line and confirmation (`Web/src/test/sitesentry.test.ts`, 6 new checks).
- Every other suite as before, all passing.
- Not checked without a camera: the format on the real card, the card's lock, the NVS marks.

**For Lucas:** load `ne301_App_signed_v4.3.1.9016_pkg.bin` and then `ne301_Web_v1.5.0.9006_pkg.bin`
from the camera's web page. Then either press "Format SD card" on the SiteSentry tab of Capture
settings, or let the portal send `format_sd`. It takes under a minute; the tab then says "The SD card
is working" with its size. If it fails, the tab and the portal give the reason; "the card does not
answer" or "format failed" means the card should be replaced.

## The web server fault after 9016 (9017)

**Bench, 2 Dec, 15:30 to 15:33 (AEDT).** 9016 was loaded with the SiteSentry tab open in Lucas's
browser. Each of its starts ended about 14 s in: a hard fault in the `web_server` task at pc
`0x90191506`, then a watchdog restart. After three starts FSBL went back to 9015, which faulted the
same way (pc `0x901904ee`, about 11 s in) twice, entered recovery, and has stayed up since.

### What is proven

- **Where.** Both pcs are the same instruction in `osMutexAcquire`,
  `Middlewares/ST/cmsis_rtos_threadx/cmsis_os2.c:2775`: `ldr r3,[r3,#0]`, the read of
  `mutex_ptr->tx_mutex_id` in `(mutex_id == NULL) || (mutex_ptr->tx_mutex_id != TX_MUTEX_ID)`.
  CFSR `0x00008200` is a precise bus fault with a valid fault address. So a web request passed
  `osMutexAcquire` a non-NULL lock pointer that does not point at memory.
- **The addresses are valid.** The pcs were decoded with `addr2line` and `objdump` against the
  exact builds: 9016's ELF gives the released `ne301_App.bin` (sha256 `383d07e3...`). 9015 was
  rebuilt at `68437d0`. Its `.bin` equals the release byte for byte, except for one 8 character
  `__TIME__` string; with that string patched, the sha256 is exactly the release's (`46dc08cc...`).
- **The caller was lost.** 9016 logged the breadcrumb in 180 character pieces. With the log's own
  prefix, the first piece passed the 256 byte line limit (`debug.c`), and the lr was cut off.
- **The "restart count was not read within 3000 ms" warnings** (310 since 9015 was loaded) are a
  separate bug in `decide()` (`ss_super_glue.c`). It took its turn with
  `__atomic_exchange_n(&g_decided, 1)`, which wrote 1 over "done" (2). So every later call waited
  3 s, logged the warning, and left 1 behind for the next caller. 9014 waited for ever at the same
  place.

### The likely cause (the caller is not yet proven)

The settings page (`GET /api/v1/sitesentry/settings`, read by an open tab, which reconnects as soon
as the web server is up after a restart) takes these locks:
- the SiteSentry lock;
- the live video, instant wake and SD card locks;
- the clips lock (`ss_clip_status_json`);
- the recorder's two locks (`ss_rec_status_json`).

All of them but the last three are in SRAM `.bss`, which is zeroed at every start, so they are
either NULL (refused safely) or made by `osMutexNew`. The clips and recorder locks were kept in
`g_clip` and `g_rec`, which live in PSRAM. The PSRAM section (`.psram_section (NOLOAD)` in
`Appli/STM32N657L0HXQ_LRUN.ld`) is never zeroed, so until `ss_clip_start` and `ss_rec_start` run,
those structures hold whatever was there before: the last start's bytes, another build's, or noise.

- `ss_clip_status_json` took the clips lock with no check that clips had started. A request that
  arrived before `ss_clip_start` used whatever pointer PSRAM held.
- `ss_rec_start` and `ss_clip_start` began with `if (started) return;`, reading "started" from
  PSRAM before they cleared it. A start that found it set skipped its init and kept the old lock
  pointer.

This is the only way we found for the SiteSentry page's requests to reach `osMutexAcquire` with a
pointer that is not a lock. It fits the timing: the tab's request lands seconds into a start, and
whether it lands before the SiteSentry service starts depends on timing. The lr that would name the
exact lock was lost, so this is not proven. 9017 removes this path and records the full registers
next time.

### Why 9015 is up now: not recovery alone

The 9015 start at 15:32:34 was already in recovery (its log says "instant wake not connected: off
while the camera recovers") and still faulted about 12 s in. The start at 15:33:03 was in recovery
too and stayed up. So recovery is not what stopped the fault. The most likely reason is timing: the
tab's request arrived after the SiteSentry service had started. That fits the cause above but is not
proven. In 9017 the fault restart itself counts toward recovery, and the start after a fault in
`web_server` closes the SiteSentry endpoints (below).

### What 9017 changes

- **Stale PSRAM is never trusted.** Whether clips and the recorder have started, and their three
  locks, now live in SRAM (`s_clip_started`, `s_clip_mx`, `s_rec_started`, `s_qmx`, `s_ixmx`),
  zeroed at every start. `g_clip` and `g_rec` are only read after their start has cleared them, and
  every entry point checks the SRAM flag first (`ss_clip_status_json`, `ss_clip_set_standby` and
  `ss_rec_sd_status` did not check before). A start after a warm restart now always runs its init.
- **A bad lock pointer is refused, not followed.** `osMutexAcquire` and `osMutexRelease` refuse a
  pointer that is not 4 byte aligned or not in RAM (AXI SRAM, DTCM, PSRAM). They answer
  `osErrorParameter` and keep the first one's pointer and caller. The supervisor logs `SiteSentry:
  N locks refused, pointer not in RAM; first 0x... from 0x...`, and every upload carries
  `sitesentry.bad_lock` while the count is above 0. Any module's bad lock now shows up this way
  instead of stopping the camera.
- **Fault handlers restart at once.** The hard, memory, bus and secure fault handlers and NMI write
  the breadcrumb, then call `NVIC_SystemReset`. They no longer spin for 16 s until the watchdog.
  The console frame dump is gone: it printed through the console, which can itself wait.
- **The full breadcrumb.** Besides pc, lr and cfsr, it now keeps:
  - `hfsr`, `bfar` and `mmfar`;
  - the stacked `r0` to `r3` and `r12` (the lock pointer is in r0).

  It fills 20 words: `TAMP BKP20R` to `BKP31R` as before, plus `BKP12R` to `BKP19R`. It is logged
  in lines of at most 100 characters, cut at "; ", each starting `SiteSentry breadcrumb:`. It is
  sent whole in `last_restart.breadcrumb` (and appended to `detail`).
- **A fault restart is reported as a fault and counts toward recovery.** The restart after a fault
  is a software reset, so the breadcrumb (not the reset flags) says what happened:
  `last_restart.reason` is the new `"fault"`. Two in a row put the camera in recovery, as two
  watchdog restarts do.
- **A fault in the web server closes the SiteSentry web endpoints for one start.** When the last
  start ended with a fault in `web_server`, `GET` and `POST /api/v1/sitesentry/settings`,
  `/sitesentry/checkin` and `/sitesentry/sd/format` answer error code 503 (in the usual envelope,
  HTTP 200) with "The camera restarted after a fault in its web server, so the SiteSentry settings
  are closed until the camera restarts again. The camera itself is running." The log says so at the
  start. `last_restart.web_closed` is true. So a tab left open cannot fault the camera again and
  again.
- **`decide()` once per start.** The first caller moves 0 to 1 with a compare and exchange (it no
  longer writes over "done"), and a caller after it is done returns at once (`ss_decide_turn`). The
  3000 ms warning can now only appear while the first caller is still reading the flash.
- **The web server's stack.** Its high-water mark (the least free it has had; the stack is 32 KB) is
  sent on every upload as `sitesentry.web_stack_free` (bytes), and the supervisor's restart report
  lists it with the other stacks (`web_server`, ninth). Every stack in that report is now measured
  from the untouched fill pattern. From `-fstack-usage`, the deepest SiteSentry page request is
  about 1.5 KB of frames before cJSON and the log's formatting. That is far inside 32 KB, so stack
  depth is not the cause.
- **"Failed to lock camera buffer for AI drawing: -6".** -6 is `AICAM_ERROR_BUSY`: another reader
  (a recorder or clip subscriber, or the encoder) still held that camera frame, so the AI boxes were
  left off that one frame of the live stream. It is harmless and unrelated to the fault. It was
  logged for every such frame, about once a second. Now it is one line a minute with the count
  ("AI boxes left off N frames since the last such line").
- Everything from 9016 is kept (`format_sd`, `sitesentry.sd` on every upload).

### Memory and size

About 2.2 KB more code than 9016; **5,980 bytes are left** in the App (4,187,300 of 4,193,280). No new
PSRAM; 384 bytes more SRAM (mostly the longer breadcrumb text). The web pages are unchanged (still 1.5.0.9006). See
`docs/SITESENTRY-BUILD.md`.

### Checked on the build computer

- `super` (127 checks, 24 new):
  - `decide()` takes its turn once and later callers never wait;
  - the 20 word breadcrumb in and out;
  - every register in the detail;
  - the log lines at most 100 characters with nothing lost;
  - a fault in `web_server` told apart;
  - `fault` as the reason after a software reset with a fault breadcrumb, a brown-out still a
    brown-out;
  - two fault restarts make recovery;
  - `last_restart` for a fault.
- `super9016` (new): the same checks with 9016's `decide()` must fail, and do (2 of them), which
  reproduces the 2 Dec warnings.
- `psram` (8 checks, new) and `psram9016` (new): a model of the start-up rules with a fake
  `osMutexAcquire` that knows which locks this start made. The cases are a request before the service
  starts, a warm restart, and PSRAM full of another build's bytes. 9017's rules pass; 9016's fail 6
  checks, using a lock pointer from PSRAM that this start never made (the fault's path).
- `psramsites` (new): the firmware sources themselves:
  - no start flag or lock is read from `g_rec` or `g_clip`;
  - the flags and locks are SRAM statics;
  - `ss_clip_status_json` checks the flag;
  - both lock calls refuse a pointer outside RAM;
  - every fault handler restarts with `NVIC_SystemReset` after the breadcrumb.
- Every other suite as before, all passing.
- Not checked without a camera: the real fault (its caller will be in the next breadcrumb, if it
  happens again), the backup registers `BKP12R` to `BKP19R`, the reset after a fault.

**For Lucas:** load only `ne301_App_signed_v4.3.1.9017_pkg.bin` from the camera's web page (the web
pages are unchanged; 1.5.0.9006 is already on the camera). Leaving the SiteSentry tab open is fine.
If the camera restarts by itself, export the log and send it: the `SiteSentry breadcrumb:` lines
now carry every register, and a line `SiteSentry: N locks refused` names a bad lock that was stopped
before it could fault.

## Playing a recording (9018)

**Lucas, 2 Dec:** "client drags to event it starts playing, drags to another event it starts
playing that one ... we need to make this quicker". Until 9018 the only way to watch a recording
was `upload_recording`: the whole MP4 (up to 50 MB at the portal's limit) went to Storage first.

### What 9018 does

The camera streams the recording from its SD card through the same RTMP push as live view
(`live_stream`): the video server, then WebRTC to the browser. It reads one frame at a time and
sends each at its own time, so the viewer sees it about as soon as live view starts. The portal's
side is `docs/PORTAL-CHANGES.md` section 29 (`play_recording`, `stop_playback`,
`sitesentry.playback`).

- **The frames.** A recording on the card is ftyp, mdat (the frames as MP4 samples: 4 byte lengths,
  no SPS or PPS inside), then moov. Its side file (`.idx`) has the recording's own SPS and PPS and
  8 bytes a frame (size, key frame, time). The camera reads the side file (as the upload does,
  `ss_recfs_load_track`), finds the frame's place in the file by adding up the sizes before it, reads
  it, and turns its lengths into Annex B start codes in place (`ss_play_to_annexb`; same size, no
  copy). The RTMP publisher takes Annex B.
- **The parameter sets.** Before the first frame of each recording, and after any reconnect, the
  recording's own SPS and PPS go out as the AVC sequence header, in order with the frames (a
  "parameters" entry in the RTMP send queue). A recording made at another video quality therefore
  plays with its own parameters. Whether every browser takes a change mid-stream is a bench
  question; the portal gets `width`, `height` and `fps` so it can restart the viewer instead.
- **Seek.** From the last key frame at or before `offset_ms` (`ss_play_seek`). The encoder makes a
  key frame every second (`enc.c`: `gop_len = fps - 1`), so a start is at most about 1 s early.
- **Pacing** (`ss_play_cur_tick`). Each frame is due at the start time plus its own time in the
  recording; it is sent with that time as its stream time. Stream times only grow, also across a
  switch to another recording. A frame more than 0.5 s late (a slow card or link) moves the clock
  on instead of sending a run of frames at once. The camera keeps at most 4 frames queued ahead of
  the video server.
- **Replace.** A new `play_recording` with the same address keeps the connection: the queue is
  emptied, the new recording's parameter sets and key frame follow (one side file read and one key
  frame read: about 0.1 to 0.3 s on the camera). Another address reconnects (1 to 2 s).
- **Alarm path first.** While a detect burst runs, nothing is sent and the recording's clock
  stops; it carries on with the very next frame when the burst ends (the rule the recording upload
  and the clips follow, without their 30 s limit, since nothing times out).
- **The card.** As the upload: the recording is found in the index under the recorder's index lock
  (at most 2 s), pinned so making room never removes it (a second pin beside the upload's:
  `ss_recfs_make_room2`), and read outside the lock. One read is one frame at the recording's own
  bit rate (0.1 to 0.5 MB/s), at the lowest priority. A recording still being written plays up to
  what is on the card; at the end the side file is read again (at most once a second) and the new
  frames follow; it ends 10 s after the last growth. The host test reads a recording while the
  recorder writes it, on FileX itself, and the recording closes whole afterwards. A format stops
  playback first and waits at most 3 s for it to let go of the card.
- **Memory**, only while playing, from the PSRAM pool: the frame table (8 bytes a frame, about
  72 KB for 5 minutes at 30 fps) and one buffer the size of the largest frame (at least 64 KB, at
  most 768 KB). The RTMP queue is live view's (6 MB, only while a stream runs). Fixed: a 16 KB task
  stack (8 KB in 9018, see "The stack overflow in the format (9019)") and a 4 KB scratch buffer in
  PSRAM.
- **One push.** The live video task (`ss_live`) is the only one that starts or stops the RTMP
  push, for live view and playback alike, so the two can never race. The latest command wins:
  `play_recording` turns live view off, `live_stream` ends playback (`live view started`). The
  installer's own RTMP stream still wins over both.

### Every wait is bounded

| Where | Bound |
|---|---|
| The reader task's loop | its semaphore, at most 20 ms (200 ms when idle); a pass never sleeps |
| Playback's own lock (`ss_play_glue.c`) | taken for a few field copies only, always with a 200 ms limit; a check-in's status read gives up after 200 ms rather than wait |
| The recorder's index lock | `ss_rec_play_pin`, `ss_rec_play_still_open`, `ss_rec_play_unpin`: at most 2 s each, as the upload and the web page |
| A card read | one frame. FileX and CamThink's SD driver time out every transfer (`sd_io_wait`); a card stuck for 5 minutes is the supervisor's (`SS_SUP_CARD_MAX_MS`) |
| The RTMP queue | never waited on: the service lock is tried for at most 20 ms (a connect holds it for seconds), a full queue answers busy at once, and the frame stays in the reader's buffer for the next pass. Only the queue's own lock, held by the others for a few instructions, is taken without a limit when a frame is committed |
| The parameter sets at a start or reconnect | offered for at most 5 s, then `failed`, `the video server did not take the recording` |
| A recording still being written | read again at most once a second; ends 10 s after it stopped growing |
| The whole playback | the lease (`duration_s`, 30 to 600 s), checked by the live video task every 250 ms |
| A format | waits at most 3 s for playback to let go of the card |

**Priorities.** The reader runs at `osPriorityLow`, the recording upload task's: below the
supervisor and `wdgTask` (the watchdog's feeder), the web server, the SiteSentry task, the webhook
task, the recorder's writer (`osPriorityLow2`) and the encoder. It can never take the processor from
them. The RTMP send task is stock (`osPriorityNormal`, as for live view). Connecting runs on the
live video task (`osPriorityBelowNormal`), as for live view. `test/play_sites.sh` checks these
points in the sources.

### App space (decision with the coordinator)

9017 left 5,980 bytes in the App's slot; playback needs about 17 KB. The App is built at `-O0`. The
17 pure SiteSentry modules (no RTOS, no hardware, no locks, no tasks, no interrupt paths, all
host tested) are now built with `-Os`: `ss_proto ss_arming ss_osd ss_power ss_checkin ss_sdfmt
ss_mp4 ss_clip ss_live ss_tls_why ss_wake ss_venc ss_image ss_recmode ss_recmp4 ss_recindex
ss_recfs`. The supervisor's rules (`ss_super`), the glue, `ss_play` and all stock code are built as
before. This frees 43,312 bytes and is its own commit (`e790a1f`), so a build with it and without
playback, or the reverse, can be made. The host suite passes with those modules at `-O1` and at
`-Os`. The unused IMX335 table (660 bytes) and the HaLow WiFi firmware are left alone.

### Tests

- `play` (new, 787 checks): the command (every field and refusal; a refused one keeps its
  recording id), the state machine (start, connect, replace with and without a reconnect, seek,
  stop, end, lease, the power gate, a lost link, a failed connect, a damaged recording, every
  refusal shown as `failed` with its reason), the reply as the camera parses it, the shared push
  (live view and playback taking it from each other through the live video task's pass, and
  neither's stop touching the other's stream), the two pins, the seek, the frame rate, Annex B in
  place (and damaged frames), the pacing (each frame at its time, stream times across a switch,
  no catching up after a stall), **the burst rule** (a burst from 2 s to 9 s: no frame sent during
  it, the clock held 7 s, the next frame the one due when it began), and on FileX itself (FAT32
  and exFAT): whole recordings frame for frame from the start and after a seek, a recording cut
  short and recovered, **a recording read while the recorder writes it** (the recording then
  closes whole and the disk checks clean), a recording whose files are gone.
- `playsites` (new): the sources (no wait without a limit, the reader's priority, the burst check,
  the lock in SRAM, the push started and stopped only by the live video task, the RTMP queue never
  written where a frame is being sent).
- Every other suite, all passing, at `-O1` and again with every pure module at `-Os`.
- Not checked without a camera and the video server: MediaMTX and the browsers with a new sequence
  header mid-stream, the time to first picture, the card's real read times while recording.

### Bench test (for Lucas, once the portal sends `play_recording`)

On 9019 or later, not on 9018 (see "The stack overflow in the format (9019)"), and only after
9019 has passed its own bench test.

Load the newest build (9019 or later; the web pages are unchanged). The camera on mains,
Power mode Full speed, Recording mode on, a card in, instant wake on. Make three recordings by
walking in front of the camera (one at video quality `standard`, one at `hd` if you can), each at
least 30 s long.

1. **Play.** In the portal, play the first recording. Expect a picture within about 2 s, the
   timeline moving, and on the camera's log `SiteSentry playback <id> from 0 ms asked for`,
   `connected in ... ms`, `playing from 0 ms (1280x720, 30 fps)`.
2. **Drag within it.** Drag to about 20 s. Expect the picture to jump within about a second, no
   reconnect line in the log, `playing from 19xxx ms`.
3. **Drag to another event.** Expect the other recording within about a second (no reconnect).
   With the `standard` and `hd` pair: does the picture carry on, freeze, or go black? Say which
   browser (phone and computer).
4. **Live view, then play.** Open live view, then play a recording: live view stops, the
   recording plays. Then open live view again: the recording stops (`live view started`).
5. **Walk past during playback** (armed, detect mode on). Expect the photos as usual; the
   recording pauses for a few seconds and then carries on from where it was.
6. **The recording being made.** Play the newest event while you are still walking in front of
   the camera. It plays up to now, keeps going while you walk, and ends about 10 s after you stop.
7. **Leave it.** Close the player. Expect `stop_playback` and the stream to stop within a few
   seconds. Leave one open: it stops by itself after 5 minutes (`the playback time ran out`).
8. **Refusals.** Take the card out and play: `there is no SD card in the camera` in the player.
   Switch Power source to battery and play: the battery reason.
9. **Health.** All the way through: check-ins every 10 s, no restart, `web_stack_free` as before.

Send the camera's log and say how long each start took, what each drag looked like, and anything
odd.

## The stack overflow in the format (9019)

**Bench, 3 Dec.** Lucas loaded 9017 (App), then web pages 9006, remotely. The SiteSentry tab
loaded (9017's web server fix works). The 128 GB card had been reporting `sd_init error 0x2` (FileX
`FX_MEDIA_INVALID`: no file system it can read), so he pressed Format SD on the camera's page. The
camera stopped about 29 s into the start: "a hard fault stopped the processor in ss_rec; pc
0x9003f5f0 lr 0x9003f53d; cfsr 0x00100000". The format was cut, so the next start left the card
alone and said why (`camera.sd_formatted`: "the camera restarted while formatting the SD card, so it
is left alone; format it again"). 9017 had not been up 10 minutes in any of its starts, so after
its third start FSBL went back to 9015 by itself. 9015 has no format; it is up, with the card in
error and recording off.

### What is proven

- **Where.** Against 9017's own ELF (`ne301_App_9017.elf`, saved with that build), `addr2line` and
  `objdump`: pc `0x9003f5f0` is the second instruction of `sd_format_card`
  (`Custom/Hal/sd_file.c`), `sub.w sp, sp, #11200`, the one that makes its stack frame. lr
  `0x9003f53d` is the return into `sd_format_guarded` just after `bl sd_format_card`.
- **Why.** CFSR `0x00100000` is the usage fault STKOF (bit 20): the Cortex-M55 stopped a stack
  pointer going below its task's stack limit. HFSR `0x400...` (FORCED, bit 30) is the same fault passed
  up. `sd_format_card` kept an `FX_MEDIA` (FileX's control block for a card, with its sector and
  FAT caches) on its stack: its frame was **11,272 bytes** (GCC's own `-fstack-usage` for the build:
  `sd_file.su`, and the instructions above: 20 pushed, then 11,200 + 52). It ran on the recorder's
  task, `ss_rec` (9016 put the format there), whose stack was **8,192 bytes**. writer_task (88),
  run_format (32), sd_format_guarded (24) and sd_format_card (11,272) need 11,416 bytes before FileX
  is even called (FileX's format adds about 2.7 KB more). It could never have fitted: every format
  on 9016, 9017 or 9018, on any card, stops the camera the same way. The card's state had nothing to
  do with it.
- **Why "about 29 s".** Nothing formats by itself at a start: the web page's format is not kept
  across a restart, a portal `format_sd` cut by a restart ends as failed and is never run again
  (9016), and a card whose format was cut is left alone. Each fault was a press of Format SD (the
  page asks to confirm each time). Lucas's page was open, so the first press after a start came as
  soon as the page answered again; the recorder's task takes the format within a second.
- **Why it went back to 9015.** FSBL counts every start of a new firmware until the firmware
  confirms itself (10 minutes up and healthy). The App load, the web pages load and the starts
  after each fault all count: the third start that did not stay up sent the camera back. It did
  not need three faults.

### The fix

- `sd_format_card` formats in the card's own media block (`g_sd.sdio_disk`, closed and cleared
  before, cleared again before the card is opened, and after a failed format). The card's lock is
  held for the whole format and the card's task does nothing while the mode is FORMATING, so nothing
  else uses that block meanwhile. Its frame is now 144 bytes, and the whole format path from the
  recorder's task is 2,920 bytes at its deepest.
- **Every SiteSentry task's stack, measured.** `test/stack_budget.py` reads the call graph GCC
  writes for the App (`-fcallgraph-info=su`), follows the calls through a pointer it knows (FileX to
  its card driver, the file layer to the SD card's functions, the recorder's card operations by
  name) and adds up the deepest chain of frames from each task's entry. With 9018's sizes it found
  more tasks whose worst chain does not fit:

| Task | Stack before | Worst chain (bytes) | Stack now | To spare after a 1 KB margin |
|---|---|---|---|---|
| `ss_rec` (recorder, format) | 8 KB | 14,136 in 9018 (the format), 9,400 now | 16 KB | 5,960 |
| `ss_recup` (recording upload) | 8 KB | 9,232 | 16 KB | 6,128 |
| `ss_play` (playback reader) | 8 KB | 8,992 | 16 KB | 6,368 |
| `ss_clip` (alarm clips) | 8 KB | 13,032 | 16 KB | 2,328 |
| `ss_wake` (instant wake) | 8 KB | 13,360 | 16 KB | 2,000 |
| `sitesentry` (detect, check-ins) | 16 KB | 15,824 | 24 KB | 7,728 |
| `ss_live` (RTMP connect) | 16 KB | 13,240 | 16 KB | 2,120 |
| `webhook_push` | 16 KB | 14,232 | 16 KB | 1,128 |
| `ss_super` | 4 KB | 2,608 | 4 KB | 464 |

  The deep chains other than the format are worst cases the camera may never reach: opening a
  recording's file in a folder (the SD layer's path buffers, 1.3 KB and 1.1 KB, then FileX's
  directory search, 1.4 KB) at the same time as the card driver writes a log line that rotates the
  log file; and, for `ss_wake` and `sitesentry`, stock code that reconnects WiFi from inside a
  read of the network's state when a camera on PoE or 4G loses that link
  (`communication_service.c`, `check_and_handle_hardware_change`, about 9 KB). They are counted all
  the same. All these stacks are in PSRAM (48 KB more of about 31 MB free), so no internal RAM and
  no App space is used.
- **The margin on every check-in.** `sitesentry.stack_free` gives each task's least free stack
  since the start (its high-water mark, bytes): `sitesentry`, `webhook_push`, `ss_super`, `ss_clip`,
  `ss_rec`, `ss_recup`, `ss_wake`, `ss_live`, `ss_play`, `web_server`, `encTask`, `tcpip_thread`.
  `web_stack_free` stays as before.

### Tests

- `stacksites` (new, host): `sd_format_card` keeps no `FX_MEDIA` on its stack and formats in the
  card's own block; each task's stack is at least the size above and in PSRAM; the check-in carries
  `stack_free` for all 12 tasks. It fails on 9018's sources.
- `stack_budget.py` (on the ARM build, `Custom/Services/SiteSentry/test/stack_budget.py <folder of
  .ci files>`): every task's worst chain plus 1 KB fits its stack, and `sd_format_card`'s frame is
  under 1 KB. Run against 9018's sources it fails on `ss_rec` (14,136 bytes in 8 KB, the format),
  `ss_recup`, `ss_play`, `ss_clip`, `ss_wake` and `sitesentry`; against 9019 every task passes.
- Every other suite, all passing, as for 9018.
- Not checked without the camera: the format of the 128 GB card itself (the host tests format
  FileX cards in memory, not through `sd_format_card`).

### 9018 must not be loaded

9018 has the same format on the same 8 KB task (and the same smaller stacks). A Format SD press on
9018 stops the camera exactly as on 9017. 9019 is 9018 with this fix; load 9019 instead.

### Bench test (for Lucas, remotely)

Load only `ne301_App_signed_v4.3.1.9019_pkg.bin` (the web pages stay 1.5.0.9006). Do **not** press
Format SD until step 3.

1. **It starts.** Within a few minutes the camera checks in with `fw_version` `us-v4.3.1-19` and a
   `sitesentry.stack_free` block. If the check-in says the camera is in recovery, wait the 10
   minutes (Format SD is refused in recovery).
2. **Let it confirm itself.** Leave it 10 minutes with check-ins answered. The camera's log says
   `this firmware is confirmed good (up and healthy); it will not be rolled back`. From here a fault
   is one restart, not a rollback.
3. **Format.** On the camera's page press Format SD once and confirm. Expect "formatting" then
   done: about 1 to 2 minutes for 128 GB. `sitesentry.sd.status` `ok`, file system exFAT, about
   119 GB in total. No restart (`uptime` keeps growing).
4. **The margin.** In the next check-in, `stack_free.ss_rec` should be well above 4,000 (the
   format used under 3 KB of its 16 KB).
5. **Recording.** Recording mode on, walk in front of the camera for a minute. A recording appears
   in `recordings_new` and `stack_free` stays above 1,000 for every task.

Send the check-in with `stack_free` from steps 1 and 4 and the camera's log around the format.

**If 9019 also faults.** Before step 2 (not yet confirmed): three starts that do not stay up send
the camera back to 9015 by itself, as today; it comes back online within a few minutes. After step
2: a fault restarts the camera once (about 10 s), the `camera.restarted` report says where, and a
format cut that way is never retried; the card is left alone. Two faults in a row start it in
recovery (card, recording and clips off; check-ins and the web page on) until it has run 10
minutes. The camera stays reachable either way; we load 9015 or a fixed build remotely.

## The format that was not checked (9020)

**Bench, 4 Dec (9019).** The format ran without a fault (9019's stack fix works), but the
recorder said `card_error` as soon as Recording mode was on. The log: at 12:11:35, one second into
the format, `sd write: start_block=8075, total_blocks=1 ErrorCode=1, retry=1`; the format then
reported success and the card opened; at 12:13:09 the recorder's check failed with FileX 0x08
(`FX_FILE_CORRUPT`) on `/rec/probe.tmp`, and from then on every `mkdir /rec` and `/captures`
failed with 0x08 (status `read_only`). A restart did not help. Lucas formatted again at 12:17:43:
the same block, the same second, the same `ErrorCode=1, retry=1`; this time the card checked out
(13 minutes later: sd `ok`, exFAT, 122,065 MB free, format `done`, recording `disarmed`).

### What is proven

- **Block 8075.** With the camera's format settings (one FAT, 256 sectors a cluster) a 128 GB card
  gets its FAT at sector 128 (7,680 sectors), the cluster heap at 7,808, the allocation bitmap in
  cluster 2, the up-case table in cluster 3 (sectors 8,064 to 8,075) and the root folder in
  cluster 4. FileX writes the up-case table's 11 whole sectors (8,064 to 8,074) in one request and
  its last, part-filled sector, 8,075, straight after (`fx_media_exFAT_format.c`). Shown by
  `fmtbig_test`, which runs the camera's own format on sparse files of three real 128 GB sizes.
- **The driver did not wait for the card during a format.** FileX's SD driver asks
  `fx_stm32_sd_get_status` whether the card is ready before every request. Ours (`sd_file.c`)
  answered "ready" without asking the card whenever the media was closed, and the media is closed
  for the whole format and while it is opened again. So every format write went out without
  waiting for the card to finish the one before. Block 8,075 is the first write after the format's
  first long write, so it is the block that fails, every time. `ErrorCode=1` is
  `SDMMC_ERROR_CMD_CRC_FAIL`: the card's answer to the write command came back garbled.
- **The retry was taken on trust.** The driver waited 1 ms, sent the write again and took the
  answer as success. Nothing read the block back.
- **Not FileX's exFAT settings.** The same format of three 128 GB sizes and a 32 GB one, from
  blank, from 0xFF and from old data, then the camera's mount with fault tolerance and the
  recorder's first writes, all pass on the computer (`fmtbig`).
- **"disarmed" means the check passed.** In Recording mode `ss_rec_state` says `card_error` for a
  card that failed (`error` or `read_only`) before it looks at arming, and after a format the
  recorder checks the new card (writes, reads back and deletes `/rec/probe.tmp`, then reads its
  index) within about a second, armed or not. `sd.status` alone proves less: a card not yet
  checked is reported `ok`.

### What is likely, not proven

The first format's 0x08 errors and the second format's clean result are best explained by the
same missing wait: a command sent while the card was still busy can leave it in a state where a
later write is lost or lands wrong, and which one depends on timing. A card that is wearing out
would also fit the first format, but not the second one passing. 9020 settles it: with the wait
in place, a format of this card should log no `sd write` retries at all. If it still does, or its
check fails, the card is the problem.

### What 9020 changes

1. **The driver waits for the card.** `fx_stm32_sd_get_status` asks the card (CMD13) unless the SD
   peripheral was never set up. Before a retried write it waits up to 500 ms for the card to be
   ready (was 1 ms).
2. **A write taken only on a retry is read back.** The driver keeps the block number and a
   checksum of what it sent (up to 16 blocks). After a format those blocks are read back with
   FileX's cache emptied and compared (`sd_verify_blocks`).
3. **A format is done only when the card passes its check** (`Custom/Hal/sd_verify.c`), run after
   the card is opened again and before fault tolerance is switched on:
   - **raw:** a test pattern written to the last sector of free clusters at the start, a quarter,
     half, three quarters and the end of the card, and at the first one plus each power of two from
     1 GB. All are written first, then read back from the card (not FileX's cache), then cleared.
     This catches a card that drops writes, fails them, or is smaller than it says (it wraps, so a
     far sector lands on the first one).
   - **files:** a folder `sdcheck` and a 32 KB file in it made, written, read back and compared,
     then both deleted and the card flushed.

   A card that fails is closed without writing (`fx_media_abort`) and left alone. The format fails
   with a plain reason naming the step and FileX's status, for example "card failed its check
   (file write, FileX 0x90): replace it". A write that failed all three of the driver's tries
   during the format already failed it (FileX 0x90); that reason now says so: "format failed: a
   write did not take after 3 tries (FileX 0x90)".
4. **`sitesentry.sd` says what only the log said** (`docs/PORTAL-CHANGES.md` section 31):
   `write_errors` and `read_errors` since start-up, `last_fx_error` (FileX's code, the operation,
   the path, how long ago), and on `format`: the failed write tries during it and the check's
   result (`passed`, or the step, FileX status, where on the card and the sector).
5. **`stack_free` lists every task.** `osThreadEnumerate` lists tasks in the order they were
   created and stops at the array's size; 9019 asked for 48 and so missed `ss_play` and `ss_wake`,
   the last ones started. Now 128, and `sitesentry.thread_count` says how many there are.
6. **Version.** 9019 reported `us-v4.3.1-18`. Its App binary held `us-v4.3.1-18` and
   `us-v4.3.1-19`, and `4.3.1.9018` six times: the objects that include `ss_version.h` and
   `version.h` were not rebuilt, because a stack analysis compile reused the build's response files
   and overwrote its dependency files. The analysis now strips those flags, releases are built
   from clean (`make clean-app`, then `make pkg`), and
   `Custom/Services/SiteSentry/test/release_check.sh <build> <App.bin> <packages>` must pass: one
   release name in the binary and it is `ss_version.h`'s, one app version and it is this build's,
   and the build number is 9000 plus the release number. It fails on 9019's binary.

FileX's own `fx_media_check` reports a lost cluster on every freshly formatted exFAT card with
more than 4,096 clusters: its exFAT lost cluster check moves its offset inside the byte loop
(`fx_media_check_lost_cluster_check.c`). The camera never runs it; `fmtbig` ignores that one flag.

### Bench test (for Lucas)

1. Load `ne301_App_signed_v4.3.1.9020_pkg.bin` (the web pages are unchanged).
2. On the camera's page, format the SD card once.
3. Send the log from the format, and note what the portal shows for the SD card.

If the format passes, recording works and the log has no `sd write` lines, the card is fine and
the missing wait was the cause. If it fails, the reason names the step; try a different card to
confirm.

## The low frame rate and the pinned QP (9021)

**Bench, 4 Dec (9020, hd).** `sitesentry.video` said 8 to 10 fps, 2,416 to 3,568 kbit/s against
a 4,000 target, `qp_avg` 40 (the maximum) and `errors` going from 2 to 3. On `standard` the
recordings were 650 to 1,700 kbit/s against 2,000. The sensor runs at 30 frames a second
(`image.sensor_fps` 30, exposure 20 ms).

### What is proven (from the code and the logs)

- **The camera lost frames to its own lock.** Every camera request (`camera_ioctl`,
  `Custom/Hal/camera.c`) holds the camera's lock and a flag that stops the frame interrupt from
  taking back a ready buffer. "Give me the next frame" (`GET_PIPE1_BUFFER`) kept both while it
  slept, up to 50 ms, waiting for the frame, and the camera node is nearly always in that wait.
  So when the encoder finished a frame, its "give the buffer back" waited for the next frame too.
  Pipe 1 has three buffers. With one at the encoder and one queued for it, the interrupt at the
  end of the next frame found none free and wrote the following frame over the one that had just
  finished; the camera node then got nothing for that frame. One frame in two reached the
  encoder (15 fps), and one in three (10 fps) whenever encoding and handing a frame on took longer
  than a frame (larger hd frames, the recorder's copy). The AI's own frame request (pipe 2) held the
  same lock the same way.
- **The logs agree.** The RTMP log has a line for every key frame, and there is one key frame
  every 30 encoded frames. On 2 Dec they were about 1.8 s apart (about 16 fps); on 4 Dec (9020)
  2.7 to 3 s (about 10 fps). The fps figure itself is right: it counts the frames encoded in the
  last second. No log from CamThink's own firmware has these numbers.
- **The rate control was told 30 fps.** CamThink's setup gives the encoder 30 frames a second
  (`frameRateNum` 30) and one tick of 1/30 s for each P frame (none for a key frame). Its budget
  is the bitrate over 30 a frame (133 kbit in hd, 67 in standard) and it judges itself by ticks,
  not real time. At 9 real frames a second a frame costs about 330 kbit, so it believed it was
  2.5 to 3 times over budget and held QP at the maximum (40) while the real bitrate stayed under
  the target, because only 9 frames a second existed.
- **hd restarts the rate control.** A new quality restarts the encoder between frames (9010), so
  the old target is not left behind.
- **`qp_avg` is the frame QP**, the one the rate control picks for a frame, averaged over the
  second. The encoder adjusts QP inside a frame too; that average was not reported.
- **`errors`** counts failed frames that were not an output overflow: almost always the encoder's
  hardware timeout (ST errata ES0620 2.7.1, more often on still scenes). Each one is a dropped frame
  and makes the next frame a key frame.
- **Can QP 40 cost 3 Mbit/s at 9 fps?** That is about 42 KB a frame. The key frames in the log are
  67 to 69 KB at QP 40, so P frames would have to be about 40 KB: possible only when most of each
  picture changes, which in a still scene means sensor noise. 9021 reports the P frames' size and
  QP apart from the key frames' to settle it.

### What 9021 changes

1. **The frame wait lets go of the camera's lock** (`camera_wait_frame`): it releases the lock and
   the flag, waits for the frame, takes them back, and reads the buffers only if the pipe is still
   running. The same for pipe 2. A buffer given back no longer waits for the next frame.
2. **The rate control gets the real time between frames** (`ss_venc_clock_ticks`,
   `Custom/Services/SiteSentry/ss_venc.c`): milliseconds since the last frame times 30, in whole
   ticks, carrying the remainder; a gap over 250 ms counts as 250 ms (a stall does not hand the
   next frames a burst of saved-up bits); the first frame after a start gets 0. At 9 fps that is
   30 ticks a second, so the budget for a second of video is the bitrate whatever the frame rate.
   The stream's headers do not change.
3. **`sitesentry.video` says more** (`docs/PORTAL-CHANGES.md` section 33): `camera_fps` (frames
   the sensor delivered last second), `camera_lost` (frames written over in the camera before
   anyone took them), `encode_ms`, and `p` (P frames last second: count, QP, the encoder's own
   average QP over its blocks, average size) and `i` (the last key frame: QP, block QP, size). The
   log line every 30 seconds has the same.

`qp_blocks` comes from the encoder's QP sum register, which its header calls "QP Sum div2"; the
camera doubles it. If it reads about half or twice `qp`, that note is wrong and the field should
be halved or doubled; it is reported as null when it is outside 0 to 51.

### Tests

`make venc`: the clock (30 fps and 9 fps both give 30 ticks a second, so hd at 9 fps gets 444 kbit
a frame instead of 133; a stall counts as 250 ms; frames closer than a tick; the tick wraps), P and
key frames apart, the encode time, the camera's count (and its wrap), the exact JSON and log
line, and stale reports. The lock change cannot run on the computer (it is the camera driver and
its interrupt); `camera_fps`, `camera_lost` and `fps` show it on the camera.

### Bench test (for Lucas)

Live video on Wi-Fi in hd for a minute, then the check-in's `sitesentry.video`:

- `camera_fps` about 30 and `fps` about 30, with `camera_lost` low. If `fps` is still well under
  `camera_fps`, `camera_lost` and `encode_ms` say where the frames go.
- `kbps` close to `target_kbps` and `p.qp` below 40 in a normal scene. If `p.qp` is still 40 while
  `kbps` is under the target, send the log.

## An upload to watch replaces the last one (9021)

The portal's player falls back to `upload_recording` when it cannot stream a recording. Before
9021 each request queued (4 slots) and the one being sent ran to the end, so clicking through
several recordings meant waiting for each earlier one. 9021 adds `"replace": true`
(`docs/PORTAL-CHANGES.md` section 32), approved as proposed:

- The queue's order and the replace rules are pure code in `ss_recmode.c` (`ss_recup_admit`,
  `ss_recup_pick`, `ss_recup_end`), next to the request slots in `ss_rec_glue.c`.
- A replace request ends every earlier replace request: a waiting one at once, the one being sent
  through a flag `body_read` checks before every piece (32 KB from 9021's upload change) and inside its wait for a detect burst. The
  HTTP client then closes the connection; the slot ends with `replaced` and is not tried again.
  If the server had already answered 2xx, the upload counts as done.
- A replace request goes before waiting downloads; a download being sent is never cut.
- The same recording asked for again to watch joins the request already there (up to 3 extra
  command ids), and every command id gets the result.
- Uploads without replace are sent oldest first.

Tests: `make rec` (the order, replaced waiting and in-flight requests, aliases and a full alias
list, a download never cut, the full queue, `replace` parsing) and `make recsites` (`body_read`
checks for a replace inside the burst wait).

### The slow upload (not settled)

A 3.4 MB recording took about 40 s on Wi-Fi (about 85 KB/s), while live video sends about
2.5 Mbit/s on the same network. Reading the code, the cause is not clear:

- The send path is the same as RTMP's (`ms_network_send`, TLS records of up to 16 KB, the same
  lwIP buffers) and does not wait for anything per piece.
- An 8 KB read from the card is a few milliseconds; 425 of them is a second or two, not 40.
- The 40 s may include the command's trip to the camera and the camera's check-in.

At 85 KB/s each 8 KB piece took about 95 ms, which looks like a wait per piece rather than a
slow link, but nothing in the code shows one. 9021 makes two safe changes and measures the rest:

- **32 KB pieces** (were 8 KB, `http_client.c`, also for clips): a quarter of the card reads, card
  locks and send calls, and two full TLS records a piece instead of one half-full one.
- **The time is split**: the log line "N bytes in M ms (reading the card R ms, waiting for bursts
  B ms, the rest at K kbit/s)", and `upload_ms` and `card_ms` on `recording_done`
  (`docs/PORTAL-CHANGES.md` section 32). If `card_ms` is most of `upload_ms`, the card read is
  the limit; if not, it is the network side, and the next step is a capture of the connection.

## What the camera stores

One file on the camera's internal flash, `/sitesentry.json`, written only when something
changes (a command arrives or is reported), never on a timer:

```json
{ "v": 1,
  "ledger": { "done": [ { "id": "c-1", "ok": true } ], "pending": [ { "id": "c-9", "ok": false, "reason": "not supported yet" } ] },
  "schedule": { "hours_enabled": true, "days": [ "..." ], "pressed": { "...": "..." }, "tz": { "...": "..." } },
  "detect": { "enabled": true, "record_while_disarmed": false },
  "checkin": { "mains_s": 10, "battery_s": 1800 },
  "osd": { "enabled": true, "site_name": "Test Yard", "camera_name": "Sim Camera", "size": "small", "live_view": true },
  "power": { "power": "mains" },
  "clips": { "enabled": true, "duration_s": 10, "pre_s": 2, "max_mb": 4 },
  "video": { "quality": "hd" },
  "record": { "mode": "recording", "pre_s": 2, "post_s": 5, "max_s": 300 },
  "guard_starts": 0,
  "fw": "us-v4.3.1-14" }
```

Alarm clips (9004) are kept in `/clips/` on the SD card or flash, see [Alarm clips](#alarm-clips).
Recordings (9013) are kept on the SD card only, in `/rec/` (the journal `index.log` and a folder per
UTC day holding each recording's `.mp4` and `.idx`), see [Recording mode](#recording-mode-9013); the
id of the card used last is in `/ssrec.json` on the flash. Hang recovery (9013) keeps its last report (`ss_hang`) and its
restarts in a row (`ss_supk`) in NVS. 9014 adds two bytes there: `ss_loop` (watchdog and fault restarts
in a row) and `sd_state` (the card is being opened, or left alone).
The live video address and stream key (9006) are never stored: they live in memory for one stream.
Instant wake (9008) keeps `"wake": { "enabled", "host", "port", "username", "topic" }` here, and its
key in the camera's NVS beside the webhook secret (`ss_wake_key`), never in this file.
`set_image` (9011) keeps `wb` and `anti_flicker` in NVS (`ss_image`, for example
`wb=office;anti_flicker=50`, only the fields ever set), where the quick snapshot path can read them;
its `scene` is the stock image configuration's ISP mode. Deleting `/sitesentry.json` does not reset
them: send `set_image` with `wb` `auto` and `anti_flicker` `50`.

`schedule`, `detect`, `checkin`, `osd`, `power`, `clips`, `wake` and `video` (9010) are the command payloads as received, read again with the
same code at start-up. A damaged file is treated as empty (stock behaviour). Deleting it from
the web page's file browser resets the camera's SiteSentry settings (delete
`/sitesentry_osd.bin` too, or a wake from sleep keeps the old photo label until the next
upload). `/sitesentry_osd.bin` is a copy of the photo label setting and the site's offset rules
for the wake-from-sleep path (above). No secrets are stored in
it, and none are compiled into the firmware: the webhook URL and the camera's secret are set
per camera on its Webhook page, as on stock firmware.

## Building

See `docs/SITESENTRY-BUILD.md`. In short, from the repository root:

```bash
docker run --rm -v "$(pwd)":/workspace camthink/ne301-dev@sha256:ca9d23863cb09d571380ee94f140f440be3015c084c161a0863274595620b59a \
  bash -c "make pkg VERSION_BUILD=9006"
make -C Custom/Services/SiteSentry/test      # host-side tests: arming, commands, label, check-ins, clips, live video, TLS, RTMPS
```

The files Lucas needs are in `build/`:

- `ne301_App_signed_v4.3.1.9006_pkg.bin`: the firmware (App), release `us-v4.3.1-6`.
- `ne301_Web_v1.5.0.9005_pkg.bin`: the rebranded web pages with the SiteSentry tab. 9006 does not
  change the web pages, so the 9005 web package is the current one (`make pkg` builds it again
  under the same name). A camera that already has it needs only the App.

Never load the FSBL, the Wi-Fi package, the model or `pkg-bundle` from this repository: they
are unchanged from CamThink's release, and the bundle writes every partition with no way back.

## Loading it onto the bench camera

One bench camera only. It must already run CamThink's v4.3.1 (Device Information shows Software
Version 4.3.1.x). If it runs an older version, first upgrade it with CamThink's own v4.3.1
files following `Docs/NE301_v4.3.1_OTA_Update_Guide.md`, and only then load ours.

Before you start:

1. Keep a copy of CamThink's v4.3.1 release files (App, Web, FSBL, model, Wi-Fi) on the
   computer, for recovery.
2. In the camera's web page, export the configuration (**System Settings, Import/Export**), and
   note the Webhook settings (URL, auth type, token) somewhere safe.
3. Have the ST-Link and its cables to hand (see Recovery) in case the camera does not come back.

**The App (the firmware):**

1. Connect the computer to the camera's Wi-Fi hotspot (or its network) and open its web page.
   Sign in.
2. Go to **System Settings**, then **Firmware Upgrade**, then click **Import Firmware**.
3. Click the **APP File** area and choose `ne301_App_signed_v4.3.1.9006_pkg.bin`.
4. Wait for the upload to finish, then click **Confirm Burn**.
5. The camera restarts by itself. After 5 to 15 seconds, reconnect to it and sign in again.
6. **Device Information** should show Software Version `4.3.1.9006`. (The firmware's own name,
   `us-v4.3.1-6`, is what it reports to the portal.)

The new App goes into the camera's other firmware slot. If it fails to start several times in a
row, the camera goes back to the previous App by itself. That only covers a fault early in
start-up; anything later needs the ST-Link (see Recovery).

**The web pages** (load them after the App; the 9005 SiteSentry tab needs a 9005 or later App;
skip this when the camera already has the 9005 web package):

1. Same page: **System Settings, Firmware Upgrade, Import Firmware**.
2. Choose `ne301_Web_v1.5.0.9005_pkg.bin` (the dialog takes it as the web package) and confirm.
3. Reload the page: the login page now shows the SiteSentry logo and "SiteSentry camera".
   CamThink's own web package (`ne301_Web_v1.5.0.8_pkg.bin`) puts the stock pages back the same way.

**Settings on the camera for SiteSentry** (unchanged from DESIGN.md "Camera settings", plus):

- Webhook tab: URL `https://<portal>/api/ingest/ne301`, auth type `bearer`, the camera's token.
  The URL must use the portal's host name, not an IP address (the certificate check needs the
  name).
- Capture Settings: Upload mode **instant**, auto retry on.
- **Mains camera that should run detect mode: Power mode "Full speed".** Battery cameras stay in
  Low power mode.
- To get the first commands to the camera straight away, press **Test** on the Webhook tab: the
  test push carries health and its reply's commands are acted on.

## Recovering a camera that will not start

From CamThink's README ("Hardware Connect" and "Flash"). Needs: an ST-Link V2, the 4P 1.25 mm to
2.54 mm Dupont adapter, a USB-C cable, and STM32CubeProgrammer 2.19 (it is inside CamThink's
Docker image; on Windows install it from ST).

1. Open the camera. Turn **DIP switch 2** on the main board **on** (flash mode).
2. Connect the ST-Link to the **DEBUG** port with the 4P adapter, and the ST-Link to the computer.
3. Connect the board to power or the computer with the USB-C cable. The DEBUG light stays on.
4. Write CamThink's v4.3.1 App to slot A and clear the boot record, from a copy of this
   repository with CamThink's release files in `build/`:
   ```bash
   STM32_Programmer_CLI -c port=SWD mode=HOTPLUG -el <ExternalLoader>/MX66UW1G45G_STM32N6570-DK.stldr \
     -hardRst -w build/ne301_App_signed_v4.3.1.107_pkg.bin 0x70100000
   make erase-ota      # clears the A/B boot record so the camera starts from slot A
   ```
   or `make flash` to write every part (FSBL, App, Web, model, Wi-Fi) and clear the boot record,
   with CamThink's release files in `build/` under the names the Makefile expects.
   `Script/maker.sh flash <file> <address>` does the same file by file.
5. Turn DIP switch 2 **off** and power the camera again (or press reset).
6. The camera starts on CamThink's firmware. Its settings (Wi-Fi, Webhook) are kept unless the
   NVS was erased; check them.

If the SiteSentry state file is the problem rather than the firmware, delete `/sitesentry.json`
from **Storage Management** (file browser) instead.

## Bench test plan

Do these in order on the one bench camera, against the staging portal. Write down the result of
each. Watch the camera's log (System Settings, logs, or the serial console) and the portal's
ingest log. Stop at the first failure.

**A. Before loading: a baseline on stock firmware**

1. Note what stock does: take a photo from the web page; it reaches the portal (`trigger_type`
   `web`). Note the daily check photo time.

**B. Stock behaviour unchanged with nothing configured** (load the App and web package)

2. The camera starts, the web page loads and you can sign in. Device Information shows
   `4.3.1.9006` and "SiteSentry, firmware by CamThink".
3. Every stock setting is still there (Wi-Fi, Webhook, timer, AI, power mode).
4. Take a photo from the web page: it reaches the portal, with `ai_result` filled in (stock
   sent null in instant mode), a long `image_id`, and a `health` block.
5. No check-ins arrive (the portal's ingest log shows only real photos), and no detect uploads.
6. Unplug the network (or set a wrong Webhook URL), take a photo, plug it back: the photo
   arrives once the network is back (stock marked it sent and lost it).
7. Leave it overnight: the daily check photo arrives as before.

**C. Branding**

8. Login page and header show the U logo and "SiteSentry"; title "SiteSentry camera"; buttons
   navy; "Firmware by CamThink" on the login page. Check on a phone too. No page loads anything
   from the internet (try with the camera's hotspot and no internet).

**D. Certificate and host name check (patch 3)**

9. With the real portal URL, uploads work (proves the corrected Let's Encrypt root).
10. Webhook URL `https://wrong.host.badssl.com/` and press **Test**: refused. The log says
    "TLS server certificate refused for wrong.host.badssl.com (verify flags 0x4)" or similar.
11. `https://self-signed.badssl.com/` and `https://untrusted-root.badssl.com/`: refused.
12. `https://badssl.com/`: the connection succeeds (the server may answer an error status; that
    is fine, it proves the handshake).
13. Put the real URL back and confirm uploads work again.

**E. Health fields (patch 1)**

14. On mains: `power_source` `mains`, no battery fields, `network` and `rssi_dbm` match the
    camera's Network page, `fw_version` `us-v4.3.1-3`, `sd_status` right for the card, `uptime_s`
    counting up.
15. On battery (unplug external power, wait for a timed or button wake): `power_source`
    `battery`, `battery_pct` and `battery_mv` plausible against the camera's own battery reading.
16. Over 4G: `network` `lte` (or as the modem reports), `csq` present.

**F. Commands (patch 2)**

17. Queue `capture` count 2: two photos arrive with `trigger_type` `remote` and different ids;
    the next upload acks the command; the portal marks it done.
18. Make the portal resend the same command id (or replay the reply): no extra photos; the ack
    is sent again.
19. `set_confidence` 0.6: the camera's AI page shows 60. `set_confidence` 0.95: refused, reason
    shown in the portal.
20. `set_check_time` 06:00 (with the timer off or set to one daily photo): the camera's timer
    page shows 06:00, and the photo arrives at 06:00. With the timer set to an interval: refused
    with "camera timer is set up for other photos", and the timer is untouched.
21. `reboot`: the camera restarts once, the ack arrives after the restart, and a resend does not
    restart it again.
22. `upload_original` and an unknown type: refused with a reason.

**G. Schedule, armed and disarmed (patch 5)** (Power mode Full speed, mains)

23. Send `set_schedule` with today's real hours, then `set_detect` enabled. The next upload has
    `sitesentry.armed` matching the portal's Home status.
24. During open hours (disarmed): walk in front of the camera. Nothing is uploaded.
25. Press Arm in the portal. Within one check-in (about 10 seconds) `armed` becomes true; walk in
    front: a burst arrives.
26. Press Disarm: within about 10 seconds walking in front uploads nothing again.
27. Set "Record during business hours" (`record_while_disarmed`): while disarmed, a walk-past
    uploads a burst (the portal records it quietly).
28. Wait for a closing time (or set the hours to close in a few minutes): the camera arms by
    itself at the boundary, with no command.
29. Re-arm time: disarm after closing, with a re-arm time a few minutes later; at the re-arm time
    detections upload again.
30. `set_schedule` with `valid_until` in the past: `schedule` `expired`, and detections upload
    (armed). Then send a good schedule again.

**H. Detection bursts and cooldown (patch 6)**

31. Armed, one person walks through: 3 photos with `trigger_type` `detect`, about 1 to 4 seconds
    apart, then nothing for 30 seconds even if the person stays.
32. Person stays in view: one burst every 30 seconds or so.
33. A car or truck: a burst. A dog, a cat, a bag: nothing.
34. Nobody there for an hour: no uploads except check-ins (and the daily photo).
35. Unplug external power: detect mode pauses (log says so); plug back in: it resumes.
36. Switch Power mode to Low power: detect mode stops; back to Full speed: it resumes.
37. Run detect mode for 24 hours: the camera stays up (`uptime_s` keeps rising, no restarts),
    its free memory (logs) does not drift down, and it does not run hot to the touch.

**I. Check-ins**

38. With a schedule set, check-ins arrive every 10 seconds on mains (the portal must accept
    them first, see `docs/PORTAL-CHANGES.md`); with the current portal they are refused with 400
    and the camera backs off to every 5 minutes. Check that.
39. "Take a photo at next check in" lands in about 10 seconds.
40. `set_checkin_interval` mains_s 60: check-ins every minute. `enabled` false: they stop.
41. `report_health`: a check-in arrives straight away with the ack.
42. Unplug the network for 10 minutes: check-ins fail and slow down to every 5 minutes; plug it
    back: they recover within 5 minutes, and nothing is lost.
43. 24 hour run with check-ins every 10 seconds: no restarts, memory steady, and measure the data
    used on the SIM.

**J. Live snapshots**

44. `live_snapshots` 2 s for 60 s: about 30 frames with `trigger_type` `live`, then they stop by
    themselves. `duration_s` 0 stops it early.
45. On battery or in Low power mode: refused with the plain reason.

**K. Start-up guard**

46. With detect mode on, power-cycle the camera 3 times within a few minutes: on the fourth start
    uploads show `safe_mode` true, `safe_mode_reason` `unstable_starts`, `guard_starts` 3, and
    detect mode is off. Check-ins carry on every 10 s (9014; the portal's last seen time keeps
    moving). Send `set_detect` again: it comes back. Repeat, and this time wait 10 minutes instead:
    safe mode ends by itself (`safe_mode` false, `guard_starts` 0) and detect mode runs again.

**L. Photo label (9002; from 9003 small by default, the band only behind the text)**

47. Take a photo from the web page: the label is on it, with the U logo, SiteSentry, the device
    name and the right local time with seconds. The camera log shows "SiteSentry OSD: drawn on
    1280x720 in N ms": note N (expected under 10).
48. The person's feet at the bottom of the picture: the AI result still finds the person (the AI
    reads the clean frame), and the box in the portal sits where the person is.
49. Send `set_osd` with the real site and camera names: the next photo shows them. A name with an
    accent (for example "Café") shows `Caf?`. A 60 character name ends in "...".
50. Every capture type carries the label: web, portal `capture`, a detect burst, a live snapshot,
    the daily photo; on a battery camera, a timed wake and a button wake (the quick snapshot).
51. With a schedule set, the time matches the site's clock; without one, the camera's own time
    zone. A camera whose clock is not set yet (no network time since it lost all power) prints
    "Time not set".
52. Capture settings, SiteSentry tab: the preview matches the photo; turning the label off
    takes it off the next photo; a restart keeps the choice.
53. Detect mode for an hour: the look rate and the AI time (`inference_time_ms`) are the same as
    on 9001.

**M. Power source setting (9002)**

54. The bench camera (no batteries, USB-C into the battery module): uploads say
    `power_source` `battery`, `power_detected` `battery`, `power_override` `auto`.
55. Capture settings, SiteSentry, Power source: Mains or USB power. The next upload says
    `power_source` `mains`, `power_detected` `battery`, `power_override` `mains`, and has no
    `battery_pct` or `battery_mv`. With a schedule or detect mode on (Full speed): check-ins every
    10 seconds start, detect mode runs, `live_snapshots` is accepted.
56. Restart the camera: the setting is kept. Send `set_power` `auto` from the portal: back to
    battery behaviour (check-ins at the battery interval, live view refused).
57. `set_power` `wind`: refused, "power must be auto, mains, battery or solar" (on 9002 to 9004
    `solar` was refused too; from 9005 it is accepted, see Q).

**N. Label size and the live view (9003)**

58. Load 9003 (App and Web). Take a photo: the label is small (text about 20 px high on a
    1280x720 photo, band about 26 px) with three separate pieces of navy band. Look at it on
    Lucas's phone, full width: can every word and the time be read? If not, try medium (step 59)
    and say which size should be the default.
59. Capture settings, SiteSentry, Label size: Medium, then Large. The next photo has the bigger
    label each time (Large looks like 9002's text). Back to Small. A restart keeps the choice.
60. Open the camera's live view (Preview) on the web page, standing in front of the camera: the
    same label is on the video, the time ticks every second without the time's band jumping in
    width, and it matches the photo's label (size, names, time zone). Change the size: the live
    view follows within a second.
61. The camera log, about 10 seconds into the live view: "SiteSentry OSD: live view 1280x720
    (small), label N us a frame on average, M us at most". Note N and M (expected under 1000
    us). Check the live view's frame rate looks the same as on 9002.
62. Turn "Show label on live view" off: the live view has no label within a second; photos
    still have it. On again: back on the live view. Turning "Photo label" off removes it from
    both.
63. With the live view open, take photos from the web page and send a portal `capture`: each
    photo has the label once (the band the same shade as on other photos, not darker; a darker
    band would mean it was drawn twice).
64. If RTSP or RTMP is set up: the stream carries the label too.
65. Detect mode with the live view open for 10 minutes: the AI still finds a person whose feet
    are behind the label, and `inference_time_ms` is the same as on 9002.
66. Portal sends `set_osd` with only the names: the size and the live view switch stay as the
    installer set them. `set_osd` with `"size": "huge"`: refused, "size must be small, medium or
    large".

**O. Check-ins (9003 fix)**

67. Lucas's bench sequence: Power source Automatic (camera reads battery), restart. With a
    schedule or detect mode on and `set_checkin_interval` mains 10, battery 86400: no regular
    check-ins on battery (one about 15 seconds after the start). Set Power source to Mains on
    the web page: a check-in arrives within 2 seconds, then one every 10 seconds, with no
    restart. Watch for 5 minutes: none missed.
68. `set_checkin_interval` mains 60 while running: check-ins every minute. mains 5: the next
    within 5 seconds, then every 5. `enabled` false: they stop; true: they start again.
69. Disarmed (business hours), detect mode on, nobody in view for 15 minutes: check-ins keep
    coming every 10 seconds. Press Arm in the portal: the camera shows armed within about 10
    seconds.
70. Turn detect mode off and on from the portal while watching the ingest log: check-ins carry
    on at the same pace throughout.
71. Capture settings, SiteSentry: **Check in now**: a check-in arrives within a second or two
    and the page says "Last check-in ... : the portal answered." With a wrong webhook URL:
    "... the portal did not answer ...". With no webhook set up: the button is greyed out and
    the page says why.
72. Any change on the SiteSentry tab (label, size, power source) is followed by a check-in
    within 2 seconds, so the portal shows the new `sitesentry` and `health` values.

**P. Alarm clips (9004)** (bench camera on mains with Power source Mains, Full speed, detect
mode on, check-ins every 10 seconds; the portal must have the "Alarm clips" changes in
`docs/PORTAL-CHANGES.md` for steps 76 on; until then do 73 to 75 and 84)

73. Load 9004 (App and Web). With clips off, nothing changes: uploads carry no `clips_waiting`,
    the log never says "following the live stream", and a walk-past burst arrives as on 9003.
74. `set_power` `auto` (the bench camera then reads battery), then `set_clips` `enabled` true:
    refused, "the camera is on battery power, clips need mains power". Set Power source back to
    Mains, send `set_clips` again: acked. The SiteSentry tab shows Alarm clips on and, once the
    site is armed, "Ready". The log shows how much memory the rolling buffer took and how full
    the PSRAM pool is: note both.
75. Armed, walk past. The first photo arrives as fast as on 9003 (compare the time from walking
    in to the alert with step 31), and its upload lists the clip as `recording`. Within about
    10 to 15 seconds a check-in lists it as `ready` with its `bytes` (expected 1 to 3 MB) and
    `duration_ms` (about 10,000). The log line "SiteSentry clip ...: 300 frames, ... written to the
    SD card in N ms": note N.
76. The portal sends `clip_upload`: the log says "upload address received", then "uploaded", the
    next check-in carries `clip_done` (its `sha256` matches the file in Storage, `bytes` matches
    Storage's size), and once the portal confirms, "the portal has it, removed from the camera".
77. **Play it on a phone**: open the event on Lucas's iPhone (Safari) and on an Android phone
    (Chrome). The clip starts within a couple of seconds over 4G, plays to the end, can be
    dragged back and forth, shows the photo label with the time ticking, starts about 2 seconds
    before the moment of the first photo and lasts about 10 seconds. Check at night too.
78. Detection keeps running: stay in view; the next burst comes after the cooldown as before
    (step 32), with its own clip. `inference_time_ms` is close to 9003's. Open the camera's live
    view while armed: it works, and so do clips.
79. Network drop: unplug the network, walk past, wait 2 minutes, plug it back in. The photos
    arrive first (as before), then the clip is listed `ready`, gets an address and uploads.
80. Drop mid-upload: on 4G or a slow link, pull the network while the log shows the clip
    uploading. "upload not answered", retried after 15 s, 30 s, 1 min ...; back on the network it
    completes. Leave it off for over 2 hours: the address runs out, the clip is listed `ready`
    again and the portal sends a new one.
81. Restart mid-upload: power-cycle the camera while a clip uploads. After the start the log says
    "1 kept on the SD card from before the restart"; the clip is listed `ready`, gets a new
    address and uploads; the event ends up with one clip.
82. Restart after the upload but before the portal confirmed: `clip_done` is sent again after
    the start, and the portal still shows one clip.
83. Walk past during a clip upload: the upload pauses (log), the burst's photos arrive as fast
    as in step 75, then the upload carries on.
84. **Storage full** without an SD card and with the network unplugged: four bursts (wait out
    each cooldown). Only 3 clips stay on the flash; the fourth removes the oldest, and once the
    network is back that one is reported in `clips_lost` ("removed to make room for a newer
    clip"); the photos are all there. With the flash nearly full of photos, a clip reports "no
    room for the clip on the camera's flash" and photos still upload.
85. Take the SD card out while a clip waits: it is reported lost ("the clip file is missing (SD
    card removed?)"). New clips go to the flash. Put the card back: new clips go to the card.
86. A wrong certificate: have the portal (or a test reply) send a `clip_upload` URL on
    `https://wrong.host.badssl.com/`: the upload is refused with the certificate log line and
    retried; the real address then works. (Check the log line for Supabase's own certificate on
    the first real upload: if it is ever refused, Storage moved to a root the camera does not
    carry.)
87. `set_clips` `pre_s` 0: while armed and waiting, the log says the stream is not followed; a
    walk-past still makes a clip, starting up to a second after the first photo.
88. 24 hours armed with clips on (the video pipeline runs all that time): no restarts, free
    memory steady in the logs, the camera not hot to the touch; compare with step 37. Disarm:
    within about 10 seconds "stopped following the live stream", then "rolling buffer given back".
89. `set_clips` `enabled` false while a clip waits: no new clips, the waiting one still uploads.

**Q. Solar (9005)** (a camera with a solar panel and a battery, Full speed, detect mode and
clips on, a schedule set; the portal must know `clips_state` and `power_source` `solar`,
`docs/PORTAL-CHANGES.md` section 12, for steps 94 on; until then the ingest log shows the fields.
Without a solar camera, steps 90 to 93 and 95 can be done on the bench camera with batteries
fitted and USB-C into the main board standing in for the panel)

90. Load 9005 (App and Web). Power source Automatic: by day (USB-C or panel in) uploads say
    `power_source` `mains`; pull the USB-C (night): `battery`, and the log says "detect mode
    paused, camera is not on mains power" (the problem this fixes).
91. Capture settings, SiteSentry, Power source: **Solar panel and battery**. The line under it
    says "It is acting on: Solar panel and battery". The next upload says `power_source` `solar`,
    `power_override` `solar`, `power_detected` `mains` (charging) or `battery`, and carries
    `battery_pct` and `battery_mv` in both cases. Compare `battery_pct` with the camera's own
    Device information with the USB-C out (they should match; with it in, ours reads a little
    high while charging, CamThink's says 0).
92. With the USB-C pulled (night), armed, walk past: the detect burst arrives, with its clip.
    Check-ins come every `battery_s` (30 minutes by default), not every 10 seconds;
    `sitesentry.clips_state` `on`. Send `set_checkin_interval` `battery_s` 300 to make this step
    shorter: check-ins every 5 minutes.
93. Restart the camera: Solar is kept. `set_power` `auto` from the portal: back to step 90's
    behaviour. `set_power` `solar` again: acked.
94. **Low battery** (let the battery run down with the USB-C out, or use a bench supply on the
    battery input set to about 4.3 V, about 29%): when `battery_pct` goes below 30 the log says
    "solar battery at N%, alarm clips paused until it is back to 40% (detect mode carries on)",
    a check-in arrives at once with `clips_state` `paused_low_battery`, and the SiteSentry tab
    says "Clips are paused: the battery is low (N%) ...". Walk past: the photos arrive, no clip
    (no `clips_waiting`). A clip already waiting still uploads.
95. Raise the battery to between 30 and 39% (about 4.4 to 4.5 V): clips stay paused. At 40% or
    more (about 4.6 V, or plug the USB-C in): "alarm clips running again", a check-in at once
    with `clips_state` `on`, and the next walk-past has a clip.
96. Take the battery out (USB-C in, solar): no `battery_pct` or `battery_mv`, clips are not
    paused (`clips_state` `on`).
97. 24 hours on solar outdoors (or a day and a night on the bench pattern): detect mode and clips
    run through the night, no restarts, the battery level in the portal follows the day.

**R. Live video on demand (9006)** (bench camera on mains with Power source Mains, Full speed,
check-ins every 10 seconds; the camera's own RTMP switch off. MediaMTX on
`video.unifiedsec.com.au` with an `rtmps` listener on 1936 serving the Let's Encrypt **full chain**,
and a publish user `cam` whose password the portal (or Lucas, by hand) sets. Until the portal has
section 13 of `docs/PORTAL-CHANGES.md`, send the commands from a test reply)

98. Load 9006 (App only; the 9005 web package stays). Device Information shows `4.3.1.9006`;
    uploads say `fw_version` `us-v4.3.1-6`. Nothing streams: MediaMTX shows no publisher.
99. Send `live_stream` with `rtmp://video.unifiedsec.com.au/live` (plain, port 1935), the key
    `<camera id>?user=cam&pass=<password>` and `duration_s` 60. The next upload acks it; within a
    second or two a check-in arrives with `sitesentry.live_stream` `on`. The log says "live video on
    (connected in N ms)": note N. The log shows `pass=***`, never the password.
100. Open the WebRTC page for `live/<camera id>` on Lucas's phone: the picture appears with the photo
     label, about 1 second behind (as the 9005 bench test). Note the time from sending the
     command to seeing the picture.
101. Wait: after 60 seconds MediaMTX shows the publisher gone; `live_stream` is `off` in the next
     check-in. The log says "live video off".
102. **rtmps**: the same with `rtmps://video.unifiedsec.com.au:1936/live`. `on` within a second or
     two; the picture as in step 100. If it says `failed`, "the video server's certificate was
     refused", the log line "RTMPS: server certificate refused for ... (verify flags 0x...)" says why
     (0x8: MediaMTX serves `cert.pem` without the intermediate: use `fullchain.pem`). **On 9006 this
     failed with an ECDSA certificate: see S below.**
103. A wrong password: `failed`, "the video server refused the stream, check the stream key" (or
     "could not reach the video server" if MediaMTX closes the connection before the publish
     step: note which), with a check-in at once.
104. Replace: while streaming, send a start with a new password and `duration_s` 120: the stream
     reconnects (a short pause in the picture) and runs 120 seconds from that command. Send the same
     URL and key again with a new id: no pause, the end moves out. Send `stop: true`: it ends at
     once.
105. Wrong certificate: `rtmps://` to a host name whose certificate does not match (for example
     MediaMTX reached by IP address): refused, `failed` with the certificate reason.
106. Clips and detect mode together: armed, clips on, stream running: walk past. The burst's photos
     arrive as fast as in step 75, the clip is made and uploaded, and the stream carries on. Open
     the camera's own web page live view too: all three work at once. Note the log's PSRAM pool
     line for clips and that nothing says "not enough memory".
107. Power: `set_power` `battery` while streaming: within a second the stream stops, `failed` with
     "the camera is on battery power, live video needs mains power"; a new `live_stream` is refused
     with that reason. `set_power` `mains` again. Low power mode: refused with its reason.
108. The installer's own stream: switch RTMP on in Application Management (any server), then send
     `live_stream`: refused, "the installer's RTMP stream is on, switch it off on the camera". Switch
     it off; check that the installer's URL and stream key on that page are exactly as before
     (the portal's address never replaces them), also after a restart.
109. Network drop while streaming: unplug the network for 20 seconds and plug it back: `starting`
     during the drop, back `on` after (the RTMP push reconnects). Unplug for 2 minutes: `failed`,
     "the connection to the video server was lost", once the reconnects run out.
110. 30 minutes of 2 minute streams back to back (the portal or a script): no restarts, free memory
     steady in the logs. Measure the data used on the SIM for one 2 minute stream on 4G.

**S. Certificates for live video (9007)** (as R; MediaMTX on `video.unifiedsec.com.au:1936`. To see
what MediaMTX sends, from any computer:
`openssl s_client -connect video.unifiedsec.com.au:1936 -servername video.unifiedsec.com.au -showcerts </dev/null | grep -E "^ *[0-9] s:|i:"`)

111. Load 9007 (App only; the 9005 web package stays). Device Information shows `4.3.1.9007`;
     uploads say `fw_version` `us-v4.3.1-7`. Photos, check-ins and a clip still upload to the
     portal and Supabase Storage (their chains did not change).
112. The RSA certificate from YR2 with the full chain (leaf, YR2, Root YR by ISRG Root X1): send
     `live_stream` with `rtmps://video.unifiedsec.com.au:1936/live`: `on`, the picture as in step
     100. Note "live video on (connected in N ms)".
113. The short chain (leaf and YR2 only, for example a file made from `cert.pem` and the first
     certificate of `chain.pem`): still `on` (Root YR is built in from 9007).
114. An ECDSA certificate (certbot `--key-type ecdsa`, P-256 key, issued from YE1 or YE2), full
     chain: `on`. Note N against step 112: the P-384 checks run in software, expect it a little
     slower, not seconds.
115. The same with `--elliptic-curve secp384r1` (a P-384 key): `on`.
116. Refusals say why: MediaMTX with `cert.pem` only (no intermediate): `failed`, "the video
     server's certificate was refused (not from a trusted root)"; the log line ends "not from a
     trusted root (verify flags 0x8)". `rtmps://` to the server's IP address: "(wrong host name)".
117. A clip upload to `https://wrong.host.badssl.com/` (as step 86): the log says "TLS server
     certificate refused for wrong.host.badssl.com: wrong host name (verify flags 0x4)".
118. Put MediaMTX back on the RSA full chain. Ten live streams in a row: all `on`, no restarts.

**T. Instant wake (9008)** (bench camera on mains with Power source Mains, Full speed, check-ins on;
the portal's wake server on `video.unifiedsec.com.au:8883`, installed by its
`public/setup/wake-server.sh`)

119. Load 9009 (App only; the 9005 web package stays; 9009 is 9008 with NanoMQ's refusals read).
     Device Information shows `4.3.1.9009`; uploads say `fw_version` `us-v4.3.1-9`. Before the portal sends `set_wake`, the `sitesentry`
     block says `"wake": "off"`. Photos, check-ins, clips and live video work as on 9007.
120. The portal sends `set_wake`. The log shows "instant wake set to
     mqtts://<id>:***@video.unifiedsec.com.au:8883 topic ss/<id>/wake", then "instant wake
     connected", and a check-in carries `"wake": "connected"` within a second or two. On the server,
     the broker's log shows the camera logged in as its id with keepalive 60. Search the camera's
     log and the broker's log for the key: it is in neither.
121. The portal moves the camera to 60 second check-ins (`set_checkin_interval`): check-ins every 60 s.
122. **Timing.** Press Take a photo, then Live video, in the portal, 10 times each, a minute apart:
     every time the log shows "wake check-in started N ms after the wake was heard, answered in M ms"
     (note N and M), the photo arrives within about 2 seconds and the live picture within about 3 to
     4. For the whole path, compare the wake server's publish time with the portal's ingest time of
     the check-in. If a 4G camera is to hand, repeat on 4G after 2 minutes of quiet each time (the
     modem idle): note the extra time.
123. **24 hours** connected with a wake every few minutes: no restarts, `connected` throughout (or
     back within a minute after a network drop), no "not enough memory on the camera for instant
     wake" and no "MQTT client task create failed" in the log.
124. **Bursts**: queue 5 commands at once (for example 5 photo requests): the camera sends one or two
     check-ins for them, not five, and all 5 commands are done.
125. **The installer's MQTT**: switch on the camera's own MQTT setting (Application Management,
     MQTT) to a test broker: it connects and works as on stock firmware, and the wake stays
     `connected`.
126. **Power**: set Power source to Battery on the camera's web page: within a second `failed`, "the
     camera is on battery power, instant wake needs mains or solar power", with a check-in; the
     portal goes back to 10 second check-ins. Set it back to Mains: `connected` within a second or
     two. The same with Power mode Low power ("the camera is in low power mode, ...").
127. **Server down**: stop the wake server: `failed`, "the connection to the wake server was lost",
     with a check-in, within a second (a silent network loss is noticed by the missing pings, within
     about a minute). Commands keep arriving at the check-ins. Start it again: `connected` after the
     back-off (5 s, 10 s, 30 s, then every 60 s).
128. **Rotate**: staff rotate the camera's wake key; the portal sends a new `set_wake`: the camera
     reconnects with the new key and is `connected`; the old key is refused by the server.
129. **Restart** the camera: `connected` again about 15 to 20 seconds after it starts, with no new
     `set_wake`.
130. **Off**: `set_wake` `enabled: false`: `"wake": "off"` with a check-in at once, and still off
     after a restart.

**U. Live video quality (9010)** (bench camera on mains with Power source Mains, Full speed, on
Wi-Fi; the same still, dim, indoor scene with a plain wall as on 1 Dec, lit the same way)

131. **Before loading 9010**, on 9009: start live video on the dim scene for 2 minutes, then search the
     camera's log for "QP floor raised to". Found means CamThink's escape raised the floor in that
     session (note the number and the `enc ret`: -8 is an output buffer overflow); not found means it
     did not, and the blocks came from the bit rate. Take a screenshot of the wall in the portal.
132. Load 9010 (App only; the 9005 web package stays). Device Information shows `4.3.1.9010`;
     uploads say `fw_version` `us-v4.3.1-10` and `"video_quality": "standard"`. The log shows
     "encoder started: 1280x720, video quality standard (2000000 bit/s, qp 18 to 40)" when a
     stream or clip lead-in starts.
133. **The dim scene in standard**: live video for 2 minutes, nobody moving. In the check-ins, note
     `video.fps`, `kbps`, `qp_avg`, `qp_floor`, `overflows`, `errors`; screenshot the wall. Expected:
     `fps` 30, `qp_floor` 0, `overflows` 0. `qp_avg` 30 or more here means the bit rate is spent on
     sensor noise.
134. **The same in hd**: send `set_video` `hd` while the stream runs. The log shows "encoder restarted
     for video quality hd (4000000 bit/s, qp 18 to 40)"; the portal's player keeps playing (at most
     a short jump, no reconnect, no "starting"); the next check-in says `"video_quality": "hd"` and
     `video.quality` `hd`, `target_kbps` 4000. Two minutes, the same numbers and a screenshot. Expected:
     `qp_avg` lower than in step 133 (1 to 3 lower is what the build computer's numbers suggest for
     a noisy scene), the wall less blocky. Put the two screenshots side by side for Lucas.
135. **The numbers in the portal**: the log line every 30 seconds ("video hd 1280x720 30 fps ...")
     matches the latest check-in's `video` object. `kbps` stays near or under `target_kbps` (a still
     scene often uses less). Stop the stream with nothing else running: the next check-in has no
     `video` object.
136. **Motion**: in hd, then standard, walk across the scene for a minute. The picture follows
     smoothly, with no grey or broken frames at key frames (every second); note the highest `kbps`
     and `qp_avg` while moving and `errors` (each is one dropped frame; a few a minute is CamThink's
     known VENC timeout).
137. **Lights on**: `qp_avg` falls and the wall's texture comes back, in both settings.
138. **Clips in hd**: with clips on, `max_mb` 4 (the default): walk in to make a detection. The clip
     plays to the end in the portal; note its length (expected about 8 seconds, the log says it
     stopped at the size limit) and size. Send `set_clips` with `max_mb` 6 and repeat: about 10
     seconds, about 5 MB. Then the same in standard (`max_mb` 4): about 10 seconds, about 2.5 MB.
139. **The camera's own web page** live view plays in hd and in standard (the web page's limit is
     now 768 KB a frame).
140. **30 minutes in hd**: keep live video running for 30 minutes (three 10 minute `live_stream`
     requests back to back, or Keep watching). Throughout: `fps` 30, `overflows` 0, `qp_floor` 0,
     no restart (uptime keeps counting), no "Queue full" or "Frame too large" lines from RTMP in the
     log. **Heat**: note the camera's case temperature by hand or with a thermometer at the start
     and after 30 minutes, and the same for 30 minutes of standard the same day; hd should be no
     warmer (same picture size, the encoder does the same work). **Memory**: note the PSRAM pool use
     the log prints when a clip lead-in starts ("PSRAM pool N KB used of M KB") at the start and
     after the 30 minutes; it must not have grown.
141. **Kept across a restart**: set `hd`, restart the camera: the first check-in says
     `"video_quality": "hd"`. Send `standard` back at the end.
142. If `overflows` is ever above 0 or `qp_floor` above 0 in any step, save the camera's log: from
     9010 that is not expected in any real scene, and the log says what the ladder did.

**V. Image colour and exposure (9011)** (bench camera on mains with Power source Mains, Full speed,
Image Management ISP mode Indoor, Grayscale off; the same office under the white LED panels as on 1
Dec; a white sheet of paper and something with known colours, for example a colour checker or a
red, green and blue object, in the middle of the picture; the lights as they normally are)

143. **Before loading 9011**, on 9010: start live video for 2 minutes. Note `video.fps` from two
     check-ins and take a screenshot. On the camera's web page (signed in), open
     `/api/v1/isp/awb` and `/api/v1/isp/aec` in the browser and save both answers: expected
     `"enable": true`, `"mode": "auto"`, `current_gains` not equal to any profile's `isp_gain`, and
     `"current_ccm": { "enable": false }` (the automatic white balance never started), and
     `"anti_flicker_freq": 0`.
144. Load 9011 (App only; the 9005 web package stays). Device Information shows `4.3.1.9011`; uploads
     say `fw_version` `us-v4.3.1-11`. Start live video: the check-ins carry `sitesentry.image` with
     `"running": true`, `"wb": "auto"`, `"anti_flicker": "50"`, `"anti_flicker_now": "50"`,
     `"awb_ok": false`, `"awb_problem": "profile D65 (6500 K) has no reference colour"`, `"wb_gains":
     null`, `"ccm": false`. The picture is still yellow-orange (nothing about the colour is changed by
     default). `/api/v1/isp/aec` now says `"anti_flicker_freq": 50`.
145. **The frame rate**: in the same check-ins compare `image.sensor_fps` with `video.fps`, and note
     `exposure_us`, `exposure_max_us`, `gain_db`, `lux`, `exposure_limits_fps`. Expected:
     `sensor_fps` 30, `exposure_us` 30000 or less, `exposure_limits_fps` false. If `video.fps` is
     still 16 or 17 while `sensor_fps` is 30, frames are lost after the sensor (the pipeline), not by
     exposure: save the camera's log for the next build. If `sensor_fps` itself is 16 or 17, that
     contradicts the code: save the log and the two API answers.
146. **Each preset on the office scene**, live video running, one `set_image` at a time, 30 seconds
     each: `wb` `warm`, `office`, `neutral`, `daylight`. For each: the picture changes within a
     second or two with no reconnect; the next check-in shows `"awb": "manual"`, `wb_profile` A,
     TL84, D50, D65 and `color_temp` 2856, 4000, 5000, 6500; `wb_gains` as in the table above;
     `"ccm": true`; the log has "white balance fixed on profile ...". Take a screenshot of each with
     the white paper in view. Expected: `office` makes the paper white or nearly; `warm` turns it
     blue; `neutral` and `daylight` turn it orange-pink. Put the five screenshots (auto and the four)
     side by side for Lucas, and note which looks right. `/api/v1/isp/awb` shows `"mode": "manual"`
     and `current_color_temp` of the preset.
147. **Back to auto**: `wb` `auto`: the picture goes back to the yellow-orange of step 144 within a
     second (not left on the last preset), `"awb": "auto"`, `"awb_ok": false`.
148. **Is CamThink's tuning right for this camera?** With `office` set, look at the colours of known
     objects: reds, greens, blues and skin tones should look natural, and the paper neutral in the
     middle and at the edges. Note anything off (for example a green or magenta tint on the paper).
     This decides whether the proposed fix for `auto` (the list ended at D50, see "The fix") can be
     tried in a later build, and whether a measured tuning is needed.
149. **Anti-flicker**: with `office`, point the camera at a plain wall under the LED panels: the
     picture has no rolling dark bands. Send `anti_flicker` `off`: `anti_flicker_now` `off`,
     `exposure_us` up to 33266 again; watch for bands or a slow pulsing brightness for 30 seconds
     (bands mean the panels flicker at 100 Hz, and 50 must stay). Send `60`: bands may come back.
     Send `50` again at the end. Note `video.fps` in each: it should not change with anti-flicker.
150. **Scene**: `scene` `outdoor`: the Image Management page shows Outdoor after a reload; the
     picture has less contrast (expected: the same sharpness, flatter shadows); `isp_mode`
     `outdoor`; `wb` stays `office`. `scene` `indoor` back: the page shows Indoor.
151. **Partial and refused**: `{ "wb": "office", "max_exposure": "smooth" }` is refused, "max_exposure
     is not supported on this camera", and nothing changes; `{ "anti_flicker": 50 }` (a number) is
     refused, "anti_flicker must be off, 50 or 60"; `{}` is refused, "set_image needs wb,
     anti_flicker or scene".
152. **Kept across a restart**: with `office` and `50`, restart the camera: the first photo and the
     live video are already `office` colours (no yellow first frames), `sitesentry.image.wb`
     `office`, `/api/v1/isp/awb` `"mode": "manual"`, `current_color_temp` 4000.
153. **Photos and clips**: with `office`, take a photo from the portal (`capture`) and make a
     detection with clips on: both have the same colours as the live video.
154. **Grayscale**: turn Grayscale on in Image Management: grey picture. Off: back to `office`
     colours (9010 stayed grey or kept the old colours until a restart). Then with `wb` `auto`:
     Grayscale on and off: back to the step 144 picture.
155. **Custom tuning**: on Image Management choose ISP mode Custom (with a saved profile; Export
     then Import the exported file if the camera has none), so the camera runs the custom tuning: `set_image` `wb` `office` is refused, "custom ISP
     tuning in use: send scene to replace it", and the picture does not change. `set_image` `wb`
     `office`, `scene` `indoor`: accepted, the page shows Indoor, the picture is `office`.
156. Leave the camera on whichever preset looked right in step 146 (most likely `office`) with
     anti-flicker 50, and note it for Lucas.

**W. Automatic white balance (9012)** (the same setup as V: bench camera on mains, Full speed, ISP
mode Indoor, Grayscale off, the office under the white LED panels, the white paper and the coloured
objects in the middle of the picture)

> 9013: sections V and W expect the IMX335 table's numbers; the bench camera is an OS04C10. For the
> white balance numbers use section AA; V's anti-flicker, scene and frame rate steps stand.

157. **Before loading 9012**: set the camera to `wb` `auto` (`set_image`), start live video and take a
     screenshot with the paper in view (the 9011 picture: yellow-orange). Keep it and step 146's
     `office` screenshot for the comparison.
158. Load 9012 (App only; the 9005 web package stays). Device Information shows `4.3.1.9012`; uploads
     say `fw_version` `us-v4.3.1-12`. The camera's log, soon after the camera starts, has
     "SiteSentry: automatic white balance leaves out D65 (6500 K): it has no reference colour", and
     no "automatic white balance could not start".
159. **auto works**: with `wb` `auto` (nothing to send if it was left on auto), start live video.
     Within a second the picture is no longer yellow-orange. The next check-in's `sitesentry.image`
     has `"awb": "auto"`, `"awb_ok": true`, no `awb_problem`, `wb_gains` not `null`, `"ccm": true`,
     and `color_temp` near 4000 (expected `"wb_profile": "TL84"`, `"color_temp": 4000`,
     `"wb_gains": [1.77, 1, 2.35]` under these panels, or a value between 2856 and 5000 with
     `wb_profile` `null` if the panels are warmer or cooler than TL84). The log line every minute
     reads "wb auto (auto, ... K)". `/api/v1/isp/awb`: `"enable": true`, `"mode": "auto"`,
     `current_color_temp` the same as `color_temp`, three profiles (A, TL84, D50) and two free slots.
160. **Compare the office scene**: take a screenshot with the paper in view and put it beside step
     157's (9011 auto) and step 146's (`office`). Expected: 9012 auto looks like `office`, or very
     close; the paper white or nearly. Note any tint (green, magenta, still warm) for Lucas.
161. **Stays put**: leave live video running for 5 minutes without moving the camera. `color_temp`
     does not change between check-ins, and the picture does not pulse or shift colour.
162. **Changes with the light**: with live video running, light the paper with a warm lamp
     (incandescent or warm white LED) close to it for 30 seconds, then take it away; then, if there
     is a window, point the camera at the daylit window area for 30 seconds. Expected: with the lamp,
     the picture stays neutral and `color_temp` falls towards 2856; in daylight `color_temp` goes to
     5000 (it cannot go above: the list ends at D50), and the picture may look a little warm in
     shade; back in the office it returns to about 4000 within a second or two.
163. **Presets as in 9011**: send `wb` `daylight`: `"awb": "manual"`, `"wb_profile": "D65"`,
     `"color_temp": 6500`, `wb_gains` `[2.45, 1, 1.55]` (as 9011; it is not moved to D50), and
     `/api/v1/isp/awb` lists all four profiles. Then `office`: TL84 4000. Then `auto` again: within a
     second the picture is back to step 159's, `"awb_ok": true` (9011 went back to yellow-orange).
164. **Kept across a restart**: with `auto`, restart the camera: the first photo and the live video
     already have step 159's colours after a few frames; `awb_ok` true.
165. **Photos and clips**: with `auto`, take a photo from the portal (`capture`) and make a detection
     with clips on: both have the same colours as the live video.
166. **Custom tuning untouched**: export the tuning on Image Management, choose ISP mode Custom with
     that file imported: `sitesentry.image.isp_mode` `custom`, and the camera uses the custom tuning
     as saved (if it was exported while in auto on 9012, it has three profiles and auto works; a file
     exported on 9011 has D65 without a reference colour, and `awb_ok` is false with the D65 reason,
     with the log line once). Then `set_image` `scene` `indoor`: accepted, and within a second
     `awb_ok` is true and the colours are step 159's, with no restart (the algorithm is restarted with
     the built-in list).
167. Leave the camera on `wb` `auto` with anti-flicker 50 if step 160 looked right; if `office` looked
     clearly better, leave it on `office` and note why for Lucas.

**X. Recording mode (9013)** (bench camera on mains with Power source Mains, Full speed, detect mode
on, check-ins every 10 s, instant wake on, the site armed unless a step says otherwise; the 128 GB
high-endurance card as bought. The portal's side may not be built yet: then send the commands by
hand in a reply and read the camera's uploads in the ingest log.)

168. **The card**: send `set_record_mode` `{ "mode": "recording" }`: acknowledged. Within a few
     seconds a check-in has `sitesentry.record_mode` `recording`, `recording.state` `waiting`,
     `sd.status` `ok`, `fs` `exFAT`, `size_mb` about 121,000, `count` 0. The log has "SD card new"
     and the memory line (8192 KB, and how full the PSRAM pool is: note it).
169. **Refusals**: Power source Battery, send it again: refused "the camera is on battery power,
     recording needs mains power" (and `state` `paused_on_battery` meanwhile). Back to Mains. Take
     the card out: `sd.status` `missing` within about 2 s (a check-in), and `set_record_mode` is
     refused "no SD card". Card back in: `ok` again.
170. **Walking past**: walk through the view for about 10 s and out. The alarm burst uploads as
     before. Log: "recording ... started", then about 5 s after you left "... closed", and within a
     second a check-in with one `recordings_new` entry: `duration_ms` about 2 to 3 s plus your time in
     view plus 5 s, `classes` `["person"]`, `peak_confidence`, `bytes` about 0.25 MB a second.
171. **Staying in view**: stand in view, moving a little, for 90 s (past the 30 s cooldown). One
     recording covers the whole time (not three), the alarm bursts still come every 30 s, and
     `dropped_frames` stays 0. Drive or push a vehicle through: `classes` has `vehicle`.
172. **The cap**: with `max_s` 60 (send it), stay in view 2.5 minutes: three files, the first two
     60.0 s (within a second), each starting where the last ended (their `start` 60 s apart). Put
     `max_s` back to 300.
173. **The index**: the recordings are in the portal's timeline (or in the check-ins); once
     acknowledged they are not sent again; `sd.oldest`, `newest` and `count` move.
174. **Playback**: press play in the portal (or send `upload_recording` with a signed address):
     acknowledged, a check-in with `recording_upload` (`total_bytes` equal to the entry's `bytes`),
     `sent_bytes` growing in the next check-ins, then `recording_done` with the same `bytes` and a
     `sha256` that matches the stored object (download it, `sha256sum`). Play it on an iPhone in
     Safari and on Android in Chrome: it starts within a couple of seconds, seeks, and the label's
     time matches `start`. Note how long the upload took over 4G and its size.
175. **Playing while recording**: start a playback of a long recording and walk in view while it
     uploads: the new recording is made (`dropped_frames` 0), the alarm photos go first (the upload
     may pause, "gave way" in the log), and the playback finishes.
176. **A recording that is not there**: send `upload_recording` with a made-up id
     `20260101T000000Z_00000000`: acknowledged, then `recording_failed` `gone`.
177. **The card on a computer**: after a recording has closed, take the card out and read it on a
     computer: `/rec/<day>/<id>.mp4` plays in VLC (index at the end). The computer's disk check
     (Windows "Scan and fix", macOS First Aid) may report one cluster used by no file: that is
     FileX's fault tolerance log, let it be (or let it free it; the camera makes a new one). Put it
     back: "SD card known", nothing listed gone or new again, no "SD fault tolerance not on" line in
     the log.
178. **24 hour soak**: leave it armed in Recording mode for 24 hours where people or traffic pass
     (or walk past every hour). At the start and the end note: the case temperature (an IR
     thermometer, same spot), `sd.free_mb` and `count`, `dropped_frames` (must stay 0), the PSRAM
     pool line, and `health.uptime` (no restarts). Free space should fall by about the recorded time
     x 0.25 MB a second. If there is a spare small card (8 to 16 GB), fill it the same way to see
     `full_cycling`: the oldest recordings go, `recordings_gone` lists them, and `free_mb` stays above
     5% of the card plus 160 MB.
179. **Power cut while recording**: walk in view and pull the power 10 s into the recording. Power
     back on: the log says "1 finished after a cut", and the recording is listed with `cut_short`
     true and a length up to the cut less about a second; it plays on the phone up to the cut. Do it
     again pulling the power just after you leave view (while it waits `post_s`). Wait 10 minutes
     between cuts, or the third quick restart trips the start-up guard (safe mode, expected).
     After the last cut, check the card on a computer as in 177: no damage beyond the one log
     cluster. Also note how long a photo upload takes before and after this build (the fault
     tolerance adds a few small writes to every file change on the card).
180. **Card pulled while recording**: walk in view and pull the card 10 s in: "the SD card was taken
     out", `sd.status` `missing` and `state` `no_card` within a couple of seconds, no restart, the
     alarm photos still upload. Card back: "SD card known ... 1 finished after a cut", that recording
     listed `cut_short`, and the next walk past records again.
181. **Another card**: put in a different card (empty, or formatted FAT32 on a computer): the 128 GB
     card's recordings appear in `recordings_gone`, the new one works (`fs` `FAT32` if so) and gets
     recordings. Put the 128 GB card back: its recordings are listed new again.
182. **Power source check-in (decision 229)**: with the camera on its USB-C supply and batteries in,
     Power source Auto, unplug the supply: within about 5 s a check-in has `health.power_detected`
     `battery`, and `recording.state` `paused_on_battery`. Plug it back: another within 5 s with
     `mains`. Unplug and plug quickly 5 times: no more than one such check-in every 30 s.
183. **Switching**: `set_record_mode` `clips`: the next detection gives a clip upload and no
     recording; the log gives the recorder's memory back after 10 s. `recording` again, then `off`:
     no clips, no recordings, the alarm photos still upload. Restart the camera: the mode is kept.
184. Leave it in Recording mode with the defaults for Lucas, and note for him the upload time, the
     sizes and the case temperature from 174 and 178.

**Y. Hang recovery (9013)** (bench camera on mains, Full speed, check-ins every 10 s, detect mode
on; the serial console connected for 185 and 186)

185. **A stalled task**: on the serial console type `sitesentry_stall sitesentry`. Check-ins stop;
     about 3 minutes later (180 s) the log says "SiteSentry supervisor: restarting the camera (test):
     sitesentry made no progress for 181 s; ..." and the camera restarts by itself. The first
     check-in after the start has `sitesentry.last_restart` with `reason` `test`, `at_uptime_s`, and
     the detail (free memory, stack low marks, the states). The next check-ins do not have it.
186. **The supervisor itself**: `sitesentry_stall supervisor`. 30 to 46 s later (9014; 16 s in
     9013) the hardware watchdog restarts the camera; `last_restart` `reason` `watchdog`,
     `at_uptime_s` null, `restarts_in_row` 1, `recovery` false.
187. **The portal not answering, Wi-Fi up**: on the Webhook page set a URL on a host that does not
     answer (or block the portal at the router) and press Save. After 5 minutes the camera restarts
     (`no_checkin` in the log). Leave it blocked: the next restart comes after 15 minutes, then 45,
     then no more (note the times; the start-up guard may turn on `safe_mode` first, which also ends
     it). Put the right URL back: `last_restart` arrives, and after 30 minutes up the log says
     "restarts in a row cleared".
188. **Wi-Fi down**: switch the access point off for 20 minutes: no restart (the link is down). Back
     on: check-ins resume with no `last_restart`.
189. **Firmware update**: with detect mode and clips on, load this same App again from the web page:
     no restart during the update (only the update's own at the end, with no `last_restart`).
190. **Changing the ISP while it runs** (the race fixed in 9013): with live video running, change
     anti-flicker and the ISP mode on the stock web page ten times, quickly, and send `set_image` `wb`
     `office` then `auto`: no freeze, no restart, the picture settles each time.
191. **The 24 hour soak** (with step 178): `health.uptime` keeps growing and no `last_restart`
     arrives. If one does, copy its `detail` for Claude.
192. **Brown-out** (only with an adjustable bench supply): lower the supply until the camera resets,
     then back: `last_restart` `brownout`.

**Z. The label on top of the AI boxes (9013)** (live view open on the camera's web page, AI and
"overlay results" on, the label on with `live_view`)

193. Walk towards the camera until your box reaches the bottom of the picture: the green box and its
     caption stop at the top of the label's rows; the label (logo, names, time) is never covered, at
     `small`, `medium` and `large`.
194. While walking past, take photos from the portal (`capture` 3): the photos have the label and no
     boxes; the live view's label never flickers or darkens.

**AA. White balance on the OS04C10 (9013)** (bench camera under the office's 4000 K LED panels, live
video on the web page, a white sheet of paper filling the middle of the picture, Image Management ISP
mode Indoor)

195. **Auto under the panels**: send `set_image` `wb` `auto` (or leave it). Within a second or two the
     paper looks white, not yellow-orange. A check-in has `sitesentry.image` `"sensor": "OS04C10"`,
     `"awb": "auto"`, `"awb_enabled": true`, `"awb_ok": true`, `color_temp` near 3800 and `wb_profile`
     `TL84` (or `null` while it blends), `wb_gains` near `[1.80, 1, 1.90]`, `ccm` true. 9012 showed
     `awb_enabled` false, `color_temp` 6500 and `[2.19, 1, 1.45]` here.
196. **Each preset's gains**: send `wb` `warm`, `office`, `neutral`, `daylight` in turn. Each check-in:
     `"awb": "manual"`, `wb_profile` `A+TL84`, `TL84+D65`, `TL84+D65`, `D65`, `color_temp` 2850, 4000,
     5000, 6500, `wb_gains` `[1.40, 1, 2.19]`, `[1.85, 1, 1.84]`, `[2.03, 1, 1.63]`, `[2.19, 1, 1.45]`.
     The paper goes from blue-ish (`warm` under these panels) to warm (`daylight`), each a visibly
     different white.
197. **Flipping live**: with live video running, send `office`, then `auto`, then `daylight`, then
     `auto` again, a few seconds apart: no restart of the stream; after each `auto` the paper is white
     again within a second or two and `awb_enabled` is true.
198. **Daylight and tungsten**: point the camera at a daylit window area for 30 s: `color_temp` rises
     towards 6500 and the picture stays neutral; light the paper with a warm lamp (incandescent or warm
     white LED) close to it: `color_temp` falls towards 2500 and the paper stays white.
199. **After a restart and a scene switch**: restart the camera with `auto` set: the first photo and
     the live video already have step 195's colours and `awb_enabled` is true. Then switch Image
     Management to Outdoor and back to Indoor (or `set_image` `scene`): `awb_enabled` stays true and the
     colours stay right. Repeat with a preset set (`office`): it stays `office` after the restart and
     after the scene switch.

**AB. The restart loop and the damaged card (9014)** (bench camera on the 2.4 A supply, mains, Full
speed, check-ins every 10 s, detect mode on; the serial console connected; a spare card that may be
lost)

200. **Load 9014 with the bench card taken out.** The camera starts and checks in; no restart for
     15 minutes; `sitesentry` has no `recovery`. The web page opens and shows the SiteSentry settings.
201. **Recovery on purpose**: `sitesentry_stall supervisor` twice in a row (wait for the camera to
     come back between them). After the second restart the first check-in has `last_restart`
     `watchdog` with `restarts_in_row` 2 and `recovery` true, and `sitesentry.recovery` with
     `clears_in_s` about 600. The log says "RECOVERY". Check-ins carry on; the web page works; a
     firmware update from the web page works (load 9014 again). 10 minutes later the log says
     "recovery ended" and `sitesentry.recovery` is gone.
202. **Brown-out, then start** (adjustable supply): with a card in and Recording mode on, lower the
     supply until the camera resets, then back. `last_restart` `brownout`, `restarts_in_row` 0 or as
     before, no loop: the camera is up 10 minutes later and `sd.status` is `ok` (FileX finished or
     undid the cut write when the card was opened).
203. **The bench card (the one from 2 Dec), as it is**: put it in and restart. Either the camera uses
     it, or it reports `sitesentry.sd` `status` `error` with a plain `reason` and carries on: photos
     upload, check-ins every 10 s, the web page opens. At no time does it restart more than twice in a
     row. Copy the log for Claude.
204. **A capture soon after the start, with a preset stored** (the 2 Dec trigger): with `set_image`
     `wb` `office` stored and detect mode on, restart the camera and press Take photo in the portal
     within 10 s of the first check-in, ten times over ten restarts. Every photo arrives, check-ins
     carry on, no restart. Then the same with Live video running, and with the card out.
205. **Pull the card while it is used** (Recording mode, a recording running): uploads and check-ins
     carry on; `sd.status` `missing`. **Reinsert it**: it is opened again and `sd.status` returns to
     `ok` (or `error` with a reason, and the camera carries on).
206. **A card left alone comes back**: after step 203 left the card alone, take it out, format it as
     exFAT on a computer, put it back: `sd.status` `ok`, no restart.
207. **Safe mode keeps check-ins** (detect mode on, mains, Full speed): power-cycle 3 times quickly so
     the fourth start is in safe mode. The portal's last seen time keeps moving every 10 s, the
     uploads say `safe_mode` true with `safe_mode_reason` `unstable_starts`, and a portal command
     (Check in now, a photo) still reaches the camera. After 10 minutes up, safe mode ends by itself.
208. **A count left by an older build is cleared**: on 9013 or 9012, trip safe mode (step 207), then
     load 9014 from the web page: the first start of 9014 says `guard_starts` 0 and `safe_mode` false,
     and the camera log says the count was cleared.

Not tested on the bench for now (not built): the SD archive and `upload_original`, battery
check-ins on a timed wake, the NE303 PIR gate.

## Known limits and what is not built

- **Not tested on hardware.** Everything above is the plan to find out.
- **The 2 Dec loop (9014)**: which of the SD driver's three paths stopped the bench camera is not
  proven without the card or the serial log (see "The restart loop and the damaged card"). A
  FileX operation already running on a card that hangs inside FileX cannot be stopped part way; the
  camera then restarts (the supervisor, or the IWDG) and leaves that card alone next time.
- **Recovery keeps detect mode and live video on**: Recording mode, clips, instant wake, the card,
  a stored white balance preset and the supervisor's judging are turned off. A fault in another part restarts the camera at
  most about once every 11 minutes.
- **Live video quality** (9010):
  - **Not measured on a camera**: the real frame sizes, QP and bit rate of the dim scene, the
    encoder restart on `set_video`, heat and memory over time (bench section U). The cause of the 1
    Dec picture is narrowed to two (the floor or the bit rate), not proven; the new numbers say which.
  - **1920x1080 is not built** (see "HD: why not 1920x1080"); `hd` is 1280x720 at 4 Mbit/s.
  - **Noise is the bigger lever in dim scenes**: more bits help by only 1 to 2 QP there. The encoder
    library has a noise filter (`noiseReductionEnable`, `H264Denoise.c`, only where the hardware
    has it: `hwCfg.dnfSupport`) and the ISP has its own; neither is tried, both need a camera.
  - **Pipe 1 stays RGB565** (see "YUV instead of RGB565"): smooth dim gradients can show steps.
  - **`qp_avg` is the frame QP the rate control chose**; with macroblock rate control on, the QP of
    single blocks varies a little around it.
- **Image colour and exposure** (9011):
  - **Not tested on a camera**: the colours of each preset, the hot-swap, anti-flicker against the
    office's lights and the frame rate numbers (bench section V).
  - **`auto` works from 9012** ("Automatic white balance fixed (9012)"), shown with ST's own code
    on the build computer, not yet on a camera (bench section W).
  - **The profiles are CamThink's own** (their reference colours are ST's, from the MiniLBox
    module), not a measured tuning for this lens; whether they are right is bench steps 148 and
    160. In auto, daylight and shade sit on D50 (5000 K, the bluest profile with a reference
    colour), a little warm; measuring D65's reference colour on this camera would let auto use it.
  - **The 16 to 17 frames a second is not fixed**: the code shows the exposure is not the cause; 9011
    reports `sensor_fps` so the bench can see where frames are lost.
  - **`max_exposure` is not built** (it cannot raise the frame rate on this camera).
  - **Dark corners**: no lens shading correction exists in this ISP.
- **Recording mode** (9013):
  - **Not tested on a camera** (bench section X): the camera's own encoder output in the recorder,
    the real card's speed and stalls, the PSRAM pool's real headroom, heat over 24 hours, Safari on
    an iPhone, a big PUT to Supabase over 4G, the hardware's power reading on a mains cut.
  - **Mains or solar, Full speed only**: a battery camera cannot record (it sleeps).
  - **Detections are detect mode's looks**, once a second (`interval_ms`): someone crossing the view
    between two looks starts no recording, as for alarms. `bicycle` and `motorcycle` count as
    `vehicle`.
  - **An upload starts again from the beginning** after a dropped connection (no resume).
  - **Results are kept in memory**: `recording_done` or `recording_failed` not yet reported when the
    camera restarts is lost (the file may be in Storage); the portal should time a request out.
  - **A card replaced while the camera was off** is not seen as replaced (its recordings are not
    listed gone); **a card from another camera** is used as it is, and its recordings not yet
    acknowledged are listed as this camera's.
  - **No web page switch** for the mode (the `record` block is read only); the Alarm clips switch
    selects clips mode.
  - **The day folders are left** on the card when their last recording is overwritten (one small
    folder a day).
  - **The `start` is the camera's clock**: with the clock not set the id is `00000000T000000Z_...`
    and `start` null.
  - **A power cut can still cost one cluster on exFAT** (about one cut in 250 in the test): 128 KB
    marked used by no file, until the card is checked on a computer or formatted. FileX's media
    check could free these at start-up, but it needs memory and time on a 128 GB card, so it is not
    run.
  - **FileX's fault tolerance is not tested on a camera** (bench 177 and 179): the extra small writes
    on every file change, and how a card that has been in a computer is handled.
- **Hang recovery** (9013):
  - **Not tested on a camera** (bench section Y). **The 1 Dec freeze's cause is not proven**: the ISP
    race fixed in 9013 fits what Lucas may have done, but with no log from the frozen camera it is not
    certain. The next freeze becomes a restart within 3 to 5 minutes with a report that names the task.
  - **Uploads of clips and recordings are not limited** (a 150 MB PUT over a slow link can take long);
    they hold no lock the rest needs.
  - **A hard fault shows as `watchdog`**: the fault handler waits for the watchdog, and nothing is kept
    to tell the two apart.
  - **CamThink's MQTT client** can still wait for ever when stopping (`ms_mqtt_client_stop`): caught by
    the wake heartbeat, not fixed in their code.
- **Patch 4 (SD archive, `upload_original`) is not built.**
- **Battery cameras do not wake for check-ins.** A battery NE301 picks up commands at the wakes
  it already makes (the daily check photo, the button). A timed 30 minute wake needs a new
  wake duty in `Custom/Core/System/wake_scheduler.c` and U0 sleep handling, which should be built
  and tested with a camera in hand.
- **The roots are built in.** A server whose chain ends at a root not in the bundle (ISRG X1, X2,
  YR, YE, GlobalSign R3, DigiCert G2, GTS R1, R4) is refused until a new build adds it. Elliptic
  curve signatures other than P-256 (P-384, P-521) are checked in software since 9007; the camera
  cannot sign with them (it never needs to as a TLS client).
- **Expired certificates are not refused**: the camera's mbedTLS is built without date checks
  (`MBEDTLS_HAVE_TIME_DATE` is off in CamThink's configuration), as in stock firmware. The host
  name and the chain to a trusted root are checked.
- **No automatic fall-back if the certificate check fails.** DECISION: an attacker could cause
  that failure on purpose. A camera that cannot verify the portal stops uploading (the photos
  wait on the camera) until the certificate or the camera's CA setting is fixed. A build with
  the check off can be made with `-DSITESENTRY_WEBHOOK_VERIFY_TLS=0` if the bench shows a problem.
- **A `capture` command on a battery camera** can be cut short if the camera goes to sleep
  during it; it is then done again at the next wake (an extra photo or two, never a lost
  command).
- **Burst photos are not exactly 1 second apart** in instant upload mode (see patch 6).
- **Live video needs a check-in to start** (9006): the camera only hears `live_stream` in the reply
  to an upload or check-in, so on mains it starts within about 10 seconds (`mains_s`), and on solar
  only at the next check-in (`battery_s`, 30 minutes by default). From 9008, with instant wake
  connected, the portal's wake brings that check-in within about a second, also on solar.
- **Instant wake** (9008):
  - **Not on battery cameras** (contract): the connection is held only on mains or solar in Full
    speed. A battery camera still picks up commands at its existing wakes.
  - **A server that silently refuses the topic cannot be seen.** mosquitto's access list, for
    example, accepts a subscription to a topic the camera may not read and then delivers nothing;
    the camera reports `connected` and never hears a wake. The server's access list must be right
    (`pattern read ss/%u/wake`), and the portal can test it by waking a camera after `set_wake`.
  - **4G paging**: on 4G an idle modem may take up to a second or two to be reached; to be measured
    on the bench (step 122).
  - **Memory**: about 125 KB of PSRAM while connected and a 16 KB task stack from the FreeRTOS
    compatibility heap (256 KB, shared with the stock MQTT client and the network drivers). If that
    heap is short the wake reports "not enough memory on the camera for instant wake"; it is not
    measured on a camera yet (bench step 123).
  - **One wake server**: the camera keeps one connection; a new `set_wake` replaces it.
  - **NanoMQ 0.25.7: a refused login that reuses a camera's client id knocks that camera's live
    connection off** (checked on the build computer: anyone who can reach the server and knows a
    camera's id, which is not secret, can do it, without the key). The camera reports `failed`, "the
    connection to the wake server was lost", checks in, and reconnects through its normal back-off
    (5 s, 10 s, 30 s, then every 60 s), so it fails safe: commands still arrive at the check-ins and
    the portal goes back to 10 second check-ins while it is not connected. Repeated on purpose it
    would keep the camera off instant wake. mosquitto 2.0 keeps the camera connected in the same test.
  - **NanoMQ 0.25.7 closes the connection on a wrong key** without a CONNACK, so the camera reports
    "the wake server refused the connection", not "... refused the camera's login".
- **One RTMP stream at a time**: the portal's live video and the installer's own RTMP setting share
  CamThink's RTMP push; while the installer's stream runs, `live_stream` is refused.
- **The live stream key is reused for reconnects**: after a drop the camera reconnects with the
  same URL and key (up to 10 times, 5 seconds apart), so the video server must accept the same
  password for the whole stream, not just once.
- **The App is 4.07 MB** (9012: 4,072,108 bytes) of the 4,193,280 bytes it may use (the 4 MB
  slot less a 1 KB header): 121,172 bytes (about 118 KB) left, so later patches must stay
  small. The label's font bitmaps are 79 KB of that; dropping the 30 and 42 px sizes would give
  back about 41 KB (1080p and 1520p photos would then use scaled 20 or 27 px text).
- **Alarm clips are mains and solar only** (Lucas's brief); DESIGN.md's "Later phases" line says
  clips work on battery, which would need the camera to keep the stream running on battery or
  record from a wake: not built.
- **Solar is a setting, not a reading** (9005): the camera cannot tell a panel from a mains
  adaptor, so an installer or the portal must choose Solar. While the panel charges, the battery
  level reads a little high (the charging voltage). A solar camera picks up an Arm or Disarm
  press outside its schedule at its next check-in (`battery_s`) or upload, not within seconds.
  Nothing protects detect mode itself on a low battery (only clips pause): a flat battery stops
  the camera until the panel brings it back.
- **Clips need the video pipeline running while armed** (for the 2 second lead-in), with
  CamThink's AI node running on every frame as during a live view. `pre_s: 0` avoids it.
- **A clip is not made by the camera's own encoder on the build computer**: the host checks use a
  stream with the same settings from another encoder. Safari playback is a bench check.
- **The photo label is drawn only on RGB565 frames** (every capture path and the live stream
  today). A build with
  CamThink's ISP tuning tool (ARGB8888 frames) logs "frame is not RGB565, not drawn".
- **CamThink's `aws_capture.c` and `http_client_test.c`** carry the same corrupt ISRG Root X1
  copy. They are not used by SiteSentry and are left as they are.

## Licence

CamThink's licence (`LICENSE`) is kept unchanged. Its Community Edition terms allow use,
modification and distribution on CamThink hardware, provided every copyright and licence notice
is kept and changes are marked (this file and `CHANGES.md`). The same licence says that use "in
a commercial product/service" needs a separate Commercial License Agreement with CamThink.
**Lucas should confirm with CamThink, before cameras with this firmware go to paying clients,
whether SiteSentry needs a commercial licence** (DESIGN.md already asks for the licence to be
checked before shipping modified firmware on client cameras).
