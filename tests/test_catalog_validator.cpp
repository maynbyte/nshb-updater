#include "core/catalog.hpp"
#include "core/json.hpp"
#include "core/sha256.hpp"
#include "platform/posix_fs.hpp"
#include "test_framework.hpp"

using namespace nshb::core;
using namespace nshb::test;

int main() {
    TestSuite suite("Catalog_And_Crypto_Validator");

    suite.run("FIPS 180-4 SHA-256 test vectors and GitHub digest prefix normalization", []() {
        NSHB_EXPECT_EQ(
            Sha256::hash_string_hex(""),
            std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
        NSHB_EXPECT_EQ(
            Sha256::hash_string_hex("abc"),
            std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        NSHB_EXPECT_EQ(
            Sha256::normalize_hex_digest("SHA256:CC8B2B335CCBE1BF1215A29C4EF3698EFFC879D3DDDE2C6C0DE505D14BC39C90"),
            std::string("cc8b2b335ccbe1bf1215a29c4ef3698effc879d3ddde2c6c0de505d14bc39c90"));
        NSHB_EXPECT_EQ(Sha256::normalize_hex_digest("not-a-digest"), std::string(""));
    });

    suite.run("JSON roundtrip and malformed input rejection", []() {
        auto ok = parse_json(R"({"a":123,"b":"hello\nworld","c":[true,null,-42]})");
        NSHB_EXPECT_TRUE(ok.ok);
        NSHB_EXPECT_EQ(ok.value.get("a")->as_int(), int64_t{123});
        NSHB_EXPECT_EQ(ok.value.get("b")->as_string(), std::string("hello\nworld"));
        NSHB_EXPECT_EQ(ok.value.get("c")->as_array().size(), size_t{3});

        auto bad = parse_json(R"({"unterminated": [1, 2)");
        NSHB_EXPECT_FALSE(bad.ok);
    });

    suite.run("Bundled romfs/catalog.json passes full schema and policy validation", []() {
        nshb::platform::PosixFileSystem fs;
        std::string catalog_path = std::string(NSHB_SOURCE_DIR) + "/romfs/catalog.json";
        auto res = Catalog::load_from_file(fs, catalog_path);
        if (!res.ok) {
            for (const auto& e : res.errors) {
                std::fprintf(stderr, "Catalog error: %s\n", e.c_str());
            }
        }
        NSHB_EXPECT_TRUE(res.ok);
        NSHB_EXPECT_EQ(res.schema_version, 1);
        NSHB_EXPECT_EQ(res.entries.size(), size_t{22});

        Catalog cat(res.entries);
        auto ftpd_std = cat.find_by_app_id("ftpd-pro");
        auto ftpd_cls = cat.find_by_app_id("ftpd-classic");
        auto jksv = cat.find_by_app_id("jksv");
        auto moon = cat.find_by_app_id("moonlight-switch");
        auto checkpoint = cat.find_by_app_id("checkpoint");
        auto goldleaf = cat.find_by_app_id("goldleaf");
        auto nxthemes = cat.find_by_app_id("nxthemes-installer");
        auto dns90 = cat.find_by_app_id("switch-90dns-tester");
        auto switchfin = cat.find_by_app_id("switchfin");
        auto smd = cat.find_by_app_id("simple-mod-downloader");
        auto swtime = cat.find_by_app_id("switch-time");
        auto sphaira = cat.find_by_app_id("sphaira");
        auto hbmenu = cat.find_by_app_id("hbmenu");
        auto appstore = cat.find_by_app_id("hb-appstore");
        auto self = cat.find_by_app_id("nshb-updater");

        NSHB_EXPECT_TRUE(ftpd_std.has_value());
        NSHB_EXPECT_TRUE(ftpd_cls.has_value());
        NSHB_EXPECT_TRUE(jksv.has_value());
        NSHB_EXPECT_TRUE(moon.has_value());
        NSHB_EXPECT_TRUE(checkpoint.has_value());
        NSHB_EXPECT_TRUE(goldleaf.has_value());
        NSHB_EXPECT_TRUE(nxthemes.has_value());
        NSHB_EXPECT_TRUE(dns90.has_value());
        NSHB_EXPECT_TRUE(switchfin.has_value());
        NSHB_EXPECT_TRUE(smd.has_value());
        NSHB_EXPECT_TRUE(swtime.has_value());
        NSHB_EXPECT_TRUE(sphaira.has_value());
        NSHB_EXPECT_TRUE(hbmenu.has_value());
        NSHB_EXPECT_TRUE(appstore.has_value());
        NSHB_EXPECT_TRUE(self.has_value());

        // Policy invariants from Section 2
        NSHB_EXPECT_NE(ftpd_std->asset_rule.exact_name, ftpd_cls->asset_rule.exact_name);
        NSHB_EXPECT_EQ(jksv->version_format, VersionFormat::DateMDY);
        NSHB_EXPECT_EQ(nxthemes->tag_prefix, std::string("nxt-"));
        NSHB_EXPECT_EQ(sphaira->support_status, SupportStatus::InfoOnly);
        NSHB_EXPECT_FALSE(sphaira->allow_update_in_v01);
        NSHB_EXPECT_EQ(hbmenu->support_status, SupportStatus::InfoOnly);
        NSHB_EXPECT_FALSE(hbmenu->allow_update_in_v01);
        NSHB_EXPECT_EQ(appstore->support_status, SupportStatus::InfoOnly);
        NSHB_EXPECT_FALSE(appstore->allow_update_in_v01);
        NSHB_EXPECT_EQ(self->support_status, SupportStatus::SelfExcluded);
        NSHB_EXPECT_FALSE(self->allow_update_in_v01);
    });

    return suite.exit_code();
}
