# Portal changes needed for SiteSentry firmware us-v4.3.1-14

For the SiteSentry portal team. The firmware fork (`docs/SITESENTRY.md` has the full detail and
every payload) adds things the portal does not handle yet. Until these are made, a fork camera
still works with today's portal as a stock camera does, except where noted under "Breaks today".

File names refer to the portal repository.

## Breaks today

1. **Check-ins are refused with 400.** A check-in is a POST with the `metadata` part only and
   no `image` part (`trigger_type: "checkin"`). Today's ingest answers 400 to an upload with no
   image, so a fork camera with a schedule or detect mode on gets no commands from check-ins
   and backs off to one attempt every 5 minutes. Commands still reach it in the replies to its
   photo uploads. Fix: item 1 below.
2. **A new command must have a new id.** The camera acts on each command id at most once
   (it remembers the last 32). Re-using an id for a changed schedule would be ignored. Today's
   `camera_commands.id` is a fresh UUID per row, which is right; keep it that way.

## 1. Accept image-less check-ins (`src/gateway/ne301/`, `app/api/ingest/ne301/`)

- Accept a multipart POST whose only part is `metadata` when `metadata.trigger_type` is
  `"checkin"`. Same bearer auth, same raw store first (safety rule 1), same idempotency key
  (`serial_number + image_id`; each check-in has its own `image_id`).
- A check-in makes **no event and no media**. It updates the camera's latest health and
  `camera_health` (one row per message, as for photos), processes `ack_command_ids` and
  `failed_command_ids`, sets "last seen", and answers `200` with the reply body (queued
  commands), exactly like a photo upload.
- Keep answering 400 to an image-less upload with any other `trigger_type`.
- Volume: up to one check-in every 10 seconds per mains camera (8,640 a day). Keep the raw rows
  for check-ins short (for example 7 days), or trim them to the parse result at once, so
  `camera_messages` does not grow by millions of rows. Consider not writing a `camera_health`
  row for a check-in whose health equals the last one.

Example (metadata part only):

```json
{
  "metadata": { "image_id": "cam01_1795852941_a3f10043", "timestamp": 1795852941, "trigger_type": "checkin" },
  "device_info": { "device_name": "NE301-278C51", "serial_number": "SN202500001" },
  "ai_result": null,
  "health": { "power_source": "mains", "network": "wifi", "rssi_dbm": -61, "fw_version": "us-v4.3.1-1",
              "sd_status": "ok", "sd_free_mb": 28110, "uptime_s": 86422 },
  "ack_command_ids": [ "c-6" ],
  "sitesentry": { "armed": false, "schedule": "ok", "detect": true, "record_while_disarmed": false,
                  "power_mode": "full_speed" }
}
```

## 2. New trigger types (`src/gateway/ne301/parse.ts`, `src/gateway/types.ts`)

`trigger()` maps unknown values to `"other"` today. Add:

| `trigger_type` | Meaning | Portal |
|---|---|---|
| `detect` | Detect mode: the camera's AI saw a person or vehicle while the site was armed (or with "Record during business hours" ticked) | Treat like `pir` (a movement photo): normal event and alarm path, the server still judges armed, class, level and zone |
| `checkin` | No photo, metadata only | See item 1: no event |
| `live` | A live snapshot (`live_snapshots` command), sent once, never retried | Not an event. Keep only the latest frame per camera (overwrite one Storage object, or a short ring), never in `event_media`, never alerting, not kept by retention rules. Idempotency still applies |

`remote` (a `capture` command), `rtc` and `schedule` are unchanged.

**Burst grouping:** in the camera's instant upload mode each burst photo is uploaded before the
next is taken, so the three photos of a detect burst can span about 3 to 10 seconds. "Group
burst photos into one event: same camera, within a few seconds" should allow about 15 seconds
for `detect` photos. The second and third photo may not show the person (they are taken as
evidence regardless); the event's outcome must keep "events only move up", as it does.

## 3. Upload fields (`src/gateway/ne301/parse.ts`)

- `health.csq` (new, 0 to 31, cellular only). `health.network` values: `lte`, `3g`, `2g`, `5g`,
  `cellular`, `wifi`, `halow`, `ethernet`. Both are optional; today's parser keeps `network` as
  text and ignores `csq` (add it to `CameraHealth` if the Cameras page should show it).
- `health.power_source` is `mains` or `battery`, and from us-v4.3.1-5 `solar` (section 12). The
  board cannot tell a solar regulator from a mains adaptor on its power input, so `solar` only
  ever comes from the override, never from the hardware. From us-v4.3.1-2 it is the
  **effective** source, after the installer's override (section 10). Battery fields are sent
  only when the hardware reads a battery and the override is not `mains`; on `solar` they are
  always sent when the battery can be read.
- New in us-v4.3.1-2: `health.power_detected` (`mains` or `battery`, what the hardware reads;
  left out when unreadable) and `health.power_override` (`auto`, `mains` or `battery`, always
  sent; `solar` from us-v4.3.1-5). Store both beside `power_source` and show them to staff (section 10).
- New in us-v4.3.1-2: `sitesentry.osd` (true when the photo label is on).
- New in us-v4.3.1-3: `sitesentry.osd_size` (`small`, `medium` or `large`) and
  `sitesentry.osd_live_view` (true when the label is also on the camera's live video stream).
- New in us-v4.3.1-6: `sitesentry.live_stream` and `sitesentry.live_stream_reason` (section 13).
- New in us-v4.3.1-18: `sitesentry.playback` (section 29).
- New in us-v4.3.1-19: `sitesentry.stack_free` (section 30).
- `failed_command_ids` entries are always `{ "id", "reason" }` objects.
- New optional top-level `sitesentry` object: `armed` (true, false or null), `schedule`
  (`none`, `ok`, `expired`, `clock_not_set`), `detect`, `record_while_disarmed`, `power_mode`
  (`full_speed`, `low_power`), `live`, `safe_mode`. Suggested: show it to staff on the camera
  page; raise a staff warning for `schedule: "expired"` or `"clock_not_set"` and for
  `safe_mode: true` (the camera restarted 3 times in a row and turned detect mode off).
- `image_id` is now `cam01_<seconds>_<boot tag><sequence>` (for example
  `cam01_1795852931_a3f10042`, up to about 30 characters). Unique per photo; nothing in the
  portal should parse it.
- `ai_result` is now filled in on instant-mode webhook uploads (stock firmware sent null there).
- A failed upload is now retried by the camera (stock marked it sent). Expect a few more
  duplicate POSTs; the idempotency key already handles them.

## 4. New commands (`src/gateway/types.ts` `CAMERA_COMMAND_TYPES`, `src/commands/validate.ts`, `src/gateway/ne301/reply.ts`)

The camera refuses anything outside these shapes and limits, so the portal must validate to
the same limits (safety rule 6). Defaults in brackets apply when a field is left out.

| Type | Wire fields | Limits | Who and when |
|---|---|---|---|
| `set_schedule` | `hours_enabled`, `days[]`, `pressed`, `tz` (below); or `clear: true` | `days` up to 7, `day` 0 to 6 once each; `tz.offsets` 1 to 32 rules in time order, `offset_min` -720 to 840 | Queued by the server, not by a person (below) |
| `set_detect` | `enabled` (required), `record_while_disarmed`, `interval_ms` (1000), `burst` (3), `burst_gap_ms` (1000), `cooldown_s` (30) | `interval_ms` 500 to 10000, `burst` 1 to 5, `burst_gap_ms` 500 to 5000, `cooldown_s` 5 to 600 | Staff (detect mode on or off); `record_while_disarmed` follows the per-camera "Record during business hours" tick box (staff and client admins), so send `set_detect` again when it changes |
| `report_health` | none | | Staff ("Refresh health" on the camera page) |
| `set_checkin_interval` | `enabled` (true), `mains_s` (10), `battery_s` (1800) | `mains_s` 5 to 3600, `battery_s` 300 to 86400 | Staff |
| `live_snapshots` | `interval_s` (2), `duration_s` (60) | `interval_s` 1 to 10, `duration_s` 0 to 120 (0 stops) | Staff and client admins, from a "Live view" button |
| `set_osd` | `enabled` (true), `site_name` (""), `camera_name` (""), `show_logo` (true), `show_time` (true); from us-v4.3.1-3 `size` and `live_view` (left out: the camera keeps its own) | names: text, at most 200 bytes (the camera keeps 40 characters); the switches: true or false; `size`: `small`, `medium` or `large` | Queued by the server (section 9) |
| `set_power` | `power` (required) | `auto`, `mains` or `battery`; `solar` from us-v4.3.1-5 only (section 12) | Staff (sections 10 and 12) |
| `live_stream` | `url`, `key`, `duration_s` (120); or `stop: true` | section 13 (us-v4.3.1-6 only) | Staff and client admins, from a "Live video" button |
| `play_recording` | `recording_id` (required), `offset_ms` (0), `url`, `key`, `duration_s` (300), `speed` (1) | section 29 (us-v4.3.1-18 only) | Staff and client admins, from the recordings timeline |
| `stop_playback` | none | section 29 (us-v4.3.1-18 only) | The portal, when the viewer leaves |

Existing commands are unchanged (`capture` 1 to 3, `set_check_time` HH:MM, `set_confidence`
0.30 to 0.90, `reboot`). `upload_original` is answered failed, "not supported yet", until
patch 4 is built: keep the "Get from camera SD card" button hidden.

Every queued command is audited (safety rule 8), including the server-queued `set_schedule`
(as `created_by` the system).

## 5. Sending the schedule (`set_schedule`)

```json
{ "id": "<new uuid>", "type": "set_schedule",
  "hours_enabled": true,
  "days": [ { "day": 0, "open": true, "opens": "08:00", "closes": "17:00", "rearm_at": "20:00" }, "...": "one per site_hours row" ],
  "pressed": { "armed": false, "at": 1795852931.4 },
  "tz": { "zone": "Australia/Sydney",
          "offsets": [ { "from": 1795852920, "offset_min": 660 }, { "from": 1806768000, "offset_min": 600 } ],
          "valid_until": 1801036920 } }
```

- `days`: the site's `site_hours` rows as stored (`day`, `is_open` as `open`, `opens`, `closes`,
  `rearm_at`). Send the strings as the database holds them; the camera reads them with the same
  `minutesOfDay` rule.
- `hours_enabled`: the Business hours switch now.
- `pressed`: the latest `site_mode_changes` row with a press (or the state recorded when the
  switch flipped), `at` in seconds since 1970 UTC (fractions allowed). `null` if none.
