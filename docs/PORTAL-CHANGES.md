# Portal changes needed for SiteSentry firmware us-v4.3.1-3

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
- `health.power_source` is `mains` or `battery` (never `solar`: the board cannot tell a solar
  regulator from a mains adaptor on its power input). From us-v4.3.1-2 it is the **effective**
  source, after the installer's override (section 10). Battery fields are sent only when the
  hardware reads a battery and the override is not `mains`.
- New in us-v4.3.1-2: `health.power_detected` (`mains` or `battery`, what the hardware reads;
  left out when unreadable) and `health.power_override` (`auto`, `mains` or `battery`, always
  sent). Store both beside `power_source` and show them to staff (section 10).
- New in us-v4.3.1-2: `sitesentry.osd` (true when the photo label is on).
- New in us-v4.3.1-3: `sitesentry.osd_size` (`small`, `medium` or `large`) and
  `sitesentry.osd_live_view` (true when the label is also on the camera's live video stream).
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
| `set_power` | `power` (required) | `auto`, `mains` or `battery` | Staff (section 10) |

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
(ISRG Root X1 and X2), GlobalSign Root R3 and DigiCert Global Root G2, unless a custom CA is
loaded on the camera. Vercel's certificates come from Let's Encrypt. **Before moving the portal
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
