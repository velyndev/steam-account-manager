#pragma once

// The CS2 items of every account, as Steam Community listed them the last time each inventory
// was checked (Find items on the CS2 screen). One snapshot per account, kept with its time in
// item_catalog.json in the vault's folder. Not secret: item names and counts per account id,
// no login or Steam ID. Snapshots never need a Game Coordinator connection; storage unit
// contents are not part of them.

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/trade/models.hpp"

namespace sam::app {

// One kind of item of an inventory: every asset with the same market name, counted.
struct CatalogItem {
    std::string market_hash_name;  // "AK-47 | Redline (Field-Tested)"; the key, shown in lists
    std::string name;              // "StatTrak™ AK-47 | Redline"; also searched
    std::string type;              // "Classified Rifle", "Base Grade Container"
    std::uint32_t count = 0;
    std::uint32_t tradable = 0;    // of count, the ones Steam lets the account trade now
};

// The outcome of the last check of one account.
enum class CheckResult {
    None,      // never checked
    Ok,        // read; the snapshot is from this check
    Failed,    // Steam answered with an error, or the answer could not be read
    SignIn,    // the account's saved sign-in no longer opens Steam Community
    Limited,   // Steam refused more requests for a while (HTTP 429)
};

struct AccountItems {
    std::int64_t checked_unix = 0;  // when `items` was read; 0 = never read
    std::vector<CatalogItem> items;
    std::int64_t tried_unix = 0;    // the last check, also when it failed
    CheckResult last = CheckResult::None;
    std::string error;              // the technical text of a failed check
};

class ItemCatalog {
public:
    // Replaces the content with `path`; a missing or damaged file leaves it empty.
    void load(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path) const;

    // Null when the account was never checked.
    const AccountItems* find(const std::string& account_id) const;
    // A successful check: the new snapshot.
    void store_items(const std::string& account_id, std::vector<CatalogItem> items, std::int64_t now);
    // A failed check: the old snapshot stays, with its own time.
    void store_failure(const std::string& account_id, CheckResult result, std::string error, std::int64_t now);
    // Drops the snapshots of accounts that are no longer in `ids`.
    void keep_only(const std::vector<std::string>& ids);

    std::unordered_map<std::string, AccountItems> accounts;
    // A new value, unique in the process, after every change: a view keeps what it built from
    // the catalog until it differs.
    std::uint64_t revision = 0;
};

// The assets of one inventory folded into kinds, sorted by market name.
std::vector<CatalogItem> fold_items(const std::vector<core::trade::InventoryItem>& assets);

}  // namespace sam::app
