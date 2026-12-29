#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

constexpr const char* kAppVersion = "0.1.2";
constexpr const char* kAppUserAgent = "NSHB-Updater/0.1.2 (+https://github.com/maynbyte/nshb-updater)";
constexpr const char* kGitHubApiVersion = "2022-11-28";
constexpr int kCurrentSchemaVersion = 1;

enum class SupportStatus {
    Supported,
    PilotCandidate,
    InfoOnly,
    SelfExcluded,
    Unsupported,
};

enum class PackageType {
    Nro,
    Zip,
    Unknown,
};

enum class VersionFormat {
    Numeric,
    DateMDY,
    DateYMD,
    DateDMY,
    Unknown,
};

enum class ScanStatus {
    Valid,
    UnknownVersion,
    InvalidFile,
    PathCollision,
    ExcludedSelf,
};

enum class MatchStatus {
    Matched,
    NeedsReview,
    InfoOnly,
    SelfExcluded,
    Unsupported,
};

enum class OwnershipStatus {
    VerifiedCatalog,
    AmbiguousDuplicate,
    ExternalManaged,
    Unknown,
};

enum class VersionCompareResult {
    RemoteNewer,
    Equal,
    LocalNewer,
    Uncertain,
};

enum class ReleaseCheckStatus {
    Unchecked,
    Fresh,
    Cached,
    Stale,
    Failed,
    RateLimited,
    Offline,
};

enum class EligibilityStatus {
    Unchecked,
    UpToDate,
    LocalNewer,
    NewReleaseFound,   // Newer release found, but not yet ready/blocked
    ReadyToInstall,    // Meets all checks for user-confirmed single-file update
    NeedsReview,
    InfoOnly,
    Blocked,
    Ignored,
    SkippedRelease,
    Unsupported,
    InvalidFile,
};

enum class TransactionPhase {
    None,
    Preflight,
    Downloading,
    Verifying,
    BackingUp,
    BackedUp,
    MovingOld,
    OldMoved,
    NewInstalled,
    Committed,
    Failed,
    Canceled,
    NeedsManualRecovery,
};

enum class TransactionKind {
    Update,
    Restore,
};

struct IdentityChecks {
    std::vector<std::string> expected_titles;
    std::vector<std::string> expected_authors;
    std::vector<std::string> required_title_tokens;
    std::vector<std::string> forbidden_title_tokens;
    std::vector<std::string> known_sha256;
};

struct AssetRule {
    std::string exact_name;
    PackageType package_type = PackageType::Nro;
    std::string platform = "switch1";
};

struct CatalogEntry {
    std::string app_id;
    std::string variant;
    std::string display_name;
    std::string owner;
    std::string repo;
    std::string switch_generation = "switch1";
    std::vector<std::string> allowed_locations;
    std::vector<std::string> expected_filenames;
    IdentityChecks identity;
    VersionFormat version_format = VersionFormat::Numeric;
    std::string tag_prefix; // Optional tag prefix stripped before version compare (e.g. "nxt-")
    AssetRule asset_rule;
    uint64_t max_size_bytes = 64ULL * 1024ULL * 1024ULL;
    SupportStatus support_status = SupportStatus::PilotCandidate;
    bool allow_update_in_v01 = false;
    std::vector<std::string> protected_paths;
    std::map<std::string, std::string> pinned_release_digests; // tag -> lowercase sha256
    std::string notes;
};

struct NroMetadata {
    bool valid_nro = false;
    bool has_asset_section = false;
    bool has_nacp = false;
    uint64_t file_size = 0;
    uint32_t nro_size = 0;
    uint64_t icon_offset = 0;
    uint64_t icon_size = 0;
    std::string build_id_hex;
    std::string title;
    std::string author;
    std::string display_version;
    std::string error_reason;
};

struct InstalledEntry {
    std::string original_path;         // e.g. "sdmc:/switch/ftpd/ftpd.nro" or relative to root
    std::string relative_path;         // relative to SD root, e.g. "switch/ftpd/ftpd.nro"
    std::string normalized_key;        // case-folded normalized key
    std::string filename;              // basename preserving original case
    uint64_t file_size = 0;
    std::string sha256;                // computed on demand or during scan/matching
    NroMetadata metadata;
    ScanStatus scan_status = ScanStatus::Valid;
    std::string scan_note;

    // Duplicate grouping (never hides copies)
    std::string duplicate_group_id;
    int duplicate_count = 1;

