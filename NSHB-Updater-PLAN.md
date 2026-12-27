# NSHB Updater

**Development plan · Nintendo Switch 1 · Proposed repository `nshb-updater`**

NSHB Updater helps players answer three questions before changing anything on their SD card. Which homebrew apps are installed? Which have a newer release? Can I restore the previous executable if the update fails?

**First usable release — v0.1.0.** Scan installed apps offline, check supported projects on GitHub when requested, update one approved standalone NRO at a time and restore the previous executable offline. Target a Switch OLED running an existing homebrew launcher. Keep the app usable with just a controller.

**First development target — a read-only inventory.** Build and test this before adding network access or changing any installed file. This document is a plan. No hardware compatibility or successful update is claimed.

## 1. What the player sees

Open NSHB Updater from Sphaira or hbmenu. The first screen shows installed apps immediately as the scan progresses. A summary separates available updates, apps needing review and unsupported entries. An offline scan never reports an unchecked app as current.

| Screen | Main actions |
| --- | --- |
| Installed | Browse name, local version, status and path. Group duplicates without hiding either copy. |
| Updates | Show eligible updates first. Display the last successful check, source repository, release tag and download size. |
| Review | Show the exact file to be replaced, installed and proposed versions, selected build, publisher link, release notes and required free space. Default to Cancel. |
| Progress | Show download, verification, backup, replacement and final verification separately. Offer Cancel while the live app is untouched. |
| History | Show outcomes and actionable errors. Choose a verified backup, preview the destination and confirm Restore. |
| Settings | Set the cache lifetime, ignore an app or skip one release. Provide a way to undo both choices. |

**Controls** — D-pad or left stick moves focus. A opens or confirms. B backs out. X checks for updates. Y switches filters. L/R changes tabs. + exits when file operations have reached a safe stopping point. Keep a visible focus outline, text labels alongside status colors and a persistent button legend. Test handheld and docked readability.

**Example** — A player has two FTPD variants. Opening the standard build must show only its matching asset. After a successful update, the Classic executable and both apps’ settings must remain byte-for-byte unchanged. If the player dislikes the release, History can restore the former standard executable without Wi-Fi.

## 2. Scope and support policy

| Release | Included |
| --- | --- |
| v0.1.0 | Installed standalone Switch 1 NROs in a small reviewed catalog. Manual checks, individual updates, a local history and offline rollback. |
| v0.2 candidate | Selected ZIP layouts with exact file manifests, protected configuration paths and recovery for the whole package. Add a queue only after single-app recovery tests pass. |
| Later | Optional PC-assisted offline imports, an authenticated catalog update mechanism and self-update through a separate helper. Assess each independently. |

Keep firmware, Atmosphère, bootloaders, system modules, overlays, games and save data outside the first release. Leave the active launcher, NSHB Updater itself and packages known to be managed by another installer untouched. Where package ownership is unclear, ask the player to verify the source and leave installation disabled until ownership is resolved. Never silently remove a duplicate.

### Pilot catalog

These are **test candidates**, not a compatibility list. The examples below reflect specific release records. Recheck the upstream project before enabling a rule. Require one tested update and one verified restore per supported variant.

