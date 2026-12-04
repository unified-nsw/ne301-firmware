# Building the NE301 firmware (SiteSentry fork)

How the firmware in this repository is built, written down so any build can be repeated exactly.
This file is part of Unified Security's SiteSentry fork of CamThink's NE301 firmware. See
`CHANGES.md` for every change from upstream and `docs/SITESENTRY.md` for what the changes do.

## The build environment

CamThink's own build image, pulled from Docker Hub:

| | |
|---|---|
| Image | `camthink/ne301-dev:v4.0` |
| Digest | `sha256:ca9d23863cb09d571380ee94f140f440be3015c084c161a0863274595620b59a` |
| Image created | 2026-06-22 |
| What is inside | Arm GNU toolchain 13.3, Node 20 and pnpm, STM32CubeProgrammer 2.19.0 (with `STM32_SigningTool_CLI` 2.19.0), STEdgeAI 4.0.1 |
| Size on disk | about 7.5 GB |

Always pull by digest so the toolchain cannot change under us:

```bash
docker pull camthink/ne301-dev@sha256:ca9d23863cb09d571380ee94f140f440be3015c084c161a0863274595620b59a
```

## The commands

From the repository root (the folder with `Makefile` in it):

```bash
docker run --rm -v "$(pwd)":/workspace camthink/ne301-dev:v4.0 \
  bash -c "make pkg VERSION_BUILD=9001 && make wakecore"
```

- **`make` on its own only prints version information** (the first target in the Makefile comes
  from `version.mk`). Use `make all` to compile, or `make pkg` to compile, sign and package in one
  go. CamThink's README says `make` builds everything; in v4.3.1 it does not.
- `make pkg` builds FSBL, App, Web and Model, signs FSBL and App, and wraps each in an OTA
  package (1 KB header) that the camera's web page accepts. It also packages the Wi-Fi module
  firmware that ships in the repository.
- `make wakecore` builds the STM32U0 power controller firmware. We never change it and never load it.
- `make pkg-bundle` makes a single "full" bundle. **Do not use it on a camera**: it writes every
  partition directly with no A/B fallback (see "Loading" in `docs/SITESENTRY.md`).
- `VERSION_BUILD=9001`: the fourth number of the App version comes from the git commit count,
  and our clone is shallow, so without this the App would call itself `4.3.1.1` while CamThink's
  release on the cameras is `4.3.1.107`. v4.3.1 does not refuse an older version over the web page
  (`validate_version` is off in `api_ota_module.c`), but a high build number keeps our builds
  obviously ours and safe if a later CamThink release turns that check on. Our own release name
  (`us-v4.3.1-N`, reported to the portal as `health.fw_version`) is set in
  `Custom/Services/SiteSentry/ss_version.h`.
