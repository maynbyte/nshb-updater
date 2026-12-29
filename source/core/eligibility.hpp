#pragma once

#include "core/catalog.hpp"
#include "core/types.hpp"

#include <map>
#include <vector>

namespace nshb::core {

// Combine scanned inventory, catalog rules, cached releases, and user settings into EvaluatedApp entries.
// Keeps "New release found" separate from "Ready to install", enforces release freshness at now_epoch,
// and never marks unchecked apps as current.
std::vector<EvaluatedApp> evaluate_inventory(const std::vector<InstalledEntry>& installed,
                                             const Catalog& catalog,
                                             const std::map<std::string, CachedRelease>& release_cache,
                                             const UserSettings& settings,
                                             int64_t now_epoch);

} // namespace nshb::core
