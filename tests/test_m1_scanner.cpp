#include "core/catalog.hpp"
#include "core/nro_parser.hpp"
#include "core/path_utils.hpp"
#include "core/scanner.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <unistd.h>

using namespace nshb::core;
using namespace nshb::test;

int main() {
    TestSuite suite("M1_Scanner");

    suite.run("Valid loose and nested NROs, corrupt, bad-offset, missing-version, self-excluded, read-only", []() {
        TempDir sd("nshb_m1_");
        FaultInjectingFileSystem fs;

        // 1. Loose valid NRO
        write_bytes(sd.path() + "/switch/ftpd.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));
        // 2. Folder-based valid NRO
        write_bytes(sd.path() + "/switch/JKSV/JKSV.nro",
                    make_synthetic_nro("JKSV", "J-D-K", "11/10/2025"));
        // 3. Valid NRO without NACP -> Unknown version
        write_bytes(sd.path() + "/switch/homebrew_no_ver.nro",
                    make_synthetic_nro("NoVer", "Anon", "", false, false));
        // 4. Valid NRO with empty display_version -> Unknown version
        write_bytes(sd.path() + "/switch/empty_ver.nro",
                    make_synthetic_nro("EmptyVer", "Anon", "", true, true));
        // 5. Corrupt magic NRO -> InvalidFile
        write_bytes(sd.path() + "/switch/corrupt.nro", std::string(512, 'X'));
        // 6. Out-of-bounds ASET NACP offset -> InvalidFile
        {
            std::string bad = make_synthetic_nro("BadOffset", "Anon", "1.0.0", true, true);
            // Corrupt nacp.offset at 0x200 + 0x18 to 0xFFFFFF
            bad[0x200 + 0x18] = static_cast<char>(0xFF);
            bad[0x200 + 0x19] = static_cast<char>(0xFF);
            bad[0x200 + 0x1A] = static_cast<char>(0xFF);
            write_bytes(sd.path() + "/switch/bad_offset.nro", bad);
        }
        // 7. Updater itself (must be excluded)
        write_bytes(sd.path() + "/switch/NSHB-Updater/NSHB-Updater.nro",
                    make_synthetic_nro("NSHB Updater", "maynbyte", "0.1.0"));
        // 8. Updater data/staging/backup locations (must be excluded)
        write_bytes(sd.path() + "/config/nshb-updater/backups/old.nro",
                    make_synthetic_nro("ftpd pro", "mtheall", "3.0.0"));

        // Enforce strictly read-only scanning: zero writes!
        fs.force_read_only = true;

        ScanOptions opts;
        opts.sd_root = sd.path();
        opts.self_executable_path = sd.path() + "/switch/NSHB-Updater/NSHB-Updater.nro";

        int progressive_count = 0;
        ScanResult res = scan_installed_nros(fs, opts, [&](const InstalledEntry&) {
            progressive_count++;
        });

        NSHB_EXPECT_FALSE(res.incomplete);
        NSHB_EXPECT_EQ(fs.write_call_count, 0);
        NSHB_EXPECT_EQ(res.entries.size(), size_t{6});
        NSHB_EXPECT_EQ(progressive_count, 6);

        auto find_by_rel = [&](const std::string& rel) -> const InstalledEntry* {
            for (const auto& e : res.entries) {
                if (e.relative_path == rel) return &e;
            }
            return nullptr;
        };

        auto* ftpd = find_by_rel("switch/ftpd.nro");
        NSHB_EXPECT_TRUE(ftpd != nullptr);
        NSHB_EXPECT_EQ(ftpd->scan_status, ScanStatus::Valid);
        NSHB_EXPECT_EQ(ftpd->metadata.title, std::string("ftpd pro"));
        NSHB_EXPECT_EQ(ftpd->metadata.author, std::string("mtheall"));
        NSHB_EXPECT_EQ(ftpd->metadata.display_version, std::string("3.1.0"));

        auto* jksv = find_by_rel("switch/JKSV/JKSV.nro");
        NSHB_EXPECT_TRUE(jksv != nullptr);
        NSHB_EXPECT_EQ(jksv->scan_status, ScanStatus::Valid);
        NSHB_EXPECT_EQ(jksv->metadata.display_version, std::string("11/10/2025"));

        auto* nover = find_by_rel("switch/homebrew_no_ver.nro");
        NSHB_EXPECT_TRUE(nover != nullptr);
        NSHB_EXPECT_EQ(nover->scan_status, ScanStatus::UnknownVersion);

        auto* emptyv = find_by_rel("switch/empty_ver.nro");
        NSHB_EXPECT_TRUE(emptyv != nullptr);
        NSHB_EXPECT_EQ(emptyv->scan_status, ScanStatus::UnknownVersion);

        auto* corrupt = find_by_rel("switch/corrupt.nro");
        NSHB_EXPECT_TRUE(corrupt != nullptr);
        NSHB_EXPECT_EQ(corrupt->scan_status, ScanStatus::InvalidFile);

        auto* badoff = find_by_rel("switch/bad_offset.nro");
        NSHB_EXPECT_TRUE(badoff != nullptr);
        NSHB_EXPECT_EQ(badoff->scan_status, ScanStatus::InvalidFile);

        // Self executable must NOT appear
        NSHB_EXPECT_TRUE(find_by_rel("switch/NSHB-Updater/NSHB-Updater.nro") == nullptr);
    });

    suite.run("Depth bounds, entry limits, symlink rejection, and case-collision detection", []() {
        TempDir sd("nshb_m1_bounds_");
        nshb::platform::PosixFileSystem fs;

        // Case-insensitive path collision on Linux
        write_bytes(sd.path() + "/switch/App.nro", make_synthetic_nro("App", "Dev", "1.0.0"));
        write_bytes(sd.path() + "/switch/app.nro", make_synthetic_nro("App", "Dev", "1.0.0"));

        // Deeply nested directory beyond max_depth
        write_bytes(sd.path() + "/switch/a/b/c/d/e/too_deep.nro",
                    make_synthetic_nro("Deep", "Dev", "1.0.0"));

        // Symlink alias
        ::symlink((sd.path() + "/switch/App.nro").c_str(),
                  (sd.path() + "/switch/alias.nro").c_str());

        ScanOptions opts;
        opts.sd_root = sd.path();
        opts.max_depth = 3;
        ScanResult res = scan_installed_nros(fs, opts);

        NSHB_EXPECT_TRUE(res.incomplete);
        NSHB_EXPECT_EQ(res.entries.size(), size_t{2});
        for (const auto& e : res.entries) {
            NSHB_EXPECT_EQ(e.scan_status, ScanStatus::PathCollision);
        }
    });

    suite.run("Duplicates are grouped without hiding either copy", []() {
        TempDir sd("nshb_m1_dups_");
        nshb::platform::PosixFileSystem fs;

        write_bytes(sd.path() + "/switch/ftpd.nro", make_synthetic_nro("ftpd pro", "mtheall", "3.1.0"));
        write_bytes(sd.path() + "/switch/ftpd/ftpd.nro", make_synthetic_nro("ftpd pro", "mtheall", "3.2.0"));

        auto cat_res = Catalog::load_from_file(fs, std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json");
        NSHB_EXPECT_TRUE(cat_res.ok);
        Catalog cat(cat_res.entries);

        ScanOptions opts;
        opts.sd_root = sd.path();
        ScanResult res = scan_installed_nros(fs, opts);
        cat.match_inventory(fs, res.entries);

        NSHB_EXPECT_EQ(res.entries.size(), size_t{2});
        for (const auto& e : res.entries) {
            NSHB_EXPECT_EQ(e.duplicate_count, 2);
            NSHB_EXPECT_EQ(e.duplicate_group_id, std::string("app:ftpd-pro"));
            NSHB_EXPECT_EQ(e.match_status, MatchStatus::NeedsReview);
            NSHB_EXPECT_EQ(e.ownership, OwnershipStatus::AmbiguousDuplicate);
        }
    });

    return suite.exit_code();
}