- Behind a proxy (as in Claude's build sandbox), add `--network host -e HTTPS_PROXY=...` and mount
  the proxy's CA certificate, with `npm_config_cafile` and `NODE_EXTRA_CA_CERTS` pointing at it,
  so `pnpm install` can fetch the web app's packages. Nothing else in the build uses the network.

## First build: unmodified upstream (2026-11-30)

Upstream `camthink-ai/ne301` at `main` `2f853989` (firmware v4.3.1), built in the image above on a
4 core build machine with `make pkg`, then `make wakecore` and `make pkg-bundle`. Everything built,
including the AI model (STEdgeAI is inside the image). Time: about 3 minutes 45 seconds for
`make pkg` from a clean tree (the web app's `pnpm install` included), under 1 minute for WakeCore
and the bundle.

That build ran before `VERSION_BUILD` was set, so the App is `4.3.1.1`.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_FSBL.bin` | 84284 | `c141fc9ca44e17ee6359d7448be72a73e32d906ea8fa74efb02e7d6d4a172aae` |
| `ne301_FSBL_signed.bin` | 85312 | `cfd2ef691464a061b46c9cf141262dcb68d5747971a37a2d592f37fd90e8361d` |
| `ne301_FSBL_signed_v1.0.3.1_pkg.bin` | 86336 | `cd1b0970aeb882895ccefbd2393d48091da2057e3d86d6dce2a973b4a5f9f959` |
| `ne301_App.bin` | 3859052 | `f6f986886bbd3b206b8f6ba19d2b40a635f360b599b20812019f5cb899568cdc` |
| `ne301_App_signed.bin` | 3860096 | `d5844c6fb7c1b2406e2dcfe42283ae1d8a32033160d8abc2e3aaf64e5643f345` |
| `ne301_App_signed_v4.3.1.1_pkg.bin` | 3861120 | `d5e168cb0820e3db2377f4a5f72c97e41814a784f4d8672cf5b5e5cba0fbee32` |
| `ne301_Web.bin` | 283809 | `84eacb7873ed6c832c43db4f413999ae9f8d204f129214eeab48a7be9065c2a2` |
| `ne301_Web_v1.5.0.8_pkg.bin` | 284833 | `a5eeb722b9a6b83eb5f3883b6a72ac0910dc28c9d0caf40bb8cfd35bc99a2b68` |
| `ne301_Model.bin` | 3250280 | `30a85acacdae5fb7f393b41da6b4d195fcee23682c561e465b4176464fb1ae77` |
| `ne301_Model_v4.0.0.0_pkg.bin` | 3251304 | `5d1b8e08dc14bd6deadad15e7288a15864ebe75a5e1d571baf8771c769c02463` |
| `ne301_Wifi_flash.bin` | 1770944 | `880561d0d6c23705f5261a4fc83e968986b927305e4ab72f1cd46bbf6b6df35f` |
| `ne301_Wifi_flash_v2.16.5.108_pkg.bin` | 1771968 | `08ec57a39e50dfb5589f091bc46797052fc62c041a0eb585769d942e45a96547` |
| `ne301_WakeCore.bin` | 98176 | not recorded (never loaded) |
| `ne301_Full_v4.3.1.1_bundle.bin` | 9259657 | not recorded (never to be loaded) |

The hashes will not match a later build byte for byte: the OTA package header carries the build
time, and the version header carries the build date. Compare file sizes and the `*.bin` files
inside a package, not the package hashes.

## SiteSentry build: us-v4.3.1-1 (2026-11-30)

Branch `sitesentry` at commit `e7aadc9` (the last code change; later commits are documentation
only), built the same way from a clean tree with `make pkg VERSION_BUILD=9001` then
`make wakecore`: about 3 minutes 20 seconds. No warnings (the App is built with `-Werror`).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9001_pkg.bin` (load this) | 3895456 | `b328e3396cc0ed5b7d8609544f7e6bd3e24dd594dc40b20cb62bd5a44e9e6be5` |
| `ne301_Web_v1.5.0.9001_pkg.bin` (load this, optional) | 327770 | `c1d63005ade4b18530dee1b309a722119b43128d1e8b1bf0d6985d28e1d0e1bc` |
| `ne301_App.bin` | 3893404 | `a8c488a77c3b950391c1cf4b8c734f8c3cbe00afc613b1e47249661c0bc06e30` |
| `ne301_Web.bin` | 326746 | `369a5639295ab12ed40c15697435f3734ce61f0bb68c76544b82c8a11fc35be8` |
| `ne301_FSBL.bin` (unchanged, never load ours) | 84284 | `c141fc9ca44e17ee6359d7448be72a73e32d906ea8fa74efb02e7d6d4a172aae` |

The FSBL compiled byte for byte the same as the upstream build above, which shows the image and
the toolchain give repeatable output. The App's slot is 4 MB; the App is 3.9 MB, so about
200 KB is left for later patches.

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks and 8 TLS checks, all passing. The web app's own unit tests
(`npx vitest run` in `Web/`): 58 pass, 1 fails (`h264Player.test.ts`, "rejects payloads
without an Annex-B start code"); that test fails the same way on upstream and is not touched by
the fork.

## SiteSentry build: us-v4.3.1-2 (2026-11-30)

Branch `sitesentry` at commit `765feaa` (the last code change; the commits after it are
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9002`. No warnings (the App is built with `-Werror`). Adds the photo
label (OSD), `set_osd`, the power source override (`set_power`) and the SiteSentry tab on the
camera's Capture settings page.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9002_pkg.bin` (load this) | 3939744 | `dd4bce44389f81502b78da7f257c35b1400ccc88846248d36f2fbd9c59068aa4` |
| `ne301_Web_v1.5.0.9002_pkg.bin` (load this with the 9002 App) | 328826 | `7fe7dc8170a6af0b9e4bc1790ceb963ea05a95f5bfd00310fc5788bf2429ded1` |
| `ne301_App.bin` | 3937684 | `73d67bb8529770804aa7edef0992599706d76dd6728c523e24463f9b5aeca314` |
| `ne301_Web.bin` | 327802 | `359ad7080edd2acdf4399d815153eecc46af138922829bb4e11501ac7990318d` |

The App grew by 44,280 bytes over 9001 (about 32 KB of font and logo bitmaps, the rest code).
It may use 4,193,280 bytes (the 4 MB slot less the 1 KB image header), so 255,596 bytes
(about 250 KB) are left. `Script/verify_ota_package.py` passes on both packages. Note: the
package header keeps only the low byte of the build number, so the tool prints the App as
`4.3.1.42` (9001 printed `4.3.1.41`); the description carries the full `4.3.1.9002`, and
Device information shows `4.3.1.9002`.

Host-side tests at the same commit: 211 arming checks, 121 command checks, 232 OSD and power
checks and 8 TLS checks, all passing. Web app unit tests (`npx vitest run` in `Web/`): 62 pass,
1 fails (the same `h264Player.test.ts` failure as upstream).

Sample photos with the label, drawn by the camera's own code on the build computer:
`make -C Custom/Services/SiteSentry/test samples PHOTO=<a photo> OUT=<folder>` (needs Python 3
with Pillow and numpy).

## SiteSentry build: us-v4.3.1-3 (2026-11-30)

Branch `sitesentry` at commit `cc0e64f` (the last code change; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9003`. No warnings (the App is built with `-Werror`). Fixes check-ins
after a power source or interval change, adds "Check in now", makes the photo label smaller
with a size choice and draws it on the live video stream.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9003_pkg.bin` (load this) | 3994944 | `af0cf23e2f2f4b08f1fe2db3cc681a6dfc5ed31954e26ce477e449152a5273d7` |
| `ne301_Web_v1.5.0.9003_pkg.bin` (load this with the 9003 App) | 329636 | `870b830a4f00a7d906c09ad258f6dc594d9b5f6d72f424e9cdf81e78bb8d7718` |
| `ne301_App.bin` | 3992876 | `903f506c624db95e7e99bc6e12ede741cfcb5464b5e2112d6f444f95fe0f5c9f` |
| `ne301_Web.bin` | 328612 | `dba04d86c0b7da92088c450eab3b2cd1e6f5c43fa178681c9aeb1b6d9f3f937b` |

The App grew by 55,192 bytes over 9002 (about 47 KB of it the three new font sizes). It may use
4,193,280 bytes, so 200,404 bytes (about 196 KB) are left. `Script/verify_ota_package.py` passes
on both packages (it prints the App as `4.3.1.43`, the low byte of 9003; the description carries
the full `4.3.1.9003`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks, 1277 OSD and power checks, the label call-site check, 43 check-in
checks and 8 TLS checks, all passing. Web app (`npx vitest run` in `Web/`): 64 pass, 1 fails
(the same `h264Player.test.ts` failure as upstream). ESLint and `tsc -b` are clean on the
SiteSentry web files.

Sample photos and live view frames with the label, at every size, day, night and burnt out,
with phone-width versions: `make -C Custom/Services/SiteSentry/test samples PHOTO=<a photo>
OUT=<folder>`.

**Commit hooks.** `make pkg` runs `pnpm install` in `Web/`, whose `prepare` script installs
CamThink's husky hooks into the clone (`core.hooksPath` = `Web/.husky/_`). From then on every
commit is checked by commitlint (conventional messages such as `fix(osd): ...`, subject lower
case, at most 72 characters) and ESLint on staged web files. The hooks need `Web/node_modules`
as installed inside the build image, so commit from inside the image, for example
`docker run --rm -v "$(pwd)":/workspace -w /workspace camthink/ne301-dev:v4.0 bash -c "git config --global --add safe.directory /workspace && git commit ..."`.
The commits for 9003 after the first build were made that way. `pnpm install` also leaves a
`.pnpm-store/` folder in the repository root; it is not committed.

## Signing, and whether our builds boot

Short answer: **yes, a build from this repository should boot on a CamThink NE301**, because
nothing on the camera checks a cryptographic signature. This is from reading the code, not from a
camera; the bench camera is the proof.

- `make sign` runs `STM32_SigningTool_CLI -s -bin <file> -nk -t fsbl|ssbl -hv 2.3`. `-nk` means
  "no key": the tool adds the STM32N6 image header (version 2.3) and the entry point, and no
  signature. So there is no private key anywhere, and CamThink's own builds are made the same way.
- The FSBL (first stage boot loader) is started by the STM32N6 boot ROM. A header without a
  signature is accepted while the chip has not been switched to secure boot (its security
  fuses are not closed). CamThink ships unsigned FSBLs, so their cameras cannot be closed. **We
  never rebuild or load the FSBL anyway**: it does not change in this fork.
- The FSBL then starts the App from slot A or B (`FSBL/Core/Src/boot.c`,
  `check_and_select_boot_slot` in `Custom/Core/System/upgrade_manager.c`). It checks the slot's
  status and boot count, not a signature.
- The web upgrade page checks the package header: a CRC32 of the image, that the package is
  for the NE301 (model `0x3010`), and that it fits the partition. Signature checking is off
  (`validate_signature = AICAM_FALSE` in `Custom/Services/Web/api/api_ota_module.c`).
- An App loaded through the web page goes into the other slot and is marked "pending
  verification". If it fails to start more than the allowed number of times, the FSBL goes
  back to the previous App by itself. **Limit:** the App marks itself as started successfully
  early in its start-up (`Custom/Hal/driver_core.c`), so a fault that happens later (for example
  in a service started after that point) will not trigger the automatic fallback. That is why
  every SiteSentry feature is off until the portal turns it on, and why the fork has a start-up
  guard (see `docs/SITESENTRY.md`). The way back from a camera that will not start is the ST-Link
  (see "Recovery" in `docs/SITESENTRY.md`).

## Building parts on their own

```bash
make app VERSION_BUILD=9001      # App only (then make pkg-app to sign and package it)
make pkg-web                     # web pages only: build/ne301_Web_v1.5.0.8_pkg.bin
make -C Custom/Services/SiteSentry/test   # host-side unit tests (needs only gcc and make)
```

The host-side tests need no Docker image: any Linux or Mac with `gcc` and `make` runs them.

## SiteSentry build: us-v4.3.1-4 (2026-11-30)

Branch `sitesentry` at commit `353a782` (the release commit; the commits after it are
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9004`, behind the build sandbox's proxy as described above. No warnings
(the App is built with `-Werror`). Adds alarm clips (`set_clips`, `clip_upload`, `clip_done`,
the Alarm clips switch on the SiteSentry tab) and the two Google Trust Services roots.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9004_pkg.bin` (load this) | 4029120 | `3d3cbe497aad4b29739b1c46b39dd1b09b83bef38a0cf288718b2252962990fb` |
| `ne301_Web_v1.5.0.9004_pkg.bin` (load this with the 9004 App) | 330080 | `b4dea24170af749343a6305caf57a164eefd183fd2c4faa5def60f0b91f8b5e4` |
| `ne301_App.bin` | 4027068 | `d356a0984a903d2595bbfb284b68767e2ba641dfdab7c40efca04c691daca8db` |
| `ne301_Web.bin` | 329056 | `af0e4d568e68c6be79e48b9b255ef9f26e8911fc68fc77fe24adea977321adfd` |

The App grew by 34,192 bytes over 9003 (the clip rules about 10 KB, the MP4 muxer 5 KB, the
camera side 13 KB, the two roots 3 KB, the rest small hooks). It may use 4,193,280 bytes, so
166,212 bytes (about 162 KB) are left. New fixed buffers in PSRAM: about 61 KB; while clips are
on and the site armed, the rolling buffer takes `max_mb` (4 MB) from the PSRAM pool (52 MB on this
build, `BOARD_PSRAM_SIZE=64`; this page said 24 MB until 9010, which is the 32 MB board's pool).
`Script/verify_ota_package.py` passes on both packages (it prints the App as `4.3.1.44`, the low
byte of 9004; the description carries the full `4.3.1.9004`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks, 1277 OSD and power checks, the label call-site check, 43 check-in
checks, 297 clip checks (301 with the real stream), the real H.264 clip checks (four clips read by
ffprobe and decoded by ffmpeg with no errors, one compared frame for frame with its source) and
8 TLS checks (now six roots), all passing. The real H.264 checks need `ffmpeg` and `ffprobe` and
are skipped without them. The four clips were also played to the end in Google Chrome (headless,
plain `<video>` tag). Web app (`npx vitest run` in `Web/`): 65 pass, 1 fails (the same
`h264Player.test.ts` failure as upstream). ESLint and `tsc -b` are clean on the SiteSentry web
files. Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-5 (2026-11-30)

Branch `sitesentry` at commit `16800e2` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9005`, behind the build sandbox's proxy: about 3 minutes 55 seconds. No
warnings (the App is built with `-Werror`). Adds the Solar power setting (`set_power` `solar`,
the Solar choice on the SiteSentry tab) and the low battery pause of alarm clips on solar
(`sitesentry.clips_state`).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9005_pkg.bin` (load this) | 4030656 | `bbc1e56849a7d5d04593854470947ed4193944956778694d8d68741b7faa89cc` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (load this with the 9005 App) | 330304 | `66e9c7ebac1e04454f7924f298067bf578d4b5d3f6e36dfc1782d35358088e02` |
| `ne301_App.bin` | 4028580 | `cc99f03a5e3d97e8907f940d2fe87dba15cb0f00c2cc2a2542387cb93b16c401` |
| `ne301_Web.bin` | 329280 | `ec99eab359383ba55ba72a394e5f00fdace9630028a1e91cb95a036a28c86539` |

The App grew by 1,512 bytes over 9004. It may use 4,193,280 bytes, so 164,700 bytes (about
161 KB) are left. No new buffers. `Script/verify_ota_package.py` passes on both packages (it
prints the App as `4.3.1.45`, the low byte of 9005; the description carries the full
`4.3.1.9005`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks, 1611 OSD and power checks (solar against every hardware reading,
the 30 / 40 hysteresis at every level, a night of readings, the state file), the label call-site
check, 52 check-in checks, 297 clip checks (301 with the real stream), the real H.264 clip
checks and 8 TLS checks, all passing. Web app (`npx vitest run` in `Web/`): 65 pass, 1 fails (the
same `h264Player.test.ts` failure as upstream). ESLint and `tsc -b` are clean on the SiteSentry
web files. Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-6 (2026-11-30)

Branch `sitesentry` at commit `c31daca` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9006`, behind the build sandbox's proxy: about 4 minutes 30 seconds. No
warnings (the App is built with `-Werror`). Adds live video on demand (`live_stream`,
`sitesentry.live_stream`) and `rtmps://` for the RTMP push. The web pages are unchanged: the web
package is still `1.5.0.9005` (rebuilt, so its build time and hash differ; its size is the same).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9006_pkg.bin` (load this) | 4041248 | `c8be2bfba77772ec49242e3ab0775a52f5db9a2540dc5802be28f26d5bcb9e03` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `8aeefe1e5d7b4b2afeaf0385aca88025990d30bf8b81168c4dbd0984320c3ba6` |
| `ne301_App.bin` | 4039180 | `7d6b255a9e323262935a31f1dd232fcb5980f128bae770233baa31ae740220a2` |
| `ne301_Web.bin` | 329280 | `c21d1c66064f0df499e3de12cccd58964dd35cfcb2f1e20721a15e101564928a` |

The App grew by 10,600 bytes over 9005 (the live video rules about 3.5 KB, the camera side
3 KB, the TLS layer 2 KB, the RTMP service and librtmp hooks the rest). It may use 4,193,280
bytes, so 154,100 bytes (about 150 KB) are left. New fixed buffers in PSRAM (no flash): the live
video task's 16 KB stack and 8 KB more for each of the RTMP push's send and auto-start task
stacks. While a stream runs, CamThink's RTMP send queue takes 4 MB from the PSRAM pool, as for an
installer's stream. `Script/verify_ota_package.py` passes on both packages (it prints the App as
`4.3.1.46`, the low byte of 9006; the description carries the full `4.3.1.9006`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks, 1611 OSD and power checks, the label call-site check, 52 check-in
checks, 297 clip checks (301 with the real stream), the real H.264 clip checks, 283 live stream
checks, 8 TLS checks, 7 RTMPS certificate checks and 5 RTMP and RTMPS publishing checks (the
camera's librtmp and publisher sending a real H.264 stream to ffmpeg as an RTMP server, plain and
through a TLS front; needs `ffmpeg`, `ffprobe` and `python3`, skipped without them), all passing.
Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-7 (2026-12-01)

Branch `sitesentry` at commit `ccd3751` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9007`, behind the build sandbox's proxy: about 4 minutes 30 seconds. No
warnings (the App is built with `-Werror`). Fixes the 9006 bench failure of `rtmps://` (the
camera could not check P-384 signatures, so Let's Encrypt's ECDSA chains were refused), adds ISRG
Root YR and Root YE, and says why a certificate was refused. The web pages are unchanged: the web
package is still `1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9007_pkg.bin` (load this) | 4045696 | `2006ccf6e68ddfb164769617049a717e62a69df7acf970bcbd0dd1731d3f1749` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `40514127ba3f398125db38b3aa10fb9ca2673ebe561316b43fa26f7ea85b9835` |
| `ne301_App.bin` | 4043636 | `1f0f7435d8722c48212fc9843a26934112d5dbf87d2cf5e6278b017d0a198568` |
| `ne301_Web.bin` | 329280 | `41c3e13661e4d5f0ed02bde13c43a98847986769b1faab7955aa19c90e72bc42` |

The App grew by 4,456 bytes over 9006 (the two roots 2.5 KB of PEM text, the software ECDSA and
ECDH paths about 1 KB, as mbedTLS's curve code was already linked, the reasons in words the rest).
It may use 4,193,280 bytes, so 149,644 bytes (about 146 KB) are left. No new fixed buffers; each
TLS connection set-up parses about 5 KB more of roots while it connects (see "Certificates and
roots (9007)" in `docs/SITESENTRY.md`). `Script/verify_ota_package.py` passes on both packages (it
prints the App as `4.3.1.47`, the low byte of 9007; the description carries the full `4.3.1.9007`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`): 211 arming
checks, 121 command checks, 1611 OSD and power checks, the label call-site check, 52 check-in
checks, 297 clip checks (301 with the real stream), the real H.264 clip checks, 283 live stream
checks, 8 TLS checks, 80 certificate chain checks (new), 7 RTMPS certificate checks and 5 RTMP and
RTMPS publishing checks, all passing. **From 9007 the TLS, chain and RTMPS tests build mbedTLS with
the camera's own configuration** (`config-ccm-psk-tls1_2.h` and the `-DMBEDTLS_*` flags read from
`Appli/Makefile`, through `test/host_mbedtls/ss_host_mbedtls_config.h`) and the camera's
`port/ecdsa_alt.c` and `port/ecdh_alt.c`; only the STM32 hardware parts (AES, GCM, SHA, RSA and the
P-256 PKA) are software, the PKA through a P-256 stand-in (`host_pka_p256.c`). Built with 9006's
`ecdsa_alt.c` and `ecdh_alt.c`, 26 of the chain checks fail with verify flags 0x8, as the bench
camera did. Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-8 (2026-12-01)

Branch `sitesentry` at commit `4800d43` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9008`, behind the build sandbox's proxy: about 3 minutes 20 seconds. No
warnings (the App is built with `-Werror`). Adds instant wake (`set_wake`, `sitesentry.wake`): a
mains or solar camera keeps an MQTT-over-TLS connection to the portal's wake server and checks in
within about a second when woken. The web pages are unchanged: the web package is still
`1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9008_pkg.bin` (load this) | 4056352 | `4011dec41f72b57533a3c0f2640bb5f45c167761d389a347a422f9cb36ff5c78` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `9471b8101389d8f890bf25778e830659f480cdc8d0873b74e5844097c8ded1fd` |
| `ne301_App.bin` | 4054292 | `9d9707e1deae7d646836628c995d609d521dfbf3d5e523af3d9b53d5b62372da` |
| `ne301_Web.bin` | 329280 | `cf8cdcdf97ca5e7a994c700d931dc04b714b8a685337b08c55d59543427e27ff` |

The App grew by 10,656 bytes over 9007 (from the link map: `ss_wake.o` 4.7 KB, `ss_wake_glue.o`
2.7 KB, `ss_wake_mqtt.o` 1.8 KB, the rest the command in `ss_proto.c` and the hooks in
`ss_service.c`; CamThink's MQTT client and TLS layer were already linked for the stock MQTT
service). It may use 4,193,280 bytes, so 138,988 bytes (about 136 KB) are left. New fixed memory:
about 0.9 KB of internal RAM and the wake task's 8 KB stack in PSRAM. While the wake is connected:
about 125 KB from the PSRAM pool (measured on the build computer) and the MQTT client task's 16 KB
stack from the FreeRTOS compatibility heap, all freed while it is not connected (see "Instant wake
(9008)" in `docs/SITESENTRY.md`). `Script/verify_ota_package.py` passes on both packages (it
prints the App as `4.3.1.48`, the low byte of 9008; the description carries the full
`4.3.1.9008`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test`, about 3 minutes):
211 arming checks, 121 command checks, 1611 OSD and power checks, the label call-site check, 52
check-in checks, 297 clip checks (301 with the real stream), the real H.264 clip checks, 283 live
stream checks, **334 instant wake checks (new)**, 8 TLS checks, 80 certificate chain checks, 7
RTMPS certificate checks, 5 RTMP and RTMPS publishing checks and **52 instant wake end to end
checks (new)**, all passing. The end to end checks build CamThink's MQTT client
(`ms_mqtt_client.c`, `mqtt_outbox.c`), its TLS layer (`ms_network.c`) and the Paho packet code for
the computer, with mbedTLS in the camera's configuration and the camera's eight built-in roots, and
run them against mosquitto over TLS with a test CA; only the RTOS calls are stand-ins
(`test/wake_shim/`, pthreads, with recursive mutexes as ThreadX's are). They need `mosquitto` and
`mosquitto_passwd` (Ubuntu: `apt-get install mosquitto mosquitto-clients`; skipped without them),
`python3`, and `valgrind` for the leak check (skipped without it). Commits made inside the image,
with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-9 (2026-12-01)

Branch `sitesentry` at commit `4236f8a` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9009`, behind the build sandbox's proxy: about 3 minutes 40 seconds. No
warnings (the App is built with `-Werror`). 9008 with one change: any SUBACK return code of 0x80
or above is a refused subscription (NanoMQ 0.25.7, the portal's wake server, answers 0x87). The
web pages are unchanged: the web package is still `1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9009_pkg.bin` (load this) | 4056384 | `0769de2517de7208b07a3b7b407136dd61bafad6631584414f57424e2c438904` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `30b58364cb4e1df97e0f78168eea0faebd65cdbd61f2857bdb9d596b3eb116e5` |
| `ne301_App.bin` | 4054324 | `a6ec6f5c199232389dfb3bf787f181b504b11dc92466c475f6867f6bd1981585` |
| `ne301_Web.bin` | 329280 | `4cb1865d20ec91e94782d17891704578421d87d4f472d0de1c254b92eaef3893` |

The App grew by 32 bytes over 9008. It may use 4,193,280 bytes, so 138,956 bytes (about 136 KB)
are left. No new memory. `Script/verify_ota_package.py` passes on both packages (it prints the
App as `4.3.1.49`, the low byte of 9009; the description carries the full `4.3.1.9009`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`, about 5 and a half minutes): 211 arming checks, 121 command checks, 1611 OSD and power
checks, the label call-site check, 52 check-in checks, 297 clip checks (301 with the real stream),
the real H.264 clip checks, 283 live stream checks, 339 instant wake checks (5 new: SUBACK codes),
8 TLS checks, 80 certificate chain checks, 7 RTMPS certificate checks, 5 RTMP and RTMPS publishing
checks, 67 instant wake end to end checks against mosquitto (15 new: SUBACK 0x80, 0x87, 0x8F
refused and 0x00 to 0x02 granted, and a refused login with the camera's client id) and **40 against
NanoMQ 0.25.7 (new)**, all passing. NanoMQ is the pinned release package
`nanomq-0.25.7-linux-amd64.deb` (sha256
`eb2ecf53c7f95474b8e82c5ae69802f39361a9b7b421c571d205611c98e83d50`, checked), unpacked with
`dpkg-deb -x` and run from there (it was not installed on the build computer); without
`NANOMQ` the NanoMQ checks are skipped. Commits made inside the image, with CamThink's commit hooks
on.

## SiteSentry build: us-v4.3.1-10 (2026-12-01)

Branch `sitesentry` at commit `2e81664` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9010`, behind the build sandbox's proxy: about 3 minutes 50 seconds. No
warnings (the App is built with `-Werror`; the only warning in the log is Vite's chunk size note for
the web pages, as before). Live video quality: an encoder output buffer the worst frame fits, QP 18
to 40, a QP-floor ladder that comes back down, `set_video` (`standard` 2 Mbit/s, `hd` 4 Mbit/s) and
the encoder's numbers (`sitesentry.video`, the log). The web pages are unchanged: the web package is
still `1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9010_pkg.bin` (load this) | 4062560 | `16cce86856d4542f1b327bc02947ff54a5328b56f8e117764ea204fff14e1eb4` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `7da286c53127329bb2510f371c2701eb9676fa1f7c16eb8cefc7e2c2c529f913` |
| `ne301_App.bin` | 4060508 | `caa99c0fc33add50d0a1db2e35179c92a66e9bf85801565bea05dabdf939d86c` |
| `ne301_Web.bin` | 329280 | `a10d3916d2736b7e10b3b9bb87da3fe0a143919ceb658c3598ea50daeacd8be9` |

The App grew by 6,184 bytes over 9009 (`ss_venc.o`, the encoder hooks in `enc.c` and the command
in `ss_proto.c` and `ss_service.c`). It may use 4,193,280 bytes, so 132,772 bytes (about 130 KB) are
left. Memory (from the link map and the code; nothing measured on a camera):

- **Fixed, in PSRAM**: the encoder's output buffer is 1,445,952 bytes (was 299,008), so the PSRAM
  section is 58,541,824 bytes of its 60 MB (was 57,394,880). Internal RAM is unchanged.
- **From the 52 MB PSRAM pool, the same in `standard` and `hd`** (the same 1280x720 picture): the
  RTMP send queue takes 6 MB while a stream runs (was 4 MB: 8 slots of 768 KB instead of 512 KB);
  the encoder's own reference frames and tables (about 2.0 MB), pipe 1's three frames (5.5 MB) and
  the clip lead-in (`max_mb`, 4 MB by default; 6 MB suggested with `hd`) are as before.

`Script/verify_ota_package.py` passes on both packages (it prints the App as `4.3.1.50`, the low
byte of 9010; the description carries the full `4.3.1.9010`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`, about 5 and a half minutes): 211 arming checks, 121 command checks, 1611 OSD and power
checks, the label call-site check, 52 check-in checks, 297 clip checks (301 with the real stream),
the real H.264 clip checks, 283 live stream checks, 339 instant wake checks, **156 video quality
checks (new: `set_video`, the profiles, the buffer size, the ladder up and down with a simulated
encoder and CamThink's five-hour failure, the numbers)**, 8 TLS checks, 80 certificate chain checks,
7 RTMPS certificate checks, 5 RTMP and RTMPS publishing checks, 67 instant wake end to end checks
against mosquitto and 40 against NanoMQ 0.25.7, all passing. The frame sizes in
`docs/SITESENTRY.md` ("What causes the blocks") were measured with the build computer's ffmpeg and
libx264 on synthetic dim frames (`test/venc_test.c` keeps the figures it relies on). Commits made
inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-11 (2026-12-01)

Branch `sitesentry` at commit `31b69b3` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9011`, behind the build sandbox's proxy: about 4 minutes. No warnings (the
App is built with `-Werror`; the only warning in the log is Vite's chunk size note for the web pages,
as before). Image colour and exposure: `set_image` (white balance presets on the IMX335 tuning's own
profiles, anti-flicker, Indoor or Outdoor), anti-flicker 50 Hz by default, CamThink's ISP hot-swap
fixed, and `sitesentry.image` with the sensor's frame rate. The web pages are unchanged: the web
package is still `1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9011_pkg.bin` (load this) | 4071968 | `53c4617a74260d2fa81c45c7d96db95a798202c47e1adeb2232aa948a68ef8da` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `84a06dad379256ccfdaecfdb555e509d48874b7873b55430005fa19f15abed80` |
| `ne301_App.bin` | 4069908 | `634253f5ccf57c341a735b9ca844feb26c5a953a43523b452949fdeeba8ecc3a` |
| `ne301_Web.bin` | 329280 | `c03364e454cc9e95ed86561d278ae83de9102d364d81d5774f3c212e0fb361ea` |

The App grew by 9,400 bytes over 9010 (`ss_image.o`, `ss_image_isp.o`, `ss_image_glue.o`, the
command in `ss_proto.c` and `ss_service.c`, the hooks in `camera.c` and `device_service.c`). It may
use 4,193,280 bytes, so 123,372 bytes (about 120 KB) are left. Memory: no new buffers; the PSRAM
section is unchanged at 58,541,824 bytes. `Script/verify_ota_package.py` passes on both packages (it
prints the App as `4.3.1.51`, the low byte of 9011; the description carries the full `4.3.1.9011`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`, about 5 and a half minutes): 211 arming checks, 121 command checks, 1611 OSD and power
checks, the label call-site check, 52 check-in checks, 297 clip checks (301 with the real stream),
the real H.264 clip checks, 283 live stream checks, 339 instant wake checks, 156 video quality
checks, **261 image checks (new: `set_image`, the presets on the camera's own IMX335 tuning and ST's
two, the NVS copy, ST's own `ISP_AWB_Init` and exposure control run on the camera's tuning, the
tuning overlay, `sitesentry.image` and the log line)**, 8 TLS checks, 80 certificate chain checks,
7 RTMPS certificate checks, 5 RTMP and RTMPS publishing checks, 67 instant wake end to end checks
against mosquitto and 40 against NanoMQ 0.25.7, all passing. The image test needs nothing new: ST's
ISP files compile for the computer with the two board headers in `test/isp_shim/`. Commits made
inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-12 (2026-12-01)

Branch `sitesentry` at commit `3a9b378` (the release commit; the commit after it is
documentation only), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9012`, behind the build sandbox's proxy: about 4 minutes. No warnings (the
App is built with `-Werror`; the only warning in the log is Vite's chunk size note for the web pages,
as before). Automatic white balance works on the IMX335: the profile without a reference colour (D65)
is left out of the list the automatic white balance is given (wb auto, built-in tunings only), its
errors are logged once and reported, and the hot-swap keeps the profile list in step. The web pages
are unchanged: the web package is still `1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9012_pkg.bin` (load this) | 4074176 | `cb9c6e76b38e567c28a91baf0cb055dea615565924fe7a5f51f2993c1dd93bad` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `f636a88c6e597d6e371b427469763749a041bd853177077dac45d4534ac703d5` |
| `ne301_App.bin` | 4072108 | `1ec57401929d371cd1079e09e2d3658cc203aa57be0ddcb690730dc347272f92` |
| `ne301_Web.bin` | 329280 | `29a0186d79d0c0003de553d03cd8bba4e2821225898555b9f046ca347f1eb13d` |

The App grew by 2,200 bytes over 9011 (`ss_image_isp.o`, `ss_image_glue.o` and the hot-swap in
`camera.c`). It may use 4,193,280 bytes, so 121,172 bytes (about 118 KB) are left. Memory: no new
buffers; the PSRAM section is unchanged. `Script/verify_ota_package.py` passes on both packages (it
prints the App as `4.3.1.52`, the low byte of 9012; the description carries the full `4.3.1.9012`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`, about 5 and a half minutes): 211 arming checks, 121 command checks, 1611 OSD and power
checks, the label call-site check, 52 check-in checks, 297 clip checks (301 with the real stream),
the real H.264 clip checks, 283 live stream checks, 339 instant wake checks, 156 video quality
checks, **288 image checks (27 new: the list automatic white balance is given, the presets keeping
every profile, the custom tuning as saved)**, **56 white balance checks (new, `awb`: ST's own
`ISP_Algo_AWB_Process`, `isp_awb_algo.c` and `ISP_SVC_Stats_EvaluateUp` run frame by frame on the
camera's tuning with the ISP simulated)**, **the white balance call-site check (new, `imagesites`:
the custom tuning never goes through the change)**, 8 TLS checks, 80 certificate chain checks,
7 RTMPS certificate checks, 5 RTMP and RTMPS publishing checks, 67 instant wake end to end checks
against mosquitto and 40 against NanoMQ 0.25.7, all passing. The white balance test needs nothing
new: ST's `isp_algo.c` compiles for the computer with the same two board headers in `test/isp_shim/`.
Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-13 (2026-12-02)

Branch `sitesentry` at commit `eee2bca` (the release commit; the two after it change only a host
test, to count a lost cluster at a cut, and documentation), built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9013`, behind the build sandbox's proxy: about 5 minutes. No warnings (the
App is built with `-Werror`; the only warning in the log is Vite's chunk size note for the web pages,
as before). New in 9013: Recording mode, hang recovery and `sitesentry.last_restart`, the label on
top of the AI boxes, automatic white balance on the OS04C10, and FileX's fault tolerance on every SD
card (with a fix to FileX's exFAT delete). The web pages are unchanged: the web package is still
`1.5.0.9005` (rebuilt, same size; its hash differs from 9012's build, the pages do not).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9013_pkg.bin` (load this) | 4163744 | `c2cb3500136125032018ab519b6f886230bf5189fef401a4dd004c39b8f024ef` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages; a camera with 9005's needs nothing new) | 330304 | `38bbe341b0031bf0c95235b76b1399ff35d47ddb13d112953b2dbf1180e85bff` |
| `ne301_App.bin` | 4161668 | `c06d08aa923c3cc91c5f68981e72532215f7eef2d3f35ecad793de57554fa0c0` |
| `ne301_Web.bin` | 329280 | `b09c14e572075bc35468932b8092362ce65103666716a978ca60070865aacad2` |

The App grew by 89,560 bytes over 9012. From the link map: `ss_rec_glue.o` 17,920, `ss_recmode.o`
9,600, `ss_recfs.o` 9,571, `ss_recmp4.o` 7,486, `ss_recindex.o` 6,746, `ss_super.o` 3,354,
`ss_super_glue.o` 3,539, FileX's fault tolerance files 6,398 (plus its hooks in FileX's other
files), the rest in `ss_service.o`, the white balance and the label. It may use 4,193,280 bytes, so
**31,612 bytes (about 31 KB) are left**: the next feature of this size needs room made first.
Memory: the PSRAM section grew by 82,752 bytes to 58,624,576 of its 60 MB (task stacks, the
supervisor's 4 KB stack, upload requests); Recording mode takes up to about 8.9 MB of the 52 MB pool
only while it is on; FileX's fault tolerance buffer is 3 KB of internal RAM.
`Script/verify_ota_package.py` passes on both packages (it prints the App as `4.3.1.53`, the low
byte of 9013; the description carries the full `4.3.1.9013`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`, about 7 minutes): 211 arming checks, 121 command checks, 1611 OSD and power checks, the
label call-site check, 52 check-in checks, 297 clip checks (301 with the real stream), the real
H.264 clip checks, 283 live stream checks, 339 instant wake checks, 156 video quality checks, 288
image checks, **154 white balance checks (98 new: the OS04C10's tuning)**, the white balance
call-site check, **1264 recording checks (new, `rec`)**, **164 recording file checks (new,
`recfs`: the camera's own FileX built for the computer with exFAT and the fault tolerance on, FAT32
and exFAT RAM disks, power cuts with FileX's media check after each)**, **the real H.264 recording
checks (new, `recmp4`: ffprobe and ffmpeg, frame for frame)**, **the recording call-site check
(new, `recsites`)**, **51 hang recovery checks (new, `super`)**, **24 label order checks (new,
`osdorder`)**, 8 TLS checks, 80 certificate chain checks, 7 RTMPS certificate checks, 5 RTMP and
RTMPS publishing checks, 68 instant wake end to end checks against mosquitto and 40 against NanoMQ
0.25.7, all passing. Power cuts at every single sector write (`RECFS_ONLY_CUTS=1 RECFS_CUTS=0`,
about an hour): FAT32 4,821 cuts (11 whole, 4,483 cut short and recovered, 326 gone, 1 before it
began), every one leaving a card FileX's media check finds whole; exFAT 4,364 cuts (10 whole, 4,052
recovered, 284 gone, 1 before it began), every one right, 17 of them leaving one cluster marked used
by no file (space only, checked one by one; the test now counts these). At most 40 frames (1.3 s at
the test's bit rate) handed to the writer were lost at a cut. With the fault tolerance left off (`RECFS_NO_FT=1`) FileX's media check
finds the card damaged after hundreds of the 241 cuts, and before the fault tolerance a FAT32 run
at every sector write left 3 cuts with a day's folder FileX could not read. Commits made inside the
image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-14 (2026-12-02)

Branch `sitesentry`, built the same way from a clean tree with `make clean` then
`make pkg VERSION_BUILD=9014`, behind the build sandbox's proxy. No warnings (the App is built with
`-Werror`). New in 9014: the restart loop fix (the watchdog fed by `wdgTask` by the supervisor's
rule, a 2 minute start-up feed, the restart count in NVS and the recovery state), the SD card's
guard, the bounded ISP lock, the bounded instant wake and Wi-Fi waits, automatic rollback, and the
reset cause and supply voltage in `health`, and safe mode that never stops check-ins (reported on every upload, ended by itself after 10 minutes, its count cleared by a new firmware). The web pages are unchanged: the web package is still
`1.5.0.9005` (rebuilt, same size).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9014_pkg.bin` (load this) | 4173216 | `cd79bc62966e3956197a0bb26d2e8f057ee8a91c1a7833dda1e4ed9b749ea28a` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages) | 330304 | `0c2c6fed9c197da05b7e10a0bfb1dfbca3cdd5928e3506fc60074fffb49d2c33` |
| `ne301_App.bin` | 4171140 | `f600b8ca46e1838e5e58cabc7117a5babe90dba6c231833fc886407fba2aed48` |
| `ne301_Web.bin` | 329280 | `ad113b912e54054835addfef2d8e424bf6181deca821e9ba9106a180ba2c457c` |

The App grew by 9,472 bytes over 9013 and may use 4,193,280 bytes, so **22,140 bytes (about 21 KB)
are left**; nothing had to be taken out (the IMX335 tuning tables, unused with the OS04C10, remain
the first place to make room). Memory: internal RAM pool 920,480 bytes (160 more), the PSRAM section
unchanged at 58,624,576. `Script/verify_ota_package.py` passes on both packages (it prints the App as
`4.3.1.54`, the low byte of 9014; the description carries the full `4.3.1.9014`).

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`): every suite of 9013 again, all passing, plus **81 hang recovery checks (30 new: the 2 Dec
loop replayed with a simulated IWDG, the feed rule, the card's grace, the restart count and
recovery)**, **`super9013` (the same checks with 9013's rule fail, 9 of them)**, **49 slot checks
(new, `slot`: CamThink's own `upgrade_manager.c`, the rollback and the reset cause)**, **110 damaged
card checks (new, `cardfault`: 14 kinds of damage on FAT32 and exFAT, FileX as 9013/9014 and as
9012 build it, the card's guard, a card that stops answering)** and **8 stalled wake server checks
(new, `wakestall`)**, and the check-in suite now runs safe mode (91 checks: a camera in safe mode
keeps checking in, safe mode ends after 10 clean minutes, a count from another firmware is cleared). Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-15 (2026-12-02)

Branch `sitesentry`, built the same way with `make pkg VERSION_BUILD=9015`, behind the build
sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9015: a SiteSentry task that
hangs from its first pass is restarted at its plain limit; the "check-ins due but not attempted"
rule; recovery is judged; the slot is not confirmed while the SiteSentry task is not passing or due
check-ins are not attempted; bounded locks for the web page, the upload and the recorder; the hang
report says where the task was and who held the lock; the watchdog breadcrumb in the RTC backup
registers; the start-up guard's count moved to `guard_n` (older builds read `guard_starts` 0); the
first start of a new firmware clears the supervisor's NVS counts. The web pages are unchanged: the
web package is still `1.5.0.9005` (rebuilt).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9015_pkg.bin` (load this) | 4181536 | `3e30b9060e1d70073a8c973c4bf5d0a9c308754a52bc80a76a1fc15b30511e21` |
| `ne301_Web_v1.5.0.9005_pkg.bin` (unchanged web pages) | 330304 | `000a9e8116e54a18f73c0e9e270b36141a0ec36509085c627fb79f222a13bc87` |
| `ne301_App.bin` | 4179476 | `46dc08cc7e54b6b17799f9f4422ad4a623bfc50f82962368b5125065fd717b4d` |
| `ne301_Web.bin` | 329280 | `7c9c38befd11c20572e744ff63bcee6620c2e7875f1f739b6c014d74ec65648b` |

The App grew by 8,336 bytes over 9014 and may use 4,193,280 bytes, so **13,804 bytes (about 13 KB)
are left**; nothing had to be taken out (the IMX335 tuning tables, unused with the OS04C10, remain
the first place to make room). `Script/verify_ota_package.py` passes on both packages.

Host-side tests at the same commit (`make -C Custom/Services/SiteSentry/test NANOMQ=<path to
nanomq>`): every suite of 9014 again, all passing, plus **110 hang recovery checks (29 new: the hang
from the start, the attempt rule, recovery judged, the report's new fields, the breadcrumb)**,
**`super9014` (the same checks with 9014's rules fail, 7 of them)**, `super9013` (fails 9) and **56
slot checks (7 new: no confirmation while the SiteSentry task is not passing or due check-ins are not
attempted)**. Commits made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-16 (2026-12-02)

Branch `sitesentry`, built the same way with `make pkg VERSION_BUILD=9016`, behind the build
sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9016: `format_sd` and the
camera's own `POST /api/v1/sitesentry/sd/format` (the format on the recorder's task, bounded and
supervised, a mark in NVS while it runs), `sitesentry.sd` on every upload with the reason a card is
not used, `recordings_reset`, and the SD card section with a "Format SD card" button on the
SiteSentry tab. **The web pages changed: load the web package too** (1.5.0.9006).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9016_pkg.bin` (load this) | 4187104 | `befec8ea3525ad0228de7c572e2534c595a143d36b7b71a3184e9340cdf642f0` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (load this too) | 330833 | `fb8688a08284f3b4f0947a711596b85930265c9b3ffc1799ea139d5abe048744` |
| `ne301_App.bin` | 4185052 | `383d07e3532370da1baaf2f9f2616f1b46b049ec4cebb68d59d0fdfca43e6338` |
| `ne301_Web.bin` | 329809 | `18b972c0cb2b5eef1ea41517b6f7960f365ed7968be1a748cf7029bb107bf457` |

The App grew by 5,576 bytes over 9015 and may use 4,193,280 bytes, so **8,228 bytes (about 8 KB)
are left**. The web package grew 529 bytes (its slot holds 1 MB). `Script/verify_ota_package.py`
passes on both packages.

Host-side tests at the same commit: every suite of 9015 again, all passing, plus **76 SD format
checks (new, `sdfmt`)** and 122 command checks (`format_sd` now known). Web tests: the 6 new SD card
checks pass; one older web test (`h264Player.test.ts`, "rejects payloads without an Annex-B start
code") fails on 9015 too and is not touched by this build. Commits made inside the image, with
CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-17 (2026-12-02)

Branch `sitesentry`, built the same way with `make pkg VERSION_BUILD=9017`, behind the build
sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9017:
- the clips and recorder start flags and locks are in SRAM (stale PSRAM is never trusted);
- `osMutexAcquire` and `osMutexRelease` refuse a lock pointer outside RAM;
- the fault handlers restart at once after the breadcrumb;
- the breadcrumb keeps every register in 20 words and is logged in short lines;
- the new restart reason `fault` counts toward recovery;
- the SiteSentry web endpoints are closed for one start after a fault in the web server;
- `decide()` runs once per start;
- `sitesentry.web_stack_free`;
- the AI drawing "busy" line once a minute.

**The web pages did not change**: the web package is still 1.5.0.9006 and need not be loaded again.
It was rebuilt from the same sources (its hash differs from 9016's only by build time).

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9017_pkg.bin` (load this) | 4189376 | `b0ebfbfa91202685b8f4790bd1cb5f45ea22b96b631578693ea7249f63ad7005` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (unchanged pages, rebuilt) | 330833 | `fce4792ce6f78ea11930fc695193cfd387559fff101c0c31909ec0be82706d68` |
| `ne301_App.bin` | 4187300 | `742988dee80cbd511d83bb1f7715d893fe450168064a2ae7427177f772a356b5` |
| `ne301_Web.bin` | 329809 | `26e3a202960b1f99aab278f06c5d6904492b50eb6432f8bc37145280b3c6135f` |

The App grew by 2,248 bytes over 9016 and may use 4,193,280 bytes, so **5,980 bytes (about 6 KB)
are left**. `Script/verify_ota_package.py` passes on both packages. The ELF is kept with the
packages (`ne301_App_9017.elf`) so a pc or caller in a breadcrumb can be decoded.

To decode 9015's fault, 9015 was rebuilt at `68437d0`, with the release's version strings
(`3c70b41-dirty`, `sitesentry`, 2026-12-02 02:59:56) and `SOURCE_DATE_EPOCH`. Its `ne301_App.bin`
differs from the released one only in one `__TIME__` string (`04:36:57` for `02:59:21`, from an object
that was not rebuilt). With that string patched, its sha256 is the release's
(`46dc08cc7e54b6b17799f9f4422ad4a623bfc50f82962368b5125065fd717b4d`).

Host-side tests: every suite of 9016 again, all passing. New:
- 24 more hang recovery checks (127);
- `super9016`: 9016's `decide()` fails 2 checks, as it must;
- `psram`: 8 checks;
- `psram9016`: 9016's start-up rules fail 6 checks, as they must;
- `psramsites`: source checks.

The web tests were not run again: no web file changed. Commits are made inside the image, with
CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-18 (2026-12-02)

Branch `sitesentry`, built the same way with `make pkg VERSION_BUILD=9018`, behind the build
sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9018, in two commits that
can be told apart:
- `e790a1f`: the 17 pure SiteSentry modules built with `-Os` (`ss_proto ss_arming ss_osd ss_power
  ss_checkin ss_sdfmt ss_mp4 ss_clip ss_live ss_tls_why ss_wake ss_venc ss_image ss_recmode
  ss_recmp4 ss_recindex ss_recfs`); nothing with a lock, a task, the supervisor or an interrupt
  path. On its own: App.bin 4,143,988 bytes (43,312 freed from 9017).
- `095be98`: playing a recording over the live video push (`play_recording`, `stop_playback`,
  `sitesentry.playback`; `docs/SITESENTRY.md` "Playing a recording (9018)"). It adds 17,128 bytes,
  so it does not fit without the first commit.

**The web pages did not change**: the web package is still 1.5.0.9006 and need not be loaded again.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9018_pkg.bin` (load this) | 4163168 | `d5b58eecd390ec6bca84f7452f5e196501d9727868ec1b94521c73484243da44` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (unchanged pages, rebuilt) | 330833 | `75e98234c3b06bb5a073d33cff1dbd80c473599b1f27884fc5ade79c3b32bda2` |
| `ne301_App.bin` | 4161116 | `2a46baa0b5ceea2ddbb3853baca23c82b8a7d06a3c606fb7a3c57d4e5b37e455` |
| `ne301_Web.bin` | 329809 | `a56ef12485e53e91ecb31ace4df76d87263e4de73cec8a507e8339c6b43057fc` |

The App shrank by 26,184 bytes from 9017 and may use 4,193,280 bytes, so **32,164 bytes (about
31 KB) are left**. `Script/verify_ota_package.py` passes on both packages. The ELF is kept with the
packages (`ne301_App_9018.elf`).

Host-side tests: every suite of 9017 again, all passing, at `-O1` (as always) and again with every
pure module at `-Os` (as the App now builds 17 of them). New:
- `play`: 787 checks (the command, the state, the reply, the shared push, the pins, seek, pacing,
  the detect burst rule, and recordings read off FileX FAT32 and exFAT, one while it is written);
- `playsites`: source checks (bounded waits, the reader's priority, the burst check, one owner of
  the push, the RTMP slot being sent never written).

`chains` (9007's certificate chain test) failed once in each of the two full runs, a different
handshake each time, while a firmware build ran beside it, and passed in seven runs on its own: it
gives `openssl s_server` 0.3 s to start, which is short on a loaded machine. Not changed by 9018.
Commits are made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-19 (2026-12-03)

Branch `sitesentry`, built with `make pkg VERSION_BUILD=9019` on 9018's build tree (make rebuilt
what changed), behind the build sandbox's proxy. No warnings (the App is built with `-Werror`).
New in 9019 (`docs/SITESENTRY.md` "The stack overflow in the format (9019)"):
- `d2823f0`: `sd_format_card` formats in the card's own media block; its frame drops from 11,272
  to 144 bytes (`sd_file.su`).
- `146c111`: the task stacks from the measured call graph (16 KB, `sitesentry` 24 KB, all in
  PSRAM), `sitesentry.stack_free` on every check-in, `stack_budget.py` and `stacksites`.

**The web pages did not change**: the web package is still 1.5.0.9006 and need not be loaded again.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9019_pkg.bin` (load this) | 4163328 | `e9a7c95bd047ed2e1c43b615d9854e46db493b4cbdeb4bac94f0dbd12a4231d2` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (unchanged pages, rebuilt) | 330833 | `51fbc1111722a67675d12ba7914f3db452bd898d24f647b3abefc30e049680ae` |
| `ne301_App.bin` | 4161252 | `ef7ede1b09bfe5b0f422eca1f91514e3cc4bdeeee82c8d481b34b503773440a8` |
| `ne301_Web.bin` | 329809 | `4ac1047119bf47d39b8c95233f2b06d9e21ae57126cda7bb959a7cc6c1392e46` |

The App grew by 136 bytes from 9018 (the `stack_free` report) and may use 4,193,280 bytes, so
**32,028 bytes (about 31 KB) are left**. The PSRAM section grew by 49,152 bytes (the larger
stacks) to 58,688,544 of its 60 MB; internal RAM (`.bss`, `.data`) is unchanged.
`Script/verify_ota_package.py` passes on both packages. The ELF is kept with the packages
(`ne301_App_9019.elf`).

**The stack budget** (`Custom/Services/SiteSentry/test/stack_budget.py`): every App source compiled
again with its own response file and `-fcallgraph-info=su` (an analysis copy; the release objects
are not touched), then `stack_budget.py <folder>`. On 9019 every task's worst chain plus 1 KB fits
(table in `docs/SITESENTRY.md`); on 9018's sources it fails on `ss_rec` (14,136 bytes in 8 KB, the
format), `ss_recup`, `ss_play`, `ss_clip`, `ss_wake` and `sitesentry`.

Host-side tests: every suite of 9018 again and the new `stacksites`, all passing at `-O1` in one
run (24 counted suites, 6,577 checks; `chains` passed this time). No pure `-Os` module changed, so
the `-Os` run of 9018 was not repeated.
Commits are made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-20 (2026-12-04)

Branch `sitesentry`, built **from clean** with `make clean-app` then `make pkg VERSION_BUILD=9020`,
behind the build sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9020
(`docs/SITESENTRY.md` "The format that was not checked (9020)"): the SD driver waits for the card
during a format, writes taken on a retry are read back, every format is checked before it is done,
the card's errors in `sitesentry.sd`, and `stack_free` lists every task.

**Why from clean.** 9019 reported `us-v4.3.1-18`: its App held `us-v4.3.1-18`, `us-v4.3.1-19` and
`4.3.1.9018`, because the stack analysis compile (`-fcallgraph-info=su` with the build's own
response files) had overwritten the build's `.d` dependency files, so objects that include
`ss_version.h` and `version.h` were not rebuilt. The analysis now strips `-MMD -MP -MF`, and
`Custom/Services/SiteSentry/test/release_check.sh 9020 ne301_App.bin <packages>` passes on 9020
(one release name, `us-v4.3.1-20`; one app version, `4.3.1.9020`; build = 9000 + 20). It fails on
9019's binary.

**The web pages did not change**: the web package is still 1.5.0.9006 and need not be loaded again.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9020_pkg.bin` (load this) | 4170944 | `10d147d6f997a82694d42ee0d5fdc5f9d619bf99f21029680b22252ddde70a9b` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (unchanged pages, rebuilt) | 330833 | `af424281d864fa44a6a18712868e669cf365eca5718ce7d95ad08747f48f3995` |
| `ne301_App.bin` | 4168884 | `57f23b337c0c9eb2b83b0b64cb27f7f8725b217c81223378672f8cc39f52b0b5` |
| `ne301_Web.bin` | 329809 | `7115586a6e6f25e1583ce74026302ebe07bc59d336ac2829420226ac723e6f7a` |

The App is 7,632 bytes larger than 9019's (the check, the error report, and objects 9019 had
left stale) and may use 4,193,280 bytes, so **24,396 bytes (about 24 KB) are left**.
`Script/verify_ota_package.py` passes on the App package. The ELF is kept with the packages
(`ne301_App_9020.elf`).

**The stack budget** (`stack_budget.py` on a fresh `-fcallgraph-info=su` analysis copy): every
task's worst chain plus 1 KB fits; `ss_rec` 9,400 of 16,384 bytes (the format and its check:
`sd_format_card` 4,352), `ss_super` the tightest with 464 to spare.

Host-side tests: every suite of 9019 and the new `fmtbig` (the camera's format on sparse 128 GB
cards, and the check on good, dropping, failing, wrapping and damaged cards), all passing at `-O1`
(6,588 counted checks); the suites linking the files changed last (`cardfault`, `fmtbig`, `sdfmt`,
`super`) run again after the last change, and `sdfmt` (its module is built `-Os`) also at `-Os`.
Commits are made inside the image, with CamThink's commit hooks on.

## SiteSentry build: us-v4.3.1-21 (2026-12-04)

Branch `sitesentry`, built **from clean** with `make clean-app` then `make pkg VERSION_BUILD=9021`,
behind the build sandbox's proxy. No warnings (the App is built with `-Werror`). New in 9021
(`docs/SITESENTRY.md` "The low frame rate and the pinned QP (9021)" and "An upload to watch
replaces the last one (9021)"): the camera's frame wait no longer holds the camera lock, the rate
control gets real time, `sitesentry.video` has the camera's frame count and P and key frames
apart, `upload_recording` `replace`, 32 KB upload pieces and the upload's timing.
`Custom/Services/SiteSentry/test/release_check.sh 9021` passes (one release name,
`us-v4.3.1-21`; one app version, `4.3.1.9021`).

**The web pages did not change**: the web package is still 1.5.0.9006 and need not be loaded again.

| File | Bytes | sha256 |
|---|---|---|
| `ne301_App_signed_v4.3.1.9021_pkg.bin` (load this) | 4175584 | `cd6eb1a73526d21891ee056371e345241a4808d3c5ec60475678cdce43bf7728` |
| `ne301_Web_v1.5.0.9006_pkg.bin` (unchanged pages, rebuilt) | 330833 | `e33713d880a1b247eb3bac6be0f7dd4570ae6425c08cf217aa364e99dba66006` |
| `ne301_App.bin` | 4173524 | `359970057ce54da741552d8e1ab768ef31a813f7d935e5bebe407c8cbeb422fd` |
| `ne301_Web.bin` | 329809 | `81c1da7405468646e22ef5693b92eccf73eae77d912a9074d4b68c461c23eaa4` |

The App is 4,640 bytes larger than 9020's and may use 4,193,280 bytes, so **19,756 bytes (about
19 KB) are left**. `Script/verify_ota_package.py` passes on the App package. The ELF is kept with
the packages (`ne301_App_9021.elf`).

**The stack budget** (`stack_budget.py` on a fresh analysis copy): every task's worst chain plus
1 KB fits; `ss_recup` 9,280 of 16,384 bytes, `ss_super` the tightest with 464 to spare,
`webhook_push` 1,128.

Host-side tests: every suite of 9020, all passing at `-O1` (24 counted suites, 6,661 checks), with
new checks in `venc` (the rate control's clock, P and key frames, the camera's count) and `rec`
(the upload queue and `replace`) and a new `recsites` check; `venc` and `rec` (their modules are
built `-Os`) also at `-Os`. The camera lock change runs only on the camera.
Commits are made inside the image, with CamThink's commit hooks on.
