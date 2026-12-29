#include "core/catalog.hpp"
#include "core/eligibility.hpp"
#include "core/github_client.hpp"
#include "core/sha256.hpp"
#include "core/state_store.hpp"
#include "platform/curl_http.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "ui/app_controller.hpp"
#include "ui/console_renderer.hpp"

using namespace nshb::core;
using namespace nshb::platform;
using namespace nshb::test;
using namespace nshb::ui;

int main() {
    TestSuite suite("M3_Online_UI");

    suite.run("Manual online check deduplicates shared repo, uses ETag/cache, respects rate limits and TLS errors", []() {
        TempDir sd("nshb_m3_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        // Install BOTH FTPD standard and FTPD classic (shared repo mtheall/ftpd!) + JKSV
        write_bytes(sd.path() + "/switch/ftpd/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));
        write_bytes(sd.path() + "/switch/ftpd/ftpd-classic.nro",
                    make_synthetic_nro("ftpd classic", "mtheall", "3.1.0"));
        write_bytes(sd.path() + "/switch/JKSV/JKSV.nro",
                    make_synthetic_nro("JKSV", "J-D-K", "11/01/2025"));

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        NSHB_EXPECT_TRUE(cat_res.ok);
        Catalog cat(cat_res.entries);

        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        {
            UserSettings opt_in;
            opt_in.allow_pilot_updates = true;
            opt_in.pilot_updates_explicit_consent = true;
            NSHB_EXPECT_TRUE(store.save_settings(opt_in).ok);
        }
        AppController ui(fs, http, clock, store, cat, sd.path(), "");
        ui.initialize();

        // Startup MUST NOT perform any network requests!
        NSHB_EXPECT_EQ(http.requests.size(), size_t{0});
        NSHB_EXPECT_EQ(ui.summary().unchecked, 3);

        // Configure mock GitHub responses
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest& req) {
                // Verify descriptive User-Agent, API version, no Authorization token!
                NSHB_EXPECT_TRUE(req.headers.count("User-Agent") == 1);
                NSHB_EXPECT_TRUE(req.headers.count("X-GitHub-Api-Version") == 1);
                NSHB_EXPECT_TRUE(req.headers.count("Authorization") == 0);
                HttpResponse r;
                r.transport_ok = true;
                if (req.headers.count("If-None-Match") && req.headers.at("If-None-Match") == "\"etag-ftpd-1\"") {
                    r.status_code = 304;
                    r.headers["etag"] = "\"etag-ftpd-1\"";
                    return r;
                }
                r.status_code = 200;
                r.headers["etag"] = "\"etag-ftpd-1\"";
                r.headers["x-ratelimit-remaining"] = "58";
                r.body = read_fixture("github_ftpd_v3.2.1.json");
                return r;
            };

        http.text_handlers["https://api.github.com/repos/J-D-K/JKSV/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = false;
                r.tls_error = true;
                r.error_message = "Certificate expired";
                return r;
            };

        // Press X to manually check for updates
        ui.handle_button(Button::X);
        // Only 2 requests (mtheall/ftpd queried ONCE for both variants, plus J-D-K/JKSV)
        NSHB_EXPECT_EQ(http.requests.size(), size_t{2});
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 2); // Both FTPD variants ready
        NSHB_EXPECT_EQ(ui.summary().unchecked, 1);     // JKSV failed TLS -> remains Unchecked with explicit error

        // Pressing X again within 6-hour cache window must use cached mtheall/ftpd without extra request for it
        http.requests.clear();
        ui.handle_button(Button::X);
        NSHB_EXPECT_EQ(http.requests.size(), size_t{1}); // Only failed JKSV retried, ftpd served from cache!

        // Advance past 6-hour cache expiry -> conditional If-None-Match 304 refresh!
        clock.advance(7 * 3600);
        http.requests.clear();
        // Simulate rate limit on JKSV now
        http.text_handlers["https://api.github.com/repos/J-D-K/JKSV/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 403;
                r.headers["x-ratelimit-remaining"] = "0";
                r.headers["x-ratelimit-reset"] = std::to_string(clock.now_epoch_seconds() + 300);
                return r;
            };
        ui.handle_button(Button::X);
        NSHB_EXPECT_EQ(http.requests.size(), size_t{2});
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 2); // FTPD refreshed via 304

        // Simulate offline mode after cache expiry: cached FTPD becomes labeled Stale (not deleted, not ReadyToInstall!)
        clock.advance(7 * 3600);
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = false;
                r.offline = true;
                r.error_message = "No Wi-Fi";
                return r;
            };
        ui.handle_button(Button::X);
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 0);
        NSHB_EXPECT_EQ(ui.summary().new_releases_blocked, 2); // Labeled Stale/Blocked until refreshed
    });

    suite.run("Controller UI navigation, Review defaults to Cancel, Settings ignore/skip and undo", []() {
        TempDir sd("nshb_m3_ui_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        write_bytes(sd.path() + "/switch/ftpd/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));

        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.body = read_fixture("github_ftpd_v3.2.1.json");
                return r;
            };

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        {
            UserSettings opt_in;
            opt_in.allow_pilot_updates = true;
            opt_in.pilot_updates_explicit_consent = true;
            NSHB_EXPECT_TRUE(store.save_settings(opt_in).ok);
        }
        AppController ui(fs, http, clock, store, cat, sd.path(), "");
        ui.initialize();
        ui.handle_button(Button::X);

        // Switch tabs with R -> Updates
        ui.handle_button(Button::R);
        NSHB_EXPECT_EQ(ui.active_screen(), Screen::Updates);

        // Open Review with A -> MUST default focus to Cancel!
        ui.handle_button(Button::A);
        NSHB_EXPECT_EQ(ui.active_screen(), Screen::Review);
        NSHB_EXPECT_FALSE(ui.review().confirm_focused);

        // Pressing A immediately cancels back to Updates without touching any file!
        ui.handle_button(Button::A);
        NSHB_EXPECT_EQ(ui.active_screen(), Screen::Updates);

        // Render frame text to verify legend, experimental pilot label, and layout render cleanly
        std::string frame = ConsoleRenderer::format_frame(ui);
        NSHB_EXPECT_TRUE(frame.find("NSHB Updater") != std::string::npos);
        NSHB_EXPECT_TRUE(frame.find("EXPERIMENTAL PILOT") != std::string::npos);
        NSHB_EXPECT_TRUE(frame.find("[+] Exit") != std::string::npos);

        // Ignore app and then undo in Settings
        ui.toggle_ignore_app("ftpd-pro");
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 0);
        ui.handle_button(Button::R); // History
        ui.handle_button(Button::R); // Settings
        NSHB_EXPECT_EQ(ui.active_screen(), Screen::Settings);

        // Find ignored row and press A to undo
        auto rows = ui.settings_rows();
        int ignore_idx = -1;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].kind == SettingsRow::Kind::IgnoredApp) ignore_idx = static_cast<int>(i);
        }
        NSHB_EXPECT_TRUE(ignore_idx >= 0);
        for (int i = 0; i < ignore_idx; ++i) ui.handle_button(Button::Down);
        ui.handle_button(Button::A); // Undo ignore!
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 1);

        // Skip release and undo
        ui.toggle_skip_release("ftpd-pro", "v3.2.1");
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 0);
        ui.toggle_skip_release("ftpd-pro", "v3.2.1");
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 1);

        // '+' requests clean exit when idle
        NSHB_EXPECT_FALSE(ui.should_exit());
        ui.handle_button(Button::Plus);
        NSHB_EXPECT_TRUE(ui.should_exit());
    });

    suite.run("HTTPS redirect host allowlist rejects HTTP and unapproved domains", []() {
        auto hosts = approved_github_download_hosts();
        NSHB_EXPECT_EQ(extract_https_host("https://objects.githubusercontent.com/file.nro"),
                       std::string("objects.githubusercontent.com"));
        NSHB_EXPECT_TRUE(is_host_allowed("objects.githubusercontent.com", hosts));
        NSHB_EXPECT_FALSE(is_host_allowed("evil.example.com", hosts));
        NSHB_EXPECT_EQ(extract_https_host("http://github.com/file.nro"), std::string(""));
        NSHB_EXPECT_EQ(extract_https_host("https://user@github.com/file.nro"), std::string(""));
    });

    suite.run("Option B 3-column grid navigation moves across columns and rows cleanly", []() {
        TempDir sd("nshb_m3_grid_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        for (int i = 1; i <= 5; ++i) {
            write_bytes(sd.path() + "/switch/app" + std::to_string(i) + ".nro",
                        make_synthetic_nro("App " + std::to_string(i), "Dev", "1.0.0"));
        }

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        AppController ui(fs, http, clock, store, cat, sd.path(), "");
        ui.initialize();

        NSHB_EXPECT_EQ(ui.selected_index(), 0);
        ui.handle_button(Button::Right);
        NSHB_EXPECT_EQ(ui.selected_index(), 1);
        ui.handle_button(Button::Down); // +3 columns -> index 4
        NSHB_EXPECT_EQ(ui.selected_index(), 4);
        ui.handle_button(Button::Up);   // -3 columns -> index 1
        NSHB_EXPECT_EQ(ui.selected_index(), 1);
        ui.handle_button(Button::Left);
        NSHB_EXPECT_EQ(ui.selected_index(), 0);
    });

    suite.run("Stale/expired/rate-limited/future cache metadata is rejected across reload and delayed start, while offline restore stays independent", []() {
        TempDir sd("nshb_m3_freshness_");
        PosixFileSystem fs;
        const int64_t t0 = 1766832000;
        FakeClock clock(t0);
        MockHttpClient http;

        std::string old_std = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "FRESH_310");
        std::string new_std = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "FRESH_321");
        std::string std_path = sd.path() + "/switch/ftpd/ftpd.nro";
        write_bytes(std_path, old_std);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UserSettings opted_in;
        opted_in.allow_pilot_updates = true;
        opted_in.pilot_updates_explicit_consent = true;
        NSHB_EXPECT_TRUE(store.save_settings(opted_in).ok);

        ScanOptions sopts;
        sopts.sd_root = sd.path();
        auto scan = scan_installed_nros(fs, sopts);
        cat.match_inventory(fs, scan.entries);

        // 1. Save valid newer release marked Stale and checked 7 hours ago -> reload with 6-hour default -> MUST reject!
        CachedRelease stale_rel;
        NSHB_EXPECT_TRUE(parse_github_release_json("mtheall/ftpd",
                                                   read_fixture("github_ftpd_v3.2.1.json"),
                                                   t0 - 7 * 3600,
                                                   stale_rel));
        stale_rel.status = ReleaseCheckStatus::Stale;
        stale_rel.last_attempt_epoch = t0 - 60;
        stale_rel.error_message = "Offline during previous refresh";
        NSHB_EXPECT_TRUE(store.save_cache({{"mtheall/ftpd", stale_rel}}).ok);

        auto reloaded_cache = store.load_cache();
        NSHB_EXPECT_TRUE(reloaded_cache.count("mtheall/ftpd") == 1);
        NSHB_EXPECT_EQ(reloaded_cache.at("mtheall/ftpd").status, ReleaseCheckStatus::Stale);
        NSHB_EXPECT_EQ(reloaded_cache.at("mtheall/ftpd").checked_at_epoch, t0 - 7 * 3600);
        NSHB_EXPECT_EQ(reloaded_cache.at("mtheall/ftpd").last_attempt_epoch, t0 - 60);

        auto evals_stale = evaluate_inventory(scan.entries, cat, reloaded_cache, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_stale.size(), size_t{1});
        NSHB_EXPECT_EQ(evals_stale[0].eligibility, EligibilityStatus::NewReleaseFound);

        UpdaterEngine engine(fs, http, clock, store, cat);
        NSHB_EXPECT_FALSE(engine.preflight_update(evals_stale[0]).ok);

        // 2. Boundary checks: just before expiry (6h - 1s) ACCEPTED, exactly at expiry (6h) REJECTED!
        CachedRelease fresh_rel;
        NSHB_EXPECT_TRUE(parse_github_release_json("mtheall/ftpd",
                                                   read_fixture("github_ftpd_v3.2.1.json"),
                                                   t0,
                                                   fresh_rel));
        fresh_rel.etag = "\"etag-boundary\"";
        NSHB_EXPECT_TRUE(store.save_cache({{"mtheall/ftpd", fresh_rel}}).ok);

        // Just before expiry: t0 + 6*3600 - 1
        clock.set(t0 + 6 * 3600 - 1);
        auto cache_before = store.load_cache(nullptr, opted_in.cache_lifetime_seconds);
        NSHB_EXPECT_EQ(cache_before.at("mtheall/ftpd").status, ReleaseCheckStatus::Cached);
        auto evals_before = evaluate_inventory(scan.entries, cat, cache_before, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_before[0].eligibility, EligibilityStatus::ReadyToInstall);
        auto pf_before = engine.preflight_update(evals_before[0]);
        NSHB_EXPECT_TRUE(pf_before.ok);

        // Delayed operation recheck: advance 1 second -> EXACTLY at expiry (t0 + 6*3600)!
        clock.set(t0 + 6 * 3600);
        // Preflight must now reject, AND execute_update with the earlier ApprovalToken must recheck and reject without downloading!
        NSHB_EXPECT_FALSE(engine.preflight_update(evals_before[0]).ok);
        http.requests.clear();
        auto delayed_out = engine.execute_update(evals_before[0], pf_before.approval);
        NSHB_EXPECT_FALSE(delayed_out.ok);
        NSHB_EXPECT_TRUE(delayed_out.return_to_review);
        NSHB_EXPECT_EQ(http.requests.size(), size_t{0});

        auto cache_at = store.load_cache(nullptr, opted_in.cache_lifetime_seconds);
        NSHB_EXPECT_EQ(cache_at.at("mtheall/ftpd").status, ReleaseCheckStatus::Stale);
        auto evals_at = evaluate_inventory(scan.entries, cat, cache_at, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_at[0].eligibility, EligibilityStatus::NewReleaseFound);

        // 3. Clock rollback (checked_at_epoch in the future) -> MUST reject!
        clock.set(t0 - 120);
        auto cache_future = store.load_cache(nullptr, opted_in.cache_lifetime_seconds);
        NSHB_EXPECT_EQ(cache_future.at("mtheall/ftpd").status, ReleaseCheckStatus::Stale);
        auto evals_future = evaluate_inventory(scan.entries, cat, cache_future, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_future[0].eligibility, EligibilityStatus::NewReleaseFound);
        NSHB_EXPECT_FALSE(engine.preflight_update(evals_future[0]).ok);

        // 4. Missing checked_at_epoch -> MUST reject!
        clock.set(t0 + 10);
        CachedRelease no_ts = fresh_rel;
        no_ts.checked_at_epoch = 0;
        no_ts.last_attempt_epoch = 0;
        auto evals_nots = evaluate_inventory(scan.entries, cat, {{"mtheall/ftpd", no_ts}}, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_nots[0].eligibility, EligibilityStatus::NewReleaseFound);

        // 5. Failed refresh followed by restart preserves Stale/RateLimited state and distinguishes last_attempt_epoch from checked_at_epoch!
        clock.set(t0 + 100);
        std::map<std::string, CachedRelease> live_cache{{"mtheall/ftpd", fresh_rel}};
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 429;
                r.headers["retry-after"] = "300";
                return r;
            };
        GitHubReleaseChecker checker(http, clock);
        auto ftpd_rule = cat.find_by_app_id("ftpd-pro");
        NSHB_EXPECT_TRUE(ftpd_rule.has_value());
        auto rl_sum = checker.check_repositories({*ftpd_rule}, live_cache, opted_in.cache_lifetime_seconds, true);
        NSHB_EXPECT_EQ(rl_sum.repos_rate_limited, 1);
        NSHB_EXPECT_EQ(live_cache.at("mtheall/ftpd").status, ReleaseCheckStatus::RateLimited);
        NSHB_EXPECT_EQ(live_cache.at("mtheall/ftpd").checked_at_epoch, t0);
        NSHB_EXPECT_EQ(live_cache.at("mtheall/ftpd").last_attempt_epoch, t0 + 100);
        NSHB_EXPECT_TRUE(store.save_cache(live_cache).ok);

        // Restart: reload cache -> MUST remain RateLimited and blocked!
        auto reloaded_rl = store.load_cache(nullptr, opted_in.cache_lifetime_seconds);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").status, ReleaseCheckStatus::RateLimited);
        auto evals_rl = evaluate_inventory(scan.entries, cat, reloaded_rl, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_rl[0].eligibility, EligibilityStatus::NewReleaseFound);

        // 6. Valid 304 after rate limit window expires refreshes metadata and re-enables install!
        clock.advance(400);
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest& req) {
                NSHB_EXPECT_TRUE(req.headers.count("If-None-Match") == 1);
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 304;
                r.headers["x-ratelimit-remaining"] = "59";
                return r;
            };
        auto ok304 = checker.check_repositories({*ftpd_rule}, reloaded_rl, opted_in.cache_lifetime_seconds, false);
        NSHB_EXPECT_EQ(ok304.repos_fresh, 1);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").status, ReleaseCheckStatus::Fresh);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").checked_at_epoch, clock.now_epoch_seconds());
        auto evals_304 = evaluate_inventory(scan.entries, cat, reloaded_rl, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_304[0].eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_TRUE(engine.preflight_update(evals_304[0]).ok);

        // 6b. Failed offline refresh followed by restart stays Stale until a successful HTTP 200 refreshes it!
        clock.advance(120);
        int64_t last_good_ts = reloaded_rl.at("mtheall/ftpd").checked_at_epoch;
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = false;
                r.offline = true;
                r.error_message = "Temporary Wi-Fi drop";
                return r;
            };
        auto fail_sum = checker.check_repositories({*ftpd_rule}, reloaded_rl, opted_in.cache_lifetime_seconds, true);
        NSHB_EXPECT_EQ(fail_sum.repos_failed, 1);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").status, ReleaseCheckStatus::Stale);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").checked_at_epoch, last_good_ts);
        NSHB_EXPECT_EQ(reloaded_rl.at("mtheall/ftpd").last_attempt_epoch, clock.now_epoch_seconds());
        NSHB_EXPECT_TRUE(store.save_cache(reloaded_rl).ok);

        auto reloaded_after_fail = store.load_cache(nullptr, opted_in.cache_lifetime_seconds);
        NSHB_EXPECT_EQ(reloaded_after_fail.at("mtheall/ftpd").status, ReleaseCheckStatus::Stale);
        auto evals_after_fail = evaluate_inventory(scan.entries, cat, reloaded_after_fail, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_after_fail[0].eligibility, EligibilityStatus::NewReleaseFound);
        NSHB_EXPECT_FALSE(engine.preflight_update(evals_after_fail[0]).ok);

        // Refresh with HTTP 200 -> restores freshness and re-enables install!
        clock.advance(30);
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.headers["etag"] = "\"etag-200-new\"";
                r.body = read_fixture("github_ftpd_v3.2.1.json");
                return r;
            };
        auto ok200 = checker.check_repositories({*ftpd_rule}, reloaded_after_fail, opted_in.cache_lifetime_seconds, false);
        NSHB_EXPECT_EQ(ok200.repos_fresh, 1);
        NSHB_EXPECT_EQ(reloaded_after_fail.at("mtheall/ftpd").status, ReleaseCheckStatus::Fresh);
        NSHB_EXPECT_EQ(reloaded_after_fail.at("mtheall/ftpd").checked_at_epoch, clock.now_epoch_seconds());
        auto evals_200 = evaluate_inventory(scan.entries, cat, reloaded_after_fail, opted_in, clock.now_epoch_seconds());
        NSHB_EXPECT_EQ(evals_200[0].eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_TRUE(engine.preflight_update(evals_200[0]).ok);

        // 7. Offline restore stays completely independent of expired cache AND allow_pilot_updates == false!
        UserSettings read_only_settings;
        read_only_settings.allow_pilot_updates = false;
        read_only_settings.pilot_updates_explicit_consent = false;
        NSHB_EXPECT_TRUE(store.save_settings(read_only_settings).ok);
        clock.advance(48 * 3600); // Cache is wildly expired!

        std::string bk_path = store.paths().backups_dir + "/ftpd_bk.nro";
        write_bytes(bk_path, old_std);
        write_bytes(std_path, new_std);
        BackupRecord bk;
        bk.backup_id = "bk_indep";
        bk.app_id = "ftpd-pro";
        bk.variant = "standard";
        bk.display_name = "FTPD Pro";
        bk.original_target_path = std_path;
        bk.backup_file_path = bk_path;
        bk.version = "3.1.0";
        bk.sha256 = Sha256::hash_string_hex(old_std);
        bk.file_size = old_std.size();
        bk.created_at_epoch = t0;
        bk.verified = true;
        NSHB_EXPECT_TRUE(store.save_backups({bk}).ok);

        OfflineHttpClient offline_http;
        UpdaterEngine offline_engine(fs, offline_http, clock, store, cat);
        auto rpf = offline_engine.preflight_restore(bk);
        NSHB_EXPECT_TRUE(rpf.ok);
        auto rres = offline_engine.execute_restore(bk, rpf.approval);
        NSHB_EXPECT_TRUE(rres.ok);
        NSHB_EXPECT_EQ(read_bytes(std_path), old_std);
    });

    suite.run("Pilot updates default to false for new/invalid settings and require explicit opt-in for legacy v0.1.0 settings", []() {
        TempDir sd("nshb_m3_pilot_consent_");
        PosixFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        write_bytes(sd.path() + "/switch/ftpd/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));
        http.text_handlers["https://api.github.com/repos/mtheall/ftpd/releases/latest"] =
            [&](const HttpRequest&) {
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.body = read_fixture("github_ftpd_v3.2.1.json");
                return r;
            };

        // 1. Default UserSettings must have allow_pilot_updates == false
        UserSettings def;
        NSHB_EXPECT_FALSE(def.allow_pilot_updates);
        NSHB_EXPECT_FALSE(def.pilot_updates_explicit_consent);

        // 2. Missing settings.json loads allow_pilot_updates == false
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        auto loaded_new = store.load_settings();
        NSHB_EXPECT_FALSE(loaded_new.allow_pilot_updates);

        // 3. Invalid settings.json preserves corrupt file and returns allow_pilot_updates == false
        write_bytes(store.paths().settings_file, "{bad settings json");
        std::vector<std::string> warnings;
        auto loaded_bad = store.load_settings(&warnings);
        NSHB_EXPECT_FALSE(loaded_bad.allow_pilot_updates);
        NSHB_EXPECT_TRUE(!warnings.empty());

        // 4. Legacy v0.1.0 settings.json with auto-saved allow_pilot_updates=true (no recorded consent)
        // MUST require one explicit opt-in while preserving cache_lifetime_seconds, ignored_app_ids, skipped_releases!
        write_bytes(store.paths().settings_file, R"({
  "schema_version": 1,
  "cache_lifetime_seconds": 3600,
  "allow_pilot_updates": true,
  "ignored_app_ids": ["jksv"],
  "skipped_releases": {"ftpd-pro": "v3.2.0"}
})");
        warnings.clear();
        auto loaded_legacy = store.load_settings(&warnings);
        NSHB_EXPECT_FALSE(loaded_legacy.allow_pilot_updates);
        NSHB_EXPECT_FALSE(loaded_legacy.pilot_updates_explicit_consent);
        NSHB_EXPECT_EQ(loaded_legacy.cache_lifetime_seconds, int64_t{3600});
        NSHB_EXPECT_EQ(loaded_legacy.ignored_app_ids.size(), size_t{1});
        NSHB_EXPECT_EQ(loaded_legacy.ignored_app_ids[0], std::string("jksv"));
        NSHB_EXPECT_TRUE(loaded_legacy.skipped_releases.count("ftpd-pro") == 1);
        NSHB_EXPECT_EQ(loaded_legacy.skipped_releases.at("ftpd-pro"), std::string("v3.2.0"));
        NSHB_EXPECT_TRUE(!warnings.empty());

        // 5. Through AppController: legacy user sees pilot candidate blocked until explicit Settings opt-in!
        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        AppController ui(fs, http, clock, store, cat, sd.path(), "");
        ui.initialize();
        NSHB_EXPECT_FALSE(ui.settings().allow_pilot_updates);
        NSHB_EXPECT_EQ(ui.settings().cache_lifetime_seconds, int64_t{3600});

        ui.handle_button(Button::X);
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 0);
        NSHB_EXPECT_EQ(ui.summary().new_releases_blocked, 1);

        // Navigate to Settings -> toggle Allow experimental pilot updates ON (explicit opt-in!)
        ui.handle_button(Button::L); // Settings
        NSHB_EXPECT_EQ(ui.active_screen(), Screen::Settings);
        ui.handle_button(Button::Down); // Row 1: AllowPilotUpdates
        ui.handle_button(Button::A);    // Explicit opt-in!
        NSHB_EXPECT_TRUE(ui.settings().allow_pilot_updates);
        NSHB_EXPECT_TRUE(ui.settings().pilot_updates_explicit_consent);
        NSHB_EXPECT_EQ(ui.summary().ready_updates, 1);

        // Reload in a fresh AppController -> explicit opt-in persists and other settings remain preserved!
        AppController ui2(fs, http, clock, store, cat, sd.path(), "");
        ui2.initialize();
        NSHB_EXPECT_TRUE(ui2.settings().allow_pilot_updates);
        NSHB_EXPECT_TRUE(ui2.settings().pilot_updates_explicit_consent);
        NSHB_EXPECT_EQ(ui2.settings().cache_lifetime_seconds, int64_t{3600});
        NSHB_EXPECT_EQ(ui2.settings().ignored_app_ids.size(), size_t{1});
        NSHB_EXPECT_EQ(ui2.summary().ready_updates, 1);

        // Review screen must visibly mark experimental pilot status
        ui2.handle_button(Button::R); // Updates
        ui2.handle_button(Button::A); // Review
        std::string review_frame = ConsoleRenderer::format_frame(ui2);
        NSHB_EXPECT_TRUE(review_frame.find("Experimental pilot") != std::string::npos);
    });

    return suite.exit_code();
}
