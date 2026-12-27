# Test Fixtures

These static JSON files model real GitHub `GET /repos/{owner}/{repo}/releases/latest` responses for offline deterministic testing in `tests/`:

- `github_ftpd_v3.2.1.json`: `mtheall/ftpd` v3.2.1 (contains both `ftpd.nro` and `ftpd-classic.nro` plus non-Switch `.3dsx` builds)
- `github_jksv_20251202.json`: `J-D-K/JKSV` `12/02/2025` (MM/DD/YYYY date tag format)
- `github_moonlight_v1.5.0.json`: `XITRIX/Moonlight-Switch` `v1.5.0` (multi-platform release with `.elf`, `.apk`, `.zip`, and `Moonlight-Switch.nro`)
- `github_sphaira_1.1.6.json`: `ITotalJustice/sphaira` `1.1.6` (ZIP launcher distribution, info-only in v0.1.0)

Synthetic NRO/ASET/NACP binaries and disposable SD directory trees are generated on the fly in `/tmp/` by `tests/test_helpers.cpp` and cleaned up automatically.