| Project | Rule to test | Expected result |
| --- | --- | --- |
| [FTPD](https://github.com/mtheall/ftpd/releases/tag/v3.2.1) | Separate `ftpd.nro` and `ftpd-classic.nro` even though they share a repository. | Never switch variants. Use a numeric version comparison only after confirming local metadata. |
| [JKSV](https://github.com/J-D-K/JKSV/releases) | Test `JKSV.nro` with a date tag such as `12/02/2025`. | Compare dates only when local and remote formats are established. Never touch the player’s save backups. |
| [Moonlight Switch](https://github.com/XITRIX/Moonlight-Switch/releases) | Check for multiple platform builds and renamed local files. | Offer only a uniquely identified Switch 1 asset. Otherwise show Review. |
| [Sphaira](https://github.com/NaGaa95/sphaira/releases) | Recognize the launcher and ZIP distribution. | Show information only. Never replace the launcher in v0.1.0. |

Ship the first release with at least one verified third-party variant. If none passes, label the build a read-only preview.

## 3. How detection and updates work

### Local scan

1. Read `sdmc:/switch/` and its app folders, including both loose NRO files and folder-based installations. Exclude the updater’s own data, staging and backup locations. Bound scan depth, number of entries and metadata sizes. Report incomplete scans.
2. Read NRO headers and the optional asset section. Validate lengths and offsets against file size before reading the embedded NACP title, author and display version. Never execute an app to detect it.
3. Preserve the original path and version text. Use a case-insensitive comparison key for SD paths and reject aliases or collisions. Missing metadata yields **Unknown version**. Invalid files are visible but ineligible.
4. Match against the bundled catalog by filename, expected identity, allowed location and variant. A known file digest can identify a reviewed build. A title or filename alone is insufficient. Treat forks, patched builds, conflicting evidence and ambiguous duplicates as **Needs review**. Do not guess a repository from a name.

### Release checks

- Check only after the player requests it. Send requests for recognized public repositories. Never upload the SD inventory, personal paths, console identifiers or save data. Explain that GitHub can see which projects are requested.
- Request `GET /repos/{owner}/{repo}/releases/latest` once per unique repository. Use a descriptive User-Agent, a supported API version and verified HTTPS. Exclude drafts and prereleases. Never embed a GitHub token.
- Cache the last good response and timestamp. Start with a six-hour cache and allow manual refresh. Use conditional requests when available. Respect rate-limit headers and retry delays. A failed request leaves an explicit stale or failed status.
- Match one exact reviewed asset for the app, variant and platform. Reject source archives, ambiguous matches and unexpected packaging. Treat release text as plain text. Never use remote filenames or tags to construct destination paths.
- Compare versions using the catalog’s declared format. Compare numeric segments as numbers, so 1.10.0 follows 1.9.0. Parse validated dates using the project’s documented order. If the local version is newer, never downgrade automatically. If ordering is uncertain, show both values for review.
- Keep **New release found** separate from **Ready to install**. Show a reason when installation is blocked. A release’s availability alone cannot establish compatibility with a particular console.

### Catalog and local records

| Record | Required fields |
| --- | --- |
| Bundled catalog entry | Stable app ID and variant, owner/repository, Switch generation, allowed location and identity checks, version parser, exact asset rule, package type, size limit and support status |
| Installed entry | App ID when known, original path, raw version, identity evidence, ownership, local file size and scan result |
| Cached release | Repository and release IDs, tag, asset ID, exact name, size, expected SHA-256, check time and ETag if supplied |
| Transaction | Local transaction ID, target, old and new hashes, backup and staged paths, phase, outcome and time |

Keep the catalog under source control and bundle it into the executable. Store mutable records under `sdmc:/config/nshb-updater/` in separate settings, cache, history, journal and backup locations. Use versioned schemas and preserve unreadable records for recovery. Do not treat a history entry as proof of the current file’s identity.

## 4. Replacement and recovery

**Rule for v0.1.0** — Only an explicitly confirmed, verified single-file update may change an existing app. The updater never writes a destination supplied by release metadata.

1. **Preflight.** Confirm one eligible target, a different running executable, writable storage and enough free space for staging, the old file’s backup, recovery records and a reserve. Bind approval to the target hash, release ID, asset ID and expected digest. If anything changes, return to Review.
2. **Download.** Stream into a unique temporary file on the same SD volume. Enforce timeouts, a size ceiling and a limited chain of approved HTTPS redirects. Verify the certificate and hostname on each connection. Never disable TLS checks to work around a device error.
3. **Verify.** Require an expected SHA-256 from the authenticated release metadata or a reviewed pinned value. Compare size and digest, validate NRO structure and check identity, variant and version against the rule. Missing or mismatched evidence blocks installation. A matching hash detects corruption or substitution relative to that metadata. It cannot establish the publisher’s build is safe.
4. **Back up.** Recheck the target hash. Write and verify an independent copy of the current NRO before moving it. Preserve the last known good backup until the transaction succeeds. Use a journal with tested flush and close behavior before each filesystem change.
5. **Replace.** Move the old file to a unique recovery path, then rename the staged file into the exact original path. Do not assume two renames form one atomic transaction. Defer cancellation during these steps. Reopen and hash the installed file before committing success.
6. **Recover.** On startup, resolve any unfinished journal before allowing another update. Inspect actual files and hashes. If the verified new file is present, finish the commit. If the original is intact, keep it. If the destination is absent, restore a verified original. If evidence conflicts, preserve all copies, block writes and show exact manual recovery paths.
7. **Restore.** Show the previous version, destination and backup date. Verify the backup and current target again. Use the same journaled process for a confirmed restore. Keep at least one verified previous version per app and never prune an active recovery copy.

Rollback covers the executable only. Explain that changes a newer app makes to its own settings or data after launch may persist. Document PC-assisted recovery in the README in case the updater itself cannot launch.

## 5. Engineering plan

**Recommended stack** — C++17, devkitPro/devkitA64, libnx and Make for the Switch target. Use a simple libnx console for the first scan, then SDL2 for the controller interface. Evaluate the Switch ports of libcurl, a maintained SHA-256 implementation and a JSON library in a small build test. Verify the certificate bundle and real SD file behavior early. Use VS Code with WSL Ubuntu for local development.

The native stack makes NRO parsing, streamed downloads and SD recovery the first things to validate. Keep the platform-independent logic buildable with a desktop C++ compiler so most failure cases can run without a console.

| Repository path | Responsibility |
| --- | --- |
| `source/core/` | Inventory, catalog matching, versions, eligibility and recovery decisions |
| `source/platform/` | libnx, controller input, SD operations, clocks and HTTP adapters |
| `source/ui/` | Screens, navigation, progress and confirmation |
| `romfs/catalog.json` | Reviewed mappings bundled with the application |
| `tests/fixtures/` | Synthetic metadata, stub release responses and disposable SD layouts |
| `tests/` | Desktop tests, fault injection and catalog checks |
| `docs/` | Hardware results, recovery instructions and catalog contribution guide |
| `.github/workflows/` | Desktop checks and Switch cross-build |

## 6. Codex milestones

Complete one milestone at a time. Keep hardware results separate from automated checks.

| ID | Deliverable | Acceptance test |
| --- | --- | --- |
| M1 | Read-only scanner and bootable NRO | A fixture with valid, corrupt, duplicate and missing-version entries is classified correctly. No network requests or writes to the scanned tree. |
| M2 | Catalog matching and release comparison | Offline fixtures cover FTPD variants, dates, numeric versions, unknown builds, wrong platforms and missing assets. All uncertain matches remain blocked. |
| M3 | Manual online check and review UI | Test HTTPS on the console. Simulate offline mode, expired certificates, rate limits and missing releases. Cached data remains labeled. No app is replaced. |
| M4 | Download and backup in a disposable test directory | A wrong digest, short download, insufficient space or failed backup leaves the old file unchanged. Cancel removes only the updater’s temporary data. |
| M5 | Journaled replacement and rollback | Interrupt the test after every file operation and restart. A verified copy survives each case. Restore the original bytes offline. |
| M6 | Switch OLED pilot and GitHub release | Test on a spare SD setup with a disposable app first, then an eligible pilot. Confirm launch, update, restore, reconnect and suspend/resume. Publish only tested support claims. |

### GitHub workflow

Use `nshb-updater` as the proposed repository name. Keep this document in the repository root. Track the Makefile, source, catalog, fixtures, setup guide, dependency versions and third-party notices. Keep private SD snapshots, keys, tokens, generated NROs and local logs out of Git.

On pull requests, validate the catalog, run desktop tests and cross-compile with a pinned toolchain. Upload the NRO as a build artifact. For a reviewed tag, attach `NSHB-Updater.nro`, its SHA-256 checksum, the tested app list and release notes. Suggested installation path is `sdmc:/switch/NSHB-Updater/NSHB-Updater.nro`. Record the firmware, Atmosphère version, launcher and launch mode used for each hardware test.

## 7. First prompt for Codex

> Read NSHB-Updater-PLAN.md, any AGENTS.md instructions and the current repository. Implement M1 only for NSHB Updater. Use C++17, devkitA64 and libnx. Build a read-only Switch 1 NRO inventory with a simple controller interface and a desktop fixture test suite. Support loose and nested NROs, validate all binary offsets, handle missing versions, highlight duplicates and skip the updater itself. Do not contact GitHub from the app, download updates or modify scanned files. Document the exact setup and build steps for WSL Ubuntu. Run the desktop tests and Switch build where available. Report changed files, test results, the NRO output path, concrete blockers and pending device tests. Leave commits, pushes and releases to me.

## Technical references

- [Switchbrew examples](https://github.com/switchbrew/switch-examples) · [NRO headers](https://switchbrew.github.io/libnx/nro_8h_source.html) · [NACP fields](https://switchbrew.github.io/libnx/structNacpStruct.html)
- [GitHub release metadata and assets](https://docs.github.com/en/rest/releases/releases) · [REST API best practices](https://docs.github.com/en/rest/using-the-rest-api/best-practices-for-using-the-rest-api) · [Rate limits](https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api)
- [libcurl certificate verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYPEER.html) · [Hostname verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYHOST.html)
