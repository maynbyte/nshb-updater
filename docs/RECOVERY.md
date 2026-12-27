# Offline & PC-Assisted Recovery Guide

NSHB Updater is designed so a verified copy of the previous executable survives power loss, crashes, or failed writes.

## 1. Automatic Startup Recovery (On Console)

Whenever NSHB Updater launches, it checks `sdmc:/config/nshb-updater/journal.json` **before** allowing any new update or restore:

- **Verified new file already in place:** Finishes the commit, cleans temporary staging files, keeps the verified backup under `backups/`, and clears the journal.
- **Original file still intact:** Cleans temporary staging files and clears the journal.
- **Target missing:** Restores the verified original executable from `staging/<tx_id>.old.nro` or `backups/`, re-hashes the restored file, and clears the journal.
- **Conflicting evidence:** Preserves **all** copies untouched, blocks all writes in the UI, and displays exact file paths for manual inspection.

## 2. Offline Rollback (In-App)

1. Open **NSHB Updater** (Wi-Fi is not required).
2. Press **R** to open the **History** tab.
3. Under **Verified Backups**, highlight the previous version and press **A**.
4. Review the exact destination path, version, and SHA-256 checksum.
5. Press **Right** to move focus from **Cancel** to **Confirm Restore**, then press **A**.

> **Important:** Rollback restores the `.nro` executable only. Any settings, databases, or files modified by a newer version of that homebrew app after you launched it may persist.

## 3. PC-Assisted Recovery (If NSHB Updater Cannot Launch)

Mount your microSD card on a PC (or via Hekate USB Mass Storage / FTP) and inspect:

```text
sdmc:/config/nshb-updater/
├── journal.json          # Active transaction record (if interrupted)
├── history.json          # Completed/failed transaction log
├── backups/
│   ├── index.json        # Maps each backup file to original_target_path & sha256
│   └── <app_id>_<tx>.nro # Verified previous executable copies
├── staging/              # Temporary downloaded / moved-aside files
└── corrupt/              # Unreadable JSON records preserved for inspection
```

### Manual Restoration Steps

1. Open `sdmc:/config/nshb-updater/backups/index.json` (or `journal.json` if an update was interrupted).
2. Locate the entry for the affected app and note:
   - `original_target_path` (for example, `sdmc:/switch/ftpd/ftpd.nro`)
   - `backup_file_path` (for example, `sdmc:/config/nshb-updater/backups/ftpd-pro_tx_....nro`)
   - `sha256`
3. Verify the backup file's SHA-256 checksum on your PC:
   - **Linux / WSL / macOS:** `sha256sum <backup_file_path>`
   - **Windows PowerShell:** `Get-FileHash <backup_file_path> -Algorithm SHA256`
4. Confirm the hash matches `sha256` from `index.json` / `journal.json`.
5. Copy (do not delete) the verified backup file over `original_target_path`.
6. Once verified, you may delete `sdmc:/config/nshb-updater/journal.json` and any leftover `.staged.nro` or `.old.nro` files inside `sdmc:/config/nshb-updater/staging/`.
7. Safely eject the SD card before booting the Switch.
