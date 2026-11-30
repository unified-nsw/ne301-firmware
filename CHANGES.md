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
