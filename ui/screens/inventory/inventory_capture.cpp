// Capture-only seam of the Inventory screen: the demo vault with an item catalog of several games
// and market prices, so every state of the screen can be drawn without Steam. Nothing here is
// compiled outside SAM_UI_CAPTURE builds. Item names are invented for the capture; the game names
// are the apps the items belong to.

#ifdef SAM_UI_CAPTURE

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "app/app_state.hpp"
#include "app/ui_capture.hpp"
#include "ui/kit/account.hpp"
#include "ui/screens/inventory/inventory_internal.hpp"

namespace sam::ui::screens::inventory {

namespace {

using app::AppState;

std::int64_t now_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct DemoItem {
    std::uint32_t app;
    const char* name;
    const char* type;
    bool marketable;
    std::int64_t price;  // hundredths of a dollar; 0 not looked up, -1 no listings
    const char* color;   // Steam's name color of its quality or rarity
};

constexpr DemoItem kItems[] = {
    {730, "Lantern Case", "Base Grade Container", true, 41, "D2D2D2"},
    {730, "Harbor Case", "Base Grade Container", true, 118, "D2D2D2"},
    {730, "Copper Kite Case", "Base Grade Container", true, 9, "D2D2D2"},
    {730, "AK-47 | Harbor Fog (Field-Tested)", "Mil-Spec Grade Rifle", true, 312, "4B69FF"},
    {730, "AWP | Paper Kite (Minimal Wear)", "Restricted Sniper Rifle", true, 2475, "8847FF"},
    {730, "Glock-18 | Slate Tide (Factory New)", "Mil-Spec Grade Pistol", true, 0, "4B69FF"},
    {730, "Service Medal of the Quiet Orchard", "Extraordinary Collectible", false, 0, "D2D2D2"},
    {440, "Supply Crate Key", "Level 5 Tool", true, 210, "7D6D00"},
    {440, "Refined Metal", "Level 3 Craft Item", true, 6, "7D6D00"},
    {440, "Reclaimed Metal", "Level 2 Craft Item", true, 2, "7D6D00"},
    {440, "Harbor Captain's Cap", "Level 10 Hat", true, 1890, "8650AC"},
    {440, "Copper Kite Bandana", "Level 42 Cosmetic", true, -1, "7D6D00"},
    {440, "Medal of the Night Ferry", "Level 1 Medal", false, 0, "7D6D00"},
    {570, "Lantern Bearer's Mantle", "Rare Back", true, 37, "4B69FF"},
    {570, "Slate Tide Blade", "Immortal Weapon", true, 645, "E4AE39"},
    {570, "Treasure of the Quiet Orchard", "Treasure", true, 0, "8847FF"},
    {app::kSteamApp, "Glass Meadow (Trading Card)", "Glass Meadow Trading Card", true, 8, "D2D2D2"},
    {app::kSteamApp, "Night Ferry (Trading Card)", "Night Ferry Trading Card", true, 11, "D2D2D2"},
    {app::kSteamApp, "Amber Static (Profile Background)", "Amber Static Profile Background", true, 4, "D2D2D2"},
    {app::kSteamApp, "Gems", "Steam Gems", false, 0, "D2D2D2"},
    {252490, "Velvet Signal Hoodie", "Hoodie", true, 156, "D2D2D2"},
};

// The demo vault with a snapshot for most accounts. Account 9 is empty, every seventh from 3
// needs a new sign-in, 5 and 16 failed after an earlier check, 8 and 21 were never checked, and
// 12 could not read its Dota 2 inventory last time.
void seed_catalog(AppState& state, bool priced) {
    app::ItemCatalog& catalog = state.item_catalog;
    catalog = app::ItemCatalog{};
    state.item_catalog_loaded = true;
    catalog.store_app(730, {"Counter-Strike 2", ""});
    catalog.store_app(440, {"Team Fortress 2", ""});
    catalog.store_app(570, {"Dota 2", ""});
    catalog.store_app(app::kSteamApp, {"Steam", ""});
    catalog.store_app(252490, {"Rust", ""});
    const std::int64_t now = now_seconds();
    for (int i = 0; i < 30; ++i) {
        const std::string id = app::ui_capture::demo_account_id(i);
        if (i == 8 || i == 21) continue;
        const std::int64_t when = now - static_cast<std::int64_t>((i * 37) % 70 + 1) * 3600;
        if (i % 7 == 3) {
            catalog.store_failure(id, app::CheckResult::SignIn, "http 401", when);
            continue;
        }
        std::vector<app::CatalogItem> items;
        if (i != 9) {
            for (std::size_t k = 0; k < std::size(kItems); ++k) {
                const DemoItem& d = kItems[k];
                // Each account holds about half of the kinds; Rust only a few.
                if ((i + static_cast<int>(k) * 3) % 5 >= 3) continue;
                if (d.app == 252490 && i % 4 != 0) continue;
                std::uint32_t n = static_cast<std::uint32_t>((i * 5 + static_cast<int>(k) * 3) % 9 + 1);
                if (d.app == 440 && k <= 9) n *= 4;           // keys and metal come in stacks
                if (d.app == app::kSteamApp && k == 19) n = 250 + static_cast<std::uint32_t>(i) * 31;  // gems
                const std::uint32_t tradable = (i + static_cast<int>(k)) % 6 == 0 ? n / 2 : n;
                items.push_back({.app_id = d.app,
                                 .market_hash_name = d.name,
                                 .name = d.name,
                                 .type = d.type,
                                 .count = n,
                                 .tradable = tradable,
                                 .marketable = d.marketable ? tradable : 0U,
                                 .color = d.color});
            }
        }
        catalog.store_items(id, std::move(items), {}, when);
        if (i == 5 || i == 16) catalog.store_failure(id, app::CheckResult::Failed, "http 500", now - 600);
    }
    // Account 12 read every game but Dota 2 on its last check.
    catalog.accounts[app::ui_capture::demo_account_id(12)].missed_apps = {570};

    state.item_prices = app::ItemPriceCache{};
    state.item_prices_loaded = true;
    if (!priced) return;
    for (const DemoItem& d : kItems) {
        if (!d.marketable || d.price == 0) continue;
        app::ItemPrice p;
        p.lowest = d.price > 0 ? d.price : -1;
        p.median = d.price > 0 ? d.price + d.price / 20 : -1;
        p.listed = d.price > 0;
        p.fetched_unix = now - 3 * 3600;
        state.item_prices.put("USD", d.app, d.name, p);
    }
}

void open(AppState& state, bool priced = true) {
    app::ui_capture::open_demo_vault(state);
    state.current_screen = app::Screen::Inventory;
    seed_catalog(state, priced);
}

void setup_empty(AppState& state) {
    app::ui_capture::open_demo_vault(state);
    state.current_screen = app::Screen::Inventory;
    state.item_catalog = app::ItemCatalog{};
    state.item_catalog_loaded = true;
    state.item_prices = app::ItemPriceCache{};
    state.item_prices_loaded = true;
}

void setup_items(AppState& state) { open(state); }

void setup_unpriced(AppState& state) { open(state, false); }

void setup_game(AppState& state) {
    open(state);
    inventory_state().game = 440;
}

void setup_search(AppState& state) {
    open(state);
    inventory_state().query = "key";
}

void setup_list(AppState& state) {
    open(state);
    inventory_state().list_mode = true;
}

void setup_account_picker(AppState& state) {
    open(state);
    kit::capture_open_account_picker("##inventory-account");
}

void setup_accounts(AppState& state) {
    open(state);
    inventory_state().view = 1;
}

void setup_one_account(AppState& state) {
    open(state);
    inventory_state().scope = "a:" + app::ui_capture::demo_account_id(4);
}

void setup_checking(AppState& state) {
    open(state);
    state.item_check.running = true;
    state.item_check.done = 4;
    state.item_check.total = 30;
    state.item_check.current = app::ui_capture::demo_account_id(4);
    state.item_pricing.running = true;
    state.item_pricing.done = 12;
    state.item_pricing.total = 41;
}

void setup_stopped(AppState& state) {
    open(state);
    state.item_check.stopped = "Steam is limiting inventory requests for now. Check again in a few minutes.";
    state.items_catalog().store_failure(app::ui_capture::demo_account_id(6), app::CheckResult::Limited,
                                        "rate limited by Steam (429)", now_seconds());
    state.item_pricing.stopped = "Steam is limiting market requests for now. Try again in a few minutes.";
}

void setup_holders(AppState& state) {
    open(state);
    InventoryState& v = inventory_state();
    v.detail_open = true;
    v.detail_app = 440;
    v.detail_name = "Supply Crate Key";
}

void setup_holders_cs2(AppState& state) {
    open(state);
    InventoryState& v = inventory_state();
    v.detail_open = true;
    v.detail_app = 730;
    v.detail_name = "Harbor Case";
}

}  // namespace

}  // namespace sam::ui::screens::inventory

