# Bundled Catalog Schema & Contribution Guide

`romfs/catalog.json` is kept under version control and bundled directly into `NSHB-Updater.nro` RomFS. NSHB Updater never guesses a repository from a filename or title alone.

## Required Fields (Schema v1)

| Field | Description |
| --- | --- |
| `app_id` | Stable unique identifier (e.g. `ftpd-pro`, `ftpd-classic`, `jksv`). |
| `variant` | Variant label separating distinct builds in the same repo (e.g. `standard` vs `classic`). |
| `display_name` | Human-readable name displayed in the UI. |
| `owner`, `repo` | Public GitHub repository queried via `GET /repos/{owner}/{repo}/releases/latest`. |
| `switch_generation` | Must be `"switch1"` in v0.1.0. |
| `allowed_locations` | Allowed case-insensitive relative paths under `sdmc:/` (e.g. `switch/ftpd/ftpd.nro`). |
| `expected_filenames` | Exact allowed `.nro` basenames (case-insensitive). |
| `identity_checks` | NACP `expected_titles`, `expected_authors`, `required_title_tokens`, `forbidden_title_tokens`, and optional reviewed `known_sha256` digests. |
| `version_format` | One of `numeric`, `date_mdy`, `date_ymd`, `date_dmy`. |
| `asset_rule` | `exact_name` (exact case-sensitive GitHub asset filename), `package_type` (`nro` or `zip`), and `platform` (`switch1`). |
| `max_size_bytes` | Hard download ceiling in bytes. |
| `support_status` | `supported`, `pilot_candidate`, `info_only`, `self_excluded`, or `unsupported`. |
| `allow_update_in_v01` | Must be `false` for non-NRO packages, `info_only`, and `self_excluded` entries. |
| `protected_paths` | User data/config paths that NSHB Updater must never touch. |
| `pinned_release_digests` | Optional map of release tag -> 64-hex lowercase SHA-256 fallback when upstream lacks GitHub's native asset `digest` field. |

## Verification Policy

1. Recheck the upstream GitHub project's latest release, NACP title/author, version format, and asset names before opening a PR.
2. Separate variants explicitly (such as `ftpd.nro` vs `ftpd-classic.nro`) using `required_title_tokens` and `forbidden_title_tokens` so variants can never cross-replace.
3. Keep launchers (`sphaira`, `hbmenu`), `NSHB-Updater` itself, firmware, Atmosphère, bootloaders, overlays, and sysmodules non-replaceable (`info_only` or `self_excluded`).
4. Mark newly added entries as `pilot_candidate` until **one tested update and one verified offline restore** have been recorded on real Switch 1 hardware in [`HARDWARE_RESULTS.md`](HARDWARE_RESULTS.md).
5. Run `ctest --test-dir build-desktop -R test_catalog_validator` to validate schema compliance before submitting.
