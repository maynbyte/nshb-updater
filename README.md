# NSHB Updater

**Safe, offline-first homebrew inventory, updater, and rollback manager for Nintendo Switch 1.**

> **Hardware Status:** Automated desktop tests (Milestones M1–M5) and cross-compilation checks are implemented. **No Nintendo Switch OLED hardware compatibility or live console update is claimed** until Milestone M6 hardware verification is recorded in [`docs/HARDWARE_RESULTS.md`](docs/HARDWARE_RESULTS.md).

## v0.1.2 changes

- Recover interrupted journal replacements and preserve conflicting evidence. See the [recovery guide](docs/RECOVERY.md) for temporary files and index errors.
- Keep three backups per app, variant and install path. Existing files survive repeated timestamps. Updates stop if the backup index cannot be read safely.
- Apply settings only after a successful save. Scroll long lists and release notes with Up/Down. During a download, B requests cancellation at a transfer checkpoint.
- Skip redundant inventory hashes for unambiguous metadata matches. Update and restore verification still hash actual files.

## What NSHB Updater Does

NSHB Updater helps players answer three questions before modifying any file on their SD card:

1. **Which homebrew apps are installed?** — Scans `sdmc:/switch/` read-only (loose and nested NROs), parses NRO/ASET/NACP headers with strict bounds validation, groups duplicates without hiding copies, and excludes itself and its own data directories. Read-only inventory continues to work even if writes are locked for manual recovery.
2. **Which have a newer release?** — Only checks GitHub when you explicitly press **X**. Queries public catalog repositories (`GET /repos/{owner}/{repo}/releases/latest`) once per unique repo, caches responses with ETag conditional requests (6-hour default), enforces freshness across reloads and before delayed installs (rejecting expired, stale, rate-limited, missing, or future/clock-rollback metadata), respects rate limits, and never uploads your SD inventory, paths, or console identifiers.
3. **Can I restore the previous executable if an update fails?** — Every confirmed single-file update verifies expected SHA-256, NRO structure, and catalog identity/variant, creates an independent verified backup under `sdmc:/config/nshb-updater/backups/`, writes a recovery journal before every filesystem change, preserves recovery copies and journals if a restore or rollback fails, keeps unresolved/corrupt recovery states blocked across restarts via `recovery_required.json`, and restores previous executables completely offline from **History** (independent of cache freshness or pilot opt-in).

## Screens & Controller Bindings

- **Installed** — Browse installed NROs, local versions, statuses, experimental pilot markers, duplicate markers, and SD paths.
- **Updates** — Eligible updates listed first with source repo, release tag, download size, and last successful check time.
- **Review** — Exact destination path, installed vs proposed versions, selected variant, publisher URL, plain-text release notes, and free space check. **Defaults to Cancel.**
- **Progress** — Separate stages for Download, Verification, Backup, Replacement, and Final Verification. Allows **B: Cancel** while the live app is untouched and defers cancellation during replacement.
- **History** — Transaction outcomes, actionable errors, and offline verified backup **Restore** preview.
- **Settings** — Configure cache lifetime, explicitly opt in to experimental pilot candidate updates (disabled/read-only by default; legacy v0.1.0 settings require one explicit opt-in while preserving other preferences), and undo ignored apps or skipped releases.

| Control | Action |
| --- | --- |
| D-Pad / Left Stick | Move focus / scroll |
| `A` | Open / confirm |
| `B` | Back / cancel (when live app untouched) |
| `X` | Check GitHub for updates (or skip release in Review) |
| `Y` | Cycle filter (or ignore app in Review) |
| `L` / `R` | Switch tabs |
| `+` | Exit (only at safe stopping points) |

## Suggested Installation Path

```text
sdmc:/switch/NSHB-Updater/NSHB-Updater.nro
```

Mutable data, cache, history, recovery journal, staging files, and verified backups are stored under:

```text
sdmc:/config/nshb-updater/
```

## Quick Build & Test

### Desktop Tests (Ubuntu / WSL / Linux)

```bash
cmake -S . -B build-desktop -DCMAKE_BUILD_TYPE=Debug
cmake --build build-desktop -j$(nproc)
ctest --test-dir build-desktop --output-on-failure
```

### Nintendo Switch NRO Cross-Build

See [`docs/SETUP_WSL.md`](docs/SETUP_WSL.md) for exact WSL Ubuntu + devkitPro setup and build steps.

```bash
make -j$(nproc)
# Produces NSHB-Updater.nro
```

## Documentation

- [`NSHB-Updater-PLAN.md`](NSHB-Updater-PLAN.md) — Full development plan and milestone specification
- [`docs/SETUP_WSL.md`](docs/SETUP_WSL.md) — WSL Ubuntu + devkitPro setup and build instructions
- [`docs/RECOVERY.md`](docs/RECOVERY.md) — Offline and PC-assisted SD card recovery guide
- [`docs/CATALOG_GUIDE.md`](docs/CATALOG_GUIDE.md) — Bundled catalog schema and verification rules
- [`docs/HARDWARE_RESULTS.md`](docs/HARDWARE_RESULTS.md) — Switch OLED Milestone M6 hardware test log
- [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) — Dependency versions and third-party notices