SAM_UI_CAPTURE_SCENE(inventory_empty, "inventory-empty", &sam::ui::screens::inventory::setup_empty, 30)
SAM_UI_CAPTURE_SCENE(inventory_items, "inventory-items", &sam::ui::screens::inventory::setup_items, 30)
SAM_UI_CAPTURE_SCENE(inventory_unpriced, "inventory-unpriced", &sam::ui::screens::inventory::setup_unpriced, 30)
SAM_UI_CAPTURE_SCENE(inventory_game, "inventory-game", &sam::ui::screens::inventory::setup_game, 30)
SAM_UI_CAPTURE_SCENE(inventory_list, "inventory-list", &sam::ui::screens::inventory::setup_list, 30)
SAM_UI_CAPTURE_SCENE(inventory_account_picker, "inventory-account-picker",
                     &sam::ui::screens::inventory::setup_account_picker, 40)
SAM_UI_CAPTURE_SCENE(inventory_search, "inventory-search", &sam::ui::screens::inventory::setup_search, 30)
SAM_UI_CAPTURE_SCENE(inventory_accounts, "inventory-accounts", &sam::ui::screens::inventory::setup_accounts, 30)
SAM_UI_CAPTURE_SCENE(inventory_one_account, "inventory-one-account", &sam::ui::screens::inventory::setup_one_account,
                     30)
SAM_UI_CAPTURE_SCENE(inventory_checking, "inventory-checking", &sam::ui::screens::inventory::setup_checking, 30)
SAM_UI_CAPTURE_SCENE(inventory_stopped, "inventory-stopped", &sam::ui::screens::inventory::setup_stopped, 30)
SAM_UI_CAPTURE_SCENE(inventory_holders, "inventory-holders", &sam::ui::screens::inventory::setup_holders, 40)
SAM_UI_CAPTURE_SCENE(inventory_holders_cs2, "inventory-holders-cs2", &sam::ui::screens::inventory::setup_holders_cs2,
                     40)

#endif  // SAM_UI_CAPTURE
