# Hardware Verification Results (Milestone M6)

> **Current Status:** Pending physical Nintendo Switch OLED testing. No hardware compatibility or live console update is claimed yet.

Keep hardware test records separate from automated desktop CI checks. Record the exact **Horizon OS firmware**, **Atmosphère version**, **homebrew launcher**, and **launch mode** (applet vs title override / full RAM) for every test run on a spare SD card setup.

## Test Environment Log

| Date | Console Model | Horizon OS | Atmosphère | Launcher | Launch Mode | Build / Commit |
| --- | --- | --- | --- | --- | --- | --- |
| _TBD_ | Switch OLED | _TBD_ | _TBD_ | Sphaira / hbmenu | Title Override (Full RAM) | _TBD_ |

## Pilot App Verification Matrix

Each variant requires **one tested single-file update** and **one verified offline restore** before changing `support_status` from `pilot_candidate` to `supported`.

| App ID | Variant | Asset | Launch & Scan | Online Check (TLS) | Single-File Update | Offline Restore | Suspend / Resume | Notes |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `ftpd-pro` | `standard` | `ftpd.nro` | Pending | Pending | Pending | Pending | Pending | Verify `ftpd-classic.nro` and `sdmc:/config/ftpd/` remain unchanged |
| `ftpd-classic` | `classic` | `ftpd-classic.nro` | Pending | Pending | Pending | Pending | Pending | Verify `ftpd.nro` remains unchanged |
| `jksv` | `default` | `JKSV.nro` | Pending | Pending | Pending | Pending | Pending | Verify `sdmc:/JKSV/` save backups untouched |
| `moonlight-switch` | `switch1` | `Moonlight-Switch.nro` | Pending | Pending | Pending | Pending | Pending | Verify multi-platform release selects only `.nro` |
| `sphaira` | `launcher` | `sphaira.zip` | Pending | Pending | N/A (`info_only`) | N/A | Pending | Must remain read-only / info-only |

## Pre-Release Checklist (v0.1.0 / v0.1.1 Recovery Stability)

- [ ] Tested on spare SD card with a disposable test NRO first.
- [ ] Handheld (720p) and Docked (1080p) readability verified, including experimental pilot labels and recovery block notices.
- [ ] Verified experimental pilot candidate updates default to disabled (read-only) on fresh install and require explicit opt-in in Settings.
- [ ] Verified stale, expired, or offline-failed release cache metadata is rejected before install while offline restore remains available.
- [ ] HTTPS certificate verification tested on live Wi-Fi (and verified rejection on invalid/expired certs).
- [ ] Wi-Fi disconnect / reconnect and Switch sleep / wake (suspend/resume) verified cleanly.
- [ ] Interrupted update and interrupted offline restore startup recovery verified on real FAT32 SD storage (confirming `libnx` `fsdev` `fsync` and `unlink`+`rename` behavior).
- [ ] Unresolved corrupt journal + `recovery_required.json` lock verified to stay blocked across console relaunch while read-only inventory remains usable, and unlocks cleanly after following `docs/RECOVERY.md`.
- [ ] At least one pilot third-party variant passed update + offline restore (otherwise label release a read-only preview).
