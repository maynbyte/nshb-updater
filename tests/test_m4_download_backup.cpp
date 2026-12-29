#include "core/catalog.hpp"
#include "core/eligibility.hpp"
#include "core/scanner.hpp"
#include "core/sha256.hpp"
#include "core/state_store.hpp"
#include "core/updater.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace nshb::core;
using namespace nshb::platform;
using namespace nshb::test;

namespace {

EvaluatedApp make_ready_ftpd(const std::string& sd_root,
                             IFileSystem& fs,
                             const Catalog& cat,
                             const std::string& new_nro_bytes,
                             const std::string& advertised_sha,
                             uint64_t advertised_size,
                             int64_t now_epoch = 1766832000) {
    ScanOptions sopts;
    sopts.sd_root = sd_root;
    auto scan = scan_installed_nros(fs, sopts);
    cat.match_inventory(fs, scan.entries);

    CachedRelease rel;
    rel.repo_key = "mtheall/ftpd";
    rel.release_id = 999;
    rel.tag_name = "v3.2.1";
    rel.checked_at_epoch = now_epoch;
    rel.last_attempt_epoch = now_epoch;
    rel.status = ReleaseCheckStatus::Fresh;
    ReleaseAsset a;
    a.asset_id = 888;
    a.name = "ftpd.nro";
    a.size = advertised_size;
    a.download_url = "https://github.com/mtheall/ftpd/releases/download/v3.2.1/ftpd.nro";
    a.sha256 = advertised_sha;
    rel.assets.push_back(a);

    (void)new_nro_bytes;
    UserSettings settings;
    settings.allow_pilot_updates = true;
    settings.pilot_updates_explicit_consent = true;
    auto evals = evaluate_inventory(scan.entries, cat, {{"mtheall/ftpd", rel}}, settings, now_epoch);
    return evals.at(0);
}

} // namespace

int main() {
    TestSuite suite("M4_Download_Backup");

    suite.run("Wrong SHA-256 leaves original file byte-for-byte unchanged and cleans staging", []() {
        TempDir sd("nshb_m4_sha_");
        FaultInjectingFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0", true, true, "OLD_PAYLOAD");
        std::string new_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "NEW_PAYLOAD");
        std::string wrong_sha = Sha256::hash_string_hex("DIFFERENT_CONTENT");

        std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
        write_bytes(target, old_bytes);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        auto app = make_ready_ftpd(sd.path(), fs, cat, new_bytes, wrong_sha, new_bytes.size());
        NSHB_EXPECT_EQ(app.eligibility, EligibilityStatus::ReadyToInstall);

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

        auto res = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_FALSE(res.ok);
        NSHB_EXPECT_EQ(read_bytes(target), old_bytes);
        NSHB_EXPECT_FALSE(fs.exists(res.record.staged_path));
    });

    suite.run("Short download, wrong variant NRO payload, insufficient space, failed backup, and cancel", []() {
        TempDir sd("nshb_m4_faults_");
        FaultInjectingFileSystem fs;
        FakeClock clock(1766832000);
        MockHttpClient http;

        std::string old_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.1.0");
        std::string new_bytes = make_synthetic_nro("ftpd pro", "mtheall", "3.2.1", true, true, "V321");
        std::string new_sha = Sha256::hash_string_hex(new_bytes);
        std::string target = sd.path() + "/switch/ftpd/ftpd.nro";
        write_bytes(target, old_bytes);

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);
        StateStore store(fs, clock, sd.path() + "/config/nshb-updater");
        UpdaterEngine engine(fs, http, clock, store, cat);

        auto app = make_ready_ftpd(sd.path(), fs, cat, new_bytes, new_sha, new_bytes.size());

        // 1. Insufficient free space blocks at Preflight
        fs.override_free_space = 1024;
        auto pf_low = engine.preflight_update(app);
        NSHB_EXPECT_FALSE(pf_low.ok);
        fs.override_free_space.reset();

        // 2. Short download
        auto pf = engine.preflight_update(app);
        NSHB_EXPECT_TRUE(pf.ok);
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_bytes.data()), new_bytes.size() / 2);
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_bytes.size() / 2;
                return r;
            };
        auto r_short = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_FALSE(r_short.ok);
        NSHB_EXPECT_EQ(read_bytes(target), old_bytes);
        NSHB_EXPECT_FALSE(fs.exists(r_short.record.staged_path));

        // 3. Wrong variant NRO payload (ftpd classic disguised under ftpd.nro with matching SHA!)
        std::string classic_bytes = make_synthetic_nro("ftpd classic", "mtheall", "3.2.1");
        std::string classic_sha = Sha256::hash_string_hex(classic_bytes);
        auto app_wrong_var = make_ready_ftpd(sd.path(), fs, cat, classic_bytes, classic_sha, classic_bytes.size());
        auto pf_wv = engine.preflight_update(app_wrong_var);
        NSHB_EXPECT_TRUE(pf_wv.ok);
        http.download_handlers[pf_wv.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(classic_bytes.data()), classic_bytes.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = classic_bytes.size();
                return r;
            };
        auto r_wv = engine.execute_update(app_wrong_var, pf_wv.approval);
        NSHB_EXPECT_FALSE(r_wv.ok);
        NSHB_EXPECT_EQ(read_bytes(target), old_bytes);

        // 4. Failed backup leaves old file untouched
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_bytes.data()), new_bytes.size());
                HttpResponse r;
                r.transport_ok = true;
                r.status_code = 200;
                r.bytes_received = new_bytes.size();
                return r;
            };
        fs.fail_next_copy = true;
        auto r_bk = engine.execute_update(app, pf.approval);
        NSHB_EXPECT_FALSE(r_bk.ok);
        NSHB_EXPECT_EQ(read_bytes(target), old_bytes);
        NSHB_EXPECT_FALSE(fs.exists(r_bk.record.staged_path));
        NSHB_EXPECT_FALSE(fs.exists(r_bk.record.backup_path));

        // 5. Cancel while downloading removes ONLY staging temp file and leaves live app untouched
        bool cancel_now = false;
        http.download_handlers[pf.approval.download_url] =
            [&](const HttpRequest&, const DownloadDataCallback& on_data, const DownloadProgressCallback&) {
                on_data(reinterpret_cast<const uint8_t*>(new_bytes.data()), 128);
                cancel_now = true;
                on_data(reinterpret_cast<const uint8_t*>(new_bytes.data()) + 128, 128);
                HttpResponse r;
                r.canceled = true;
                return r;
            };
        auto r_canc = engine.execute_update(app, pf.approval, nullptr, [&]() { return cancel_now; });
        NSHB_EXPECT_FALSE(r_canc.ok);
        NSHB_EXPECT_TRUE(r_canc.canceled);
        NSHB_EXPECT_EQ(read_bytes(target), old_bytes);
        NSHB_EXPECT_FALSE(fs.exists(r_canc.record.staged_path));
    });

    return suite.exit_code();
}