- `tz.offsets`: the offset now (`from` = now rounded down to the minute), then one rule at every
  change of the site zone's offset up to `valid_until`. With the helpers already in
  `src/rules/site-time.ts` (`offsetMinutes`) and `arming.ts` (`clockChanges`), walking day by day
  to `valid_until` gives the list. Build it in `src/gateway/ne301/` (only the gateway knows the
  camera's format). Suggested `valid_until`: now plus 60 days.
- **When to queue it**, for every camera on the site that reports a fork `fw_version`:
  - when the hours, a re-arm time, the Business hours switch or the site's time zone change, and
    on every Arm or Disarm press;
  - when the newest acknowledged `set_schedule` for that camera is older than 7 days (keeps
    `valid_until` far away);
  - when a fork camera first reports, or reports `sitesentry.schedule` `none` or `expired`.
- When a newer `set_schedule` is queued, expire the older queued ones for that camera, so a
  camera never applies a stale schedule after a newer one. If two end up in one reply, put the
  newest last (the camera applies them in order).
- The camera counts the site as **armed** when it has no schedule, when `valid_until` has passed,
  or when its clock was never set. The server still judges every photo that arrives.

## 6. Home and camera page copy

- DESIGN.md says "Cameras pick this up within 30 minutes" after an Arm or Disarm press. For a
  **mains fork camera in detect mode** it is **within about 10 seconds** (the check-in interval).
  A **battery NE301 does not check in on a timer** (that wake is not built yet): it picks up a
  press at its next upload. Suggested line for a fork mains camera: "Cameras pick this up within
  a minute."
- "Take a photo at next check in": on a mains fork camera it lands in about 10 seconds. The
  button wording can stay.
- **Live view** button: show it only for a fork camera whose latest health says
  `power_source: "mains"` and `sitesentry.power_mode: "full_speed"`. Show the newest `live`
  frame for that camera, refreshing every couple of seconds, with "Live snapshots, every 2
  seconds" and a Stop button (`duration_s: 0`). The camera refuses on battery with "the camera is
  on battery power, live view needs mains power": show that reason.
- Data: a 60 second live view at 2 seconds is about 3 to 4 MB. Check-ins every 10 seconds are
  roughly 1.5 to 2 GB a month on 4G. **Lucas to decide the 4G check-in interval** (for example
  `mains_s: 60` on 4G sites, 10 on Wi-Fi or Ethernet), sent with `set_checkin_interval`.

## 7. Staff Cameras page

- Show `sitesentry.armed`, `schedule`, `detect`, `power_mode` beside the health readouts.
- Controls (staff): detect mode on or off (`set_detect`), check-in interval
  (`set_checkin_interval`), "Refresh health" (`report_health`).
- Warnings: `schedule` `expired` or `clock_not_set`; `safe_mode`; a detect-mode camera reporting
  `power_mode: "low_power"` ("Set Power mode to Full speed on the camera") or
  `power_source: "battery"` ("Detect mode paused: camera on battery").

## 8. Certificates

The camera now checks the portal's certificate and host name. It trusts only Let's Encrypt
(ISRG Root X1 and X2; from us-v4.3.1-7 also Root YR and Root YE, Let's Encrypt's Generation Y),
GlobalSign Root R3, DigiCert Global Root G2 and Google Trust Services Root R1 and R4, unless a
custom CA is loaded on the camera. From us-v4.3.1-7 the camera also checks P-384 signatures (Let's
Encrypt's ECDSA chains, GTS Root R4); us-v4.3.1-6 and earlier refuse those.
Vercel's certificates come from Let's Encrypt. **Before moving the portal
to a host or CDN whose certificates chain to another root, add that root to the firmware
first**, or every fork camera stops uploading (it keeps its photos and sends them once it can
verify the server again). Cameras must be given the portal's host name in the Webhook URL, never
an IP address.

## 9. OSD (the photo label, us-v4.3.1-2, smaller and on the live view in us-v4.3.1-3)

Lucas, 2026-11-30: the camera burns the label into every photo; the portal does not add one.
The label along the bottom shows the logo and SiteSentry, "Site name, Camera name", and the
site's date and time with seconds. From us-v4.3.1-3 it is smaller by default, has a size
choice, sits on a navy band only behind each piece of text, and is also drawn on the camera's
live video stream. Until the camera receives `set_osd` it shows its device name
(for example `NE301-278C51`) in the middle, so **the portal must send the real names**.

```json
{ "id": "<new uuid>", "type": "set_osd", "enabled": true,
  "site_name": "Test Yard", "camera_name": "Sim Camera", "show_logo": true, "show_time": true }
```

- **When to queue it**, for every camera reporting a fork `fw_version` of `us-v4.3.1-2` or later:
  when the camera is added to a site, when the camera or its site is renamed, when the camera is
  moved to another site, and on first contact (the first upload from a camera with no
  acknowledged `set_osd`, or one whose upload says `sitesentry.osd` differs from what the portal
  wants). As with `set_schedule`, expire older queued `set_osd` rows for that camera when a newer
  one is queued.
- Send the names as the portal shows them (UTF-8). The camera draws ASCII only: other characters
  show as `?`, and names are cut at 40 characters with "...". Suggest keeping site and camera
  names short and plain, and warn on the edit form when a name has characters outside ASCII.
- The time on the label uses the `set_schedule` offset rules, so keep sending `set_schedule` as in
  section 5 even for a site with business hours off; with no schedule the camera uses its own
  whole-hour time zone, which is wrong for Lord Howe and during daylight saving if set by hand.
- `enabled: false` turns the label off (for example if a client asks). An installer can also turn
  it off on the camera; uploads then say `sitesentry.osd: false`. Show that on the staff camera
  page rather than silently turning it back on.
- The photo keeps its size and the AI boxes stay in the same coordinates: the bar is drawn over
  the bottom rows of the picture (from us-v4.3.1-3 at the default small size, 3.6% of the
  height and only behind the text; large is the old 7%). Nothing changes in how the portal
  draws boxes. The portal should no longer draw its own caption on photos from these cameras.
- Audit each queued `set_osd` (safety rule 8), created by the system.

**us-v4.3.1-3: `size` and `live_view`** (Lucas, 2026-11-30: "we need to make the OSD smaller,
and shown on the camera's web page live view").

```json
{ "id": "<new uuid>", "type": "set_osd", "enabled": true, "site_name": "Test Yard",
  "camera_name": "Sim Camera", "size": "small", "live_view": true }
```

- `size`: `small` (the default: text about 2.75% of the photo's height, 20 px on a 1280x720
  photo), `medium` (3.75%) or `large` (5%, the us-v4.3.1-2 size). Anything else is refused with
  "size must be small, medium or large".
- `live_view`: true (default) draws the same label on the camera's live video stream: its own
  web page's live view, and RTSP and RTMP, which share that stream. It only applies while
  `enabled` is true. Not a string: "live_view must be true or false".
- **Unlike the other fields, leaving `size` or `live_view` out keeps the camera's current value**
  (an installer often sets them on the camera's own page). So the portal can keep sending
  `set_osd` with only the names, as in us-v4.3.1-2, without undoing the installer's choice.
  Send them only when staff change them on the camera page; if the portal offers the choice,
  read the current values from the upload's `sitesentry.osd_size` and `sitesentry.osd_live_view`.
- An older camera (us-v4.3.1-2) ignores both fields and acks the command; check `fw_version`
  before offering them.
- Nothing changes for the AI boxes: the AI still never sees the label, and the picture keeps
  its size. The label now covers less of the bottom rows (3.6% of the height at small, and only
  behind the text).

**Check-ins (us-v4.3.1-3 fix).** On us-v4.3.1-2 a camera that started on battery and was then
set to Mains (or got a shorter `set_checkin_interval`) did not check in again until the old
interval had run out (up to a day). Fixed: changes now apply within a second. Any change an
installer makes on the camera's SiteSentry tab also sends a check-in within a second or two,
and the tab has a "Check in now" button. Expect a few extra check-ins while someone works on a
camera on site; nothing else changes for the portal.

## 10. Power source override (`set_power`, us-v4.3.1-2)

Some cameras report the wrong power source: an NE301 with no batteries fed by USB-C through the
battery module reads as `battery`, so detect mode, check-ins and live view stay off. The camera
now takes an override: `auto` (the hardware decides), `mains` or `battery`.

```json
{ "id": "<new uuid>", "type": "set_power", "power": "mains" }
```

- Staff control on the camera page: "Power source: Automatic / Mains or USB power / Battery",
  with "Choose Mains if this camera has no battery or is always plugged in. Choosing Mains on a
  battery camera will drain the battery." under it. The installer can also set it on the camera.
- Health now carries `power_source` (effective, use this for every rule), `power_detected` and
  `power_override`. Show "Battery (set to Mains by an installer)" style wording when they differ.
  With the override on `mains`, no `battery_pct` or `battery_mv` arrive: do not raise a low
  battery warning from an old reading, and do not count them as missing.
- Suggested staff warning: `power_override: "mains"` while `power_detected: "battery"` and the
  last `battery_pct` was falling (a battery camera set to mains will run flat).
- The Live view button rule (section 6) and the detect-mode warnings (section 7) use
  `power_source` as before; it is now the effective value.
- Audit each queued `set_power`.

## 11. Alarm clips (`set_clips`, `clip_upload`, `clip_done`, us-v4.3.1-4)

Lucas, 2026-11-30: playback of events. A fork camera in detect mode records a short H.264 clip of
each burst (about 10 seconds: 2 before the detection, 8 after) and keeps it on its SD card or
flash. Clips are bigger than Vercel's 4.5 MB request limit, so they never go through
`/api/ingest/ne301`: **the portal hands the camera a one-time Supabase Storage signed upload URL
in a reply, the camera PUTs the MP4 straight to Storage, and then reports `clip_done` in a
normal upload or check-in.** The full camera side, every field and every reason is in
`docs/SITESENTRY.md` "Alarm clips". Nothing changes for a camera that never gets `set_clips`,
and today's portal keeps working with a clips camera: it ignores the new fields, the camera keeps
its clips (up to 8) and gives up on each after 7 days.

### What the camera sends (top level, beside `ack_command_ids`; each only when non-empty, at most 4, newest first)

```json
"clips_waiting": [
  { "image_id": "cam01_1795852931_a3f10042", "state": "recording", "ts": 1795852931 },
  { "image_id": "cam01_1795851000_a3f10031", "state": "ready", "ts": 1795851000, "bytes": 2275127, "duration_ms": 10000 },
  { "image_id": "cam01_1795849000_a3f10020", "state": "uploading", "ts": 1795849000, "bytes": 2201544, "duration_ms": 10000 }
],
"clip_done": [
  { "id": "<the clip_upload id>", "image_id": "cam01_1795848000_a3f10011", "bytes": 2275127, "duration_ms": 10000,
    "sha256": "<64 lower-case hex>", "width": 1280, "height": 720, "content_type": "video/mp4" }
],
"clips_lost": [ { "image_id": "cam01_1795840000_a3f10002", "reason": "removed to make room for a newer clip" } ]
```

- `image_id` is the **first photo of the burst**: the clip belongs to that photo's event. The
  first photo's own upload already lists the clip as `recording`, so the event and the clip
  arrive together.
- `state`: `recording` (no file yet), `ready` (**on the camera, needs an upload URL**),
  `uploading` (the camera holds a URL: send nothing).
- `ts`: when the burst started, seconds since 1970 (absent when the camera clock is not set).
- `sitesentry.clips`: true when clips are on.
- Parse all of these in `src/gateway/ne301/parse.ts` into normalised types (rule 5); all
  optional, unknown states ignored.

### 1. `set_clips` (staff)

```json
{ "id": "<new uuid>", "type": "set_clips", "enabled": true, "duration_s": 10, "pre_s": 2, "max_mb": 4 }
```

| Field | Limits | Default |
|---|---|---|
| `enabled` | true or false, required | |
| `duration_s` | whole number 5 to 15 (the whole clip, lead-in included) | 10 |
| `pre_s` | whole number 0 to 3 (seconds before the detection) | 2 |
| `max_mb` | whole number 1 to 8 (a clip's size cap and the camera memory kept for it) | 4 |

- Refused on battery: "the camera is on battery power, clips need mains power". Offer the staff
  control ("Alarm clips: Off / On") only for a camera reporting `fw_version` `us-v4.3.1-4` or later
  and `power_source: "mains"`. Validate to the same limits in `src/commands/validate.ts`. Audit it.
- Off by default on the camera. Suggested: staff turn it on per camera; no client control yet.
  Lucas to decide whether clips are on for every mains camera.

### 2. Give the camera an upload URL (`clip_upload` in the reply)

For each entry in `clips_waiting` with state `recording` or `ready`, put one `clip_upload` in the
reply (top level, beside `commands`; one object, or an array when there are several: the camera
reads two per reply):

```json
{ "ok": true, "commands": [ ... ],
  "clip_upload": { "id": "<clip_uploads.id>", "image_id": "cam01_1795852931_a3f10042",
    "url": "<signedUrl from createSignedUploadUrl>", "headers": { "x-upsert": "true" },
    "expires_at": 1795860131, "max_bytes": 16777216 } }
```

- **Path**: next to the burst's first photo, in the private `media` bucket:
  `cameras/<camera_id>/<yyyy-mm-dd>/<image_id>.mp4`, with the same day rule as
  `storagePath()` in `src/ingest/ingest.ts` (use `ts`, or the photo's own day). The path does
  not depend on the event, so the URL can be made in the reply to the first photo itself.
- **URL**: service role, `storage.from('media').createSignedUploadUrl(path, { upsert: true })`
  (Supabase signed upload URLs last 2 hours). Send its `signedUrl` exactly; it carries its own
  token. `upsert` so a retry after a cut-off upload, or after a restart, overwrites.
- `expires_at`: when the URL stops working, seconds since 1970 (issue time plus 2 hours less a
  minute). `max_bytes`: 16 MiB (16777216); the camera never makes more than about 8 MB.
- `headers`: optional, at most 4, never `Host`, `Content-Length`, `Content-Type`, `Connection`,
  `Transfer-Encoding` or `User-Agent`. `x-upsert: true` matches the URL's upsert option.
- **Keep a `clip_uploads` row** per URL issued (`id` uuid, `camera_id`, `image_id`,
  `storage_path`, `issued_at`, `expires_at`, `status` issued/done/lost, `bytes`, `sha256`,
  `duration_ms`, `reason`), RLS on with no client policies (service role only, rule 4).
- **Not every 10 seconds**: a camera lists its clips in every check-in.
  - `recording`: issue a URL the first time; while it is still `recording`, sending the same
    unexpired `id` and `url` again is harmless (or send nothing).
  - `ready`: the camera has **no** usable URL (the one it had ran out or was refused). Issue a
    **new** one, but at most one per clip per 60 seconds: if the last was issued less than 60
    seconds ago, send nothing this time. Never send a refused or expired URL again (each refusal
    counts; after 5 the camera gives the clip up).
  - `uploading`: send nothing.
  - A retried POST (same idempotency key) gets the same reply body as the first, as today.
- **Never** put the camera's bearer secret in the URL or headers; the camera never sends it to
  Storage either.

### 3. Accept `clip_done`

For each `clip_done` entry (repeated until an upload carrying it is answered 2xx):

1. Find the `clip_uploads` row by `id` (and check `image_id` and camera match).
2. Check the object exists at its path with Storage's size equal to `bytes` (list the folder
   with `search` on the file name, as `src/retention/supabase-store.ts` does). Optional, stronger:
   download it and compare `sha256`.
3. If it is there: insert `event_media` (idempotent): `event_id` = the event holding the photo
   whose `source_image_id` is `image_id`; `kind = 'clip'`; `storage_path`; `content_type =
   'video/mp4'`; `bytes`, `width`, `height`, `duration_ms` from `clip_done`; `captured_at` =
   that photo's `captured_at` (or `ts`); `is_original = true`; **`source_image_id` =
   `image_id || ':clip'`** (the table's unique key is `(event_id, source_image_id)`, which the
   photo already holds); `detections` `[]`. Set the `clip_uploads` row `done`. Answer 2xx as
   usual: **that 2xx is the camera's confirmation**, after which it deletes its copy.
4. If the object is missing or the wrong size: answer 2xx and put a **new `clip_upload` for the
   same `image_id` in that same reply**. The camera then does not delete it and uploads again.
5. If the photo's event does not exist yet (its message is still being processed): keep the
   row `done` with no `event_media`, and have the pipeline link it when the event appears
   (look up `clip_uploads` by `camera_id` and `image_id` when processing a detect photo).
6. Events only move up as before; a clip never changes an event's outcome or sends an alert.

### 4. `clips_lost`, and clips that never come

- For each `clips_lost` entry, set the `clip_uploads` row (if any) `lost` with the reason, delete
  any object at its path (a cut-off upload), and add a staff-only timeline line to the event:
  "Clip not available: <reason>". The reasons are plain English (`docs/SITESENTRY.md` lists
  them).
- A clip listed `recording` that is never listed again within 5 minutes, with no `clip_done` or
  `clips_lost`, will not come (the camera restarted while recording): mark it lost, "camera
  restarted while recording".
- A clip listed `ready` for days (portal not issuing, Storage refusing) is given up by the camera
  after 7 days and reported.

### 5. Show it (`src/portal/media-viewer.tsx`, the `clip` case)

- Render `<video controls playsInline muted preload="metadata" poster={first photo}>` with a
  signed **download** URL for `storage_path`, same expiry rules as photos. The file is a plain
  fast start MP4 (index first, H.264 baseline or main, 1280x720, about 30 fps, no audio), which
  Safari and Chrome on phones play and seek in from Storage's range requests. `playsInline` and
  `muted` let iOS play it inside the sheet.
- The Activity badge counts the clip as a media item and shows the play icon (already reserved).
- The clip shows the camera's own label (site, camera, time ticking): no caption from the portal.
- The share page plays it too; links stop working when the media is deleted (as photos).

### 6. Retention, RLS and sizes

- **Retention exactly as photos**: the nightly job deletes clip objects with the rest of the
  event's media after `media_retention_days`, sets `deleted_at` and `delete_reason =
  'retention'`, skips kept events, retries a failed delete. The viewer card for a removed clip:
  "Clip removed after 60 days, as set for this site."
- **Who sees it**: the clip is an `event_media` row of the event, so the existing policies apply
  (staff only for "Below alert level" and "Outside zone" events).
- **Sizes**: a 10 second clip is about 2.2 MB (1 to 3 MB expected; 15 seconds about 3.3 MB; never
  over `max_mb`, 8 MB at most). Allow 16 MiB per object; the `media` bucket has no size limit or
  type list set today (the project's upload limit, 50 MB by default, applies). If a type list is
  ever set on the bucket, include `video/mp4`. About 2.2 MB of 4G data per alarm.
- **Certificates**: the camera checks Storage's certificate and host name like the webhook's. It
  trusts ISRG X1 and X2 (Let's Encrypt), GlobalSign R3, DigiCert G2 and, from us-v4.3.1-4, GTS
  Root R1 and R4 (Google Trust Services, which Cloudflare uses for Supabase). A custom Storage
  domain on another root needs a firmware change first.

### 7. Tests for the portal

Parsing the three new fields (with and without them, unknown states); the reply builder (one URL
per clip, the same URL again within 60 seconds, nothing for `uploading`); `clip_done` with the
object present (one `event_media` clip row, idempotent on a resend), missing (a new
`clip_upload` in the same reply), and before the photo's event exists; `clips_lost`; the
`recording` time-out; `set_clips` limits; RLS on `clip_uploads`; retention deleting a clip.

## 12. Solar power setting (`set_power` `solar`, us-v4.3.1-5)

Lucas, 2026-11-30: the board cannot tell a solar regulator from mains. A solar camera reads
`mains` while the panel charges and `battery` at night, so on `auto` detect mode and alarm clips
stopped at night, exactly when the site is armed. On clips' 2 second lead-in (the video pipeline
running while armed), Lucas: it "is fine for solar / mains powered devices. and this is whats
wanted." The camera now takes a fourth override value, `solar`. The full camera side is in
`docs/SITESENTRY.md`, "The power source setting", "Solar (9005)".

### What `solar` does on the camera

| | `auto` | `mains` | `battery` | `solar` |
|---|---|---|---|---|
| `health.power_source` | what the hardware reads | `mains` | `battery` | `solar` |
| Detect mode, live snapshots | mains only | yes | no | yes, day and night |
| Alarm clips | mains only | yes | no | yes, paused while the battery is low |
| `health.battery_pct`, `battery_mv` | when the hardware reads a battery | never | when the hardware reads a battery | always when readable, charging or not |
| Check-in interval | `mains_s` on mains, else `battery_s` | `mains_s` | `battery_s` | `battery_s` (30 minutes by default) |

**Low battery protection, solar only:** clips pause when `battery_pct` is below 30 and start
again at 40 or more (in between, nothing changes). Detect mode keeps running and the burst's
photos are sent as always; a paused camera makes no clip for those bursts (no `clips_waiting`
entry), and clips already on the camera still upload. If the battery cannot be read (no
`battery_pct` in health), clips are never paused. A pause or a resume sends a check-in at once.

### 1. Send it (`src/gateway/types.ts`, `src/commands/validate.ts`)

```json
{ "id": "<new uuid>", "type": "set_power", "power": "solar" }
```

- Add `solar` to the allowed `power` values, **only for a camera reporting `fw_version`
  `us-v4.3.1-5` or later**. An older fork camera refuses it with `failed_command_ids`
  `{ "id": "...", "reason": "power must be auto, mains or battery" }`. From us-v4.3.1-5 the
  reason for any other value is "power must be auto, mains, battery or solar". Audit it, as
  every `set_power`.
- Staff control on the camera page: "Power source: Automatic / Mains or USB power / Battery /
  Solar panel and battery", with, under it (as on the camera's own page): "Choose Solar for a
  camera with a solar panel and a battery. Detect mode and alarm clips keep running at night,
  the battery level is sent to the SiteSentry portal, and check-ins happen less often to save
  power. Clips pause when the battery drops below 30% and start again at 40%."
- An installer can also choose it on the camera; uploads then say `power_override: "solar"`.
- The check-in interval on solar is `battery_s`. The camera applies the site's schedule itself,
  but an Arm or Disarm press outside the schedule (and any other command) reaches a solar camera
  only at its next check-in or upload. "Cameras pick this up within a minute" (section 6) is not
  true for solar: suggested wording for a solar camera, "Solar cameras pick this up within 30
  minutes" (or send a shorter `battery_s` with `set_checkin_interval`, from 300 seconds, if
  Lucas wants presses to arrive sooner at the cost of battery and data).

### 2. Read it (`src/gateway/ne301/parse.ts`, `src/gateway/types.ts`)

```json
"health": { "power_source": "solar", "power_detected": "battery", "power_override": "solar",
            "battery_pct": 27, "battery_mv": 4248, "network": "lte", "rssi_dbm": -83, "csq": 15,
            "fw_version": "us-v4.3.1-5", "sd_status": "ok", "sd_free_mb": 28110, "uptime_s": 86422 },
"sitesentry": { "armed": true, "schedule": "ok", "detect": true, "record_while_disarmed": false,
                "power_mode": "full_speed", "osd": true, "osd_size": "small", "osd_live_view": true,
                "clips": true, "clips_state": "paused_low_battery" }
```

- `health.power_source`: add `solar` to the parsed values (today unknown values may be dropped
  or mapped; keep it as `solar`). `health.power_override`: add `solar`. `health.power_detected`
  stays `mains` or `battery` (by day a charging panel reads `mains`).
- New `sitesentry.clips_state` (us-v4.3.1-5 on, always sent beside `clips` when the `sitesentry`
  block is sent): `off` (clips not on), `on`, `paused_on_battery` (clips on, but the camera acts
  on battery: `auto` reading battery, or `battery`) or `paused_low_battery` (solar, battery
  below 30% and not yet back to 40%). Keep an unknown value as text for staff. `sitesentry.clips`
  (true or false) is unchanged; an older camera sends no `clips_state`.
- `battery_pct` on solar while the panel charges includes the charging voltage and reads a
  little high; at night it is the battery's own level.

### 3. Show it (staff camera page, Cameras list)

- Power: "Solar panel and battery" for `power_source: "solar"`, with the battery level (show
  `battery_pct` as for a battery camera; it now arrives by day too).
- Clips: for `clips_state: "paused_low_battery"` show "Clips paused: battery low (27%). They
  start again at 40%." and a staff warning (not an alert). For `paused_on_battery`: "Clips
  paused: camera on battery".
- Low battery warning: the portal's existing battery warning applies to solar cameras too. A
  solar camera whose `battery_pct` keeps falling day after day has a panel problem (dirty,
  shaded, too small): suggested staff warning when the highest `battery_pct` of a day is lower
  than the day before's for 3 days in a row.
- **Live view** button (section 6): also offer it for `power_source: "solar"` (the camera allows
  it from us-v4.3.1-5); it still needs `sitesentry.power_mode: "full_speed"`.
- **Alarm clips** control (section 11): offer it for `power_source` `mains` or `solar`.
- **Detect mode** warnings (section 7): "Detect mode paused: camera on battery" applies only to
  `power_source: "battery"`, never to `solar`. Suggested new staff hint: a camera with detect
  mode on whose `power_source` goes `mains` by day and `battery` at night on `auto` is probably
  solar: "This camera may be solar powered. Set Power source to Solar so detect mode runs at
  night."

### 4. Tests for the portal

Parsing `power_source` and `power_override` `solar` and `clips_state` (each value, missing,
unknown); `set_power` `solar` accepted only for `us-v4.3.1-5` or later and audited; the Live
view and Alarm clips controls offered for `solar`; the detect-mode battery warning not raised
for `solar`; the clips paused line for `paused_low_battery`.

## 13. Live video on demand (`live_stream`, us-v4.3.1-6)

Lucas, 2026-11-30: the bench camera streamed through its stock RTMP setting to our MediaMTX
server, `video.unifiedsec.com.au`, and WebRTC playback had about 1 second of delay, but stock RTMP
streams all the time once switched on. From us-v4.3.1-6 the portal starts the camera's stream only
while someone watches, to an address it gives each time, and the camera stops it by itself. The
full camera side is in `docs/SITESENTRY.md`, "Live video on demand (9006)".

### 1. The command (`src/gateway/types.ts`, `src/commands/validate.ts`, `src/gateway/ne301/reply.ts`)

Start (in the reply's `commands`, like every command):

```json
{ "id": "<new uuid>", "type": "live_stream",
  "url": "rtmps://video.unifiedsec.com.au:1936/live",
  "key": "<camera_id>?user=cam&pass=<token>",
  "duration_s": 120 }
```

Stop:

```json
{ "id": "<new uuid>", "type": "live_stream", "stop": true }
```

Validate to exactly the camera's limits (safety rule 6); the camera refuses anything else with
the reason in brackets:

| Field | Limits | Camera's reason when refused |
|---|---|---|
| `url` | `rtmp://` or `rtmps://` (lower case), host name, optional `:port` 1 to 65535, `/` and one application name of letters, digits, `.`, `_`, `-` (optional `/` after it); nothing else (no path, query, fragment or `user@`); at most 200 bytes | "url must be rtmp:// or rtmps://, host and app only" |
| `key` | 1 to 255 bytes, printable ASCII (0x21 to 0x7E), no space, no `/` | "key must be 1 to 255 printable characters, no space or /" |
| `duration_s` | whole number 30 to 600; left out: 120 | "duration_s must be 30 to 600" |
| `stop` | `true` or `false`; with `true`, `url`, `key` and `duration_s` are ignored | "stop must be true or false" |

- The camera publishes to `url + "/" + key`: `rtmps://video.unifiedsec.com.au:1936/live/<camera_id>?user=cam&pass=<token>`,
  which MediaMTX reads as path `live/<camera_id>` with the credentials in the query. Make the
  token URL safe (letters, digits, `-`, `_`; for example 32 random bytes in base64url): no `/`,
  no space, no `&` or `=` inside it.
- **The token must stay valid for the whole stream, not one connection.** After a network drop the
  camera reconnects with the same URL and key, up to 10 times, 5 seconds apart. Suggested: a
  random token per start, accepted by MediaMTX's auth hook for publishing to `live/<camera_id>`
  only, until `issued_at + duration_s + 60 s`, then never again. Store it hashed with the session.
- Use `rtmps://` (port 1936). The camera checks the server's certificate exactly as the webhook's:
  it must chain to a built-in root (Let's Encrypt ISRG X1, X2, YR and YE are there) and be issued
  for the URL's host. **MediaMTX must serve `fullchain.pem`**. Never give the camera an IP address.
  A us-v4.3.1-6 camera works only with an RSA certificate served as the full chain (see section
  14); us-v4.3.1-7 also takes ECDSA certificates and the short chain.
- Offer the button only for a camera reporting `fw_version` `us-v4.3.1-6` or later, with
  `power_source` `mains` or `solar` and `sitesentry.power_mode` `full_speed`. An older fork camera
  answers `failed_command_ids` `{ "id", "reason": "unknown command" }`.
- **Audit every `live_stream`** (safety rule 8): who started or stopped live video on which
  camera, when, and for how long. Never write the token to the audit log or any log.

### 2. What the camera answers

- **Acked when accepted** (`ack_command_ids`): the camera has taken the stream on. Whether it
  connected is in `sitesentry.live_stream` (below), not in the ack.
- **Refused at once** (`failed_command_ids`) with one of:
  - "the camera is on battery power, live video needs mains power" (it acts on battery after the
    power override; `solar` is allowed)
  - "the camera is in low power mode, set Power mode to Full speed"
  - "the installer's RTMP stream is on, switch it off on the camera" (the camera's own RTMP setting
    is streaming; the portal's address never replaces it)
  - the field reasons in the table above
- A stop is always acked, also when nothing was streaming.
- As every command, an `id` is acted on once: resending the same `id` does not restart anything.

### 3. The state (`src/gateway/ne301/parse.ts`)

In the upload's `sitesentry` block (sent while `live_stream` is not `off`, and with every block):

```json
"sitesentry": { "...": "...", "live_stream": "failed",
                "live_stream_reason": "the video server's certificate was refused" }
```

| `live_stream` | Meaning | Show (viewer) |
|---|---|---|
| `off` (or the field or block missing) | no stream | the Live video button |
| `starting` | connecting, or reconnecting after a drop | "Starting live video..." with a spinner |
| `on` | the camera is publishing | the player |
| `failed` | given up; `live_stream_reason` says why (kept until the next `live_stream`) | "Live video could not start: <reason>" and a Try again button |

`live_stream_reason` values: "could not reach the video server", "the video server's certificate
was refused" (from us-v4.3.1-7 followed by a hint in brackets, see section 14), "the video server
refused the stream, check the stream key", "the connection to the
video server was lost", "not enough memory on the camera for the stream", "the camera's video
stream did not start", "the stream was stopped on the camera's web page", "the installer's RTMP
stream is on, switch it off on the camera", "the camera is on battery power, live video needs
mains power", "the camera is in low power mode, set Power mode to Full speed", "the stream could not
be started". Keep an unknown value as text. Raise a staff warning (not an alert) for the
certificate and refused reasons: they mean MediaMTX or the token handling needs fixing. Match the
certificate reason by its start ("the video server's certificate was refused"), not the whole text.

**The camera sends a check-in straight away when the stream goes `on` or `failed`**, so the portal
hears within a second or two. A stream that ends because its time ran out goes `off` with no
check-in of its own.

### 4. The flow (`app/` camera page, `src/gateway/ne301/`)

1. A viewer presses **Live video**. The server makes a token, queues `live_stream` with
   `duration_s` 120 (suggested), audits it, and shows "Starting live video...". The command
   reaches a mains camera at its next check-in: **within about 10 seconds** (`mains_s`; 5 at the
   least, at the cost of data). On solar it waits for the next check-in (`battery_s`, 30 minutes
   by default): suggested, do not offer the button for solar cameras unless their `battery_s` is
   short, or say "Starts at the camera's next check-in, within N minutes".
2. Meanwhile the player opens MediaMTX's WebRTC reader for `live/<camera_id>` (with a separate,
   read-only token) and waits for the publisher; it can also watch for `live_stream: "on"`.
3. **While the viewer stays**, send the **same `url` and `key`** again with a **new `id`** before the
   time runs out (for example every 60 seconds with `duration_s` 120): the camera restarts its
   timer without interrupting the stream. A different key makes the camera reconnect (a pause).
4. When the viewer leaves (page closed, Stop pressed, or no heartbeat from the page for 30
   seconds), queue `{ "stop": true }` and expire any queued `live_stream` starts for that camera.
   The camera stops by itself at `duration_s` anyway, so a lost stop costs at most that much
   streaming.
5. When several people watch the same camera, keep one session: extend it, and stop only when the
   last viewer leaves.

As with `set_schedule`, when a newer `live_stream` is queued for a camera, expire older queued
ones, so a stale start never follows a stop.

### 5. Data and cost

The stream is about 1.8 Mbit/s, about 13.5 MB a minute: 27 MB for a 2 minute view, 135 MB at the
600 second limit. **Lucas to decide the longest view on 4G sites** (the portal can send a smaller
`duration_s` and stop extending after a limit), and whether client admins may use it on 4G.

### 6. Faster start (built in us-v4.3.1-8)

Without a wake, a command waits for the camera's next check-in. From us-v4.3.1-8 the portal wakes
the camera when it queues the `live_stream`, and the camera checks in within about a second: see
section 15.

### 7. Tests for the portal

`validate.ts`: every limit in the table (URL forms accepted and refused, key length 255 and 256,
space and `/` refused, `duration_s` 29, 30, 600, 601 and 30.5), `stop`; the reply builder (one
`live_stream`, older ones expired, the token never logged); parsing `live_stream` and
`live_stream_reason` (each value, missing, unknown); the button offered only for us-v4.3.1-6 on
mains or solar in Full speed; the extend loop sends the same key with a new id; stop when the last
viewer leaves; the MediaMTX auth hook (right token publishes to its own path only, a wrong or
expired token is refused, the same token accepted again within the session); audit rows.

## 14. Certificate refusals say why (us-v4.3.1-7)

From us-v4.3.1-7 the certificate reason for live video carries a short hint in brackets, the first
one or two of: "not from a trusted root", "wrong host name", "expired or not yet valid",
"unsupported signature or key", "not for a server", "revoked", "no certificate sent", "other
problem". For example:

```json
"sitesentry": { "...": "...", "live_stream": "failed",
                "live_stream_reason": "the video server's certificate was refused (not from a trusted root)" }
```

- The whole reason is at most 99 characters (the camera holds up to 127; the portal's limit is
  200). A camera before us-v4.3.1-7 sends the text without brackets.
- `src/gateway/ne301/parse.ts`: treat any reason starting "the video server's certificate was
  refused" as the certificate reason (the staff warning in section 13), and show the whole text.
- Staff wording, suggested: "not from a trusted root" usually means MediaMTX is not serving
  `fullchain.pem`, or (on us-v4.3.1-6 only) the certificate is ECDSA; "wrong host name" means the
  URL's host is not on the certificate.
- Nothing else changes: no new command, field or value. A us-v4.3.1-7 camera can be offered the
  Live video button exactly as a us-v4.3.1-6 camera (section 13).
- Tests: parsing a reason with and without the hint, and an unknown hint, all as the certificate
  reason.

## 15. Instant wake (`set_wake`, us-v4.3.1-8)

Lucas approved on 2026-12-01 (the shared contract for firmware 9008 and the portal). A mains or
solar camera keeps an MQTT-over-TLS connection to the portal's wake server; when anything is queued
for it, the portal publishes to the camera's topic and the camera checks in within about a second.
**The wake carries no command and no data**: every command still goes in the check-in's reply
(DESIGN.md safety rule 6, one command path), so a forged wake can at worst cause one extra check-in.
The camera side is in `docs/SITESENTRY.md`, "Instant wake (9008)". This section is the contract as
the camera builds it; where it says more than the contract, that is marked "camera".

### 1. The wake server (the portal's choice of broker)

- On `video.unifiedsec.com.au`, MQTT over TLS on **port 8883**, with the same Let's Encrypt **RSA
  full chain** as MediaMTX (`fullchain.pem`). The camera checks the chain to its built-in roots
  (ISRG X1, X2, YR and YE are there) and the host name, exactly as for the webhook and `rtmps://`.
  An ECDSA certificate works on us-v4.3.1-7 and later only; keep RSA.
- Each camera logs in with **client id and user name = its camera id** (uuid, lower case) and its
  wake key as the password; the server must check the login against the portal (or another way
  with no per-camera step on the server), must let each camera **subscribe only to
  `ss/<its id>/wake`**, and must accept publishes from the portal over HTTPS with a secret.
- **Camera**: MQTT 3.1.1, clean session, keepalive 60 s (it pings every 30 s), one subscription at
  QoS 0, nothing published, no last will. A refused subscription is reported: from us-v4.3.1-9 any
  SUBACK return code of 0x80 or above (NanoMQ 0.25.7 answers 0x87 even on MQTT 3.1.1; us-v4.3.1-8
  read only 0x80, so with NanoMQ it would report a refused topic as `connected`). A broker
  that grants the subscription and then delivers nothing (mosquitto's `acl_file` does that for a
  topic the user may not read) cannot be seen by the camera: test it by waking a camera after
  `set_wake`.

### 2. The command (`src/gateway/types.ts`, `src/commands/validate.ts`, `src/gateway/ne301/reply.ts`)

```json
{ "id": "<new uuid>", "type": "set_wake", "enabled": true,
  "host": "video.unifiedsec.com.au", "port": 8883,
  "username": "<camera_id>", "password": "<wake key>", "topic": "ss/<camera_id>/wake" }

{ "id": "<new uuid>", "type": "set_wake", "enabled": false }
```

Validate to exactly the camera's limits (safety rule 6); the camera refuses anything else, in
`failed_command_ids`, with the reason in brackets:

| Field | Limits | Camera's reason when refused |
|---|---|---|
| `enabled` | `true` or `false`, required; with `false` nothing else is read | "enabled must be true or false" |
| `host` | required with `enabled: true`. Lower case DNS name: labels of `a-z`, `0-9`, `-` (not first or last in a label), 1 to 63 each, joined by `.`, at most 100 bytes. **Camera**: an IP address (a last label of digits only) is refused | "host must be a lower case DNS name, at most 100 bytes" |
| `port` | required; whole number 1 to 65535 | "port must be 1 to 65535" |
| `username` | required; 1 to 128 bytes, printable ASCII 0x21 to 0x7E (no space) | "username must be 1 to 128 printable characters, no space" |
| `password` | required; 16 to 128 bytes of `A-Z a-z 0-9 - _ . ~` (**camera**: "URL safe" read as RFC 3986 unreserved; the contract's hex HMAC-SHA256, 64 characters, fits) | "password must be 16 to 128 URL safe characters" |
| `topic` | required; as `username`, and no `+` or `#` | "topic must be 1 to 128 printable characters, no space, + or #" |

- Also refused: "could not save the wake key" (the camera's NVS could not be written; nothing
  changed). An older fork camera answers "unknown command".
- **Acked when the settings are kept** (`ack_command_ids`); the connection is reported in
  `sitesentry.wake` (below), not in the ack.
- **Camera: accepted on any power source** and kept; the camera connects only while it acts on
  mains or solar (after `set_power`) in Power mode Full speed, and otherwise reports `failed` with the
  reason. So a camera that is moved from battery to mains needs no new `set_wake`.
- The same settings sent again (a reissue with a new `id`) change nothing on the camera and do not
  reconnect; new settings (a rotated key) reconnect at once with them. `enabled: false` disconnects
  and forgets them, the key included.
- The camera stores the settings across restarts: the key in its NVS beside the webhook secret,
  never in a file and never returned by any camera API. It is never logged (log lines show
  `mqtts://<camera_id>:***@host:port`). **Never write the key to the audit log or any portal log.**
- The key: HMAC-SHA256(server secret, `"wake:" || camera_id || ":" || generation`), hex, only its
  hash stored; staff revoke by raising `generation` (rotate) and the portal reissues `set_wake`.
- Issue it once, automatically, to every eligible camera: `fw_version` `us-v4.3.1-8` or later
  (**camera: us-v4.3.1-9 or later recommended** with NanoMQ, see section 1; 9008 was only ever on
  the build computer),
  `power_source` `mains` or `solar`; reissue after a rotate. As with `set_schedule`, expire an older
  queued `set_wake` when a newer one is queued for the same camera.

### 3. What the camera reports (`src/gateway/ne301/parse.ts`)

In the upload's `sitesentry` block (from us-v4.3.1-8 the block is also sent whenever `wake` is not
`off`):

```json
"sitesentry": { "...": "...", "wake": "failed", "wake_reason": "could not reach the wake server" }
```

| `wake` | Meaning | Staff camera page |
|---|---|---|
| `off` (or the field or block missing) | not set up, or `set_wake` `enabled: false` | "Instant wake: Off" |
| `connecting` | first try after `set_wake`, a restart, or the camera coming back to mains or Full speed | "Instant wake: Not connected (connecting)" |
| `connected` | logged in and subscribed to its topic | "Instant wake: Connected" |
| `failed` | not connected; `wake_reason` says why (at most 100 characters). The camera keeps retrying (5 s, 10 s, 30 s, then every 60 s) and stays `failed` with the last reason until it connects | "Instant wake: Not connected (<wake_reason>)" |

`wake_reason` values: "the camera is on battery power, instant wake needs mains or solar power",
"the camera is in low power mode, set Power mode to Full speed", "the camera is in safe mode after
restarting several times", "the camera's webhook is not set up", "the wake key is missing on the
camera, send set_wake again", "could not reach the wake server", "the wake server's certificate was
refused" followed by a hint in brackets as in section 14 (match it by its start), "the wake server
refused the camera's login", "the wake server refused the connection", "the wake server refused the
camera's topic", "the wake server did not answer", "the connection to the wake server was lost",
"not enough memory on the camera for instant wake", "instant wake could not start". Keep an unknown
value as text. Suggested: a staff warning (not an alert) for the certificate, login and topic
reasons and "the wake key is missing": they need the server, the key or a reissue fixed.

**The camera checks in straight away** when `wake` changes to `connected` or `failed` (or the
`failed` reason changes), and (**camera**) when it leaves `connected` for any state, so the portal
hears within a second or two.

### 4. Waking a camera

- Whenever a command is queued for a camera (every path: portal, Telegram, the schedule jobs, live
  video, Keep watching), publish once to `ss/<camera_id>/wake`, payload exactly `{"v":1}` or empty
  (**camera**: the payload is not read at all), QoS 0. One wake per queue burst. A failed wake is
  logged and never blocks the queue: the camera still checks in at its interval.
- **What the camera does** with a wake: it checks in through its normal check-in, within about a
  second (measured on the build computer: under 1 ms from the publish to the start of the check-in,
  before the network between server and camera; on 4G an idle modem may add a second or two), at most one check-in every 2 seconds for wakes: wakes that arrive together give one
  check-in, and a wake that arrives while a check-in is being sent gives one more right after it
  (2 seconds after the first one started). So a command queued after the first check-in's reply was
  built still arrives within about 2 to 3 seconds.
- Only while the camera reports `wake: "connected"`: set its default mains check-in to 60 s
  (`set_checkin_interval` `mains_s: 60`); otherwise the normal 10 s. Staff-set intervals are left
  alone. (The camera keeps whatever `set_checkin_interval` says; it does not change it by itself.)
- The live video player polls every 1 s while starting, and the starting wording uses the real
  expected time when the wake is connected ("This usually takes a few seconds").

### 5. Data and cost (per camera)

The connection costs about 250 bytes every 30 seconds (under 1 MB a day) and a TLS handshake (about
6 KB) per reconnect; each wake costs one check-in (6 to 8 KB). Moving mains cameras from 10 to 60
second check-ins saves roughly 40 to 60 MB a day each on 4G.

### 6. Tests for the portal

`validate.ts`: every limit in the table (host forms, upper case, an IP address, 100 and 101 bytes;
port 0, 1, 65535, 65536, 8883.5; username and topic of 128 and 129, a space; `+` and `#` in the
topic; passwords of 15, 16, 128 and 129, `+`, `/`, `=`); `enabled: false` alone; the reply builder
(one `set_wake`, older ones expired, the key never logged); parsing `wake` and `wake_reason` (each
value, missing, unknown, the certificate reason with and without a hint); issued only to
us-v4.3.1-8 or later on mains or solar; the 60 s / 10 s interval following `wake`; one wake per
queue burst from every path; a failed publish logged and not blocking; the broker's auth hook (right
key subscribes to its own topic only, a wrong or rotated key refused).

### 7. NanoMQ 0.25.7, as checked on the build computer (us-v4.3.1-9)

The camera's own MQTT and TLS code was run against NanoMQ 0.25.7 (the pinned release package, its
sha256 checked) with an access list of `ss/${username}/wake`, read only, per user:

- Connects, subscribes and hears wakes exactly as with mosquitto (`docs/SITESENTRY.md`, "Checked on
  the build computer").
- **Another camera's topic: SUBACK 0x87** (logged by NanoMQ as "acl deny subscribe"). us-v4.3.1-9
  reports "the wake server refused the camera's topic".
- **A wrong key: NanoMQ closes the connection without a CONNACK**, so the camera reports "the wake
  server refused the connection", not "... refused the camera's login". Treat both as "check the
  key" on the staff page.
- **Known limit: a refused login that reuses a camera's client id knocks that camera's live
  connection off.** The camera ids are not secret, so anyone who can reach port 8883 can do it
  without a key. The camera fails safe: it reports `failed` ("the connection to the wake server was
  lost") with a check-in, the portal puts it back on 10 second check-ins, and it reconnects through
  its back-off (5 s, 10 s, 30 s, then every 60 s). Worth raising with NanoMQ, or limiting who can
  reach 8883, if it is seen in practice.

## 16. Live video quality (`set_video`, `sitesentry.video`, us-v4.3.1-10)

The 1 Dec bench picture (large flat blocks on a plain wall in a still, dim scene) has two possible
causes on the camera: CamThink's encoder could lock itself into a raised minimum QP after its
output buffer overflowed, or the 1.8 Mbit/s target is spent on sensor noise. us-v4.3.1-10 removes
the first (a buffer the worst frame fits, and a floor that comes back down), adds a setting for more
bits, and reports the encoder's numbers so the portal and staff can see which it is. The camera side
is in `docs/SITESENTRY.md`, "Live video quality (9010)". **Everything here is optional**: a portal
that ignores it gets the better encoder settings in `standard` anyway.

### 1. The command (`src/gateway/types.ts`, `src/commands/validate.ts`, `src/gateway/ne301/reply.ts`)

```json
{ "id": "<new uuid>", "type": "set_video", "quality": "hd" }
{ "id": "<new uuid>", "type": "set_video", "quality": "standard" }
```

| Field | Limits | Camera's reason when refused |
|---|---|---|
| `quality` | required; exactly `"standard"` or `"hd"` (lower case, no spaces) | "quality must be standard or hd" |

- Acked at once (`ack_command_ids`), on any power source and any network; an older fork camera
  answers "unknown command" (send it only to `fw_version` `us-v4.3.1-10` or later).
- Kept on the camera across restarts; **`standard` by default**. As with `set_schedule`, expire an
  older queued `set_video` when a newer one is queued for the same camera.
- `standard`: 1280x720, 30 frames a second, 2 Mbit/s target, QP 18 to 40. `hd`: the same picture
  at 4 Mbit/s. **Not 1920x1080** (the encoder and PSRAM are too slow for 1080p at 30 frames a
  second alongside detect mode, and pipe 1 is shared with photos; see the camera doc).
- **The camera never refuses `hd` on 4G**: there is no technical reason on the camera (same memory,
  same encoder work). **The portal decides**: the 4G module is LTE category 1, whose upload is
  often 1 to 2 Mbit/s, so offer `hd` only when `health.network` is `wifi` or `ethernet`, and send
  `standard` if a camera moves to `lte`. Suggested: a per-camera staff setting "Live video quality:
  Standard / HD" with the line "HD uses about twice the data (about 1.8 GB an hour of live video
  against 0.9 GB). Use it on Wi-Fi."
- **One encoder serves everything**: live video, alarm clips and the camera's own web page all
  follow it. Changing it while live video plays restarts the encoder between two frames: the player
  keeps playing (a short jump at most, no reconnect).
- **Clips in `hd`** are about twice the size (about 5 MB for 10 seconds). With the default `max_mb`
  of 4 a clip stops at 4 MB (about 8 seconds). When setting `hd` on a camera with clips on, also
  send `set_clips` with `max_mb: 6` (the camera allows up to 8); back to 4 with `standard`. Storage
  and data budgets: about 0.5 MB a second of clip in `hd`, 0.25 MB in `standard`.

### 2. What the camera reports (`src/gateway/ne301/parse.ts`, `src/gateway/types.ts`)

In the upload's `sitesentry` block. The block is now also sent while the camera's encoder runs and
whenever the setting is `hd`. All fields are optional: treat a missing one as unknown.

```json
"sitesentry": { "...": "...", "video_quality": "hd",
  "video": { "quality": "hd", "width": 1280, "height": 720, "fps": 30, "kbps": 3950,
             "target_kbps": 4000, "qp_avg": 27.5, "qp_min": 18, "qp_max": 40, "qp_floor": 0,
             "overflows": 0, "errors": 0 } }
```

| Field | Type | Meaning |
|---|---|---|
| `video_quality` | `"standard"` or `"hd"` | the setting kept on the camera (always in the block from us-v4.3.1-10) |
| `video` | object or missing | present only while the encoder runs (live video, a clip's lead-in while armed, the camera's web page live view); missing otherwise |
| `video.quality` | `"standard"` or `"hd"` | the setting the encoder runs with now |
| `video.width`, `video.height` | integer | the encoded picture, 1280 and 720 |
| `video.fps` | integer | frames encoded in the last full second (30 when healthy; 0 when none in the last 3 s) |
| `video.kbps` | integer | kbit/s that came out of the encoder in the last full second (0 when none in the last 3 s) |
| `video.target_kbps` | integer | the rate control's target, 2000 or 4000 |
| `video.qp_avg` | number (one decimal) or `null` | average frame QP over the last second; `null` when no frame came out in the last 3 s |
| `video.qp_min`, `video.qp_max` | integer | the configured QP range, 18 and 40 |
| `video.qp_floor` | integer | the QP floor in force, 0 = none; above 0 means overflows happened in this encoder session |
| `video.overflows` | integer | output buffer overflows since the encoder started (expected 0) |
| `video.errors` | integer | other failed frames since then (each a dropped frame; a few a minute is the chip's known encoder timeout) |

Suggested display (staff camera page, beside Live video, only while `video` is present): "Video:
HD, 30 fps, 3.9 Mbit/s, QP 27.5". Picture quality from `qp_avg`: under 30 "Good", 30 to 34
"Soft", 35 and over "Blocky". A staff warning (not an alert) when `qp_floor` is above 0 or
`overflows` above 0 ("the camera's encoder overflowed, send the camera's log to support"), and
when `fps` is under 20 for two check-ins in a row while live video is `on`. Keep the latest values
on the camera row; no history table is needed.

### 3. Tests for the portal

`validate.ts`: `standard` and `hd` accepted; missing, `null`, `"HD"`, `" hd"`, `""`, `"1080p"`,
`1`, `true` refused; the reply builder (older `set_video` expired); sent only to us-v4.3.1-10 or
later; `hd` not offered on `lte`. `parse.ts`: the block with and without `video`, `qp_avg` `null`,
unknown `video_quality` kept as text, extra fields ignored.

## 17. Image colour and exposure (`set_image`, `sitesentry.image`, us-v4.3.1-11)

The 1 Dec bench picture (a strong yellow-orange cast in an office under white LED panels) has one
cause the code proves: CamThink's IMX335 tuning stops the automatic white balance from ever
starting, so no white balance is applied. us-v4.3.1-11 does not change `auto` (it reports the
problem); it adds white balance presets on the tuning's own profiles, anti-flicker and the Indoor or
Outdoor choice as one command, and reports what the ISP is doing. The camera side is in
`docs/SITESENTRY.md`, "Image colour and exposure (9011)". **Everything here is optional**: a portal
that ignores it gets anti-flicker 50 Hz (the camera's new default) and nothing else changes.

### 1. The command (`src/gateway/types.ts`, `src/commands/validate.ts`, `src/gateway/ne301/reply.ts`)

```json
{ "id": "<new uuid>", "type": "set_image", "wb": "office" }
{ "id": "<new uuid>", "type": "set_image", "anti_flicker": "50" }
{ "id": "<new uuid>", "type": "set_image", "scene": "indoor" }
{ "id": "<new uuid>", "type": "set_image", "wb": "office", "anti_flicker": "50", "scene": "indoor" }
```

| Field | Type and values | Left out | Camera's reason when refused |
|---|---|---|---|
| `wb` | string: `"auto"`, `"warm"`, `"office"`, `"neutral"`, `"daylight"` (lower case, exactly) | the camera keeps its value (`auto` on a camera never sent it) | "wb must be auto, warm, office, neutral or daylight" |
| `anti_flicker` | string: `"off"`, `"50"`, `"60"` (a string, not a number) | kept (`"50"` on a camera never sent it) | "anti_flicker must be off, 50 or 60" |
| `scene` | string: `"indoor"`, `"outdoor"` | kept (the camera's Image Management ISP mode) | "scene must be indoor or outdoor" |
| `max_exposure` | **not supported**: never send it | | any value: "max_exposure is not supported on this camera" |

- **Every field is optional, at least one is required** ("set_image needs wb, anti_flicker or
  scene"). It is a partial update: send only what changes. One bad field refuses the whole command
  and nothing changes. Unknown other fields are ignored.
- What the presets mean on the IMX335 camera (the camera picks the profile of its sensor tuning
  nearest the target and reports which in `wb_profile`):

  | `wb` | Target | Profile | Suggested label for staff |
  |---|---|---|---|
  | `auto` | | the tuning's automatic white balance (does not start on the IMX335 on us-v4.3.1-11; works from us-v4.3.1-12, section 18) | "Automatic" |
  | `warm` | about 2850 K | A, 2856 K | "Warm light (incandescent, warm white LED)" |
  | `office` | about 4000 K | TL84, 4000 K | "Office light (fluorescent, neutral LED panels)" |
  | `neutral` | about 5000 K | D50, 5000 K | "Neutral daylight" |
  | `daylight` | about 6500 K | D65, 6500 K | "Daylight, shade, cool white LED" |

- `scene` is the camera's own Image Management ISP mode (indoor = 1, outdoor = 0): the camera's
  page shows the same value. Indoor adds a contrast curve; Outdoor has less contrast (it is not less
  sharp). White balance and exposure are the same in both.
- **The installer's custom tuning**: on a camera whose ISP mode is Custom, `wb` or `anti_flicker`
  without `scene` is refused, "custom ISP tuning in use: send scene to replace it". Show that to
  staff as "This camera uses a custom image tuning loaded by the installer. Choose Indoor or Outdoor
  to replace it." and only send `scene` with it if staff confirm. `sitesentry.image.isp_mode`
  `custom` tells you beforehand.
- Other refusals (rare): "the camera's image settings could not be read", "the tuning has no white
  balance profile for this", "the image settings could not be saved", "the scene could not be set".
- Acked at once (`ack_command_ids`), on any power source; applied live with no restart; kept across
  restarts. An older fork camera answers "unknown command": send it only to `fw_version`
  `us-v4.3.1-11` or later. As with `set_video`, expire an older queued `set_image` for the same
  camera when a newer one is queued (or merge their fields, newest wins).
- **Audit**: write the command (who, which camera, the fields) to `audit_log` when staff send it, and
  its ack or refusal reason when it arrives, as for the other settings commands. The next upload's
  `sitesentry.image` is the camera's own record of the result.
- Suggested default for our cameras: none needed for anti-flicker (the camera defaults to 50 Hz).
  For indoor cameras under fluorescent or LED panels, staff choose `office` after looking at the
  picture; outdoor cameras stay `auto` until the bench has tried the presets in daylight. **From
  us-v4.3.1-12 `auto` works and is the default to keep** (section 18): send a preset only when staff
  find `auto` wrong for a scene.

### 2. What the camera reports (`src/gateway/ne301/parse.ts`, `src/gateway/types.ts`)

In the upload's `sitesentry` block. The block is now also sent while the camera runs and once
`set_image` has set `wb` or `anti_flicker`. All fields are optional: treat a missing one as unknown.

```json
"sitesentry": { "...": "...",
  "image": { "isp_mode": "indoor", "wb": "office", "anti_flicker": "50", "running": true,
             "awb": "manual", "awb_enabled": false, "wb_profile": "TL84", "color_temp": 4000,
             "wb_gains": [1.77, 1, 2.35], "ccm": true, "anti_flicker_now": "50",
             "exposure_us": 30000, "exposure_max_us": 33266, "gain_db": 12.3, "lux": 85,
             "sensor_fps": 30, "exposure_limits_fps": false } }
```

While the camera is not running only the first four fields are sent:
`{ "isp_mode": "indoor", "wb": "auto", "anti_flicker": "50", "running": false }`.

| Field | Type | Meaning |
|---|---|---|
| `image.isp_mode` | `"indoor"`, `"outdoor"`, `"custom"` or `"unknown"` | the camera's ISP mode |
| `image.wb` | string | the kept preset (`auto` when never set) |
| `image.anti_flicker` | `"off"`, `"50"`, `"60"` | the kept anti-flicker (`"50"` when never set; a custom tuning uses its own, see `anti_flicker_now`) |
| `image.running` | boolean | the camera delivered a frame in the last 2 seconds; the fields below only when true |
| `image.awb` | `"auto"` or `"manual"` | what the white balance is doing now |
| `image.awb_enabled` | boolean | the tuning in force has automatic white balance on |
| `image.awb_ok` | boolean, only with `awb` auto | the automatic white balance can start |
| `image.awb_problem` | string, only when `awb_ok` is false | why not, for example "profile D65 (6500 K) has no reference colour" |
| `image.wb_profile` | string or `null` | the profile in force (`A`, `TL84`, `D50`, `D65` on the IMX335) |
| `image.color_temp` | integer (kelvin) or `null` | that profile's colour temperature, or auto's estimate |
| `image.wb_gains` | `[r, g, b]` numbers or `null` | the ISP's white balance gains now (1 = x1.0); `null` = no white balance applied |
| `image.ccm` | boolean | the colour matrix is on |
| `image.anti_flicker_now` | `"off"`, `"50"`, `"60"` | the anti-flicker in force now |
| `image.exposure_us`, `image.exposure_max_us` | integer | the sensor's exposure and its longest (33266) |
| `image.gain_db` | number, one decimal | the sensor's gain |
| `image.lux` | integer or `null` | the ISP's estimate of the light on the scene |
| `image.sensor_fps` | integer | frames the sensor delivered in the last second (30 when healthy) |
| `image.exposure_limits_fps` | boolean | the exposure could not fit one frame at 30 fps (expected false) |

Suggested display (staff camera page, an "Image" panel): "White balance: Office (TL84, 4000 K) ·
Anti-flicker: 50 Hz · Scene: Indoor", and while running "Exposure 30.0 ms, gain 12.3 dB, about 85 lux,
sensor 30 fps". A staff warning (not an alert) when `awb` is `auto` and `awb_ok` is false: "Automatic
white balance is not working on this camera; colours will look wrong. Choose a white balance preset."
When `video.fps` is under 25 while `image.sensor_fps` is 30, show "Frames are being dropped on the
camera (sensor 30 fps, video N fps)". Keep the latest values on the camera row; no history table is
needed.

### 3. Tests for the portal

`validate.ts`: each `wb`, `anti_flicker` and `scene` value accepted alone and together; `{}`,
`null` values, `"Office"`, `"office "`, `"A"`, `"TL84"`, `50` (number), `"50Hz"`, `"custom"`, `1`
refused; `max_exposure` never sent; sent only to us-v4.3.1-11 or later; an older queued `set_image`
expired or merged. `parse.ts`: `image` with `running` false (four fields), running in manual, running
in auto with `awb_ok` false and `awb_problem`, `null` `wb_profile`, `color_temp`, `wb_gains` and
`lux`; unknown values kept as text; extra fields ignored. The custom-tuning refusal shown to staff
with the Indoor or Outdoor choice.

## 18. Automatic white balance works (us-v4.3.1-12)

us-v4.3.1-12 makes `wb` `auto` work on the IMX335 (the camera side is in `docs/SITESENTRY.md`,
"Automatic white balance fixed (9012)"). **No field, command or value is added or removed**; the
portal needs no change to keep working. What changes is what the existing fields say, and the
suggested default.

- **Default**: leave new cameras on `auto` (send nothing). `office` and the other presets stay for
  a scene where staff find `auto` wrong. A camera already set to a preset stays on it after the
  update: to try `auto`, send `{ "type": "set_image", "wb": "auto" }`.
- **`sitesentry.image` in auto on us-v4.3.1-12** (while running):

  ```json
  "image": { "isp_mode": "indoor", "wb": "auto", "anti_flicker": "50", "running": true,
             "awb": "auto", "awb_enabled": true, "awb_ok": true, "wb_profile": "TL84",
             "color_temp": 4000, "wb_gains": [1.77, 1, 2.35], "ccm": true, "...": "..." }
  ```

  | Field | On us-v4.3.1-11 in auto | On us-v4.3.1-12 in auto |
  |---|---|---|
  | `awb_ok` | `false` | `true` (it works) |
  | `awb_problem` | "profile D65 (6500 K) has no reference colour" | not sent; if it is, one of the reasons in section 17, or the new "the ISP refused its tuning" (not expected) |
  | `wb_profile` | `null` | `A`, `TL84` or `D50` when it sits on one; `null` while it blends two |
  | `color_temp` | `null` | the automatic white balance's estimate, 2856 to 5000 (never above 5000 on this tuning) |
  | `wb_gains`, `ccm` | `null`, `false` | the gains in use, `true` |

  The presets report exactly as on us-v4.3.1-11 (`daylight` is still D65, 6500 K).
- **Staff warning**: keep section 17's warning for `awb` `auto` with `awb_ok` false. On
  us-v4.3.1-12 it should not appear on a camera with the built-in tuning; it can still appear on a
  camera running the installer's custom tuning (`isp_mode` `custom`) saved with an unmeasured profile,
  where the fix is to choose Indoor or Outdoor (`scene`).
- **Display**: in auto, show "White balance: Automatic (about 4000 K)" from `color_temp`, and the
  profile name when `wb_profile` is not `null`.
- **Tests** (`parse.ts`): `image` in auto with `awb_ok` true, a `wb_profile` and `color_temp`; with
  `wb_profile` `null` and `color_temp` 4385 (blending); `awb_problem` "the ISP refused its tuning"
  kept as text.

## 19. Recording mode (`set_record_mode`, `upload_recording`, us-v4.3.1-13)

This is the shared contract of 2 Dec (Lucas) **as built** on the camera. Where the camera had to
settle something the contract left open, it says so in **bold**. The camera side, every decision
and the reasons are in `docs/SITESENTRY.md`, "Recording mode (9013)". A camera on us-v4.3.1-12 or
older answers both new commands `unknown command`; nothing else changes for it.

### 1. The mode (`set_record_mode`, staff only)

```json
{ "id": "<command id>", "type": "set_record_mode", "mode": "recording", "pre_s": 2, "post_s": 5, "max_s": 300 }
```

| Field | Values | Default |
|---|---|---|
| `mode` | `"off"`, `"clips"`, `"recording"` (required) | |
| `pre_s` | whole number 0 to 3: seconds kept before the first detection | 2 |
| `post_s` | whole number 2 to 30: seconds recorded after the last detection | 5 |
| `max_s` | whole number 30 to 600: the longest file; a longer recording rolls into a new file | 300 |

- `recording` turns clip uploads off; `clips` turns recording off (the clip length, lead-in and
  size `set_clips` gave are kept); `off` turns both off. Kept across restarts.
- **`set_clips` `enabled: true` also switches the mode to `clips`** (it is the same switch);
  `set_clips` `enabled: false` sets `off` only from `clips` and leaves `recording` alone. Send
  `set_record_mode`; keep `set_clips` for the clip length.
- Refusals (`failed_command_ids`, the exact words, so the portal can show them):

  | When | `reason` |
  |---|---|
  | `recording` while the camera acts on battery (after the power override; solar is allowed) | `the camera is on battery power, recording needs mains power` |
  | `clips` while the camera acts on battery | `the camera is on battery power, clips need mains power` |
  | `recording` in Low power mode (Power mode not Full speed) | `the camera is in low power mode, set Power mode to Full speed` |
  | `recording` with no card in the slot | `no SD card` |
  | `recording` with a card that failed the camera's write check (read only, or not readable) | `no SD card: the card in the camera cannot be written` |
  | a field out of range | `mode must be off, clips or recording`, `pre_s must be 0 to 3`, `post_s must be 2 to 30`, `max_s must be 30 to 600` |

  Both card reasons start with `no SD card`, so one prefix match covers them. `off` is never refused.
  Accepted modes stay set if the power or the card changes later; the camera then pauses and says
  why in `sitesentry.recording.state` (below).

### 2. When the camera records

As the contract: from detect mode's own results, person or vehicle (`person`; `car`, `truck`,
`bus`, `motorcycle`, `bicycle` count as `vehicle`) at or above the camera's confidence threshold,
from the latest key frame at least `pre_s` before the detection (a key frame every second, so 2 to
3 s), extended by every later detection, ending `post_s` after the last one, rolling into a new file
at a key frame before `max_s` would be passed (each file is at most `max_s`, the next starts with
the very next frame), while armed (no schedule counts as armed), or while disarmed with
`record_while_disarmed`; detect mode on, mains or solar (not while a solar battery is low, as clips),
Full speed, not in safe mode, not while live snapshots run, a card that works. **During the
cooldown after an alarm the camera keeps looking every `interval_ms` (a photo and an AI run that are
never kept or uploaded) so a recording goes on while someone is in view**; alarms themselves are
unchanged (bursts upload at once, `cooldown_s` apart). The detect loop needs `set_detect`
`enabled: true`: without it nothing is recorded (`state` `detect_off`).

### 3. The index (camera to portal)

Top level, beside `ack_command_ids`, in uploads and check-ins, only when not empty:

```json
"recordings_new": [
  { "id": "20261202T031522Z_a3f10007", "start": "2026-12-02T03:15:22Z", "duration_ms": 42033,
    "classes": ["person", "vehicle"], "peak_confidence": 0.88, "bytes": 10511622,
    "width": 1280, "height": 720 },
  { "id": "20261202T030001Z_a3f10006", "start": "2026-12-02T03:00:01Z", "duration_ms": 3000,
    "classes": ["person"], "peak_confidence": 0.61, "bytes": 731220, "width": 1280, "height": 720,
    "cut_short": true }
],
"recordings_gone": ["20261128T221000Z_77c20012", "20261128T220512Z_77c20011"]
```

- `id`: `<start, UTC, YYYYMMDDTHHMMSSZ>_<4 hex: a random tag per camera start-up><4 digits: a
  counter>`, 25 characters, stable and unique per camera. **The clock not set** (rare): the id
  starts `00000000T000000Z_` and `start` is `null`; place it by when it was reported.
- `start`: ISO UTC, to the second. `duration_ms`: the file's length. `classes`: what was seen in it.
  `peak_confidence`: 0 to 1, two decimals. `width`, `height`: 1280 x 720 today (`standard` and `hd`
  are the same size).
- **`bytes` is the size of the MP4 the portal will receive** for that recording (the camera's card
  file has the same bytes with the index at the end; see 5).
- **`cut_short: true`**: a recording ended by a power cut or a pulled card, recovered at the next
  start up to the cut (at most about a second of video is lost). Show it as normal; "Ended early
  (power cut)" if wanted.
- At most **50** in each list per upload, newest first. Each entry is sent again until an upload
  carrying it is answered 2xx (as `clip_done`); then never again, unless the camera is given a card
  it did not use last (then every recording on that card is listed again: upsert by `id`).
- `recordings_gone`: ids the camera overwrote (card full), lost (files missing or damaged, the card
  failed while writing, cut before anything was saved) or that went with a replaced card. Grey
  them out. An id can be gone without ever having been listed new (cut before it was finished):
  ignore unknown ids. **A card replaced while the camera was off** is not seen as replaced: its
  recordings are not listed gone; a play request for one then fails with `gone` (below).
- **A check-in is sent within a second when a recording closes**, at most one per 10 s for this
  reason (the regular check-in interval still applies too).

### 4. The card and the recorder in `sitesentry`

```json
"sitesentry": { "...": "...",
  "record_mode": "recording",
  "recording": { "state": "waiting", "pre_s": 2, "post_s": 5, "max_s": 300,
                 "dropped_frames": 0, "recorded": 37, "memory_kb": 8192 },
  "sd": { "status": "ok", "size_mb": 121600, "free_mb": 98330, "fs": "exFAT",
          "oldest": "2026-11-28T22:05:12Z", "newest": "2026-12-02T03:15:22Z", "count": 412 },
  "recording_upload": { "id": "20261202T031522Z_a3f10007", "command_id": "<command id>",
                        "sent_bytes": 4194304, "total_bytes": 10511622 } }
```

- `record_mode` is always sent once the camera has a mode other than `off` or a card with
  recordings. `recording` only in mode `recording`; `sd` in mode `recording` or with a card that
  has recordings; `recording_upload` only while an upload runs.
- `recording.state`: `recording` (a recording is being made now), `waiting` (armed and watching),
  `disarmed`, `detect_off`, `paused_on_battery`, `paused_low_battery` (solar), `paused_low_power`,
  `paused_live` (live snapshots running), `safe_mode`, `checking_card` (just started or a card just
  put in), `no_card`, `card_error`. `dropped_frames` counts frames the camera had to leave out
  because the card could not keep up (since start-up; it should stay 0). `recorded`: files saved
  since start-up. `memory_kb`: the pre-roll and write queue's memory.
- `sd.status`: `ok`, `missing`, `error`, `read_only`, `full_cycling` (as the contract). With
  anything but `ok` a plain `reason` is added for staff, exactly:
  - `missing`: "There is no SD card in the camera."
  - `error`: "The SD card could not be read or written. Try another card." or "The SD card is full
    of files the camera did not make. Nothing new can be recorded."
  - `read_only`: "The SD card can be read but not written. It may be worn out: replace it."
  - `full_cycling`: "The card is full. The oldest recordings are being replaced by new ones."
- `size_mb`, `free_mb`: the file system's size and free space (left out when missing). `fs`:
  `exFAT` or `FAT32`. `oldest`, `newest`: the start of the oldest and newest recording kept (null
  when none): staff show "from Mon 3pm to now". `count`: recordings kept.
- The camera keeps about 5% of the card free (plus room for one more file): `full_cycling` means it
  has reached that point and every new recording overwrites the oldest ones.

### 5. Playback (`upload_recording`, portal to camera)

```json
{ "id": "<command id>", "type": "upload_recording", "recording_id": "20261202T031522Z_a3f10007",
  "url": "https://<project>.supabase.co/storage/v1/object/upload/sign/recordings/<camera>/20261202T031522Z_a3f10007.mp4?token=...",
  "headers": { "x-upsert": "true" }, "expires_at": 1796184922, "max_bytes": 167772160 }
```

- **`recording_id` carries the recording's id.** The contract wrote `upload_recording { id, ... }`,
  but in the commands list `id` is already the command's own id (the camera acts on each command
  id once, so a second play of the same recording would be ignored if the two were the same).
  Everything else is as the contract and as `clip_upload`: `url` https only and used exactly as
  given; `headers` optional, at most 4, never `Host`, `Content-Length`, `Content-Type`,
  `Connection`, `Transfer-Encoding` or `User-Agent`; `expires_at` seconds since 1970; `max_bytes`.
- **The command is acknowledged when taken** (`ack_command_ids`), whether or not the camera still has
  the recording; the outcome always follows as exactly one `recording_done` or `recording_failed`
  for that `recording_id` and `command_id`. It is refused (`failed_command_ids`) only when it cannot
  be read (`recording_id must be a recording's id`, `url must be https://`, `a header the camera
  cannot send`, `at most 4 headers`, `expires_at must be seconds since 1970`, `max_bytes must be a
  size in bytes`) or when 4 uploads already wait (`busy: 4 recordings are already waiting to
  upload`).
- The camera sends one at a time, in the order asked, a PUT of `Content-Type: video/mp4` with the
  given headers and nothing else (never its webhook secret), TLS checked against the built-in roots
  as clips (Let's Encrypt and Google Trust Services: Supabase through Cloudflare). **The body is the
  index-first MP4** (ftyp, moov, mdat; H.264 only, no audio), made on the fly from the card file
  (where the index is at the end): iPhone Safari and Android Chrome play it from a plain `<video>`
  tag as it downloads and can seek.
- **One file per recording, never split.** A file is at most `max_s` and at most 160 MiB
  (167,772,160 bytes; the camera rolls to a new file before that). Five minutes at `standard`
  (2 Mbit/s) is about 75 MB, at `hd` (4 Mbit/s) about 150 MB. **Set `max_bytes` and the
  bucket's file size limit to at least 167772160** (Supabase's default 50 MB limit is too small
  for anything over about 3 minutes at `standard`). A recording over `max_bytes` fails `too_big`.
- **No answer** (network down, time-out): the same address is tried again **from the start of the
  file** after 15 s, 30 s, 1, 2, 4 and then every 5 minutes, until 30 s before `expires_at` (by
  the camera's clock; at least a minute, at most 2 hours; 10 minutes if the clock is not set). The
  upload gives way to an alarm burst's photos (it pauses, and after 30 s tries again later).
- Progress: a check-in is sent as the upload starts, carrying `sitesentry.recording_upload`
  (`sent_bytes`, `total_bytes`); every later check-in (every 10 s on mains) has the bytes sent so
  far. Show "Getting the recording from the camera" with `sent_bytes / total_bytes`.
- The result, in the next upload or check-in (one is sent within a second), until an upload carrying
  it is answered 2xx, at most 4 of each per upload:

  ```json
  "recording_done": [ { "id": "20261202T031522Z_a3f10007", "command_id": "<command id>",
      "bytes": 10511622, "sha256": "5f1c...64 hex...", "duration_ms": 42033, "content_type": "video/mp4" } ],
  "recording_failed": [ { "id": "20261128T221000Z_77c20012", "command_id": "<command id>",
      "reason": "gone", "detail": "the camera no longer has this recording" } ]
  ```

  `sha256` is of the bytes sent (the index-first MP4). `reason` is one of: `gone` (overwritten,
  lost, or not on the card in the camera), `no_card`, `card_error`, `too_big` (over `max_bytes`, or
  Storage answered 413), `refused` (Storage answered another 4xx or 5xx: ask again with a new
  address), `expired` (the address ran out before the camera could send it), `replaced` (from
  us-v4.3.1-21: a newer `replace` upload replaced it, section 32). `detail` is plain words for
  the log.
- Timing: the portal wakes the camera (instant wake), the camera checks in within about a second,
  the reply carries `upload_recording`, the next check-in (straight away) acks it and shows
  `recording_upload`, then bytes flow at the 4G uplink's speed (a 10 MB recording at 5 Mbit/s is
  about 16 s), then `recording_done` within a second of the last byte.

### 6. Power source changes (decision 229)

When the hardware's power reading (`health.power_detected`) changes between `mains` and `battery`
(two readings 2 s apart agree), the camera checks in straight away, at most once every 30 s for
this reason, so a mains cut shows within about 5 seconds instead of at the next battery-interval
check-in (up to 30 minutes). Nothing new to parse: `health.power_source` and `power_detected` are
as before. It works only while the camera is awake (Full speed): mains cameras.

### 7. Tests for the portal

- `parse.ts`: `recordings_new` with two entries (one `cut_short`, one with `start` null and a
  `00000000T000000Z_` id); `recordings_gone` with an unknown id; `recording_done` and
  `recording_failed` (each `reason`); `sitesentry.sd` in each `status`, with and without `reason`;
  `sitesentry.recording.state` values; `recording_upload`.
- `validate.ts`: `set_record_mode` limits (mode list, `pre_s` 0 to 3, `post_s` 2 to 30, `max_s` 30
  to 600, whole numbers); `upload_recording` needs `recording_id` (1 to 31 printable characters)
  and an https `url`.
- Flows: switching to recording shows clips off; a refusal with each reason above shown in plain
  words; play: wake, ack, progress, done, plays; play a gone recording: `recording_failed` `gone`
  greys the block; a second viewer within 24 h plays the cached copy (no new command).

## 20. Why a camera restarted (`sitesentry.last_restart`, us-v4.3.1-13)

us-v4.3.1-13 adds hang recovery (`docs/SITESENTRY.md`, "Hang recovery (9013)"): a camera whose key
tasks stop making progress, or that gets no answer for 5 minutes with its network up and check-ins
on, restarts itself, at most three times in a row. After any restart the camera did not choose
normally, the first upload or check-in carries, once:

```json
"sitesentry": { "...": "...",
  "last_restart": { "reason": "task_stalled", "at_uptime_s": 4337,
    "detail": "webhook made no progress for 181 s; restart 1 in a row; free: RAM 123 KB, PSRAM 31744 KB; stack free low marks: sitesentry 9300 webhook_push 1200; last check-in not answered 190 s before; encoder running, clips on, live off, wake connected, recorder off" } }
```

- `reason`: `task_stalled` (a watched task stopped: the detail names it: `sitesentry`, `webhook`,
  `video_clips`, `video_recording`, `network`, `wake`), `no_checkin` (no answer for 5, 15 or 45
  minutes with the link up), `watchdog` (the hardware watchdog: the supervisor itself stopped, or a
  processor fault), `brownout` (the supply dipped), `lockup` (the processor locked up), `test` (the
  bench's console command).
- `at_uptime_s`: how long the camera had been up when it restarted; `null` for `watchdog`,
  `brownout` and `lockup` (nothing could be saved).
- `detail`: plain words for staff and for Claude; do not parse it.
- Sent until an upload carrying it is answered 2xx, then never again. A power cut, the reset button,
  the `reboot` command, a firmware update and waking from low power are not reported.
- The `sitesentry` block is sent when `last_restart` is present, even on a camera with nothing else
  turned on.

What the portal should do:

1. **Store it** with the camera's events (`camera_events` or the ingest log) and show it on the staff
   camera page: "Restarted itself at 01 Dec 23:08 after 72 minutes up: the upload task stopped
   (webhook)". Use the upload's own time: the camera reports it in its first upload after the start,
   within a minute.
2. **Alert staff** when a camera reports three in a day, or any `brownout` (the power supply).
3. **Nothing to send**: there is no command.

Tests (`parse.ts`): each `reason`; `at_uptime_s` null; an unknown `reason` kept as text; a check-in
whose only `sitesentry` field is `last_restart`.

## 21. The photo label sits on top of the AI boxes (us-v4.3.1-13)

Lucas, 2 Dec: "the OSD overlay sits on top of everything". On the camera, the AI boxes the stock
live view can draw on the stream now stop at the top of the label's rows, and the label is exactly as
drawn whichever path labelled the frame (`docs/SITESENTRY.md`, "The label on top of the AI boxes
(9013)"). The camera draws no zone or grid. **Draw the portal's own boxes and zone overlays the same
way: stop them at the top of the label's rows.**

The label's rows are a band across **the whole width** of the picture, from row `bar_y` to the
bottom row (the navy pieces sit only behind the text, but nothing is to be drawn anywhere in these
rows). Its height depends only on the picture's height and `osd_size` (`sitesentry.osd_size`):

| Picture | `small` | `medium` | `large` |
|---|---|---|---|
| 1280 x 720 (live video, clips, recordings, photos at the default resolution) | rows 694 to 719 (26 rows, the bottom 3.6%) | rows 685 to 719 (35 rows, 4.9%) | rows 672 to 719 (48 rows, 6.7%) |
| 1920 x 1080 (photos, fast capture resolution 1) | rows 1040 to 1079 (40) | rows 1024 to 1079 (56) | rows 1008 to 1079 (72) |
| 2688 x 1520 (photos, fast capture resolution 2) | rows 1464 to 1519 (56) | rows 1448 to 1519 (72) | rows 1424 to 1519 (96) |

- With the label off (`sitesentry.osd` false; or `osd_live_view` false for video) there is no band.
- Boxes come from the AI's normalised coordinates: clip each box's bottom at `bar_y / height` of
  the picture shown (for 1280 x 720 small: 694 / 720 = 0.9639). A box caption drawn below its box
  (near the bottom) moves above the box instead.
- Test (`media-viewer`): a detection whose box reaches the bottom of the picture is drawn to the top
  of the band and no further, at each `osd_size`.

## 22. White balance on the OS04C10 (`sitesentry.image`, us-v4.3.1-13)

The bench camera's sensor is the OS04C10, not the IMX335 (sections 17 and 18 were written for the
IMX335 table, which this build does not use; `docs/SITESENTRY.md`, "Automatic white balance on the
OS04C10 (9013)"). No command changes. In `sitesentry.image`:

- **`sensor`** (new): the sensor the camera found: `"OS04C10"` (the NE301 here), `"IMX335"`,
  `"VD66GY"`, or `""` when unknown. Show it on the staff camera page beside the image settings.
- **`wb_profile` is now named.** Before 9013 it was always `null` on the bench camera. It is one
  profile's label (`"A"`, `"TL84"`, `"D65"` on the OS04C10), or **two joined by `+`** when a preset sits
  between two profiles and mixes them: `warm` `"A+TL84"`, `office` `"TL84+D65"`, `neutral` `"TL84+D65"`,
  `daylight` `"D65"`. In `auto` it is the profile the algorithm sits on, or `null` while it blends two.
  Treat it as text; do not split it.
- **`color_temp`**: a preset's own (2850, 4000, 5000, 6500); in `auto` the algorithm's estimate,
  2500 to 6500 on the OS04C10.
- In `auto` on 9013: `awb_enabled` true and `awb_ok` true (on 9012 `awb_enabled` was false here, with
  `wb_gains` `[2.19, 1, 1.45]` whatever the light). Section 17's warning for `awb` `auto` with `awb_ok`
  false stays.

Tests (`parse.ts`): `sensor` with each value; `wb_profile` `"TL84+D65"` kept as text; `null`.

## 23. Recovery after a restart loop, and a card the camera does not use (us-v4.3.1-14)

us-v4.3.1-14 fixes the bench camera's restart loop of 2 Dec (`docs/SITESENTRY.md`, "The restart loop
and the damaged card (9014)"). No new command. Three additions in `sitesentry`:

**`recovery`** (new, only while it is on). A camera restarted by the watchdog or a fault twice or
more in a row starts in recovery: Recording mode, clips and its SD card are off and its own hang
checks are relaxed, while detect mode, uploads, check-ins and its web page keep working, so it can be
seen and updated. Instant wake is off too (`wake` `failed` with `wake_reason` "off while the camera
recovers after restarting in a loop"), so check-ins are at the plain 10 s or 60 s interval. It ends
by itself after 10 minutes without a restart.

```json
"sitesentry": { "...": "...",
  "recovery": { "restarts_in_row": 3, "clears_in_s": 412,
    "detail": "restarted by the watchdog or a fault twice or more in a row: recording, clips and the SD card are off and the watchdog is fed as before 9013; check-ins and the web page work; it ends after 10 minutes without a restart" } }
```

- `restarts_in_row`: watchdog, lock-up and hang recovery restarts in a row (2 or more here).
- `clears_in_s`: seconds until it ends if there is no further restart.
- `detail`: plain words; do not parse it.
- Absent when the camera is not in recovery (the field going away is the "ended" signal).
- In recovery a stored white balance preset is not used: the camera runs the tuning's automatic white
  balance, while `sitesentry.image.wb` still shows the stored setting (it comes back when recovery
  ends). Say so beside the Image card while `recovery` is present.

**`last_restart`** gains two fields, on every report from us-v4.3.1-14:

```json
"last_restart": { "reason": "watchdog", "at_uptime_s": null, "detail": "...",
  "restarts_in_row": 2, "recovery": true }
```

- `restarts_in_row`: as above, including this restart (0 after a brown-out on its own: a brown-out
  is reported but not counted).
- `recovery`: whether this start is in recovery.

**`sd` on every camera with a card problem.** Until now `sitesentry.sd` came only in Recording mode
or from a card with recordings. From us-v4.3.1-14 it also comes whenever the camera is not using a
card that is in it, with `status` `"error"` and a plain `reason`, for example "the camera restarted
while opening the SD card, so it is left alone; take it out and put it back to try again, or format
it (exFAT)". Other reasons: the card stopped answering; an operation on it took too long and the
camera restarted; it could not be opened; it is held back during recovery. The camera carries on
without it (photos are kept on its flash until uploaded).

What the portal should do:

1. **Parse** `recovery` (object or absent), `last_restart.restarts_in_row` (number) and
   `last_restart.recovery` (boolean), all optional (older firmware has none of them).
2. **Staff camera page**: while `recovery` is present, a warning at the top of the System tab and an
   amber dot: "Recovering after restarting N times in a row. Recording, clips and the SD card are off
   for about M minutes. The camera still checks in and can be updated." Show `sd.reason` under the SD
   card line whenever `sd.status` is `error`.
3. **Alert staff** once when a camera reports `recovery` (it restarted in a loop), and once when
   `sd.status` turns `error`.
4. **Nothing to send.**

Tests (`parse.ts`): a check-in with `recovery`; one without; `last_restart` with and without the two
new fields; `sd` with `status` `error` and a `reason` on a camera not in Recording mode.

## 24. Why every start happened, the supply, and rollbacks (us-v4.3.1-14)

**In `health`, on every upload and check-in:**

- `reset_cause`: `"power_on"`, `"brownout"`, `"watchdog"`, `"lockup"`, `"software"`, `"low_power"`
  or `"reset_pin"` (the camera's own `reboot` resets it through the power controller's pin).
- `reset_flags`: the processor's raw reset register, as `"0x00e00000"`; keep it, do not parse it.
- `supply_mv`, `supply_min_mv`: the voltage on the battery input now and the lowest since the start.
  On a camera powered through the battery module's input that is the supply; with batteries in, the
  battery. Absent when it cannot be read.

Before 9014, `last_restart` `brownout` was also sent after any power-on (a clean power-on sets the
brown-out flag too). From 9014 a power-on sends no `last_restart`, and `brownout` means a real dip.

**`last_restart` `rolled_back`.** A new firmware that does not stay up (three starts in a row that
each end within 10 minutes before it has confirmed itself) is replaced by the one before it, by the
camera alone. That one, if it is us-v4.3.1-14 or later, says so once:

```json
"last_restart": { "reason": "rolled_back", "from_version": "4.3.1.9015", "to_version": "4.3.1.9014",
  "cause": "watchdog", "at_uptime_s": null, "restarts_in_row": 1, "recovery": false,
  "detail": "firmware 4.3.1.9015 did not stay up for three starts in a row, so the camera went back to 4.3.1.9014 by itself" }
```

Show it on the camera page and alert staff once. `health.fw_version` then shows the older version.

**`wake_reason`** has two new values: "off while the camera recovers after restarting in a loop"
and "off for this start: the camera restarted while connecting instant wake last time".

Tests (`parse.ts`): each `reset_cause`; `supply_mv` present and absent; `rolled_back` with both
versions.

## 25. Safe mode is reported on every upload and never stops check-ins (us-v4.3.1-14)

Field finding, 2 Dec: the bench camera (on 9012 after the loop) was in the start-up guard's safe mode
and, as 9012 and 9013 did in safe mode, stopped regular check-ins after the first one. Its web page
and live view worked, so staff saw it as "frozen". From us-v4.3.1-14:

- **Check-ins carry on in safe mode and in recovery**, at the normal interval. Commands queued by the
  portal reach the camera within one interval as usual.
- **Safe mode ends by itself** after 10 minutes up (or at once on `set_detect` or `set_schedule`).
- **The first start of a new firmware clears the start-up guard's count**, so a camera updated from
  a build that left it in safe mode starts clean.
- **Every upload and check-in says so**, in `sitesentry`:

```json
"sitesentry": { "...": "...",
  "safe_mode": true, "guard_starts": 3, "safe_mode_reason": "unstable_starts",
  "safe_mode_detail": "the camera restarted three times in a row soon after starting, so detect, recording, clips and instant wake are off until it has stayed up 10 minutes (or the portal sends set_detect or set_schedule); check-ins carry on" }
```

- `safe_mode`: always present from 9014 (true or false). Before 9014 it was present only when true.
- `guard_starts`: the start-up guard's count of short starts in a row (0 to 3).
- `safe_mode_reason`: `"unstable_starts"` (the start-up guard: detect mode is off), `"restart_loop"`
  (recovery, section 23: detect mode stays on), or null when off.
- `safe_mode_detail`: plain words, present only while it is on; do not parse it.

What the portal should do:

1. **Parse** the four fields, all optional (older firmware sends `safe_mode` true only).
2. **Staff camera page**: while `safe_mode` is true, an amber banner: "Safe mode: the camera restarted
   several times soon after starting. Detect mode is off until it has stayed up 10 minutes. It still
   checks in. Send detect mode again to end it now." Use `safe_mode_reason` to pick the wording.
3. **Do not treat a camera on 9012 or 9013 that has stopped checking in but answers live view as
   offline for good**: it may be in safe mode. Sending `set_detect` (on its next check-in or photo)
   ends it; loading 9014 ends it for good.
4. **Alert staff** once when `safe_mode` turns true.

Tests (`parse.ts`): a check-in with `safe_mode` true and each reason; one with `safe_mode` false and
`guard_starts` 0; an older upload with only `safe_mode` true.

## 26. A service that never checks in, the watchdog breadcrumb and busy answers (us-v4.3.1-15)

Bench, 2 Dec: on 9014 the camera's SiteSentry service hung from its first start (no photo, no
check-in) and the camera's own settings tab never loaded. From us-v4.3.1-15 (`docs/SITESENTRY.md`,
"The service that hung from the start (9015)"):

- **New `last_restart.reason`: `"checkin_not_attempted"`.** Check-ins were due (the link up) for 12
  minutes or more at a 10 s interval (2 x max(interval, 300 s) + 120 s) and the camera did not even
  try one, so it restarted itself. The detail says where the SiteSentry task was:

```json
"last_restart": { "reason": "checkin_not_attempted", "at_uptime_s": 742,
  "detail": "check-ins were due but none was attempted for 722 s; at \"settings\" for 715 s; SiteSentry lock held by ss_task; ..." }
```

- **New `last_restart.breadcrumb`** (string, only after a `watchdog` or `lockup` restart): what the
  camera noted just before the hardware watchdog fired, for example `"before the restart: up 31 s;
  wdgTask last ran at 14 s, the supervisor last passed at 14 s; wdgTask kept from running for 17 s
  while webhook_push (priority 8) was ready above it"`, or a fault (`"...; a bus fault stopped the
  processor in webhook_push at pc 0x..., lr 0x..., cfsr 0x..."`), or `"...; no task was seen above
  wdgTask: interrupts or the scheduler stopped"`. The same words are appended to `detail`. Plain words for staff and
  Claude; do not parse it.
- **New `sitesentry_busy`** (string, top level of an upload): the SiteSentry lock was held for 5 s
  while the upload was built, so the `sitesentry` block and the acks are left out of this upload; they
  come with the next one. Text like `"SiteSentry is busy (upload): its lock is held by
  ss_task; the SiteSentry task is at \"check-in\" for 40 s"`.
- **New `sitesentry.recording.recording_busy`** (string): the recorder was busy with the SD card, so
  the recording status is left out of this upload.
- A firmware that hangs like this is never kept: it is not confirmed and FSBL rolls it back after
  three starts (`sitesentry.rollback`, section 24).
- After a rollback from 9015 to 9012, 9013 or 9014, the old firmware no longer starts in safe mode
  because of a count 9015 left (it reads `guard_starts` 0).

What the portal should do:

1. **Parse** `checkin_not_attempted` as a known reason ("the camera's SiteSentry service stopped
   checking in, so it restarted itself"), `last_restart.breadcrumb`, `sitesentry_busy` and
   `recording_busy`, all optional.
2. **Staff camera page**: show the breadcrumb under the restart line, in small text.
3. **Do not treat an upload with `sitesentry_busy` as a camera with SiteSentry turned off**: keep
   the last known `sitesentry` values, and do not count missing acks as refused. Commands queued for
   it are sent again as usual.
4. **Alert staff** once when a camera reports `checkin_not_attempted`, and when two uploads in a row
   carry `sitesentry_busy`.

Tests (`parse.ts`): the new reason; a `last_restart` with and without `breadcrumb`; an upload with
`sitesentry_busy` and no `sitesentry` block; a recording block with `recording_busy`.

## 27. Formatting the SD card from the portal, and the card's state on every upload (us-v4.3.1-16)

Bench, 2 Dec: the bench camera on 9015 reports `health.sd_status` `"error"` for the 128 GB card that
was in it during the 9013 loop, and sends no `sitesentry.sd`, so nobody can see why. Lucas has no
card reader and no serial cable. From us-v4.3.1-16:

### 1. `sitesentry.sd` on every upload and check-in

Sent always (every upload and check-in, card or not), so the portal can show why a card is not used:

```json
"sitesentry": { "...": "...",
  "record_mode": "off",
  "sd": { "status": "error",
          "reason": "the SD card could not be opened (damaged, or not FAT32 or exFAT); format it on the camera or on a computer (exFAT)",
          "oldest": null, "newest": null, "count": 0 } }
```

```json
"sd": { "status": "ok", "size_mb": 121600, "free_mb": 121597, "fs": "exFAT",
        "oldest": null, "newest": null, "count": 0 }
```

```json
"sd": { "status": "formatting", "reason": "the SD card is being formatted",
        "oldest": null, "newest": null, "count": 0,
        "format": { "state": "running", "by": "portal", "since_s": 4 } }
```

```json
"sd": { "status": "ok", "size_mb": 121600, "free_mb": 121597, "fs": "exFAT",
        "oldest": null, "newest": null, "count": 0,
        "format": { "state": "done", "by": "web" } }
```

```json
"sd": { "status": "error", "reason": "the SD card could not be formatted; replace it",
        "oldest": null, "newest": null, "count": 0,
        "format": { "state": "failed", "by": "portal", "reason": "format failed 0x90" } }
```

- `status`: as section 4 of the recording contract (`ok`, `missing`, `error`, `read_only`,
  `full_cycling`) plus two new values:
  - `formatting`: a format is queued or running (a few seconds to a minute).
  - `busy`: the card opened, but another task has held it for more than 2 s just now (the camera's
    own `health.sd_status` says `error` then). Show it as "busy"; it is not a fault unless it stays.
- `reason`: plain words for staff, present whenever `status` is not `ok` (do not parse it). The ones
  a card in error can carry now:
  - "the SD card stopped answering (read or write errors); ..." (8 failed reads or writes in a row)
  - "the camera restarted while opening the SD card, so it is left alone; ..." (the NVS mark)
  - "an SD card operation took too long and the camera restarted, so the card is left alone; ..."
  - "the SD card could not be opened (damaged, or not FAT32 or exFAT); ..." (the mount failed)
  - "not used while the camera is in recovery after restarting in a loop; ..."
  - "the camera restarted while formatting the SD card, so it is left alone; format it again" (new)
  - "the SD card could not be formatted; replace it" (new)
  - "the SD card opened, but its free space could not be read; format it" (new)
  - "the SD card is in the slot but could not be read; format it" (new: no other reason known)
  - and, for `busy`, "another task has held the SD card for more than 2 s".
- `size_mb`, `free_mb`, `fs` (`exFAT` or `FAT32`): whenever the card is open and readable, also
  with Recording mode off. `oldest`, `newest`, `count`: as before (null, null, 0 without recordings).
- `format`: present after a format since the camera started (and while one runs). `state`
  `running`, `done` or `failed`; `by` `portal` (the command) or `web` (the camera's own page);
  `since_s` while running; `reason` when failed (the same text as the command's failure, below).
- `record_mode` is now always sent too (`"off"` when off).

### 2. Command `format_sd` (portal to camera)

```json
{ "id": "<command id>", "type": "format_sd" }
```

- No other fields (any are ignored). Formats the card exFAT on the camera, gives it a fresh start in
  the camera's card guard (clears the "left alone" mark and the failure count), opens it again and
  starts the recorder's index afresh. **Everything on the card is deleted**: photos kept there and
  all recordings. Ask staff to confirm ("Format the SD card in <camera>? Everything on it is
  deleted.").
- The format runs on the recorder's own task, never while the reply is handled. **The command is
  not acknowledged when taken**: its id is reported once the format has ended, in `ack_command_ids`
  (formatted and opened) or in `failed_command_ids` with one of these reasons, exactly:
  - `no card: there is no SD card in the camera`
  - `busy: a format is already running`
  - `busy: a recording upload is running`
  - `busy: the camera is in recovery, try in 10 minutes`
  - `busy: the card is in use, try again`
  - `the card does not answer`
  - `format failed 0xNN` (FileX's status, two hex digits)
  - `formatted, but it could not be opened 0xNN`
  - `the camera restarted during the format; card left alone`
  - `the camera restarted; the format's result is not known`
  - `unknown command` (a camera older than us-v4.3.1-16)
- While it runs, uploads and check-ins carry `sd.status` `formatting`; a check-in is sent when it
  starts and when it ends. The same id sent again while it runs is ignored (it is not formatted
  twice); sent again after it ended, the result is reported again, as for any command.
- **If the camera restarts during the format** the card is left alone at the next start (`sd.status`
  `error`, the "restarted while formatting" reason) and the command fails with `the camera
  restarted during the format; card left alone`. Sending `format_sd` again (a new id) tries again.
- The supervisor treats a format running for more than 10 minutes as stalled and restarts the
  camera (then as above).
- **Recordings:** the camera does not list each recording as gone. The first upload after a format
  starts carries, at the top level, `"recordings_reset": true`, sent again until an upload carrying
  it is answered 2xx (kept on the camera's flash across a restart). On it, mark **every** recording
  the portal holds for that camera as gone (reason "card formatted"). Recordings listed in
  `recordings_new` after it are on the new card. (Listing every id would need the old card's
  index, which a damaged card often cannot give.)

### 3. The camera's own page (for an installer on site)

`POST /api/v1/sitesentry/sd/format` (signed in, as the other routes; no body) starts the same format
and answers at once, in the camera's usual envelope (HTTP 200 always): `success` true with data
`{ "started": true }`, or `success` false with error code 503 and the refusal reason above as
`message`. `GET /api/v1/sitesentry/settings` now carries the same object as `record.sd`. The SiteSentry tab of Capture
settings shows the card's state and a "Format SD card" button with a confirmation.

### 4. What the portal should do

1. **Parse** `sd` on every upload (all fields optional; older firmware sends it only in Recording
   mode or with a card problem) and `recordings_reset`.
2. **Staff camera page**: the card's state from `sd.status` and `sd.reason` (not from
   `health.sd_status`, which cannot say why), size and free space, and a "Format SD card" button
   (staff only, with the confirmation above) that queues `format_sd`. Show "Formatting..." while
   `sd.status` is `formatting`, then the command's result.
3. **On `recordings_reset: true`**: mark every recording of that camera gone, then answer 2xx.
4. **Do not queue a second `format_sd`** while one is queued or the camera reports `formatting`.
5. **Alert staff** when a camera reports `sd.status` `error` for an hour, or a `format_sd` fails.

Tests (`parse.ts`): each `sd.status` including `formatting` and `busy`; an `sd` with and without
`size_mb`; each `format.state`; `recordings_reset` true; a `format_sd` ack and each failure reason.

## 28. A fault restart, the full breadcrumb and the web server's stack (us-v4.3.1-17)

Bench, 2 Dec: 9016 and then 9015 had hard faults in the camera's web server while the SiteSentry
tab was open. Each fault was followed by a watchdog restart 16 s later (`docs/SITESENTRY.md`, "The
web server fault after 9016 (9017)"). From us-v4.3.1-17 a fault restarts the camera at once, and the
next upload says so:

```json
"last_restart": { "reason": "fault", "at_uptime_s": null,
  "detail": "a fault stopped the processor and the camera restarted at once (the breadcrumb says where); before the restart: up 14 s; ...",
  "breadcrumb": "before the restart: up 14 s; wdgTask last ran at 14 s, the supervisor last passed at 13 s; a hard fault stopped the processor in web_server; pc 0x90191506 lr 0x9008a1c3; cfsr 0x00008200 hfsr 0x40000000 bfar 0x... mmfar 0x...; r0 0x... r1 0x... r2 0x... r3 0x... r12 0x...",
  "web_closed": true, "restarts_in_row": 1, "recovery": false }
```

- **New `last_restart.reason`: `"fault"`.** A fault handler (hard, memory, bus, secure fault or
  NMI) stopped the processor and restarted the camera at once. Before 9017 the same event showed
  as `watchdog`. It counts toward recovery like `watchdog`: two in a row and the camera is in
  recovery (section 23).
- **`last_restart.breadcrumb` is now complete** after a fault: pc, lr, cfsr, hfsr, bfar, mmfar and
  the stacked r0 to r3 and r12, in groups separated by "; ". It is sent whole (9016's log lost
  part of it). Still plain words for staff and Claude: show it, do not parse it.
- **New `last_restart.web_closed`** (bool, only with `fault`): the fault was in the camera's web
  server, so the SiteSentry settings on the camera's own page answer 503 until the camera restarts
  again. The camera itself, check-ins, photos and commands from the portal all work as usual.
- **New `sitesentry.web_stack_free`** (number, bytes, every upload that carries the `sitesentry`
  block): the least free stack the camera's web server task has had since this start. Its stack is
  32768 bytes.
- **New `sitesentry.bad_lock`** (object, only while it happened in this start): `{ "count": 3,
  "pointer": "0x...", "caller": "0x..." }`. The camera refused to take a lock through a pointer that
  is not memory (before 9017 this was a fault and a restart). The pointer and caller are the first
  one's; Claude decodes the caller against the build.

What the portal should do:

1. **Parse** `fault` as a known reason ("a fault stopped the camera's processor and it restarted at
   once"), `web_closed`, `web_stack_free` and `bad_lock`, all optional.
2. **Staff camera page**: show the breadcrumb under the restart line, in small text (as section 26).
   With `web_closed` true, add "The camera's own SiteSentry settings page is closed until its next
   restart."
3. **Alert staff** once when a camera reports `fault`, and when it reports `bad_lock`, with the
   breadcrumb or the pointer and caller in the alert, so Claude can decode them.
4. Do not alert on `web_stack_free`; show it on the staff diagnostics page only. A value under 4096
   is worth telling Claude.

Tests (`parse.ts`): `fault` with and without `web_closed`; a breadcrumb with every register; an
upload with `web_stack_free`; one with `bad_lock`; an older upload without any of them.

## 29. Playing a recording over the live video path (`play_recording`, us-v4.3.1-18)

Lucas, 2 Dec: "client drags to event it starts playing, drags to another event it starts playing
that one ... we need to make this quicker". `upload_recording` (section 24) sends the whole MP4
before anything can play. From us-v4.3.1-18 the camera can instead stream a recording from its SD
card through the same RTMP push as live video (section 13): the video server, then WebRTC to the
browser, exactly as live view. The camera reads one frame at a time and sends it at its own time,
so the viewer sees the recording about as soon as live view starts (expect 1 to 2 s, as live view).
`upload_recording` is unchanged and stays the way to download a recording or keep it as evidence.

### 1. Command `play_recording` (portal to camera)

```json
{ "id": "<new uuid>", "type": "play_recording",
  "recording_id": "20261202T031522Z_a3f10007", "offset_ms": 12500,
  "url": "rtmps://video.unifiedsec.com.au:1936/live",
  "key": "<camera_id>?user=cam&pass=<one-time token>",
  "duration_s": 300, "speed": 1 }
```

- `recording_id` (required): an id from `recordings_new`.
- `offset_ms` (0): where to start, ms from the recording's start, 0 to 86,400,000. The camera
  starts at the **key frame at or before** it. The camera makes one key frame a second, so a start
  is at most about 1 s early. `sitesentry.playback.position_ms` says where it really started.
- `url`, `key`: exactly as `live_stream` (section 13): `rtmp://` or `rtmps://`, host, optional
  port and one app name; key 1 to 255 printable characters, no space and no `/`. Kept in memory
  only and never logged in full. The same address as live view is fine: the stream key is the
  stream's name on the video server.
- `duration_s` (300): a lease, 30 to 600. Playback stops by itself when it runs out, whatever is
  playing. A new `play_recording` starts a new lease. DECISION: a lease rather than `expires_at`,
  because the camera's clock may not be set, and live view already works this way.
- `speed` (1): only 1 in this version. Any other value is refused: `only normal speed (1) is supported`.
- Acknowledged in `ack_command_ids` as soon as it is taken; what happens next is in
  `sitesentry.playback`.

**Replace, seek, and "drag to another event".** A new `play_recording` replaces the one playing
(another recording, or the same one at another offset):
- **same `url` and `key`** as the one playing: the connection to the video server is kept. The
  camera drops the frames it had queued, sends the new recording's parameter sets (SPS and PPS)
  and its key frame. The camera's part is one read of the recording's side file and one key frame
  read from the card: about 0.1 to 0.3 s. The viewer's picture changes without a reconnect.
- **another address**: the camera reconnects (about 1 to 2 s, as live view).

So for seeking and dragging, keep the same stream key for the whole viewing session and send a new
`play_recording` each time.

### 2. Command `stop_playback` (portal to camera)

```json
{ "id": "<new uuid>", "type": "stop_playback" }
```

No fields. Stops playback and the stream (`sitesentry.playback.state` `off`). Acknowledged at once.
Send it when the viewer closes the player or leaves the page. **The camera cannot tell whether
anyone is watching** (an RTMP publisher gets no viewer count), so this command and the lease are
what end an abandoned playback.

### 3. `sitesentry.playback` (camera to portal, every upload that carries `sitesentry`)

```json
"playback": { "state": "playing", "recording_id": "20261202T031522Z_a3f10007",
  "position_ms": 12000, "duration_ms": 58466, "width": 1280, "height": 720, "fps": 30 }
```

- `state`: `off` (nothing asked for, or stopped), `starting` (connecting, or reading the
  recording), `playing` (frames are going out), `ended` (finished by itself), `failed` (refused or
  gave up). `ended` and `failed` stay until the next `play_recording` or `stop_playback`.
- `recording_id`: the recording asked for (also when refused). `null` before any.
- `position_ms`: where the camera is in the recording, ms from its start, updated about 4 times a
  second and sent with each check-in. Good for the timeline's cursor, not frame exact.
- `duration_ms`, `width`, `height`, `fps`: the recording being played, once it is read
  (`duration_ms` is `null` before). **New for the portal's player:** when two recordings differ in
  `width`, `height` or `fps` (for example one recorded at video quality `standard` and one at
  `hd`), the stream's parameter sets change mid-stream. The video server accepts this. If the
  browser's decoder does not, the portal can restart the viewer's WebRTC session when it sees a
  change, rather than relying on the browser.
- `still_recording: true` (only when so): the recording was still being written when it was
  opened. It plays up to what is on the card, then waits for more while the camera keeps recording
  it. It ends with reason `the recording was still being made` once nothing new has arrived for
  10 s.
- `reason` (only with `ended` or `failed`), one of these, exactly:
  - ended: `the end of the recording`, `the recording was still being made`,
    `the playback time ran out` (the lease), `live view started` (a `live_stream` took the push);
  - refused (the command is also in `failed_command_ids` with the same reason):
    `the camera is on battery power, live video needs mains power`,
    `the camera is in low power mode, set Power mode to Full speed`,
    `the camera is in recovery, recordings are off for now`, `the camera is in safe mode`,
    `the installer's RTMP stream is on, switch it off on the camera`,
    `there is no SD card in the camera`, `the SD card cannot be read`,
    `the camera no longer has this recording`, `the SD card is being formatted`,
    `recordings are not running on this camera`, `only normal speed (1) is supported`, or a field
    error (`recording_id must be a recording id`, `offset_ms must be a whole number of ms, 0 or more`,
    the `url`, `key` and `duration_s` errors of `live_stream`);
  - failed after it was taken: `the recording is damaged on the SD card`,
    `the recording could not be read from the SD card`, `not enough memory on the camera to play it`,
    `the video server did not take the recording`, `the stream was stopped on the camera`, and
    the connection reasons of `live_stream` (`could not reach the video server`, the certificate
    reason, `the video server refused the stream, check the stream key`,
    `the connection to the video server was lost`).
- **A refused `play_recording` is always shown here as `failed` with its reason** (contract
  point 6), as well as in `failed_command_ids`, so the player can show it without matching command
  ids. Whatever was playing stops.
- A check-in is sent at once when playback starts playing, ends or fails, and when a command is
  taken or refused.

### 4. One RTMP push: live view and playback

The camera has one RTMP push. **The latest command wins:**
- `play_recording` while live view runs: live view stops (`sitesentry.live_stream` `off`) and
  playback takes the push. With the same url and key the viewer stays on the same stream name.
- `live_stream` during playback: playback ends (`ended`, `live view started`) and live view takes
  the push.
- `stop_playback` never stops live view, and a `live_stream` stop never stops playback.
- The installer's own RTMP stream (the camera's web page) still wins over both: both are refused.

### 5. What keeps running

- **Detection, recording of new events, alarm photos and check-ins carry on throughout.** Playback
  reads the card at the recording's own bit rate (0.1 to 0.5 MB/s) at the lowest priority, below
  the recorder's writer, detection, check-ins, uploads and the camera's web page.
- **Alarm photos go first:** while a detect burst runs (photos being taken and uploaded), playback
  sends nothing and its clock stops; it carries on with the very next frame when the burst ends.
  The viewer sees the picture pause for the burst (a few seconds).
- The recording being played is never overwritten to make room on the card. A `format_sd` stops
  playback first (`failed`, `the SD card is being formatted`).

### 6. What the portal should do

1. **Player**: on "play" or a drag to an event, queue `play_recording` with the event's
   `recording_id` and `offset_ms` (the event's time minus the recording's start), and open the
   WebRTC viewer for the stream key, as for live view. Keep the same stream key while the viewer
   is open, so every further drag or seek is a new `play_recording` with no reconnect.
2. **Send `play_recording` through instant wake** like `live_stream`: the camera checks in at once
   on a wake and takes the command from the reply.
3. **Show** `sitesentry.playback.state` and `reason` in the player (`starting` as a spinner; a
   `failed` reason in plain words). Move the timeline's cursor from `position_ms`.
4. **On a change of `width`, `height` or `fps`** between two recordings, the portal may restart the
   WebRTC session (a cheap fallback if a browser stalls on the new parameter sets).
5. **Send `stop_playback`** when the viewer closes the player or the page (best effort; the lease
   is the backstop). Keep `duration_s` short (the default 300 s) and renew it with the next
   `play_recording`.
6. Do not offer playback when `sitesentry.live_stream` cannot work (battery, low power, recovery):
   the same rules refuse both.
7. Keep `upload_recording` for "Download" and evidence.

Tests (`parse.ts`): each `playback.state`; a `playing` block with every field; `still_recording`;
each `reason`; a refusal with `recording_id`; an upload with no `playback` (older firmware).

## 30. Every task's stack margin on every check-in (`sitesentry.stack_free`, us-v4.3.1-19)

9017 stopped on a stack overflow in the recorder's task as a format began (the format kept an 11 KB
block on an 8 KB stack; see `docs/SITESENTRY.md` "The stack overflow in the format (9019)"). 9019
fixes it, gives the tasks that touch the card or the network bigger stacks, and reports every
SiteSentry task's margin, so a task running low shows on the server before it stops the camera.

```json
"stack_free": { "sitesentry": 15120, "webhook_push": 3400, "ss_super": 2900, "ss_clip": 9800,
  "ss_rec": 12100, "ss_recup": 14500, "ss_wake": 11800, "ss_live": 12900, "ss_play": 15900,
  "web_server": 21000, "encTask": 3100, "tcpip_thread": 2600 }
```

- **New `sitesentry.stack_free`** (object, every upload that carries the `sitesentry` block): for
  each task, the least free stack it has had since this start (its high-water mark), in bytes. A
  task that is not running is left out (for example `ss_play` before the first start, or on older
  firmware). The values above are only an example.
- The stacks (bytes): `sitesentry` 24576, `webhook_push` 16384, `ss_super` 4096, `ss_clip` 16384,
  `ss_rec` 16384, `ss_recup` 16384, `ss_wake` 16384, `ss_live` 16384, `ss_play` 16384,
  `web_server` 32768. `encTask` and `tcpip_thread` are CamThink's.
- `sitesentry.web_stack_free` (section 28) is unchanged and equals `stack_free.web_server`.

What the portal should do:

1. **Parse** `stack_free` as an optional map of task name to number; keep unknown names.
2. **Staff diagnostics page**: show it as a small table (task, bytes free), lowest first.
3. **Alert staff** once per camera and start when any task is under 1024 bytes free (a stack
   that low is one deep call from a fault), naming the task. Do not alert customers.
4. Keep the latest value per camera; no history is needed.

Tests (`parse.ts`): an upload with every task; one with some tasks missing; one with a task under
1024 (the staff alert); an older upload without `stack_free`.

## 31. The SD card's errors and the format's check in `sitesentry.sd` (us-v4.3.1-20)

On 9019 a format "succeeded", then the recorder said `card_error`, and only the camera's log said
why (FileX 0x08 on `/rec/probe.tmp`, after a write that needed a retry during the format). 9020
checks every format before calling it done (`docs/SITESENTRY.md` "The format that was not checked
(9020)") and puts the details in the check-in.

```json
"sd": { "status": "ok", "size_mb": 122112, "free_mb": 122065, "fs": "exFAT",
  "oldest": null, "newest": null, "count": 0,
  "write_errors": 0, "read_errors": 0,
  "last_fx_error": { "code": "0x08", "op": "mkdir", "path": "/rec", "age_s": 42, "count": 7 },
  "format": { "state": "failed", "by": "web",
    "reason": "card failed its check (raw read back: wrong data): replace it",
    "write_errors": 1,
    "check": { "step": "raw read back", "fx_status": "0x00", "at_pct": 50, "sector": 125030655 } } },
"thread_count": 53
```

- **New `sd.write_errors`, `sd.read_errors`** (numbers, every upload): failed block writes and
  reads since this start. Each failed try of a write counts, and so does a transfer that did not
  finish. A healthy card stays at 0.
- **New `sd.last_fx_error`** (object, only once FileX has failed since this start): the last FileX
  error's code (hex string), the operation (`create`, `open`, `write`, `read`, `close`, `flush`,
  `delete`, `rename`, `seek`, `mkdir`), the path (up to 47 characters; empty for `flush`), seconds
  since it happened, and how many there have been. "Not found", "already there" and "folder not
  empty" are normal answers and are not kept.
- **New on `sd.format`** (after a format ends): `write_errors` (failed write tries during the
  format and its check), and `check`: the string `"passed"`, or an object with the failed `step`
  in plain words, FileX's status at that step (`"0x00"` when the data read back was wrong), how far
  into the card (`at_pct`, 0 to 100) and the `sector`. Steps: `raw write`, `raw read`,
  `raw read back`, `folder create`, `file create`, `file write`, `flush`, `file read`,
  `file read back`, `file delete`, `folder delete`, `no free space`, `retried write`. No `check`
  when the format failed before the card could be opened.
- **New format reasons** (`format.reason` and the `format_sd` command's failure reason, under 64
  characters): "card failed its check (STEP, FileX 0xNN): replace it", "card failed its check
  (STEP: wrong data): replace it", "format failed: a write did not take after 3 tries (FileX
  0x90)", "format failed (FileX 0xNN)" (was "format failed 0xNN").
- **New `sitesentry.thread_count`**: how many tasks the camera runs. `stack_free` (section 30) now
  lists every task named there; 9019 missed `ss_play` and `ss_wake`.

What the portal should do:

1. **Parse** the new fields as optional; older firmware sends none of them.
2. **Camera page, SD card**: when `format.state` is `failed`, show `format.reason` as it is. When
   `check` is an object, the card failed its check: say "Replace the SD card" with the reason.
3. **Staff diagnostics**: show `write_errors`, `read_errors` and `last_fx_error` (code, operation,
   path, age). Alert staff once per camera and start when `write_errors` or `read_errors` goes up
   between check-ins while the card is in use, or `last_fx_error` appears; not customers.
4. Show `thread_count` with `stack_free`.

Tests (`parse.ts`): an upload with no errors and `check: "passed"`; one with `last_fx_error` and
a failed check object; one with a format that failed before the open (no `check`); an older upload
with none of these.

## 32. `upload_recording` with `replace`: the player never waits behind its own old requests (us-v4.3.1-21)

Before 9021 every `upload_recording` queued (4 slots) and the one being sent always ran to the
end, so a viewer who clicked several recordings waited for each earlier one. The player's
fallback can now say that its request replaces its earlier ones.

```json
{ "id": "<command id>", "type": "upload_recording", "recording_id": "20261202T031522Z_a3f10007",
  "url": "https://...", "headers": { "x-upsert": "true" }, "expires_at": 1796184922,
  "max_bytes": 167772160, "replace": true }
```

- **New optional `replace`** (`true`, `false` or missing; anything else is refused with
  "replace must be true or false"). Set it only from the player; Download and evidence uploads
  leave it out and queue as before. 9018 to 9020 ignore it and queue.
- **When `replace` is true:**
  - every earlier `replace` upload that has not finished ends: a waiting one at once, the one being
    sent at its next 32 KB piece (on Wi-Fi well under a second; on a stalled link up to the
    30 s send time-out). Each gets `recording_failed` with the new reason **`replaced`** ("a newer
    upload replaced it"). If every byte had already gone, it finishes and reports
    `recording_done` as usual. Storage keeps nothing of a PUT that did not finish (please confirm
    on our bucket);
  - it is sent before any waiting upload without `replace`;
  - an upload without `replace` already being sent (a download, evidence) is never cut; the
    player's request waits for it.
- **The same recording asked for again with `replace`** while its `replace` upload waits or is
  being sent: the camera does not start it again. The new command id is acked and gets the same
  `recording_done` or `recording_failed` as the first, so a second click costs nothing. (Up to 3
  extra command ids are kept on one upload; a fourth pushes out the oldest, which gets `replaced`.)
- Uploads without `replace` are now sent oldest first (before: the lowest of 4 slots, which was
  not always the oldest).

- **New on `recording_done`** (optional, us-v4.3.1-21): `upload_ms`, how long the PUT took on the
  camera, and `card_ms`, the part of it spent reading the SD card. `bytes * 8 / upload_ms` is the
  speed in kbit/s; if `card_ms` is most of `upload_ms` the card is the limit, otherwise the
  network is. Staff diagnostics only.

What the portal should do:

1. Send `replace: true` from the player's "get the recording" fallback only.
2. Treat `recording_failed` with `replaced` as expected: drop that request's spinner, no error.
3. Tests (`validate.ts`, `parse.ts`): `replace` true, false, missing and `"yes"` (refused); a
   `recording_failed` with `replaced`; two command ids for one recording each getting
   `recording_done`.

## 33. The real frame rate and QP per frame type in `sitesentry.video` (us-v4.3.1-21)

9020 in hd ran at 8 to 10 fps with QP held at 40 under the bitrate target. 9021 fixes both
(`docs/SITESENTRY.md` "The low frame rate and the pinned QP (9021)") and adds fields so the fix
can be checked from the server.

```json
"video": { "quality": "hd", "width": 1280, "height": 720, "fps": 30, "kbps": 3920,
  "target_kbps": 4000, "qp_avg": 31.2, "qp_min": 18, "qp_max": 40, "qp_floor": 0,
  "overflows": 0, "errors": 0,
  "camera_fps": 30, "camera_lost": 0, "encode_ms": 16.4,
  "p": { "frames": 29, "qp": 31.0, "qp_blocks": 31.6, "kb": 15.2 },
  "i": { "qp": 30, "qp_blocks": 30.8, "kb": 58.4 } }
```

- **New `camera_fps`** (number or null): frames the sensor delivered in the last second.
  **`camera_lost`** (number or null): of those, frames written over in the camera before anyone
  took them. `fps` (unchanged) is the frames encoded in that second, the real frame rate.
- **New `encode_ms`** (number or null): the average time the encoder took for a frame.
- **New `p`** (object): the P frames in the last second. `frames`, `qp` (the frame QP), `qp_blocks`
  (the encoder's own average over the picture's blocks; null when not known), `kb` (average size
  in kilobytes, 1000 bytes). All null with `frames` 0 when there were none.
- **New `i`** (object): the last key frame: `qp`, `qp_blocks`, `kb`.
- All of these are null when the numbers are stale (as `qp_avg` already is).

What the portal should do:

1. **Parse** them as optional; older firmware sends none.
2. **Staff diagnostics, camera page**: show "fps (camera fps, lost)", `encode_ms`, and P and key
   frame QP and size next to `kbps` and `target_kbps`. Customers see none of it.
3. Optional staff alert: `fps` under 20 while `camera_fps` is 25 or more for three check-ins in a
   row with live video running.

Tests (`parse.ts`): an upload with all of these, one stale (nulls), one from 9020 without them.
