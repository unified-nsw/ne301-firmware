# Changes from upstream (SiteSentry fork)

This repository is Unified Security's fork of CamThink's NE301 firmware
(`camthink-ai/ne301`), made for SiteSentry, Unified Security's camera alert portal. It is based
on upstream `main` at `2f853989` (firmware v4.3.1).

All CamThink copyright and licence notices are kept unchanged (see `LICENSE`). Under its
Community Edition terms, every change from upstream is listed here: the file, what changed and
why. New files written for the fork carry a "SiteSentry fork" note at the top.

Our releases are tagged `us-v4.3.1-1`, `us-v4.3.1-2`, and so on, and report that name to the
portal as `health.fw_version`.

| # | Files | What | Why |
|---|---|---|---|
| 1 | `docs/SITESENTRY-BUILD.md`, `CHANGES.md` (new) | How the firmware is built (image digest, commands, outputs, hashes) and this change list | So every build can be repeated, and the licence's "mark your changes" is met |
| 2 | `Web/index.html`, `Web/public/brand/*` (new), `Web/src/layout/index.tsx`, `Web/src/pages/login/index.tsx`, `Web/src/pages/deviceInformation/index.tsx`, `Web/src/styles/index.css`, `Web/src/styles/globals.css`, 13 files that hard-coded CamThink orange `#f24a00` (now navy `#0F1F3D`), `Web/package.json`, `version.mk` (`WEB_VERSION_OVERRIDE` 1.5.0.8 to 1.5.0.9001) | Device web pages rebranded: title "SiteSentry camera", Unified Security U logo with "SiteSentry" on the login page and in the header, navy for actions, Archivo or the system font (nothing loaded from the internet). "Firmware by CamThink" kept on the login page and in Device information. No behaviour changed | Lucas asked for the camera's own pages to carry SiteSentry branding; the CamThink credit stays as the licence asks |
| 3 | `Custom/Services/Webhook/webhook_service.c`, `webhook_service.h`, `Custom/Services/Upload/upload_coordinator.c` | New `webhook_service_push_capture_wait()`, which waits for the result of its own POST. The upload queue uses it, so an upload only counts as sent when the portal answered 2xx. The INSTANT webhook upload now sends the AI result (stock sent `"ai_result": null`). The AI result loaded back from flash for a retry is freed after use | Stock firmware waited only for the webhook queue to empty and marked a capture "sent" even when the POST failed, so it was never retried (it could be silently lost). Stock also left out the detections on INSTANT webhook uploads, and leaked a little memory on each retried upload. A safety camera must not drop photos, and mains cameras run for weeks |
| 4 | `Custom/Services/Webhook/webhook_service.c`, `Custom/Hal/Network/ms_network_port/ms_network.c`, `Custom/Services/SiteSentry/test/` (new: `Makefile`, `tls_test.c`, `.gitignore`) | Patch 3: the webhook now checks the server's certificate: it must lead to a trusted root and be issued for the host in the webhook URL (`is_verify_hostname = 1`, which is mbedTLS `VERIFY_REQUIRED`). The built-in ISRG Root X1 was corrupt (two wrong characters) and is replaced with the real certificate; ISRG Root X2 is added. A refused certificate is logged with the reason. Host-side test proves the bundle parses, each root matches its published fingerprint, and a wrong host or unknown CA is refused | Stock firmware used `VERIFY_OPTIONAL`, so it accepted any certificate at all (not only a wrong host name, as DESIGN.md thought): anyone able to intercept the camera's connection could read its photos and its secret. With the check on, the corrupt X1 would have stopped every upload to a Let's Encrypt site (Vercel), so it had to be fixed in the same change |
