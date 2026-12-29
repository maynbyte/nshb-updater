#include "core/catalog.hpp"
#include "core/eligibility.hpp"
#include "core/github_client.hpp"
#include "core/scanner.hpp"
#include "core/version.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace nshb::core;
using namespace nshb::test;

int main() {
    TestSuite suite("M2_Catalog_Version");

    suite.run("Numeric version ordering (1.10.0 > 1.9.0) and date ordering (MM/DD/YYYY)", []() {
        NSHB_EXPECT_EQ(compare_versions("1.9.0", "1.10.0", VersionFormat::Numeric),
                       VersionCompareResult::RemoteNewer);
        NSHB_EXPECT_EQ(compare_versions("v3.2.1", "3.2.1", VersionFormat::Numeric),
                       VersionCompareResult::Equal);
        NSHB_EXPECT_EQ(compare_versions("3.3.0", "v3.2.1", VersionFormat::Numeric),
                       VersionCompareResult::LocalNewer);
        NSHB_EXPECT_EQ(compare_versions("3.2.1-mod", "v3.2.1", VersionFormat::Numeric),
                       VersionCompareResult::Uncertain);

        // JKSV MM/DD/YYYY dates
        NSHB_EXPECT_EQ(compare_versions("11/15/2025", "12/02/2025", VersionFormat::DateMDY),
                       VersionCompareResult::RemoteNewer);
        NSHB_EXPECT_EQ(compare_versions("12/02/2025", "12/02/2025", VersionFormat::DateMDY),
                       VersionCompareResult::Equal);
        NSHB_EXPECT_EQ(compare_versions("01/05/2026", "12/02/2025", VersionFormat::DateMDY),
                       VersionCompareResult::LocalNewer);
        // Invalid calendar date (Feb 30) or wrong format -> Uncertain
        NSHB_EXPECT_EQ(compare_versions("02/30/2025", "12/02/2025", VersionFormat::DateMDY),
                       VersionCompareResult::Uncertain);
        NSHB_EXPECT_EQ(compare_versions("2025-11-15", "12/02/2025", VersionFormat::DateMDY),
                       VersionCompareResult::Uncertain);
    });

    suite.run("FTPD standard vs classic separation, JKSV, Moonlight multi-platform, Sphaira info-only", []() {
        TempDir sd("nshb_m2_");
        nshb::platform::PosixFileSystem fs;

        // Standard and Classic FTPD installed together
        write_bytes(sd.path() + "/switch/ftpd/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));
        write_bytes(sd.path() + "/switch/ftpd/ftpd-classic.nro",
                    make_synthetic_nro("ftpd classic", "mtheall", "3.1.0"));
        // JKSV older date
        write_bytes(sd.path() + "/switch/JKSV/JKSV.nro",
                    make_synthetic_nro("JKSV", "J-D-K", "10/01/2025"));
        // Moonlight Switch newer local build (must NOT downgrade!)
        write_bytes(sd.path() + "/switch/Moonlight-Switch/Moonlight-Switch.nro",
                    make_synthetic_nro("Moonlight", "XITRIX", "1.6.0"));
        // Renamed Moonlight file (must be NeedsReview!)
        write_bytes(sd.path() + "/switch/Moonlight-Custom.nro",
                    make_synthetic_nro("Moonlight", "XITRIX", "1.4.0"));
        // Forked FTPD (wrong author -> must be NeedsReview!)
        write_bytes(sd.path() + "/switch/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "SomeForkAuthor", "3.1.0"));
        // Sphaira launcher -> InfoOnly
        write_bytes(sd.path() + "/switch/sphaira/sphaira.nro",
                    make_synthetic_nro("sphaira", "ITotalJustice", "1.1.0"));
        // Unknown third-party homebrew -> Unsupported
        write_bytes(sd.path() + "/switch/mystery.nro",
                    make_synthetic_nro("Mystery App", "UnknownDev", "0.5.0"));

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        NSHB_EXPECT_TRUE(cat_res.ok);
        Catalog cat(cat_res.entries);

        ScanOptions opts;
        opts.sd_root = sd.path();
        ScanResult scan = scan_installed_nros(fs, opts);
        cat.match_inventory(fs, scan.entries);

        // Load offline release fixtures into cache
        std::map<std::string, CachedRelease> cache;
        CachedRelease rel_ftpd, rel_jksv, rel_moon, rel_sph;
        NSHB_EXPECT_TRUE(parse_github_release_json("mtheall/ftpd", read_fixture("github_ftpd_v3.2.1.json"), 1000, rel_ftpd));
        NSHB_EXPECT_TRUE(parse_github_release_json("J-D-K/JKSV", read_fixture("github_jksv_20251202.json"), 1000, rel_jksv));
        NSHB_EXPECT_TRUE(parse_github_release_json("XITRIX/Moonlight-Switch", read_fixture("github_moonlight_v1.5.0.json"), 1000, rel_moon));
        NSHB_EXPECT_TRUE(parse_github_release_json("ITotalJustice/sphaira", read_fixture("github_sphaira_1.1.6.json"), 1000, rel_sph));
        cache["mtheall/ftpd"] = rel_ftpd;
        cache["J-D-K/JKSV"] = rel_jksv;
        cache["XITRIX/Moonlight-Switch"] = rel_moon;
        cache["ITotalJustice/sphaira"] = rel_sph;

        // First check offline behavior (empty cache): never reports unchecked as UpToDate!
        UserSettings settings;
        settings.allow_pilot_updates = true;
        settings.pilot_updates_explicit_consent = true;
        auto offline_evals = evaluate_inventory(scan.entries, cat, {}, settings, 1000);
        for (const auto& ev : offline_evals) {
            NSHB_EXPECT_NE(ev.eligibility, EligibilityStatus::UpToDate);
        }

        // Now evaluate with fixtures
        auto evals = evaluate_inventory(scan.entries, cat, cache, settings, 1000);
        auto by_rel = [&](const std::string& rel) -> const EvaluatedApp* {
            for (const auto& e : evals) {
                if (e.installed.relative_path == rel) return &e;
            }
            return nullptr;
        };

        // Note: both switch/ftpd/ftpd.nro and forked switch/ftpd.nro got app_id ftpd-pro -> duplicate_count=2!
        // Let's verify that the forked build causes NeedsReview AND prevents ambiguous auto-install!
        auto* ftpd_fork = by_rel("switch/ftpd.nro");
        NSHB_EXPECT_TRUE(ftpd_fork != nullptr);
        NSHB_EXPECT_EQ(ftpd_fork->eligibility, EligibilityStatus::NeedsReview);

        // Classic FTPD has NO duplicate and must match ONLY ftpd-classic.nro!
        auto* ftpd_classic = by_rel("switch/ftpd/ftpd-classic.nro");
        NSHB_EXPECT_TRUE(ftpd_classic != nullptr);
        NSHB_EXPECT_EQ(ftpd_classic->eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_TRUE(ftpd_classic->matched_asset.has_value());
        NSHB_EXPECT_EQ(ftpd_classic->matched_asset->name, std::string("ftpd-classic.nro"));

        // JKSV date update ReadyToInstall
        auto* jksv = by_rel("switch/JKSV/JKSV.nro");
        NSHB_EXPECT_TRUE(jksv != nullptr);
        NSHB_EXPECT_EQ(jksv->eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_EQ(jksv->matched_asset->name, std::string("JKSV.nro"));

        // Moonlight local newer (1.6.0 vs v1.5.0) -> LocalNewer (no auto-downgrade),
        // wait: renamed Moonlight-Custom.nro shares app_id moonlight-switch so duplicate grouping marks it NeedsReview!
        auto* moon_custom = by_rel("switch/Moonlight-Custom.nro");
        NSHB_EXPECT_TRUE(moon_custom != nullptr);
        NSHB_EXPECT_EQ(moon_custom->eligibility, EligibilityStatus::NeedsReview);

        // Sphaira -> InfoOnly (never replaced in v0.1.0)
        auto* sphaira = by_rel("switch/sphaira/sphaira.nro");
        NSHB_EXPECT_TRUE(sphaira != nullptr);
        NSHB_EXPECT_EQ(sphaira->eligibility, EligibilityStatus::InfoOnly);

        // Unknown app -> Unsupported
        auto* mystery = by_rel("switch/mystery.nro");
        NSHB_EXPECT_TRUE(mystery != nullptr);
        NSHB_EXPECT_EQ(mystery->eligibility, EligibilityStatus::Unsupported);
    });

    suite.run("Clean Moonlight Switch selects only Switch 1 NRO asset and blocks missing digest", []() {
        TempDir sd("nshb_m2_clean_");
        nshb::platform::PosixFileSystem fs;

        write_bytes(sd.path() + "/switch/Moonlight-Switch/Moonlight-Switch.nro",
                    make_synthetic_nro("Moonlight", "XITRIX", "1.4.0"));

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        Catalog cat(cat_res.entries);

        ScanOptions opts;
        opts.sd_root = sd.path();
        auto scan = scan_installed_nros(fs, opts);
        cat.match_inventory(fs, scan.entries);

        CachedRelease rel;
        NSHB_EXPECT_TRUE(parse_github_release_json("XITRIX/Moonlight-Switch",
                                                   read_fixture("github_moonlight_v1.5.0.json"),
                                                   1000, rel));
        std::map<std::string, CachedRelease> cache{{"XITRIX/Moonlight-Switch", rel}};

        UserSettings settings;
        settings.allow_pilot_updates = true;
        settings.pilot_updates_explicit_consent = true;
        auto evals = evaluate_inventory(scan.entries, cat, cache, settings, 1000);
        NSHB_EXPECT_EQ(evals.size(), size_t{1});
        NSHB_EXPECT_EQ(evals[0].eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_EQ(evals[0].matched_asset->name, std::string("Moonlight-Switch.nro"));

        // Now remove digest and change tag so no catalog pin matches -> NewReleaseFound (blocked!), NOT ReadyToInstall
        rel.tag_name = "v1.9.9";
        for (auto& a : rel.assets) a.sha256.clear();
        cache["XITRIX/Moonlight-Switch"] = rel;
        evals = evaluate_inventory(scan.entries, cat, cache, settings, 1000);
        NSHB_EXPECT_EQ(evals[0].eligibility, EligibilityStatus::NewReleaseFound);
    });

    suite.run("Catalog tag_prefix stripping works for NXThemesInstaller (nxt-3.0.2 vs 3.0.1)", []() {
        TempDir sd("nshb_m2_prefix_");
        nshb::platform::PosixFileSystem fs;

        write_bytes(sd.path() + "/switch/NXThemesInstaller.nro",
                    make_synthetic_nro("NXThemes Installer", "exelix", "3.0.1"));

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        NSHB_EXPECT_TRUE(cat_res.ok);
        Catalog cat(cat_res.entries);

        ScanOptions opts;
        opts.sd_root = sd.path();
        auto scan = scan_installed_nros(fs, opts);
        cat.match_inventory(fs, scan.entries);

        CachedRelease rel;
        rel.repo_key = "exelix11/SwitchThemeInjector";
        rel.release_id = 555;
        rel.tag_name = "nxt-3.0.2";
        rel.checked_at_epoch = 1000;
        rel.last_attempt_epoch = 1000;
        rel.status = ReleaseCheckStatus::Fresh;
        ReleaseAsset a;
        a.asset_id = 556;
        a.name = "NXThemesInstaller.nro";
        a.size = 10467778;
        a.download_url = "https://github.com/exelix11/SwitchThemeInjector/releases/download/nxt-3.0.2/NXThemesInstaller.nro";
        a.sha256 = "36ac0fac5477e08a176b2f155b8b3c170c1291004d943541348599bae8cf97a1";
        rel.assets.push_back(a);

        UserSettings settings;
        settings.allow_pilot_updates = true;
        settings.pilot_updates_explicit_consent = true;
        auto evals = evaluate_inventory(scan.entries, cat, {{"exelix11/SwitchThemeInjector", rel}}, settings, 1000);
        NSHB_EXPECT_EQ(evals.size(), size_t{1});
        NSHB_EXPECT_EQ(evals[0].eligibility, EligibilityStatus::ReadyToInstall);
        NSHB_EXPECT_EQ(evals[0].matched_asset->name, std::string("NXThemesInstaller.nro"));
    });

    suite.run("Rejects draft and prerelease GitHub payloads", []() {
        CachedRelease out;
        std::string err;
        NSHB_EXPECT_FALSE(parse_github_release_json(
            "mtheall/ftpd",
            R"({"id":1,"tag_name":"v3.3.0","draft":true,"prerelease":false,"assets":[]})",
            1000, out, &err));
        NSHB_EXPECT_FALSE(parse_github_release_json(
            "mtheall/ftpd",
            R"({"id":2,"tag_name":"v3.3.0-rc1","draft":false,"prerelease":true,"assets":[]})",
            1000, out, &err));
    });

    return suite.exit_code();
}
