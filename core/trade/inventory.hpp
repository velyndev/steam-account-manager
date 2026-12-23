#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/account_store/account.hpp"
#include "core/trade/models.hpp"

namespace sam::core::trade {

struct InventoryFetchResult {
    bool ok = false;
    int http_status = 0;
    std::string error;
    bool needs_relogin = false;
    std::vector<InventoryItem> items;
    bool more = false;                 // Steam paginated; more pages remain
    std::uint64_t last_assetid = 0;    // cursor for the next page
};

// One inventory of a game: Steam keeps a game's items in numbered contexts (CS2 and TF2 use 2,
// the Steam app 753 keeps trading cards, backgrounds and emoticons in 6).
struct InventoryContext {
    std::uint32_t id = 0;
    std::string name;            // "Backpack", "Community"
    std::uint32_t asset_count = 0;
};

// A game the account holds items of, as the account's inventory page lists it.
struct InventoryApp {
    std::uint32_t app_id = 0;
    std::string name;            // "Team Fortress 2"
    std::string icon;            // URL of the game's small icon; may be empty
    std::vector<InventoryContext> contexts;  // only the ones holding items
};

struct InventoryAppsResult {
    bool ok = false;
    int http_status = 0;
    std::string error;
    bool needs_relogin = false;
    std::vector<InventoryApp> apps;
};

// The games the account holds items of, read from the g_rgAppContextData object of its own
// inventory page (steamcommunity.com/profiles/<id>/inventory/) with its web session. Steam has
// no JSON endpoint for this list. Mutates `a` with any refreshed session. Must run on a worker
// thread.
InventoryAppsResult fetch_inventory_apps(core::Account& a);

// The g_rgAppContextData object of an inventory page's HTML, parsed: games without items are
// left out. ok is false when the page holds no such object. Split out for tests.
InventoryAppsResult parse_inventory_apps(const std::string& html);

// Fetches an inventory via steamcommunity.com/inventory/<owner>/<appid>/<contextid>
// using the web session cookie, joining assets with descriptions. For our own CS2
// inventory pass owner = a.steam_id_64, app_id 730, context_id 2. Mutates `a` with
// any refreshed session. Must run on a worker thread.
InventoryFetchResult fetch_inventory(core::Account& a, std::uint64_t owner_steam_id_64,
                                     std::uint32_t app_id = 730, std::uint32_t context_id = 2,
                                     int count = 2000, std::uint64_t start_assetid = 0);

}  // namespace sam::core::trade
