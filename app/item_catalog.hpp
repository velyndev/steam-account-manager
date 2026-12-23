#pragma once

// The items of every account in every game, as Steam Community listed them the last time each
// inventory was checked (the Inventory screen). One snapshot per account, kept with its time in
// item_catalog.json in the vault's folder. Not secret: item names and counts per account id,
// no login or Steam ID. Snapshots never need a Game Coordinator connection; CS2 storage unit
// contents are not part of them. Files written before 2.0.4 hold CS2 items only, without a
// game; they read as app 730.

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/trade/models.hpp"

namespace sam::app {

// The Steam app whose inventory holds trading cards, backgrounds, emoticons and gems.
inline constexpr std::uint32_t kSteamApp = 753;

// One kind of item of an inventory: every asset of one game with the same market name, counted.
struct CatalogItem {
    std::uint32_t app_id = 730;    // the game; with the market name the key
    std::string market_hash_name;  // "AK-47 | Redline (Field-Tested)"; the market's name, shown in lists
    std::string name;              // "StatTrak™ AK-47 | Redline"; also searched
    std::string type;              // "Classified Rifle", "Base Grade Container"
    std::string icon_url;          // the economy CDN path of its picture; may be empty
    std::uint32_t count = 0;
    std::uint32_t tradable = 0;    // of count, the ones Steam lets the account trade now
    std::uint32_t marketable = 0;  // of count, the ones Steam lets the account sell on the market
    std::string color;             // Steam's name color as hex ("4B69FF"), the item's quality or rarity
};

// A game as its inventory names it.
struct CatalogApp {
    std::string name;  // "Team Fortress 2"
    std::string icon;  // URL of its small icon; may be empty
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
    // Games whose inventory the last good check could not read; their items are the ones of the
    // check before (or none).
    std::vector<std::uint32_t> missed_apps;
};

class ItemCatalog {
public:
    // Replaces the content with `path`; a missing or damaged file leaves it empty.
    void load(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path) const;

    // Null when the account was never checked.
    const AccountItems* find(const std::string& account_id) const;
    // A successful check: the new snapshot. The items of `missed_apps` stay as the last snapshot
    // had them.
    void store_items(const std::string& account_id, std::vector<CatalogItem> items,
                     std::vector<std::uint32_t> missed_apps, std::int64_t now);
    // The name and icon of a game, learned from an inventory page.
    void store_app(std::uint32_t app_id, CatalogApp app);
    // The name of a game: the one learned, a known one, else "App <id>".
    std::string app_name(std::uint32_t app_id) const;
    // A failed check: the old snapshot stays, with its own time.
    void store_failure(const std::string& account_id, CheckResult result, std::string error, std::int64_t now);
    // Drops the snapshots of accounts that are no longer in `ids`.
    void keep_only(const std::vector<std::string>& ids);

    std::unordered_map<std::string, AccountItems> accounts;
    std::unordered_map<std::uint32_t, CatalogApp> apps;
    // A new value, unique in the process, after every change: a view keeps what it built from
    // the catalog until it differs.
    std::uint64_t revision = 0;
};

// The assets of one inventory folded into kinds (per game and market name), sorted by game and
// market name.
std::vector<CatalogItem> fold_items(const std::vector<core::trade::InventoryItem>& assets);

}  // namespace sam::app
