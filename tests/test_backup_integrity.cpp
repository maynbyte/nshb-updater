#include "core/github_client.hpp"
#include "ui/console_renderer.hpp"
#include "core/eligibility.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "ui/app_controller.hpp"

using namespace nshb::core;
using namespace nshb::platform;
using namespace nshb::test;
using namespace nshb::ui;

namespace {

std::string executable(const std::string& label, const std::string& version = "3.1.0") {
    return make_synthetic_nro("ftpd pro", "mtheall", version, true, true, label);
}

struct Fixture {
    TempDir sd;
    FaultInjectingFileSystem fs;
    FakeClock clock;
    MockHttpClient http;
    Catalog catalog{Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json").entries};
    StateStore store{fs, clock, sd.path() + "/config/nshb-updater"};
    std::string first = sd.path() + "/switch/ftpd/ftpd.nro";
    std::string second = sd.path() + "/switch/ftpd.nro";
    std::string payload = executable("new", "3.2.1");

    Fixture() {
        NSHB_EXPECT_TRUE(store.ensure_directories().ok);
        write_bytes(first, executable("original"));
    }

    TransactionOutcome update() {
        UserSettings settings;
        settings.allow_pilot_updates = settings.pilot_updates_explicit_consent = true;
        NSHB_EXPECT_TRUE(store.save_settings(settings).ok);
        ScanOptions opts;
        opts.sd_root = sd.path();
        auto scan = scan_installed_nros(fs, opts);
        catalog.match_inventory(fs, scan.entries);
        CachedRelease rel;
        rel.repo_key = "mtheall/ftpd";
        rel.release_id = 123;
        rel.tag_name = "v3.2.1";
        rel.checked_at_epoch = rel.last_attempt_epoch = clock.now_epoch_seconds();
        rel.status = ReleaseCheckStatus::Fresh;
        ReleaseAsset asset;
        asset.name = "ftpd.nro";
        asset.asset_id = 456;
        asset.size = payload.size();
        asset.download_url = "https://github.com/mtheall/ftpd/releases/download/v3.2.1/ftpd.nro";
        asset.sha256 = Sha256::hash_string_hex(payload);
        rel.assets.push_back(asset);
        auto apps = evaluate_inventory(scan.entries, catalog, {{rel.repo_key, rel}}, settings, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(apps.size(), size_t{1});
        // Start a fresh process for every update, resetting its in-memory counter.
        UpdaterEngine engine(fs, http, clock, store, catalog);
        auto pf = engine.preflight_update(apps.front());
        NSHB_EXPECT_TRUE(pf.ok);
        http.download_handlers[asset.download_url] = [this](const HttpRequest&, const DownloadDataCallback& send,
                                                             const DownloadProgressCallback&) {
            send(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
            HttpResponse r;
            r.transport_ok = true;
            r.status_code = 200;
            r.bytes_received = payload.size();
            return r;
        };
        return engine.execute_update(apps.front(), pf.approval);
    }
};

} // namespace

int main() {
    TestSuite suite("BackupIntegrity");

    suite.run("Recover an interrupted journal replacement with only a synced temp file", [] {
        Fixture f;
        TransactionRecord rec;
        rec.transaction_id = "tx_fixture";
        rec.app_id = "ftpd-pro";
        rec.variant = "standard";
        rec.phase = TransactionPhase::OldMoved;
        rec.target_path = f.first;
        rec.recovery_old_path = f.store.paths().staging_dir + "/tx_fixture.old.nro";
        rec.staged_path = f.store.paths().staging_dir + "/tx_fixture.staged.nro";
        rec.old_sha256 = Sha256::hash_string_hex(read_bytes(f.first));
        rec.new_sha256 = Sha256::hash_string_hex(f.payload);
        write_bytes(rec.staged_path, f.payload);
        NSHB_EXPECT_TRUE(f.fs.rename_file(f.first, rec.recovery_old_path).ok);
        NSHB_EXPECT_TRUE(f.store.write_journal(rec).ok);
        const auto journal = f.store.paths().journal_file;
        NSHB_EXPECT_TRUE(f.fs.rename_file(journal, journal + ".tmp").ok);
        NSHB_EXPECT_TRUE(f.store.has_unresolved_recovery());
        UpdaterEngine engine(f.fs, f.http, f.clock, f.store, f.catalog);
        auto report = engine.recover_on_startup();
        NSHB_EXPECT_TRUE(report.had_pending_journal && report.recovered_cleanly);
        NSHB_EXPECT_EQ(read_bytes(f.first), executable("original"));
        NSHB_EXPECT_FALSE(f.store.has_unresolved_recovery());
        NSHB_EXPECT_FALSE(engine.recover_on_startup().had_pending_journal);
    });

    suite.run("Uncertain temporary journal evidence survives two restarts", [] {
        for (bool both : {false, true}) {
            Fixture f;
            auto path = f.store.paths().journal_file;
            if (both) write_bytes(path, "unresolved");
            write_bytes(path + ".tmp", "{truncated");
            for (int i = 0; i < 2; ++i) {
                UpdaterEngine engine(f.fs, f.http, f.clock, f.store, f.catalog);
                NSHB_EXPECT_TRUE(engine.recover_on_startup().writes_blocked);
                NSHB_EXPECT_TRUE(f.store.has_unresolved_recovery());
                NSHB_EXPECT_EQ(read_bytes(path + ".tmp"), "{truncated");
                if (both) NSHB_EXPECT_EQ(read_bytes(path), "unresolved");
            }
        }
    });

    suite.run("Restart at the same timestamp cannot replace an older backup", [] {
        Fixture f;
        NSHB_EXPECT_TRUE(f.update().ok);
        write_bytes(f.first, executable("another build"));
        NSHB_EXPECT_TRUE(f.update().ok);
        auto rows = f.store.load_backups();
        NSHB_EXPECT_EQ(rows.size(), size_t{2});
        NSHB_EXPECT_NE(rows[0].backup_id, rows[1].backup_id);
        NSHB_EXPECT_EQ(read_bytes(rows[0].backup_file_path), executable("original"));
        NSHB_EXPECT_EQ(read_bytes(rows[1].backup_file_path), executable("another build"));
    });

    suite.run("Index read failure aborts the update without losing existing restore points", [] {
        Fixture f;
        NSHB_EXPECT_TRUE(f.update().ok);
        const auto index = f.store.paths().backups_index;
        const auto saved = read_bytes(index);
        f.clock.advance(10);
        write_bytes(f.first, executable("next"));
        f.fs.should_fail_read = [&](const std::string& p) { return p == index ? "SD read error" : ""; };
        NSHB_EXPECT_FALSE(f.update().ok);
        f.fs.should_fail_read = nullptr;
        NSHB_EXPECT_EQ(read_bytes(index), saved);
        NSHB_EXPECT_EQ(read_bytes(f.first), executable("next"));
        NSHB_EXPECT_TRUE(f.update().ok);
        NSHB_EXPECT_EQ(f.store.load_backups().size(), size_t{2});
    });

    suite.run("Invalid backup indexes stay intact across retries", [] {
        Fixture f;
        auto index = f.store.paths().backups_index;
        for (const auto* bad : {"{", R"({"schema_version":1,"backups":[{}]})"}) {
            write_bytes(index, bad);
            NSHB_EXPECT_FALSE(f.update().ok);
            NSHB_EXPECT_EQ(read_bytes(index), std::string(bad));
            NSHB_EXPECT_EQ(read_bytes(f.first), executable("original"));
        }
    });

    suite.run("Each target keeps its own three most recent restore points", [] {
        Fixture f;
        NSHB_EXPECT_TRUE(f.update().ok);
        auto original = f.store.load_backups().front();
        NSHB_EXPECT_TRUE(f.fs.remove_file(f.first).ok);
        for (int i = 0; i < 4; ++i) {
            f.clock.advance(1);
            write_bytes(f.second, executable(std::to_string(i)));
            NSHB_EXPECT_TRUE(f.update().ok);
        }
        auto rows = f.store.load_backups();
        NSHB_EXPECT_EQ(rows.size(), size_t{4});
        NSHB_EXPECT_EQ(read_bytes(original.backup_file_path), executable("original"));
        NSHB_EXPECT_EQ(read_bytes(rows[1].backup_file_path), executable("1"));
    });

    suite.run("Unsuccessful settings writes never change the UI or report success", [] {
        Fixture f;
        AppController ctl(f.fs, f.http, f.clock, f.store, f.catalog, f.sd.path(), "");
        ctl.initialize();
        f.fs.should_fail_write_atomic = [&](const std::string& p, const std::string&) {
            return p == f.store.paths().settings_file ? "SD write error" : "";
        };
        ctl.handle_button(Button::L);
        ctl.handle_button(Button::Right);
        NSHB_EXPECT_EQ(ctl.settings().cache_lifetime_seconds, 6 * 3600);
        ctl.handle_button(Button::Down);
        ctl.handle_button(Button::A);
        NSHB_EXPECT_FALSE(ctl.settings().allow_pilot_updates);
        NSHB_EXPECT_FALSE(ctl.settings().pilot_updates_explicit_consent);
        NSHB_EXPECT_TRUE(ctl.status_banner().find("SD write error") != std::string::npos);
        ctl.toggle_ignore_app("ftpd-pro");
        ctl.toggle_skip_release("ftpd-pro", "v3.2.1");
        NSHB_EXPECT_TRUE(ctl.settings().ignored_app_ids.empty());
        NSHB_EXPECT_TRUE(ctl.settings().skipped_releases.empty());
        f.fs.should_fail_write_atomic = nullptr;
        ctl.handle_button(Button::A);
        NSHB_EXPECT_TRUE(f.store.load_settings_readonly().allow_pilot_updates);
    });
    suite.run("Unindexed backup and staging files survive a repeated timestamp", [] {
        Fixture f;
        auto id = "tx_" + std::to_string(f.clock.now_epoch_seconds()) + "_1_ftpd-pro";
        auto backup = f.store.paths().backups_dir + "/ftpd-pro_" + id + ".nro";
        auto staging = f.store.paths().staging_dir + "/tx_" +
                       std::to_string(f.clock.now_epoch_seconds()) + "_2_ftpd-pro.staged.nro";
        write_bytes(backup, "preserve backup");
        write_bytes(staging, "preserve staging");
        NSHB_EXPECT_TRUE(f.update().ok);
        NSHB_EXPECT_EQ(read_bytes(backup), "preserve backup");
        NSHB_EXPECT_EQ(read_bytes(staging), "preserve staging");
        NSHB_EXPECT_FALSE(f.fs.copy_file_sync(f.first, backup).ok);
        NSHB_EXPECT_EQ(read_bytes(backup), "preserve backup");
    });

    suite.run("A failed prune index write leaves every recovery copy intact", [] {
        Fixture f;
        for (int i = 0; i < 3; ++i) {
            write_bytes(f.first, executable(std::to_string(i)));
            f.clock.advance(1);
            NSHB_EXPECT_TRUE(f.update().ok);
        }
        int writes = 0;
        f.fs.should_fail_write_atomic = [&](const std::string& p, const std::string&) {
            return p == f.store.paths().backups_index && ++writes == 2 ? "Index busy" : "";
        };
        write_bytes(f.first, executable("final"));
        NSHB_EXPECT_TRUE(f.update().ok);
        auto rows = f.store.load_backups();
        NSHB_EXPECT_EQ(rows.size(), size_t{4});
        for (const auto& b : rows) NSHB_EXPECT_EQ(Sha256::hash_string_hex(read_bytes(b.backup_file_path)), b.sha256);
    });

    suite.run("A transfer checkpoint can cancel from the controller and scroll long release notes", [] {
        Fixture f;
        UserSettings u;
        u.allow_pilot_updates = u.pilot_updates_explicit_consent = true;
        NSHB_EXPECT_TRUE(f.store.save_settings(u).ok);
        CachedRelease rel;
        NSHB_EXPECT_TRUE(parse_github_release_json("mtheall/ftpd", read_fixture("github_ftpd_v3.2.1.json"),
                                                   f.clock.now_epoch_seconds(), rel));
        rel.body_plain.clear();
        for (int i = 0; i < 30; ++i) rel.body_plain += "Line " + std::to_string(i) + "\n";
        NSHB_EXPECT_TRUE(f.store.save_cache({{rel.repo_key, rel}}).ok);
        AppController ctl(f.fs, f.http, f.clock, f.store, f.catalog, f.sd.path(), "");
        ctl.initialize();
        ctl.handle_button(Button::A);
        NSHB_EXPECT_TRUE(ctl.review().preflight.ok);
        for (int i = 0; i < 50; ++i) ctl.handle_button(Button::Down);
        NSHB_EXPECT_EQ(ctl.review().notes_scroll_line, 23);
        NSHB_EXPECT_TRUE(ConsoleRenderer::format_frame(ctl).find("Line 29") != std::string::npos);
        for (int i = 0; i < 50; ++i) ctl.handle_button(Button::Up);
        NSHB_EXPECT_EQ(ctl.review().notes_scroll_line, 0);
        bool transferring = false;
        ctl.set_cancel_poll([&] { return transferring; });
        f.http.download_handlers[ctl.review().preflight.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback&, const DownloadProgressCallback& progress) {
                transferring = true;
                HttpResponse r;
                r.canceled = !progress(1, 100);
                transferring = false;
                return r;
            };
        ctl.handle_button(Button::Right);
        ctl.handle_button(Button::A);
        NSHB_EXPECT_TRUE(ctl.progress().finished && !ctl.progress().succeeded && ctl.progress().cancel_requested);
        NSHB_EXPECT_TRUE(ctl.progress().final_message.find("canceled") != std::string::npos);
        NSHB_EXPECT_EQ(read_bytes(f.first), executable("original"));
        NSHB_EXPECT_FALSE(f.store.has_unresolved_recovery());
    });

    suite.run("Long lists track focus through the last row and back", [] {
        Fixture f;
        UserSettings settings;
        for (int i = 0; i < 12; ++i) {
            settings.ignored_app_ids.push_back("example" + std::to_string(i));
            TransactionRecord rec;
            rec.transaction_id = rec.app_id = "log" + std::to_string(i);
            rec.target_path = f.first;
            rec.phase = TransactionPhase::Committed;
            NSHB_EXPECT_TRUE(f.store.append_history(rec).ok);
        }
        NSHB_EXPECT_TRUE(f.store.save_settings(settings).ok);
        AppController ctl(f.fs, f.http, f.clock, f.store, f.catalog, f.sd.path(), "");
        ctl.initialize();
        ctl.handle_button(Button::L);
        for (int i = 0; i < 20; ++i) ctl.handle_button(Button::Down);
        NSHB_EXPECT_EQ(ctl.first_visible_row(6), size_t{8});
        NSHB_EXPECT_TRUE(ConsoleRenderer::format_frame(ctl).find("example11") != std::string::npos);
        ctl.handle_button(Button::L);
        ctl.handle_button(Button::Y);
        for (int i = 0; i < 20; ++i) ctl.handle_button(Button::Down);
        NSHB_EXPECT_EQ(ctl.first_visible_row(6), size_t{6});
        for (int i = 0; i < 20; ++i) ctl.handle_button(Button::Up);
        NSHB_EXPECT_EQ(ctl.first_visible_row(6), size_t{0});
    });

    suite.run("Scan avoids full reads for exact metadata but retains digest-only detection", [] {
        Fixture f;
        auto rules = f.catalog.entries();
        rules.front().identity.known_sha256 = {Sha256::hash_string_hex(executable("original"))};
        Catalog cat(rules);
        ScanOptions options;
        options.sd_root = f.sd.path();
        auto scan = scan_installed_nros(f.fs, options);
        int streams = 0;
        f.fs.should_fail_read = [&](const std::string& p) {
            if (p == f.first) ++streams;
            return "";
        };
        cat.match_inventory(f.fs, scan.entries);
        NSHB_EXPECT_EQ(streams, 0);
        NSHB_EXPECT_EQ(scan.entries.front().match_status, MatchStatus::Matched);
        scan.entries.front().metadata.has_nacp = false;
        cat.match_inventory(f.fs, scan.entries);
        NSHB_EXPECT_EQ(streams, 1);
        NSHB_EXPECT_EQ(scan.entries.front().match_status, MatchStatus::Matched);
    });

    suite.run("Failed promotion leaves the temporary journal intact for a later retry", [] {
        Fixture f;
        const auto journal = f.store.paths().journal_file;
        TransactionRecord r;
        r.transaction_id = "tx_pending";
        r.kind = TransactionKind::Update;
        r.phase = TransactionPhase::MovingOld;
        r.target_path = f.first;
        r.old_sha256 = Sha256::hash_string_hex(read_bytes(f.first));
        r.new_sha256 = Sha256::hash_string_hex(f.payload);
        r.staged_path = f.store.paths().staging_dir + "/tx_pending.staged.nro";
        r.recovery_old_path = f.store.paths().staging_dir + "/tx_pending.old.nro";
        f.fs.should_fail_rename = [&](const std::string&, const std::string& to) {
            return to == journal ? "Simulated promotion failure" : "";
        };
        NSHB_EXPECT_FALSE(f.store.write_journal(r).ok);
        NSHB_EXPECT_TRUE(f.fs.exists(journal + ".tmp"));
        UpdaterEngine start(f.fs, f.http, f.clock, f.store, f.catalog);
        NSHB_EXPECT_TRUE(start.recover_on_startup().writes_blocked);
        NSHB_EXPECT_TRUE(f.fs.exists(journal + ".tmp"));
        f.fs.should_fail_rename = nullptr;
        UpdaterEngine retry(f.fs, f.http, f.clock, f.store, f.catalog);
        NSHB_EXPECT_TRUE(retry.recover_on_startup().recovered_cleanly);
        NSHB_EXPECT_FALSE(f.store.has_unresolved_recovery());
        NSHB_EXPECT_EQ(read_bytes(f.first), executable("original"));
    });

    return suite.exit_code();
}
