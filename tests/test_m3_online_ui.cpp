#include "core/catalog.hpp"
#include "core/github_client.hpp"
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

        // Render frame text to verify legend and layout render cleanly
        std::string frame = ConsoleRenderer::format_frame(ui);
        NSHB_EXPECT_TRUE(frame.find("NSHB Updater") != std::string::npos);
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

    return suite.exit_code();
}
