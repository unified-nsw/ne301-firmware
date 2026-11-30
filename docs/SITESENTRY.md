# SiteSentry firmware for the NE301

Unified Security's fork of CamThink's NE301 firmware v4.3.1, for SiteSentry, Unified Security's
camera alert portal. This page says what the fork changes, every new setting and reply command,
the exact JSON the camera now sends, how to build it, how to load it onto the bench camera, how
to recover a camera that will not start, and how to test it on the bench.

**Only one camera runs this firmware: the bench camera** (build 4.3.1.9001 since 30 Nov; build
9002 adds the photo label and the power source setting and has not run on a camera yet).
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
10. [What the camera stores](#what-the-camera-stores)
11. [Building](#building)
12. [Loading it onto the bench camera](#loading-it-onto-the-bench-camera)
13. [Recovering a camera that will not start](#recovering-a-camera-that-will-not-start)
14. [Bench test plan](#bench-test-plan)
15. [Known limits and what is not built](#known-limits-and-what-is-not-built)
16. [Licence](#licence)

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
  certificate does not lead to one of the four built-in roots (Let's Encrypt ISRG X1 and X2,
  GlobalSign R3, DigiCert G2), or is for a different host name, uploads stop until that is
  fixed. Vercel's certificates come from Let's Encrypt, so this should pass; it is the first
  thing to check on the bench.
- **A failed upload is retried** instead of being marked sent.
- **The portal's reply is read.** Stock firmware ignored the body; the fork acts on commands in
  it (only the allowlist below).
- **The web pages are rebranded**, and Capture settings has a SiteSentry tab (photo label and
  power source).
- **Every photo carries the photo label** (build 9002): a bar along the bottom with the logo,
  the device name (until the portal sends the site and camera names) and the time. Lucas
  decided the camera draws it, so it is on by default; `set_osd` or the web page turns it off.

No detect loop, no check-ins and no live view run until the portal turns them on.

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
| `live_snapshots` | `interval_s` 1 to 10 (2), `duration_s` 0 to 120 (60); 0 stops a running one | Uploads a frame every `interval_s` for `duration_s` | the camera is on battery, or in Low power mode |
| `set_osd` | `enabled` (true), `site_name` (""), `camera_name` (""), `show_logo` (true), `show_time` (true) | Sets the photo label, see [below](#the-photo-label-osd). Each `set_osd` replaces the whole label setting | a switch that is not true or false; a name that is not text or is over 200 bytes |
| `set_power` | `power`: `"auto"`, `"mains"` or `"battery"` (required) | Sets the power source the camera acts on, see [below](#the-power-source-setting) | any other value |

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
  { "id": "c-10", "type": "set_power", "power": "mains" }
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
| `power_source` | the power source the camera acts on | `power_detected`, unless `power_override` says `mains` or `battery` |
| `power_detected` | U0 "USB in" flag, then the battery ADC | `mains` when external power is present (USB-C or the DC input). The board cannot tell a mains adaptor from a solar regulator on that input. `battery` otherwise, including a camera with no batteries fed through the battery module's input (Lucas's bench camera). Left out when it cannot be read |
| `power_override` | `set_power` or the web page | `auto` (the hardware decides), `mains` or `battery`. Always sent (9002 on) |
| `battery_pct` | battery ADC | Only when the hardware reads a battery and the override is not `mains`. CamThink's straight line from 3.6 V (0%) to 6.0 V (100%) |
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
on; 9002 on), and `live` and `safe_mode` when they apply. For staff screens and the ingest log; nothing depends on it.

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
not last 10 minutes, the detect loop and check-ins stay off for that start (`"safe_mode": true`
in uploads) and the camera behaves as stock, so a fault in the new code cannot keep a camera on
a pole restarting forever. The portal's next `set_detect` or `set_schedule` turns them back on.
On the bench, three quick power cycles in a row will trip it: that is expected.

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
  on battery, and only while the camera stays awake (Power mode Full speed). Any upload answered
  2xx counts as a check-in, so a camera that just sent a photo waits a full interval.
- A check-in that fails is retried less and less often, up to every 5 minutes.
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
power mode. The detect loop waits while it runs. Frames are the camera's normal JPEG (about 50 to
150 KB), so 60 seconds at 2 seconds is about 3 to 4 MB of data. DECISION: frames are not made
smaller; the camera's JPEG size is set inside CamThink's capture code and changing it is a
separate, riskier patch.

## The photo label (OSD)

**Lucas, 30 Nov:** the overlay is drawn by the camera, not added by the portal. Every photo the
camera encodes carries a bar along the bottom:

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

Look: a band of 75% navy (#0F1F3D) over the picture, white bold text, the logo in brand red
(#E8192C). Text is about 5% of the photo's height: 36 px at 1280x720, 54 px at 1920x1080,
72 px at 2688x1520; the bar is 48, 72 and 96 px (6 to 7% of the height). The picture is not
moved or cropped: the bar covers its bottom rows, so `width`, `height` and the AI boxes in the
upload metadata are unchanged. A long middle is cut to fit with "..."; on a narrow photo the
middle goes first, then the logo, then the time.

**Where it is drawn.** On the raw frame (RGB565, DCMIPP pipe 1), just before the JPEG encoder
reads it, in each of the three places a photo is encoded:

| Path | Used for | File |
|---|---|---|
| `device_service_camera_capture()` | every capture on an awake camera: web, portal `capture`, button, GPIO, detect looks and bursts, live snapshots, the timer while awake | `Custom/Services/Device/device_service.c` |
| `device_service_camera_capture_fast()` | a timed or PIR wake when the quick snapshot is not running | same file |
| the quick snapshot thread | a timed, PIR or button wake from sleep (battery cameras) | `Custom/Hal/Quick_Bootstrap/quick_snapshot.c` |

So the stored photo, the uploaded JPEG, the copy with AI boxes (which is made from the same
frame) and MQTT uploads all carry it. The quick snapshot runs before the services start, so the
settings and the site's offset rules are also kept in a small binary copy, `/sitesentry_osd.bin`
(written only when they change, read without parsing); a missing or damaged copy means the
defaults.

**The AI never sees the bar.** The AI reads DCMIPP pipe 2, a separate 256 x 256 buffer the ISP
fills from the same sensor frame; the bar is drawn into pipe 1 only. In the stock order the
JPEG is encoded before the AI runs, but on another buffer, so nothing needed reordering: the AI
input is the clean frame whatever the order. Detection boxes stay in the clean frame's
coordinates and the portal draws them on top as before.

**The live stream.** The capture locks its frame before drawing (only possible when it is the
frame's sole user), so the camera's own live stream does not pick up a frame with the bar. When
the stream already shares that frame, the bar is still drawn (the photo must carry it) and the
stream may show it for one frame. DECISION.

**Cost.** One pass over the bar's rows (two pixels per 32-bit word, shifts and masks only) plus
the text and logo pixels. Measured on the build computer with the camera's code
(`osd_test`): 0.14 ms at 1280x720, 0.16 ms at 1920x1080, 0.27 ms at 2688x1520. The camera's
Cortex-M55 at 800 MHz, writing to PSRAM, is estimated at 10 to 20 times slower: about 2 to
5 ms a photo, against about 1 second between detect looks and tens of milliseconds for the JPEG
encode and the AI. The camera logs the real time for the first photo after a start ("SiteSentry
OSD: drawn on 1280x720 in N ms") and for any photo that takes 20 ms or more.

**Font.** Bitmaps rendered once on a computer from Inter Bold (SIL Open Font License 1.1, text
in `Custom/Services/SiteSentry/OSD-FONT-LICENCE.txt`) by `test/gen_osd_assets.py`, at two
sizes (27 and 36 px), 2 bits per pixel, characters 32 to 126, scaled by whole numbers. No font
renderer on the camera. A character the font cannot draw is shown as `?` (one per character).
Names are trimmed and cut at 40 characters with "...". Bitmaps and code add about 44 KB to the
App.

**Control.**

```json
{ "id": "o-1", "type": "set_osd", "enabled": true, "site_name": "Test Yard",
  "camera_name": "Sim Camera", "show_logo": true, "show_time": true }
```

- Every field is optional; a field left out takes its default (`enabled` true, `show_logo` true,
  `show_time` true, names empty). Each `set_osd` replaces the whole setting.
- `show_logo` false leaves out the logo and the word SiteSentry (DECISION: the brand block goes
  together), which gives the names more room.
- Names are UTF-8; anything over 200 bytes is refused, otherwise they are made drawable and cut
  as above, never refused for their content.
- Kept in `/sitesentry.json` (`"osd"`), so it survives a restart or a sleep.
- **On the camera:** Capture settings, tab **SiteSentry**: "Photo label" on or off, with a
  preview of the text the next photo will carry. Changing it there keeps the names the portal
  sent. API: `GET /api/v1/sitesentry/settings`, `POST` with `{ "osd_enabled": true|false }`.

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

## What the camera stores

One file on the camera's internal flash, `/sitesentry.json`, written only when something
changes (a command arrives or is reported), never on a timer:

```json
{ "v": 1,
  "ledger": { "done": [ { "id": "c-1", "ok": true } ], "pending": [ { "id": "c-9", "ok": false, "reason": "not supported yet" } ] },
  "schedule": { "hours_enabled": true, "days": [ "..." ], "pressed": { "...": "..." }, "tz": { "...": "..." } },
  "detect": { "enabled": true, "record_while_disarmed": false },
  "checkin": { "mains_s": 10, "battery_s": 1800 },
  "osd": { "enabled": true, "site_name": "Test Yard", "camera_name": "Sim Camera" },
  "power": { "power": "mains" },
  "guard_starts": 0 }
```

`schedule`, `detect`, `checkin`, `osd` and `power` are the command payloads as received, read again with the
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
  bash -c "make pkg VERSION_BUILD=9002"
make -C Custom/Services/SiteSentry/test      # host-side tests: arming rule, commands, TLS
```

The files Lucas needs are in `build/`:

- `ne301_App_signed_v4.3.1.9002_pkg.bin`: the firmware (App), release `us-v4.3.1-2`.
- `ne301_Web_v1.5.0.9002_pkg.bin`: the rebranded web pages with the SiteSentry tab. Load it with
  9002: the 9001 App does not have the SiteSentry settings API, so the tab would show "Could not
  load the SiteSentry settings" (nothing else breaks).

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
3. Click the **APP File** area and choose `ne301_App_signed_v4.3.1.9002_pkg.bin`.
4. Wait for the upload to finish, then click **Confirm Burn**.
5. The camera restarts by itself. After 5 to 15 seconds, reconnect to it and sign in again.
6. **Device Information** should show Software Version `4.3.1.9002`. (The firmware's own name,
   `us-v4.3.1-2`, is what it reports to the portal.)

The new App goes into the camera's other firmware slot. If it fails to start several times in a
row, the camera goes back to the previous App by itself. That only covers a fault early in
start-up; anything later needs the ST-Link (see Recovery).

**The web pages on their own** (optional; the App works with either):

1. Same page: **System Settings, Firmware Upgrade, Import Firmware**.
2. Choose `ne301_Web_v1.5.0.9002_pkg.bin` (the dialog takes it as the web package) and confirm.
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
   `4.3.1.9002` and "SiteSentry, firmware by CamThink".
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
    camera's Network page, `fw_version` `us-v4.3.1-2`, `sd_status` right for the card, `uptime_s`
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
    uploads show `safe_mode` true and detect mode is off. Send `set_detect` again: it comes back.

**L. Photo label (9002)**

47. Take a photo from the web page: the bar is on it, with the U logo, SiteSentry, the device
    name and the right local time with seconds. The camera log shows "SiteSentry OSD: drawn on
    1280x720 in N ms": note N (expected under 10).
48. The person's feet at the bottom of the picture: the AI result still finds the person (the AI
    reads the clean frame), and the box in the portal sits where the person is.
49. Send `set_osd` with the real site and camera names: the next photo shows them. A name with an
    accent (for example "Café") shows `Caf?`. A 60 character name ends in "...".
50. Every capture type carries the bar: web, portal `capture`, a detect burst, a live snapshot,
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
57. `set_power` `solar`: refused, "power must be auto, mains or battery".

Not tested on the bench for now (not built): the SD archive and `upload_original`, battery
check-ins on a timed wake, the NE303 PIR gate.

## Known limits and what is not built

- **Not tested on hardware.** Everything above is the plan to find out.
- **Patch 4 (SD archive, `upload_original`) is not built.**
- **Battery cameras do not wake for check-ins.** A battery NE301 picks up commands at the wakes
  it already makes (the daily check photo, the button). A timed 30 minute wake needs a new
  wake duty in `Custom/Core/System/wake_scheduler.c` and U0 sleep handling, which should be built
  and tested with a camera in hand.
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
- **The live view is snapshots**, not video. Real video needs a media server (a later phase).
- **The App is 3.94 MB** (9002: 3,937,692 bytes) of the 4,193,280 bytes it may use (the 4 MB
  slot less a 1 KB header): about 250 KB left, so later patches must stay small.
- **The photo label is drawn only on RGB565 frames** (every capture path today). A build with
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
