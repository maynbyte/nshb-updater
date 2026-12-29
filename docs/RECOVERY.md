# Offline & PC-Assisted Recovery Guide

NSHB Updater is designed so a verified copy of the previous executable survives power loss, crashes, or failed writes.

## 1. Automatic Startup Recovery (On Console)

Whenever NSHB Updater launches, it checks for an unresolved recovery lock (`sdmc:/config/nshb-updater/recovery_required.json`) and any active transaction journal (`sdmc:/config/nshb-updater/journal.json`) **before** enabling updates, restores, or backup pruning. Read-only inventory browsing remains available even while writes are blocked.

- **Unresolved recovery lock (`recovery_required.json`) present:** Blocks all updates, restores, and backup pruning across **every** restart until you follow the manual resolution procedure below. NSHB Updater never automatically unlocks after a corrupt or unresolved journal.
- **Corrupt, unreadable, truncated, or incompatible `journal.json`:** Copies the invalid journal under `corrupt/` (when readable) and writes `recovery_required.json` before clearing `journal.json`. If `recovery_required.json` cannot be written (for example, full or read-only SD), `journal.json` is kept in place so subsequent launches remain blocked.
- **Verified new file already in place:** Finishes the commit, verifies temporary staging/recovery cleanup and journal removal, keeps the verified backup under `backups/`, and unlocks only after cleanup succeeds.
- **Original file still intact (or absent-target restore interrupted before install):** Cleans temporary staging files, verifies journal removal, and unlocks cleanly.
- **Target missing after moving the live executable:** Restores the verified original executable from `staging/<tx_id>.old.nro` / `staging/<tx_id>.restore_old.nro` (or a hash-matching `backups/` copy for updates), re-hashes the restored target before cleanup, and clears the journal only after verification and cleanup succeed.
- **Failed offline restore + failed rollback:** Preserves the newer live executable recovery copy (`staging/<tx_id>.restore_old.nro`), the older permanent backup under `backups/`, the staged copy, and `journal.json`, blocks further mutations, and shows exact recovery paths. If final verification fails on a target, NSHB Updater moves the suspect target aside instead of deleting the only copy.
- **Conflicting evidence or interrupted cleanup:** Preserves **all** copies untouched, keeps writes blocked across restarts, and displays exact file paths for manual inspection.

### Temporary files and backup index errors

A lone, complete `journal.json.tmp` can remain after an interrupted SD card rename. On restart, the updater validates it, moves it back to `journal.json`, and follows normal recovery. If both files exist, the temporary record is incomplete, or the rename fails, the updater preserves the evidence and blocks updates, restores and pruning. Retry on a readable, writable card before manual intervention.

An unreadable or invalid backup index, duplicate file references, or an unfinished `backups/index.json.tmp` stops new updates. Copy the updater data directory to a PC before inspection. For a transient read error, try restarting. For interrupted index writes, compare both index files against the actual backup paths and hashes. Only restore a known good index when you have verified its records. Keep every unmatched backup and both original index files in the PC copy. Never reset the index to an empty list to dismiss an error.

The default retention limit is three backups per app, variant and normalized installation path. A clock reset cannot authorize reusing an existing backup filename. A failed prune can leave extra files on the card.

## 2. Offline Rollback (In-App)

Offline rollback is independent of Wi-Fi, release cache freshness, and experimental pilot update opt-in settings.

1. Open **NSHB Updater** (Wi-Fi is not required).
2. Press **R** to open the **History** tab.
3. Under **Verified Backups**, highlight the previous version and press **A**.
4. Review the exact destination path, version, and SHA-256 checksum.
5. Press **Right** to move focus from **Cancel** to **Confirm Restore**, then press **A**.

> **Important:** Rollback restores the `.nro` executable only. Any settings, databases, or files modified by a newer version of that homebrew app after you launched it may persist.

## 3. PC-Assisted Recovery & Manual Unlock Procedure

If NSHB Updater blocks writes (`recovery_required.json` or unresolved `journal.json`) or cannot launch, mount your microSD card on a PC (or via Hekate USB Mass Storage / FTP) and inspect:

```text
sdmc:/config/nshb-updater/
├── recovery_required.json # Durable unresolved recovery lock (blocks writes across restarts)
├── journal.json           # Active transaction record (if interrupted or lock could not be written)
├── history.json           # Completed/failed transaction log
├── backups/
│   ├── index.json         # Maps each backup file to original_target_path & sha256
│   └── <app_id>_<tx>.nro  # Verified previous executable copies
├── staging/               # Temporary staged, moved-aside (.old.nro / .restore_old.nro), or suspect copies
└── corrupt/               # Unreadable/invalid JSON records preserved for inspection
```

### Manual Restoration & Unlock Steps

1. Copy the complete updater data directory to a PC. Inspect any `journal.json.tmp` alongside the active journal. Open `sdmc:/config/nshb-updater/recovery_required.json` (if present), `journal.json` (if present), any preserved file under `corrupt/`, and `backups/index.json`.
2. Locate the affected app entry and note:
   - `original_target_path` / `target_path` (for example, `sdmc:/switch/ftpd/ftpd.nro`)
   - `backup_file_path` (for example, `sdmc:/config/nshb-updater/backups/ftpd-pro_tx_....nro`)
   - `recovery_old_path` inside `staging/` (for an interrupted restore, this holds the newer executable that was moved aside before restore!)
   - Expected `sha256` (`old_sha256` or `new_sha256` / backup `sha256`)
3. Verify the target file and candidate recovery/backup file SHA-256 checksums on your PC:
   - **Linux / WSL / macOS:** `sha256sum <file_path>`
   - **Windows PowerShell:** `Get-FileHash <file_path> -Algorithm SHA256`
4. Confirm the file you want at `original_target_path` matches its expected SHA-256. If needed, **copy** (do not delete) the verified backup or recovery file over `original_target_path` and re-hash `original_target_path`.
5. Only after confirming `original_target_path` has the verified executable bytes:
   - If two journals exist, verify each affected target first. Archive any `journal.json.tmp` off the card after verification.
   - Delete `sdmc:/config/nshb-updater/recovery_required.json` (if present).
   - Delete `sdmc:/config/nshb-updater/journal.json` (if present).
   - Optionally delete leftover `.staged.nro`, `.old.nro`, `.restore_staged.nro`, `.restore_old.nro`, or `.suspect.nro` files inside `sdmc:/config/nshb-updater/staging/`.
   - Keep `backups/` intact so future offline rollbacks remain available.
6. Safely eject the SD card before booting the Switch. On the next launch, NSHB Updater will see no recovery lock or active journal and re-enable writes.

## 4. Platform Sync & Rename Caveats (Switch FAT32/exFAT vs Desktop POSIX)

- On desktop Linux/POSIX, `write_file_atomic_sync` flushes file data with `fsync`, renames atomically over an existing file, and best-effort syncs the parent directory.
- On Nintendo Switch (`libnx` `fsdev` over Horizon OS FAT32/exFAT), `rename()` fails if the destination already exists, so replacing an existing file uses `unlink` followed by `rename` (creating a brief non-atomic window if power is lost between the two calls), and directory `fsync` is not supported. File `fsync` flushes file contents where supported and ignores `EINVAL`/`ENOSYS`.
- Exact Switch SD power-loss and rename durability remain **pending physical hardware verification** on spare FAT32/exFAT media in [`docs/HARDWARE_RESULTS.md`](HARDWARE_RESULTS.md). Do not test deliberate power cuts on a daily-use SD card.