    // Catalog matching
    MatchStatus match_status = MatchStatus::Unsupported;
    OwnershipStatus ownership = OwnershipStatus::Unknown;
    std::string app_id;
    std::string variant;
    std::string matched_display_name;
    std::vector<std::string> identity_evidence;
    std::string match_reason;
};

struct ScanResult {
    std::vector<InstalledEntry> entries;
    bool incomplete = false;
    int directories_visited = 0;
    int files_inspected = 0;
    std::vector<std::string> warnings;
};

struct ReleaseAsset {
    uint64_t asset_id = 0;
    std::string name;
    uint64_t size = 0;
    std::string download_url;
    std::string sha256; // lowercase 64-hex if present in GitHub API digest
};

struct CachedRelease {
    std::string repo_key;      // "owner/repo"
    uint64_t release_id = 0;
    std::string tag_name;
    std::string release_name;
    std::string html_url;
    std::string body_plain;
    std::string published_at;
    bool is_draft = false;
    bool is_prerelease = false;
    std::vector<ReleaseAsset> assets;
    int64_t checked_at_epoch = 0;      // Last successful validation (HTTP 200 or 304)
    int64_t last_attempt_epoch = 0;    // Last check attempt (success or failure)
    std::string etag;
    ReleaseCheckStatus status = ReleaseCheckStatus::Unchecked;
    std::string error_message;
    int64_t rate_limit_reset_epoch = 0;
    int rate_limit_remaining = -1;
};

struct EvaluatedApp {
    InstalledEntry installed;
    std::optional<CatalogEntry> catalog_entry;
    std::optional<CachedRelease> release;
    std::optional<ReleaseAsset> matched_asset;
    std::string expected_sha256;
    std::string digest_source; // "github_api" or "catalog_pin" or ""
    VersionCompareResult version_compare = VersionCompareResult::Uncertain;
    EligibilityStatus eligibility = EligibilityStatus::Unchecked;
    std::string status_reason;
    bool is_ignored = false;
    bool is_skipped_release = false;
};

struct BackupRecord {
    std::string backup_id;
    std::string app_id;
    std::string variant;
    std::string display_name;
    std::string original_target_path;
    std::string backup_file_path;
    std::string version;
    std::string sha256;
    uint64_t file_size = 0;
    int64_t created_at_epoch = 0;
    bool verified = false;
};

struct TransactionRecord {
    int schema_version = kCurrentSchemaVersion;
    std::string transaction_id;
    TransactionKind kind = TransactionKind::Update;
    std::string app_id;
    std::string variant;
    std::string target_path;
    std::string old_version;
    std::string new_version;
    std::string old_sha256;
    std::string new_sha256;
    uint64_t release_id = 0;
    uint64_t asset_id = 0;
    std::string staged_path;
    std::string recovery_old_path;
    std::string backup_path;
    TransactionPhase phase = TransactionPhase::None;
    std::string outcome;
    std::string error_detail;
    int64_t started_at_epoch = 0;
    int64_t updated_at_epoch = 0;
};

struct UserSettings {
    int schema_version = kCurrentSchemaVersion;
    int64_t cache_lifetime_seconds = 6 * 3600; // 6 hours default
    std::vector<std::string> ignored_app_ids;
    std::map<std::string, std::string> skipped_releases; // app_id -> tag_name
    bool allow_pilot_updates = false;                    // Requires explicit user opt-in
    bool pilot_updates_explicit_consent = false;         // Distinguishes explicit opt-in from legacy v0.1.0 default
};

std::string to_string(SupportStatus s);
std::string to_string(PackageType p);
std::string to_string(VersionFormat f);
std::string to_string(ScanStatus s);
std::string to_string(MatchStatus m);
std::string to_string(EligibilityStatus e);
std::string to_string(ReleaseCheckStatus s);
std::string serialize_release_check_status(ReleaseCheckStatus s);
std::string to_string(TransactionPhase p);
std::string to_string(TransactionKind k);

SupportStatus parse_support_status(const std::string& s);
PackageType parse_package_type(const std::string& s);
VersionFormat parse_version_format(const std::string& s);
ReleaseCheckStatus parse_release_check_status(const std::string& s);
TransactionPhase parse_transaction_phase(const std::string& s);
TransactionKind parse_transaction_kind(const std::string& s);

} // namespace nshb::core
