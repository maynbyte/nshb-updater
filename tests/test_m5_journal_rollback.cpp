#include "core/catalog.hpp"
#include "core/eligibility.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"
#include "core/state_store.hpp"
#include "core/updater.hpp"
#include "platform/curl_http.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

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
                                       const std::string& new_bytes) {
    ScanOptions sopts;
    sopts.sd_root = sd_root;
    auto scan = scan_installed_nros(fs, sopts);
    cat.match_inventory(fs, scan.entries);

    CachedRelease rel;
    rel.repo_key = "mtheall/ftpd";
    rel.release_id = 12345;
    rel.tag_name = "v3.2.1";
    rel.status = ReleaseCheckStatus::Fresh;
    ReleaseAsset a;
    a.asset_id = 67890;
    a.name = "ftpd.nro";
    a.size = new_bytes.size();
    a.download_url = "https://github.com/mtheall/ftpd/releases/download/v3.2.1/ftpd.nro";
    a.sha256 = Sha256::hash_string_hex(new_bytes);
    rel.assets.push_back(a);

    UserSettings settings;
    auto evals = evaluate_inventory(scan.entries, cat, {{"mtheall/ftpd", rel}}, settings);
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

    return suite.exit_code();
}
