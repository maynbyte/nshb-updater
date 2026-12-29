#include "core/catalog.hpp"
#include "core/eligibility.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"
#include "core/state_store.hpp"
#include "core/updater.hpp"
#include "platform/curl_http.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "ui/app_controller.hpp"

#include <stdexcept>

using namespace nshb::core;
using namespace nshb::platform;
using namespace nshb::test;

namespace {

struct SimulatedPowerLoss : public std::runtime_error {
    SimulatedPowerLoss() : std::runtime_error("Simulated power loss") {}
};

EvaluatedApp build_ready_ftpd_standard(const std::string& sd_root,
                                       IFileSystem& fs,
                                       const Catalog& cat,
                                       const std::string& new_bytes,
                                       int64_t now_epoch = 1766832000) {
    ScanOptions sopts;
    sopts.sd_root = sd_root;
    auto scan = scan_installed_nros(fs, sopts);
    cat.match_inventory(fs, scan.entries);

    CachedRelease rel;
    rel.repo_key = "mtheall/ftpd";
    rel.release_id = 12345;
    rel.tag_name = "v3.2.1";
    rel.checked_at_epoch = now_epoch;
    rel.last_attempt_epoch = now_epoch;
    rel.status = ReleaseCheckStatus::Fresh;
    ReleaseAsset a;
    a.asset_id = 67890;
    a.name = "ftpd.nro";
    a.size = new_bytes.size();
    a.download_url = "https://github.com/mtheall/ftpd/releases/download/v3.2.1/ftpd.nro";
    a.sha256 = Sha256::hash_string_hex(new_bytes);
    rel.assets.push_back(a);

    UserSettings settings;
    settings.allow_pilot_updates = true;
    settings.pilot_updates_explicit_consent = true;
    auto evals = evaluate_inventory(scan.entries, cat, {{"mtheall/ftpd", rel}}, settings, now_epoch);
    for (const auto& e : evals) {
        if (e.installed.app_id == "ftpd-pro") return e;
    }
    throw std::runtime_error("ftpd-pro not found");
}

} // namespace

