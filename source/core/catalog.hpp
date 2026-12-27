#pragma once

#include "core/types.hpp"
#include "platform/fs_interface.hpp"

#include <optional>
#include <string>
#include <vector>

namespace nshb::core {

struct CatalogLoadResult {
    bool ok = false;
    int schema_version = 0;
    std::vector<CatalogEntry> entries;
    std::vector<std::string> errors;
};

class Catalog {
public:
    static CatalogLoadResult load_from_json_string(const std::string& json_text);
    static CatalogLoadResult load_from_file(const platform::IFileSystem& fs, const std::string& path);

    Catalog() = default;
    explicit Catalog(std::vector<CatalogEntry> entries) : entries_(std::move(entries)) {}

    const std::vector<CatalogEntry>& entries() const { return entries_; }
    std::optional<CatalogEntry> find_by_app_id(const std::string& app_id) const;

    // Match every scanned entry against the bundled catalog, group duplicates without hiding copies,
    // and flag forks/patched builds/conflicting evidence/ambiguous duplicates as NeedsReview.
    void match_inventory(const platform::IFileSystem& fs,
                         std::vector<InstalledEntry>& entries) const;

    // Validate whether a freshly downloaded NRO's metadata satisfies a catalog entry's identity rules.
    bool verify_downloaded_nro_identity(const CatalogEntry& entry,
                                        const NroMetadata& meta,
                                        std::string* reason_out = nullptr) const;

private:
    std::vector<CatalogEntry> entries_;
};

} // namespace nshb::core
