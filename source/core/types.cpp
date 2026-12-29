#include "core/types.hpp"

namespace nshb::core {

std::string to_string(SupportStatus s) {
    switch (s) {
        case SupportStatus::Supported: return "supported";
        case SupportStatus::PilotCandidate: return "pilot_candidate";
        case SupportStatus::InfoOnly: return "info_only";
        case SupportStatus::SelfExcluded: return "self_excluded";
        case SupportStatus::Unsupported: return "unsupported";
    }
    return "unsupported";
}

std::string to_string(PackageType p) {
    switch (p) {
        case PackageType::Nro: return "nro";
        case PackageType::Zip: return "zip";
        case PackageType::Unknown: return "unknown";
    }
    return "unknown";
}

std::string to_string(VersionFormat f) {
    switch (f) {
        case VersionFormat::Numeric: return "numeric";
        case VersionFormat::DateMDY: return "date_mdy";
        case VersionFormat::DateYMD: return "date_ymd";
        case VersionFormat::DateDMY: return "date_dmy";
        case VersionFormat::Unknown: return "unknown";
    }
    return "unknown";
}

std::string to_string(ScanStatus s) {
    switch (s) {
        case ScanStatus::Valid: return "Valid";
        case ScanStatus::UnknownVersion: return "Unknown version";
        case ScanStatus::InvalidFile: return "Invalid file";
        case ScanStatus::PathCollision: return "Path collision";
        case ScanStatus::ExcludedSelf: return "Excluded (self)";
    }
    return "Unknown";
}

std::string to_string(MatchStatus m) {
    switch (m) {
        case MatchStatus::Matched: return "Matched";
        case MatchStatus::NeedsReview: return "Needs review";
        case MatchStatus::InfoOnly: return "Info only";
        case MatchStatus::SelfExcluded: return "Self excluded";
        case MatchStatus::Unsupported: return "Unsupported";
    }
    return "Unsupported";
}

std::string to_string(EligibilityStatus e) {
    switch (e) {
        case EligibilityStatus::Unchecked: return "Unchecked";
        case EligibilityStatus::UpToDate: return "Current";
        case EligibilityStatus::LocalNewer: return "Local newer";
        case EligibilityStatus::NewReleaseFound: return "New release found";
        case EligibilityStatus::ReadyToInstall: return "Ready to install";
        case EligibilityStatus::NeedsReview: return "Needs review";
        case EligibilityStatus::InfoOnly: return "Info only";
        case EligibilityStatus::Blocked: return "Blocked";
        case EligibilityStatus::Ignored: return "Ignored";
        case EligibilityStatus::SkippedRelease: return "Release skipped";
        case EligibilityStatus::Unsupported: return "Unsupported";
        case EligibilityStatus::InvalidFile: return "Invalid file";
    }
    return "Unknown";
}

std::string to_string(ReleaseCheckStatus s) {
    switch (s) {
        case ReleaseCheckStatus::Unchecked: return "Unchecked";
        case ReleaseCheckStatus::Fresh: return "Checked";
        case ReleaseCheckStatus::Cached: return "Cached";
        case ReleaseCheckStatus::Stale: return "Stale";
        case ReleaseCheckStatus::Failed: return "Check failed";
        case ReleaseCheckStatus::RateLimited: return "Rate limited";
        case ReleaseCheckStatus::Offline: return "Offline";
    }
    return "Unchecked";
}

std::string serialize_release_check_status(ReleaseCheckStatus s) {
    switch (s) {
        case ReleaseCheckStatus::Unchecked: return "unchecked";
        case ReleaseCheckStatus::Fresh: return "fresh";
        case ReleaseCheckStatus::Cached: return "cached";
        case ReleaseCheckStatus::Stale: return "stale";
        case ReleaseCheckStatus::Failed: return "failed";
        case ReleaseCheckStatus::RateLimited: return "rate_limited";
        case ReleaseCheckStatus::Offline: return "offline";
    }
    return "unchecked";
}

std::string to_string(TransactionPhase p) {
    switch (p) {
        case TransactionPhase::None: return "none";
        case TransactionPhase::Preflight: return "preflight";
        case TransactionPhase::Downloading: return "downloading";
        case TransactionPhase::Verifying: return "verifying";
        case TransactionPhase::BackingUp: return "backing_up";
        case TransactionPhase::BackedUp: return "backed_up";
        case TransactionPhase::MovingOld: return "moving_old";
        case TransactionPhase::OldMoved: return "old_moved";
        case TransactionPhase::NewInstalled: return "new_installed";
        case TransactionPhase::Committed: return "committed";
        case TransactionPhase::Failed: return "failed";
        case TransactionPhase::Canceled: return "canceled";
        case TransactionPhase::NeedsManualRecovery: return "needs_manual_recovery";
    }
    return "none";
}

std::string to_string(TransactionKind k) {
    switch (k) {
        case TransactionKind::Update: return "update";
        case TransactionKind::Restore: return "restore";
    }
    return "update";
}

SupportStatus parse_support_status(const std::string& s) {
    if (s == "supported") return SupportStatus::Supported;
    if (s == "pilot_candidate") return SupportStatus::PilotCandidate;
    if (s == "info_only") return SupportStatus::InfoOnly;
    if (s == "self_excluded") return SupportStatus::SelfExcluded;
    return SupportStatus::Unsupported;
}

PackageType parse_package_type(const std::string& s) {
    if (s == "nro") return PackageType::Nro;
    if (s == "zip") return PackageType::Zip;
    return PackageType::Unknown;
}

VersionFormat parse_version_format(const std::string& s) {
    if (s == "numeric") return VersionFormat::Numeric;
    if (s == "date_mdy") return VersionFormat::DateMDY;
    if (s == "date_ymd") return VersionFormat::DateYMD;
    if (s == "date_dmy") return VersionFormat::DateDMY;
    return VersionFormat::Unknown;
}

ReleaseCheckStatus parse_release_check_status(const std::string& s) {
    if (s == "fresh") return ReleaseCheckStatus::Fresh;
    if (s == "cached") return ReleaseCheckStatus::Cached;
    if (s == "stale") return ReleaseCheckStatus::Stale;
    if (s == "failed") return ReleaseCheckStatus::Failed;
    if (s == "rate_limited") return ReleaseCheckStatus::RateLimited;
    if (s == "offline") return ReleaseCheckStatus::Offline;
    return ReleaseCheckStatus::Unchecked;
}

TransactionPhase parse_transaction_phase(const std::string& s) {
    if (s == "preflight") return TransactionPhase::Preflight;
    if (s == "downloading") return TransactionPhase::Downloading;
    if (s == "verifying") return TransactionPhase::Verifying;
    if (s == "backing_up") return TransactionPhase::BackingUp;
    if (s == "backed_up") return TransactionPhase::BackedUp;
    if (s == "moving_old") return TransactionPhase::MovingOld;
    if (s == "old_moved") return TransactionPhase::OldMoved;
    if (s == "new_installed") return TransactionPhase::NewInstalled;
    if (s == "committed") return TransactionPhase::Committed;
    if (s == "failed") return TransactionPhase::Failed;
    if (s == "canceled") return TransactionPhase::Canceled;
    if (s == "needs_manual_recovery") return TransactionPhase::NeedsManualRecovery;
    return TransactionPhase::None;
}

TransactionKind parse_transaction_kind(const std::string& s) {
    if (s == "restore") return TransactionKind::Restore;
    return TransactionKind::Update;
}

} // namespace nshb::core