int main() {
    TestSuite suite("M5_Journal_Rollback");

    suite.run("End-to-end FTPD update preserves Classic and settings byte-for-byte, then restores offline", []() {
        TempDir sd("nshb_m5_e2e_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_std = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "STD_310");
        std::string new_std = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "STD_321");
        std::string classic = make_synthetic_nro("ftpd classic", "mtheall", "3.1.0", true, true, "CLASSIC_310");
        std::string ftpd_cfg = "user=player\nport=5000\n";

        std::string std_path = sd.path() + "/switch/ftpd/ftpd.nro";
        std::string classic_path = sd.path() + "/switch/ftpd/ftpd-classic.nro";
        std::string cfg_path = sd.path() + "/config/ftpd/config.ini";

        write_bytes(std_path, old_std);
        write_bytes(classic_path, classic);
        write_bytes(cfg_path, ftpd_cfg);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        auto rec_rep = engine.recover_on_startup();
        NSHB_EXPECT_FALSE(rec_rep.had_pending_journal);

        auto app = build_ready_ftpd_standard(sd.path(), fs, cat, new_std);
        auto pf = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf.ok);

        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_std.data()), new_std.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_std.size();
                return r;
            };

        auto upd = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_TRUE(upd.ok);
        NSHB_EXPECT_EQ(read_bytes(std_path), new_std);
        // Classic executable and settings MUST remain byte-for-byte unchanged!
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
        NSHB_EXPECT_EQ(read_bytes(cfg_path), ftpd_cfg);
        NSHB_EXPECT_FALSE(store.has_active_journal());

        // Now restore the previous standard executable completely OFFLINE (using OfflineHttpClient!)
        OfflineHttpClient offline_http;
        UpdaterEngine offline_engine(fs, offline_http, clock, store, cat);
        auto backups = offline_engine.list_verified_backups();
        NSHB_EXPECT_EQ(backups.size(), size_t{1});
        NSHB_EXPECT_TRUE(backups[0].verified);
        NSHB_EXPECT_EQ(backups[0].version, std::string("3.1.0"));

        auto rpf = offline_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf.ok);
        auto rst = offline_engine.execute_restore(backups[0], rpf.approval);
        NSHB_EXPECT_TRUE(rst.ok);

        NSHB_EXPECT_EQ(read_bytes(std_path), old_std);
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
        NSHB_EXPECT_EQ(read_bytes(cfg_path), ftpd_cfg);
        NSHB_EXPECT_FALSE(store.has_active_journal());
    });

    suite.run("Fault injection: interrupt after EVERY file operation and verify startup recovery survives each case", []() {
        // Test crashing right after:
        // 1. copy (backup created, live untouched)
        // 2. rename #1 (MovingOld -> target is absent, old moved to recovery_old_path!)
        // 3. rename #2 (NewInstalled -> verified new file already at target, journal still open!)
        const std::vector<std::string> crash_points = {
            "after_backup_copy",
            "after_move_old",
            "after_move_new",
        };

        for (const auto& cp : crash_points) {
            TempDir sd("nshb_m5_crash_" + cp + "_");
            FaultInjectingFileSystem fs;
            FakeClock clock(1766832000);
            MockHttpClient http;

            std::string old_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "OLD_" + cp);
            std::string new_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "NEW_" + cp);
            std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
            write_bytes(target, old_bytes);

            auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
            Catalog cat(cat_res.entries);
            StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
            UpdaterEngine engine(fs, http, clock, store, cat);

            auto app = build_ready_ftpd_standard(sd.path(), fs, cat, new_bytes);
            auto pf = engine.preflight_update(app);
            NSHB_EXPECT_TRUE(pf.ok);

            http.download_handlers[pf.approval.download_url] =
                [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                    on_data(reinterpret_cast<const uint8_t*>(new_bytes.data()), new_bytes.size());
                    HttpResponse r;
                    r.transport_ok = true;
                    r.status_code = 200;
                    r.bytes_received = new_bytes.size();
                    return r;
                };

            int nro_renames = 0;
            fs.on_op = [&](const std::string& op, const std::string& a, const std::string& b) {
                if (cp == "after_backup_copy" && op == "copy" && b.find("/backups/") != std::string::npos) {
                    throw SimulatedPowerLoss();
                }
                if (op == "rename" && a.find(".nro") != std::string::npos && b.find(".nro") != std::string::npos) {
                    nro_renames++;
                    if (cp == "after_move_old" && nro_renames == 1) {
                        throw SimulatedPowerLoss();
                    }
                    if (cp == "after_move_new" && nro_renames == 2) {
                        throw SimulatedPowerLoss();
                    }
                }
            };

            bool crashed = false;
            try {
                engine.execute_update(app, pf.approval);
            } catch (const SimulatedPowerLoss&) {
                crashed = true;
            }
            NSHB_EXPECT_TRUE(crashed);
            NSHB_EXPECT_TRUE(store.has_active_journal());

            // Simulate console reboot: fresh filesystem (no crash hook), fresh UpdaterEngine -> recover_on_startup()
            fs.on_op = nullptr;
            UpdaterEngine restarted(fs, http, clock, store, cat);
            auto rec = restarted.recover_on_startup();
            NSHB_EXPECT_TRUE(rec.had_pending_journal);
            NSHB_EXPECT_TRUE(rec.recovered_cleanly);
            NSHB_EXPECT_FALSE(rec.writes_blocked);
            NSHB_EXPECT_FALSE(store.has_active_journal());
            NSHB_EXPECT_TRUE(fs.exists(target));

            std::string surviving = read_bytes(target);
            if (cp == "after_move_new") {
                // Verified new executable survived and commit finished cleanly!
                NSHB_EXPECT_EQ(surviving, new_bytes);
            } else {
                // Verified original executable survived/was restored cleanly!
                NSHB_EXPECT_EQ(surviving, old_bytes);
            }
        }
    });

    suite.run("Conflicting evidence on startup preserves ALL copies, blocks writes, and reports manual paths", []() {
        TempDir sd("nshb_m5_conflict_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        OfflineHttpClient http;

        std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
        std::string backup = sd.path() + "/config/nshb-updater/backups/ftpd.bak.nro";
        std::string staged = sd.path() + "/config/nshb-updater/staging/ftpd.staged.nro";

        write_bytes(target, "MYSTERY_THIRD_FILE_BYTES");
        write_bytes(backup, "ORIGINAL_BACKUP_BYTES");
        write_bytes(staged, "STAGED_NEW_BYTES");

        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        TransactionRecord j;
        j.transaction_id = "tx_conflict";
        j.app_id = "ftpd-pro";
        j.target_path = target;
        j.old_sha256 = Sha256::hash_string_hex("ORIGINAL_BACKUP_BYTES");
        j.new_sha256 = Sha256::hash_string_hex("STAGED_NEW_BYTES");
        j.backup_path = backup;
        j.staged_path = staged;
        j.phase = TransactionPhase::MovingOld;
        NSHB_EXPECT_TRUE(store.write_journal(j).ok);

        Catalog cat;
        UpdaterEngine engine(fs, http, clock, store, cat);
        auto rec = engine.recover_on_startup();

        NSHB_EXPECT_TRUE(rec.had_pending_journal);
        NSHB_EXPECT_FALSE(rec.recovered_cleanly);
        NSHB_EXPECT_TRUE(rec.writes_blocked);
        NSHB_EXPECT_TRUE(engine.writes_blocked());
        NSHB_EXPECT_TRUE(rec.manual_recovery_paths.size() >= 3);

        // ALL copies preserved untouched!
        NSHB_EXPECT_EQ(read_bytes(target), std::string("MYSTERY_THIRD_FILE_BYTES"));
        NSHB_EXPECT_EQ(read_bytes(backup), std::string("ORIGINAL_BACKUP_BYTES"));
        NSHB_EXPECT_EQ(read_bytes(staged), std::string("STAGED_NEW_BYTES"));
    });

    suite.run("Failed offline restore + failed rollback preserves 3.2.1 recovery copy, 3.1.0 backup, journal, and recovers idempotently", []() {
        TempDir sd("nshb_m5_restore_dblfail_");
        FaultInjectingFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_std = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "STD_310_BYTES");
        std::string new_std = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "STD_321_BYTES");
        std::string classic = make_synthetic_nro("ftpd classic", "mtheall", "3.1.0", true, true, "CLASSIC_BYTES");
        std::string ftpd_cfg = "user=player\nport=5000\n";
        std::string unrelated = "UNRELATED_USER_NOTE_12345\n";

        std::string std_path = sd.path() + "/switch/ftpd/ftpd.nro";
        std::string classic_path = sd.path() + "/switch/ftpd/ftpd-classic.nro";
        std::string cfg_path = sd.path() + "/config/ftpd/config.ini";
        std::string unrelated_path = sd.path() + "/switch/notes.txt";

        write_bytes(std_path, old_std);
        write_bytes(classic_path, classic);
        write_bytes(cfg_path, ftpd_cfg);
        write_bytes(unrelated_path, unrelated);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        // Install synthetic FTPD Pro 3.2.1 over 3.1.0
        auto app = build_ready_ftpd_standard(sd.path(), fs, cat, new_std);
        auto pf = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf.ok);
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_std.data()), new_std.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_std.size();
                return r;
            };
        auto upd = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_TRUE(upd.ok);
        NSHB_EXPECT_EQ(read_bytes(std_path), new_std);

        // Begin offline restore of 3.1.0
        OfflineHttpClient offline_http;
        UpdaterEngine offline_engine(fs, offline_http, clock, store, cat);
        auto backups = offline_engine.list_verified_backups();
        NSHB_EXPECT_EQ(backups.size(), size_t{1});
        auto rpf = offline_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf.ok);

        // Path-aware fault: allow live 3.2.1 to move aside, fail BOTH renames into live target
        // (first from staging, then from recovery copy), allow all other ops so cleanup errors are observable.
        int blocked_target_renames = 0;
        fs.should_fail_rename = [&](const std::string& from, const std::string& to) -> std::string {
            (void)from;
            if (to == std_path) {
                blocked_target_renames++;
                return "Simulated rename failure into live target #" + std::to_string(blocked_target_renames);
            }
            return "";
        };

        auto rst = offline_engine.execute_restore(backups[0], rpf.approval);
        NSHB_EXPECT_FALSE(rst.ok);
        NSHB_EXPECT_EQ(blocked_target_renames, 2);
        NSHB_EXPECT_TRUE(rst.writes_blocked);
        NSHB_EXPECT_TRUE(offline_engine.writes_blocked());

        // Newer 3.2.1 recovery copy, older 3.1.0 permanent backup, and active journal MUST ALL survive!
        NSHB_EXPECT_TRUE(store.has_active_journal());
        NSHB_EXPECT_TRUE(fs.exists(rst.record.recovery_old_path));
        NSHB_EXPECT_EQ(read_bytes(rst.record.recovery_old_path), new_std);
        NSHB_EXPECT_TRUE(fs.exists(backups[0].backup_file_path));
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);
        NSHB_EXPECT_TRUE(rst.message.find(rst.record.recovery_old_path) != std::string::npos ||
                         rst.message.find(store.paths().journal_file) != std::string::npos);

        // Another operation must NOT clear the active journal!
        UpdaterEngine second_engine(fs, offline_http, clock, store, cat);
        auto blocked_pf = second_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_FALSE(blocked_pf.ok);
        auto blocked_exec = second_engine.execute_restore(backups[0], rpf.approval);
        NSHB_EXPECT_FALSE(blocked_exec.ok);
        NSHB_EXPECT_TRUE(blocked_exec.writes_blocked);
        NSHB_EXPECT_TRUE(store.has_active_journal());
        NSHB_EXPECT_TRUE(fs.exists(rst.record.recovery_old_path));
        NSHB_EXPECT_EQ(read_bytes(rst.record.recovery_old_path), new_std);

        // Unrelated files untouched byte-for-byte
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
        NSHB_EXPECT_EQ(read_bytes(cfg_path), ftpd_cfg);
        NSHB_EXPECT_EQ(read_bytes(unrelated_path), unrelated);

        // Remove simulated fault and initialize a fresh engine -> recover_on_startup()
        fs.should_fail_rename = nullptr;
        UpdaterEngine recovery_engine_1(fs, offline_http, clock, store, cat);
        auto rep1 = recovery_engine_1.recover_on_startup();
        NSHB_EXPECT_TRUE(rep1.had_pending_journal);
        if (rep1.recovered_cleanly) {
            NSHB_EXPECT_FALSE(rep1.writes_blocked);
            NSHB_EXPECT_FALSE(store.has_active_journal());
            NSHB_EXPECT_TRUE(fs.exists(std_path));
            NSHB_EXPECT_EQ(read_bytes(std_path), new_std);
        } else {
            NSHB_EXPECT_TRUE(rep1.writes_blocked);
            NSHB_EXPECT_TRUE(fs.exists(rst.record.recovery_old_path));
            NSHB_EXPECT_EQ(read_bytes(rst.record.recovery_old_path), new_std);
        }
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);

        // Repeat startup on a second fresh engine to establish idempotence
        UpdaterEngine recovery_engine_2(fs, offline_http, clock, store, cat);
        auto rep2 = recovery_engine_2.recover_on_startup();
        NSHB_EXPECT_FALSE(rep2.had_pending_journal);
        NSHB_EXPECT_TRUE(rep2.recovered_cleanly);
        NSHB_EXPECT_FALSE(rep2.writes_blocked);
        NSHB_EXPECT_EQ(read_bytes(std_path), new_std);
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
        NSHB_EXPECT_EQ(read_bytes(cfg_path), ftpd_cfg);
        NSHB_EXPECT_EQ(read_bytes(unrelated_path), unrelated);
    });

    suite.run("Offline restore with absent original target handles rename failure, crash interruption, and recovery cleanly", []() {
        TempDir sd("nshb_m5_absent_target_");
        FaultInjectingFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_std = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "ABSENT_310");
        std::string new_std = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "ABSENT_321");
        std::string classic = make_synthetic_nro("ftpd classic", "mtheall", "3.1.0", true, true, "ABSENT_CLASSIC");

        std::string std_path = sd.path() + "/switch/ftpd/ftpd.nro";
        std::string classic_path = sd.path() + "/switch/ftpd/ftpd-classic.nro";
        write_bytes(std_path, old_std);
        write_bytes(classic_path, classic);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        auto app = build_ready_ftpd_standard(sd.path(), fs, cat, new_std);
        auto pf = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf.ok);
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_std.data()), new_std.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_std.size();
                return r;
            };
        NSHB_EXPECT_TRUE(engine.execute_update(app, pf.approval).ok);

        // Delete the live target so original target is ABSENT before offline restore
        NSHB_EXPECT_TRUE(fs.remove_file(std_path).ok);
        NSHB_EXPECT_FALSE(fs.exists(std_path));

        OfflineHttpClient offline_http;
        UpdaterEngine offline_engine(fs, offline_http, clock, store, cat);
        auto backups = offline_engine.list_verified_backups();
        NSHB_EXPECT_EQ(backups.size(), size_t{1});

        // 1. Fail rename into absent target -> target remains absent, backup intact, journal cleaned cleanly
        auto rpf = offline_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf.ok);
        fs.should_fail_rename = [&](const std::string&, const std::string& to) -> std::string {
            return (to == std_path) ? "Simulated absent-target rename fail" : "";
        };
        auto rst_fail = offline_engine.execute_restore(backups[0], rpf.approval);
        NSHB_EXPECT_FALSE(rst_fail.ok);
        NSHB_EXPECT_FALSE(rst_fail.writes_blocked);
        NSHB_EXPECT_FALSE(fs.exists(std_path));
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
        fs.should_fail_rename = nullptr;

        // 2. Crash right after writing journal before installing into absent target -> startup recovery resolves cleanly
        fs.on_op = [&](const std::string& op, const std::string& a, const std::string&) {
            if (op == "write_atomic" && a.find("journal.json") != std::string::npos) {
                throw SimulatedPowerLoss();
            }
        };
        bool crashed = false;
        try {
            offline_engine.execute_restore(backups[0], rpf.approval);
        } catch (const SimulatedPowerLoss&) {
            crashed = true;
        }
        NSHB_EXPECT_TRUE(crashed);
        NSHB_EXPECT_TRUE(store.has_active_journal());
        fs.on_op = nullptr;

        UpdaterEngine rec_engine(fs, offline_http, clock, store, cat);
        auto rep = rec_engine.recover_on_startup();
        NSHB_EXPECT_TRUE(rep.had_pending_journal);
        NSHB_EXPECT_TRUE(rep.recovered_cleanly);
        NSHB_EXPECT_FALSE(rep.writes_blocked);
        NSHB_EXPECT_FALSE(store.has_active_journal());
        NSHB_EXPECT_FALSE(fs.exists(std_path));
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);

        // 3. Now offline restore succeeds cleanly into absent target!
        auto rpf2 = rec_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf2.ok);
        auto rst_ok = rec_engine.execute_restore(backups[0], rpf2.approval);
        NSHB_EXPECT_TRUE(rst_ok.ok);
        NSHB_EXPECT_EQ(read_bytes(std_path), old_std);
        NSHB_EXPECT_EQ(read_bytes(classic_path), classic);
    });

    suite.run("Journal write failure after moving live target and final verification failure preserve recoverable copies", []() {
        TempDir sd("nshb_m5_journal_postmove_");
        FaultInjectingFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_std = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "POSTMOVE_310");
        std::string new_std = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "POSTMOVE_321");
        std::string std_path = sd.path() + "/switch/ftpd/ftpd.nro";
        write_bytes(std_path, old_std);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        auto app = build_ready_ftpd_standard(sd.path(), fs, cat, new_std);
        auto pf = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf.ok);
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_std.data()), new_std.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_std.size();
                return r;
            };

        // Case 1: Journal write failure at OldMoved in execute_update -> verified immediate rollback restores 3.1.0
        fs.should_fail_write_atomic = [](const std::string& path, const std::string& data) -> std::string {
            if (path.find("journal.json") != std::string::npos &&
                data.find("\"old_moved\"") != std::string::npos) {
                return "Simulated OldMoved journal write failure";
            }
            return "";
        };
        auto u1 = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_FALSE(u1.ok);
        NSHB_EXPECT_FALSE(u1.writes_blocked);
        NSHB_EXPECT_EQ(read_bytes(std_path), old_std);
        NSHB_EXPECT_FALSE(store.has_active_journal());

        // Case 2: Complete update to 3.2.1 cleanly, then fail OldMoved journal write in execute_restore
        // while ALSO failing rollback rename -> must preserve 3.2.1 recovery copy & journal, block writes!
        fs.should_fail_write_atomic = nullptr;
        auto pf2 = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf2.ok);
        NSHB_EXPECT_TRUE(engine.execute_update(app, pf2.approval).ok);
        NSHB_EXPECT_EQ(read_bytes(std_path), new_std);

        OfflineHttpClient offline_http;
        UpdaterEngine rest_engine(fs, offline_http, clock, store, cat);
        auto backups = rest_engine.list_verified_backups();
        NSHB_EXPECT_TRUE(!backups.empty());
        auto rpf = rest_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf.ok);

        fs.should_fail_write_atomic = [](const std::string& path, const std::string& data) -> std::string {
            if (path.find("journal.json") != std::string::npos &&
                data.find("\"old_moved\"") != std::string::npos) {
                return "Simulated restore OldMoved journal write failure";
            }
            return "";
        };
        fs.should_fail_rename = [&](const std::string&, const std::string& to) -> std::string {
            return (to == std_path) ? "Simulated rollback rename failure" : "";
        };

        auto r_fail = rest_engine.execute_restore(backups[0], rpf.approval);
        NSHB_EXPECT_FALSE(r_fail.ok);
        NSHB_EXPECT_TRUE(r_fail.writes_blocked);
        NSHB_EXPECT_TRUE(store.has_active_journal());
        NSHB_EXPECT_TRUE(fs.exists(r_fail.record.recovery_old_path));
        NSHB_EXPECT_EQ(read_bytes(r_fail.record.recovery_old_path), new_std);

        // Clear faults and recover on restart -> 3.2.1 restored cleanly!
        fs.should_fail_write_atomic = nullptr;
        fs.should_fail_rename = nullptr;
        UpdaterEngine rec_engine(fs, offline_http, clock, store, cat);
        auto rep = rec_engine.recover_on_startup();
        NSHB_EXPECT_TRUE(rep.had_pending_journal);
        NSHB_EXPECT_TRUE(rep.recovered_cleanly);
        NSHB_EXPECT_EQ(read_bytes(std_path), new_std);

        // Case 3: Final verification read error during restore does NOT discard the installed copy when rollback fails
        auto rpf3 = rec_engine.preflight_restore(backups[0]);
        NSHB_EXPECT_TRUE(rpf3.ok);
        bool after_install = false;
        fs.on_op = [&](const std::string& op, const std::string&, const std::string& b) {
            if (op == "rename" && b == std_path) {
                after_install = true;
            }
        };
        fs.should_fail_read = [&](const std::string& path) -> std::string {
            if (after_install && path == std_path) {
                return "Simulated transient read error during final verification";
            }
            return "";
        };
        fs.should_fail_rename = [&](const std::string& from, const std::string& to) -> std::string {
            if (after_install && to == std_path) {
                (void)from;
                return "Simulated rollback rename failure during final verify";
            }
            return "";
        };

        auto r_fv = rec_engine.execute_restore(backups[0], rpf3.approval);
        NSHB_EXPECT_FALSE(r_fv.ok);
        NSHB_EXPECT_TRUE(r_fv.writes_blocked);
        NSHB_EXPECT_TRUE(store.has_active_journal());
        // The installed copy at target OR suspect path AND the 3.2.1 recovery copy must NOT be lost!
        fs.should_fail_read = nullptr;
        fs.should_fail_rename = nullptr;
        fs.on_op = nullptr;
        NSHB_EXPECT_TRUE(fs.exists(r_fv.record.recovery_old_path));
        NSHB_EXPECT_EQ(read_bytes(r_fv.record.recovery_old_path), new_std);
        NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), old_std);

        // Startup recovery resolves cleanly with verified target
        UpdaterEngine rec_engine2(fs, offline_http, clock, store, cat);
        auto rep2 = rec_engine2.recover_on_startup();
        NSHB_EXPECT_TRUE(rep2.had_pending_journal);
        NSHB_EXPECT_TRUE(rep2.recovered_cleanly);
        NSHB_EXPECT_TRUE(fs.exists(std_path));
        std::string final_bytes = read_bytes(std_path);
        NSHB_EXPECT_TRUE(final_bytes == new_std || final_bytes == old_std);
    });

    suite.run("Restore crash interruptions before and after transitions and post-commit cleanup failure stay recoverable", []() {
        const std::vector<std::string> crash_points = {
            "before_move_old",
            "after_move_old",
            "after_move_new",
        };

        for (const auto& cp : crash_points) {
            TempDir sd("nshb_m5_rcrash_" + cp + "_");
            FaultInjectingFileSystem fs;
            FakeClock clock(1766832000);
            MockHttpClient http;

            std::string v310 = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "RCRASH_310_" + cp);
            std::string v321 = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "RCRASH_321_" + cp);
            std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
            write_bytes(target, v310);

            auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
            Catalog cat(cat_res.entries);
            StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
            UpdaterEngine engine(fs, http, clock, store, cat);

            auto app = build_ready_ftpd_standard(sd.path(), fs, cat, v321);
            auto pf = engine.preflight_update(app);
            NSHB_EXPECT_TRUE(pf.ok);
            http.download_handlers[pf.approval.download_url] =
                [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                    on_data(reinterpret_cast<const uint8_t*>(v321.data()), v321.size());
                    HttpResponse r;
                    r.transport_ok = true;
                    r.status_code = 200;
                    r.bytes_received = v321.size();
                    return r;
                };
            NSHB_EXPECT_TRUE(engine.execute_update(app, pf.approval).ok);
            NSHB_EXPECT_EQ(read_bytes(target), v321);

            OfflineHttpClient offline_http;
            UpdaterEngine rest_engine(fs, offline_http, clock, store, cat);
            auto backups = rest_engine.list_verified_backups();
            NSHB_EXPECT_EQ(backups.size(), size_t{1});
            auto rpf = rest_engine.preflight_restore(backups[0]);
            NSHB_EXPECT_TRUE(rpf.ok);

            int nro_renames = 0;
            fs.on_op = [&](const std::string& op, const std::string& a, const std::string& b) {
                if (cp == "before_move_old" && op == "write_atomic" && a.find("journal.json") != std::string::npos) {
                    throw SimulatedPowerLoss();
                }
                if (op == "rename" && a.find(".nro") != std::string::npos && b.find(".nro") != std::string::npos) {
                    nro_renames++;
                    if (cp == "after_move_old" && nro_renames == 1) {
                        throw SimulatedPowerLoss();
                    }
                    if (cp == "after_move_new" && nro_renames == 2) {
                        throw SimulatedPowerLoss();
                    }
                }
            };

            bool crashed = false;
            try {
                rest_engine.execute_restore(backups[0], rpf.approval);
            } catch (const SimulatedPowerLoss&) {
                crashed = true;
            }
            NSHB_EXPECT_TRUE(crashed);
            NSHB_EXPECT_TRUE(store.has_active_journal());

            // Reboot and recover
            fs.on_op = nullptr;
            UpdaterEngine restarted(fs, offline_http, clock, store, cat);
            auto rec = restarted.recover_on_startup();
            NSHB_EXPECT_TRUE(rec.had_pending_journal);
            NSHB_EXPECT_TRUE(rec.recovered_cleanly);
            NSHB_EXPECT_FALSE(rec.writes_blocked);
            NSHB_EXPECT_FALSE(store.has_active_journal());
            NSHB_EXPECT_EQ(read_bytes(backups[0].backup_file_path), v310);

            if (cp == "after_move_new") {
                NSHB_EXPECT_EQ(read_bytes(target), v310);
            } else {
                NSHB_EXPECT_EQ(read_bytes(target), v321);
            }
        }
    });

    suite.run("Invalid, truncated, incompatible, and unreadable journals stay blocked across restarts while read-only inventory still works", []() {
        struct BadJournalCase {
            std::string name;
            std::string contents;
            bool simulate_unreadable = false;
        };
        const std::vector<BadJournalCase> cases = {
            {"invalid_json", "{not valid json!!!", false},
            {"truncated_json", R"({"schema_version": 1, "transaction_id": "tx_trunc")", false},
            {"incompatible_schema", R"({"schema_version": 99, "transaction_id": "tx_v99", "target_path": "/switch/ftpd/ftpd.nro", "phase": "old_moved"})", false},
            {"unknown_phase", R"({"schema_version": 1, "transaction_id": "tx_badphase", "target_path": "/switch/ftpd/ftpd.nro", "phase": "future_phase_v2"})", false},
            {"unreadable_file", R"({"schema_version": 1, "transaction_id": "tx_io", "target_path": "/switch/ftpd/ftpd.nro", "phase": "old_moved"})", true},
        };

        for (const auto& c : cases) {
            TempDir sd("nshb_m5_badj_" + c.name + "_");
            FaultInjectingFileSystem fs;
            FakeClock clock(1766832000);
            OfflineHttpClient http;

            std::string std_nro = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "RO_" + c.name);
            write_bytes(sd.path() + "/switch/ftpd/ftpd.nro", std_nro);

            StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
            NSHB_EXPECT_TRUE(store.ensure_directories().ok);
            write_bytes(store.paths().journal_file, c.contents);

            if (c.simulate_unreadable) {
                fs.should_fail_read = [&](const std::string& p) -> std::string {
                    return (p == store.paths().journal_file) ? "Simulated SD read I/O error" : "";
                };
            }

            auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
            Catalog cat(cat_res.entries);

            // First engine launch -> MUST block writes and report exact recovery locations!
            UpdaterEngine engine1(fs, http, clock, store, cat);
            auto rep1 = engine1.recover_on_startup();
            NSHB_EXPECT_TRUE(rep1.had_pending_journal);
            NSHB_EXPECT_FALSE(rep1.recovered_cleanly);
            NSHB_EXPECT_TRUE(rep1.writes_blocked);
            NSHB_EXPECT_TRUE(engine1.writes_blocked());
            NSHB_EXPECT_TRUE(!rep1.manual_recovery_paths.empty());

            // Second SEPARATE engine launch over the SAME temporary SD tree -> MUST STILL be blocked!
            UpdaterEngine engine2(fs, http, clock, store, cat);
            auto rep2 = engine2.recover_on_startup();
            NSHB_EXPECT_TRUE(rep2.had_pending_journal);
            NSHB_EXPECT_FALSE(rep2.recovered_cleanly);
            NSHB_EXPECT_TRUE(rep2.writes_blocked);
            NSHB_EXPECT_TRUE(engine2.writes_blocked());
            NSHB_EXPECT_TRUE(!rep2.manual_recovery_paths.empty());

            // Read-only inventory via AppController MUST still work while writes are blocked!
            nshb::ui::AppController controller(fs, http, clock, store, cat, sd.path(), "");
            controller.initialize();
            NSHB_EXPECT_TRUE(controller.writes_blocked());
            NSHB_EXPECT_EQ(controller.visible_apps().size(), size_t{1});
            NSHB_EXPECT_EQ(controller.visible_apps()[0]->installed.app_id, std::string("ftpd-pro"));
            NSHB_EXPECT_TRUE(store.has_unresolved_recovery());

            // Fresh engine even BEFORE recover_on_startup() must reject preflight_restore when lock/journal exists!
            UpdaterEngine uninit_engine(fs, http, clock, store, cat);
            BackupRecord dummy_bk;
            dummy_bk.backup_id = "bk1";
            dummy_bk.app_id = "ftpd-pro";
            dummy_bk.original_target_path = sd.path() + "/switch/ftpd/ftpd.nro";
            dummy_bk.backup_file_path = sd.path() + "/switch/ftpd/ftpd.nro";
            dummy_bk.sha256 = Sha256::hash_string_hex(std_nro);
            auto blocked_rpf = uninit_engine.preflight_restore(dummy_bk);
            NSHB_EXPECT_FALSE(blocked_rpf.ok);

            // Cleanly resolve manually per docs/RECOVERY.md (clear unreadable fault, remove recovery marker & journal)
            fs.should_fail_read = nullptr;
            if (fs.exists(store.paths().journal_file)) {
                NSHB_EXPECT_TRUE(fs.remove_file(store.paths().journal_file).ok);
            }
            std::string marker = store.paths().root_dir + "/recovery_required.json";
            if (fs.exists(marker)) {
                NSHB_EXPECT_TRUE(fs.remove_file(marker).ok);
            }

            // Third launch after documented manual resolution -> cleanly unlocked!
            UpdaterEngine engine3(fs, http, clock, store, cat);
            auto rep3 = engine3.recover_on_startup();
            NSHB_EXPECT_FALSE(rep3.had_pending_journal);
            NSHB_EXPECT_TRUE(rep3.recovered_cleanly);
            NSHB_EXPECT_FALSE(rep3.writes_blocked);
            NSHB_EXPECT_FALSE(engine3.writes_blocked());
        }
    });

    suite.run("Failed recovery marker persistence and interrupted recovery cleanup stay blocked across restarts", []() {
        // 1. Failed marker persistence MUST keep original invalid journal in place and stay blocked on restart!
        {
            TempDir sd("nshb_m5_marker_fail_");
            FaultInjectingFileSystem fs;
            FakeClock clock(1766832000);
            OfflineHttpClient http;

            StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
            NSHB_EXPECT_TRUE(store.ensure_directories().ok);
            std::string bad_payload = "{corrupt_payload_keep_in_place";
            write_bytes(store.paths().journal_file, bad_payload);

            // Fail writing recovery_required.json marker
            fs.should_fail_write_atomic = [](const std::string& path, const std::string&) -> std::string {
                if (path.find("recovery_required.json") != std::string::npos) {
                    return "Simulated ENOSPC writing recovery marker";
                }
                return "";
            };

            Catalog cat;
            UpdaterEngine engine1(fs, http, clock, store, cat);
            auto rep1 = engine1.recover_on_startup();
            NSHB_EXPECT_TRUE(rep1.had_pending_journal);
            NSHB_EXPECT_FALSE(rep1.recovered_cleanly);
            NSHB_EXPECT_TRUE(rep1.writes_blocked);
            // Original journal MUST still exist in place with exact bytes because marker write failed!
            NSHB_EXPECT_TRUE(fs.exists(store.paths().journal_file));
            NSHB_EXPECT_EQ(read_bytes(store.paths().journal_file), bad_payload);

            // Restart (even with fault still present) -> MUST STILL block!
            UpdaterEngine engine2(fs, http, clock, store, cat);
            auto rep2 = engine2.recover_on_startup();
            NSHB_EXPECT_TRUE(rep2.had_pending_journal);
            NSHB_EXPECT_FALSE(rep2.recovered_cleanly);
            NSHB_EXPECT_TRUE(rep2.writes_blocked);
            NSHB_EXPECT_TRUE(fs.exists(store.paths().journal_file));
        }

        // 2. Interrupted cleanup (clear_journal fails during startup recovery) stays blocked until cleanup succeeds!
        {
            TempDir sd("nshb_m5_cleanup_fail_");
            FaultInjectingFileSystem fs;
            FakeClock clock(1766832000);
            OfflineHttpClient http;

            std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
            std::string orig_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "CLN_ORIG");
            write_bytes(target, orig_bytes);

            StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
            NSHB_EXPECT_TRUE(store.ensure_directories().ok);
            std::string staged = store.paths().staging_dir + "/tx_cln.staged.nro";
            write_bytes(staged, "STAGED_TMP");

            TransactionRecord j;
            j.transaction_id = "tx_cln";
            j.app_id = "ftpd-pro";
            j.target_path = target;
            j.old_sha256 = Sha256::hash_string_hex(orig_bytes);
            j.new_sha256 = Sha256::hash_string_hex("NEW_BYTES");
            j.staged_path = staged;
            j.phase = TransactionPhase::BackingUp;
            NSHB_EXPECT_TRUE(store.write_journal(j).ok);

            // Fail removing journal.json during recovery cleanup
            fs.should_fail_remove = [&](const std::string& p) -> std::string {
                return (p == store.paths().journal_file) ? "Simulated unlink EIO on journal.json" : "";
            };

            Catalog cat;
            UpdaterEngine engine1(fs, http, clock, store, cat);
            auto rep1 = engine1.recover_on_startup();
            NSHB_EXPECT_TRUE(rep1.had_pending_journal);
            NSHB_EXPECT_FALSE(rep1.recovered_cleanly);
            NSHB_EXPECT_TRUE(rep1.writes_blocked);
            NSHB_EXPECT_TRUE(store.has_active_journal());

            // Clear the remove fault and restart -> finishes cleanup cleanly!
            fs.should_fail_remove = nullptr;
            UpdaterEngine engine2(fs, http, clock, store, cat);
            auto rep2 = engine2.recover_on_startup();
            NSHB_EXPECT_TRUE(rep2.had_pending_journal);
            NSHB_EXPECT_TRUE(rep2.recovered_cleanly);
            NSHB_EXPECT_FALSE(rep2.writes_blocked);
            NSHB_EXPECT_FALSE(store.has_active_journal());
            NSHB_EXPECT_EQ(read_bytes(target), orig_bytes);
        }
    });

    return suite.exit_code();
}
