// The Inventory screen: the items of every account in every game, from the last check of each
// inventory (app::ItemCatalog), valued at Steam Community Market prices (app::ItemPriceCache).
// Searching, filtering and valuing need no connection; Check inventories reads the inventories
// from Steam Community in the background, and the prices follow one item at a time.

#include "ui/screens/inventory_screen.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include <facet/core/color.h>
#include <facet/core/draw.h>
#include <facet/core/icons.h>
#include <facet/core/image.h>
#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/item_catalog.hpp"
#include "app/item_prices.hpp"
#include "app/library_prices.hpp"
#include "core/http/url.hpp"
#include "core/i18n/i18n.hpp"
#include "ui/icons.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/actions.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/kit/page.hpp"
#include "ui/kit/row.hpp"
#include "ui/kit/table.hpp"
#include "ui/kit/transient.hpp"
#include "ui/screens/cs2_screen.hpp"
#include "ui/screens/cs2_screen_state.hpp"
#include "ui/screens/inventory/inventory_internal.hpp"
#include "ui/util.hpp"
#include "ui/widgets/avatar_cache.hpp"

namespace sam::ui::screens::inventory {

namespace {

constexpr float kBlockWidth = 520.0F;   // units; the centered empty states
constexpr float kIconUnits = 36.0F;     // the item pictures in the table
constexpr float kTileUnits = 140.0F;    // the least width of an item tile in the grid
constexpr float kRailUnits = 220.0F;    // the categories beside the grid
constexpr float kRailMinUnits = 760.0F; // below this page width the categories become a dropdown
constexpr float kGutterUnits = 14.0F;   // kept free for the grid's scroll bar in every frame
constexpr float kDrawerUnits = 600.0F;
constexpr const char* kEconomyImage = "https://community.cloudflare.steamstatic.com/economy/image/";

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void gap(float units) { ImGui::Dummy(ImVec2(0.0F, facet::Px(units))); }

void note(const std::string& text) {
    facet::StyledText(text.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
}

// A column of at least `least` units that also holds each of `texts`, whose length depends on the
// language.
float column_width(float least, std::initializer_list<const char*> texts) {
    float width = least;
    for (const char* text : texts) {
        width = std::max(width, facet::MeasureText(facet::TextStyle::Body, text).x / facet::Scale());
    }
    return width;
}

void center_next(float units) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0F, (ImGui::GetContentRegionAvail().x - facet::Px(units)) * 0.5F));
}

std::string item_image_url(const std::string& icon_url) {
    return icon_url.empty() ? std::string() : std::string(kEconomyImage) + icon_url + "/128fx128f";
}

std::string market_url(std::uint32_t app_id, const std::string& name) {
    return "https://steamcommunity.com/market/listings/" + std::to_string(app_id) + "/" + http::url_encode(name);
}

// --- Scope ------------------------------------------------------------------------------------

bool group_exists(const app::AppState& state, const std::string& id) {
    return std::any_of(state.vault.groups.begin(), state.vault.groups.end(),
                       [&id](const core::Group& g) { return g.id == id; });
}

// The accounts the scope covers, in the order of the Accounts list (the groups in their order,
// then the ungrouped ones); only accounts with a Steam ID, since an inventory is read by it.
std::vector<const core::Account*> scoped_accounts(const app::AppState& state, const std::string& scope) {
    std::vector<const core::Account*> out;
    auto take = [&out](const core::Account& a) {
        if (a.steam_id_64 != 0) out.push_back(&a);
    };
    if (scope.rfind("a:", 0) == 0) {
        const std::string id = scope.substr(2);
        for (const core::Account& a : state.vault.accounts) {
            if (a.id == id) take(a);
        }
        return out;
    }
    const std::string group = scope.rfind("g:", 0) == 0 ? scope.substr(2) : std::string();
    for (const core::Group& g : state.vault.groups) {
        if (scope != "*" && group != g.id) continue;
        for (const core::Account& a : state.vault.accounts) {
            if (a.group_id == g.id) take(a);
        }
    }
    if (scope == "*" || scope == "-") {
        for (const core::Account& a : state.vault.accounts) {
            if (a.group_id.empty() || !group_exists(state, a.group_id)) take(a);
        }
    }
    return out;
}

// One account or every account: the app's account picker (searched by name, login and group,
// accounts under their group headers, with avatars), empty meaning every account.
void account_scope(app::AppState& state, InventoryState& v) {
    std::string id = v.scope.rfind("a:", 0) == 0 ? v.scope.substr(2) : std::string();
    if (!id.empty() && state.find_account(id) == nullptr) {
        id.clear();
        v.scope = "*";
    }
    if (kit::account_picker("##inventory-account", state, &id,
                            {.filter = &kit::has_steam_id, .placeholder = tr("All accounts"), .width = 220.0F})) {
        v.scope = "a:" + id;
    }
}

// --- The model --------------------------------------------------------------------------------

// One kind of item across the accounts of the scope.
struct Kind {
    std::uint32_t app_id = 0;
    const app::CatalogItem* item = nullptr;  // the first holder's entry: names, type, picture
    std::uint64_t count = 0;
    std::uint64_t tradable = 0;
    std::uint64_t marketable = 0;
    int holders = 0;
    std::int64_t price = -1;   // hundredths each; -1 when there is none
    std::int64_t value = -1;   // price times count
    const app::ItemPrice* cached = nullptr;
    std::string search;        // lower-case market name and name
};

struct GameTotal {
    std::uint32_t app_id = 0;
    std::uint64_t count = 0;
    std::int64_t value = 0;   // hundredths of what has a price
    std::size_t kinds = 0;
};

struct AccountRow {
    const core::Account* account = nullptr;
    const app::AccountItems* entry = nullptr;
    long long items = -1;      // -1: never read
    int games = 0;
    std::int64_t value = 0;    // hundredths of what has a price
};

// Everything the screen draws, built from the catalog and the prices when one of them, the scope,
// the game, the search or a sort changed. Pointers lead into the catalog and the price cache,
// both changed only between frames, after which the revisions differ and this is rebuilt.
struct Model {
    std::vector<GameTotal> games;        // every game of the scope, most items first
    std::vector<Kind> kinds;             // every kind of the scope, every game
    std::vector<std::size_t> shown;      // kinds of the game that match the search, sorted
    std::size_t kinds_in_game = 0;       // kinds of the chosen game (all of them for every game)
    std::vector<AccountRow> accounts;    // sorted
    std::uint64_t total_items = 0;
    std::int64_t total_value = 0;
    std::size_t priced = 0;              // kinds with a price
    std::size_t unpriced_marketable = 0; // marketable kinds without a price yet
    int accounts_known = 0;              // accounts of the scope read at least once
    int accounts_with_items = 0;
    std::int64_t oldest_check = 0;
    // The search's summary.
    std::uint64_t shown_items = 0;
    std::int64_t shown_value = 0;
    std::size_t shown_holders = 0;
};

struct ModelKey {
    std::uint64_t catalog = ~0ULL;
    std::uint64_t prices = ~0ULL;
    std::string currency;
    std::string scope_ids;
    std::uint32_t game = 0;
    std::string query;
    int item_sort = -1;
    bool item_desc = false;
    int account_sort = -1;
    bool account_desc = false;
    bool operator==(const ModelKey&) const = default;
};

const Model& model(app::AppState& state, const InventoryState& v, const std::vector<const core::Account*>& accounts) {
    static Model m;
    static ModelKey built;
    app::ItemCatalog& catalog = state.items_catalog();
    app::ItemPriceCache& prices = state.market_prices();
    ModelKey key;
    key.catalog = catalog.revision;
    key.prices = prices.revision;
    key.currency = state.market_currency();
    for (const core::Account* a : accounts) key.scope_ids += a->id + "\n";
    key.game = v.game;
    key.query = lower(v.query);
    key.item_sort = v.item_sort_column;
    key.item_desc = v.item_sort_descending;
    key.account_sort = v.account_sort_column;
    key.account_desc = v.account_sort_descending;
    if (key == built) return m;
    built = key;
    m = Model{};

    std::unordered_map<std::uint32_t, GameTotal> per_game;
    std::unordered_map<std::string, std::size_t> index;
    for (const core::Account* a : accounts) {
        const app::AccountItems* entry = catalog.find(a->id);
        AccountRow row{a, entry};
        if (entry != nullptr && entry->checked_unix > 0) {
            ++m.accounts_known;
            if (m.oldest_check == 0 || entry->checked_unix < m.oldest_check) m.oldest_check = entry->checked_unix;
            row.items = 0;
            std::unordered_set<std::uint32_t> games;
            for (const app::CatalogItem& item : entry->items) {
                const std::string k = std::to_string(item.app_id) + "/" + item.market_hash_name;
                auto [it, fresh] = index.try_emplace(k, m.kinds.size());
                if (fresh) {
                    Kind kind;
                    kind.app_id = item.app_id;
                    kind.item = &item;
                    kind.cached = prices.find(key.currency, item.app_id, item.market_hash_name);
                    kind.price = kind.cached != nullptr ? kind.cached->value() : -1;
                    kind.search = lower(item.market_hash_name) + "\n" + lower(item.name);
                    m.kinds.push_back(std::move(kind));
                }
                Kind& kind = m.kinds[it->second];
                kind.count += item.count;
                kind.tradable += item.tradable;
                kind.marketable += item.marketable;
                ++kind.holders;
                if (v.game != 0 && item.app_id != v.game) continue;
                games.insert(item.app_id);
                row.items += item.count;
                if (kind.price >= 0) row.value += kind.price * static_cast<std::int64_t>(item.count);
            }
            row.games = static_cast<int>(games.size());
            if (row.items > 0) ++m.accounts_with_items;
        }
        m.accounts.push_back(row);
    }
    for (std::size_t i = 0; i < m.kinds.size(); ++i) {
        Kind& kind = m.kinds[i];
        if (kind.price >= 0) kind.value = kind.price * static_cast<std::int64_t>(kind.count);
        GameTotal& g = per_game[kind.app_id];
        g.app_id = kind.app_id;
        g.count += kind.count;
        ++g.kinds;
        if (kind.value > 0) g.value += kind.value;
        if (v.game != 0 && kind.app_id != v.game) continue;
        ++m.kinds_in_game;
        if (kind.price >= 0) {
            m.total_value += kind.value;
            ++m.priced;
        } else if (kind.marketable > 0 && kind.cached == nullptr) {
            ++m.unpriced_marketable;
        }
        m.total_items += kind.count;
        if (!key.query.empty() && kind.search.find(key.query) == std::string::npos) continue;
        m.shown.push_back(i);
        m.shown_items += kind.count;
        if (kind.value > 0) m.shown_value += kind.value;
    }
    for (const auto& [app_id, g] : per_game) m.games.push_back(g);
    std::sort(m.games.begin(), m.games.end(), [](const GameTotal& l, const GameTotal& r) {
        return l.count != r.count ? l.count > r.count : l.app_id < r.app_id;
    });
    if (!key.query.empty()) {
        std::unordered_set<std::string> holders;
        std::unordered_set<std::string> wanted;
        for (std::size_t i : m.shown) {
            wanted.insert(std::to_string(m.kinds[i].app_id) + "/" + m.kinds[i].item->market_hash_name);
        }
        for (const AccountRow& row : m.accounts) {
            if (row.entry == nullptr || row.entry->checked_unix == 0) continue;
            for (const app::CatalogItem& item : row.entry->items) {
                if (wanted.count(std::to_string(item.app_id) + "/" + item.market_hash_name) != 0) {
                    holders.insert(row.account->id);
                    break;
                }
            }
        }
        m.shown_holders = holders.size();
    }

    const int column = v.item_sort_column;
    const bool desc = v.item_sort_descending;
    std::stable_sort(m.shown.begin(), m.shown.end(), [&](std::size_t li, std::size_t ri) {
        const Kind& l = m.kinds[li];
        const Kind& r = m.kinds[ri];
        auto cmp = [](auto a, auto b) { return a == b ? 0 : (a < b ? -1 : 1); };
        const int names = cmp(l.item->market_hash_name, r.item->market_hash_name);
        int by = 0;
        switch (column) {
            case 1: by = cmp(l.holders, r.holders); break;
            case 2: by = cmp(l.count, r.count); break;
            case 3: by = cmp(l.price, r.price); break;
            case 4: by = cmp(l.value, r.value); break;
            default: by = names; break;
        }
        // Ties keep the names in order, whichever way the column sorts.
        if (by == 0) return names < 0;
        return desc ? by > 0 : by < 0;
    });

    // Column 0 keeps the order of the Accounts list; the others sort, with that order on ties.
    const int ac = v.account_sort_column;
    const bool ad = v.account_sort_descending;
    if (ac == 0) {
        if (ad) std::reverse(m.accounts.begin(), m.accounts.end());
    } else {
        std::stable_sort(m.accounts.begin(), m.accounts.end(), [&](const AccountRow& l, const AccountRow& r) {
            long long a = 0;
            long long b = 0;
            switch (ac) {
                case 1: a = l.games; b = r.games; break;
                case 2: a = l.items; b = r.items; break;
                case 3: a = l.value; b = r.value; break;
                case 4:
                    a = l.entry != nullptr ? l.entry->checked_unix : 0;
                    b = r.entry != nullptr ? r.entry->checked_unix : 0;
                    break;
                default: break;
            }
            return ad ? a > b : a < b;
        });
    }
    return m;
}

// --- Pieces -----------------------------------------------------------------------------------

std::string money(app::AppState& state, std::int64_t hundredths) {
    return app::format_money(hundredths, state.market_currency());
}

// Right-aligned text in a table cell, like the headers of number columns.
void trailing_cell(const char* text, bool secondary = false) {
    const float w = facet::MeasureText(facet::TextStyle::Body, text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    kit::RowCell cell;
    facet::StyledText(text, {.secondary = secondary});
}

// The item's picture in a square of `units`, or the image glyph while it loads or has none.
void item_picture(const app::CatalogItem& item, float units) {
    const float side = facet::Px(units);
    ImGui::Dummy(ImVec2(side, side));
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string url = item_image_url(item.icon_url);
    ID3D11ShaderResourceView* tex = url.empty() ? nullptr : widgets::texture_for(url);
    if (tex != nullptr) {
        facet::DrawImage(dl, tex, min, max, {.fit = facet::ImageFit::Contain, .showStates = false});
        return;
    }
    const float glyph = side * 0.5F;
    const ImVec2 c((min.x + max.x) * 0.5F, (min.y + max.y) * 0.5F);
    facet::DrawIcon(dl, facet::Icon("image"), ImVec2(c.x - glyph * 0.5F, c.y - glyph * 0.5F), glyph,
                    facet::ToU32(facet::T().colors.labelTertiary));
}

// The price cell of a kind: its price, or why there is none.
void price_cell(app::AppState& state, const Kind& k) {
    if (k.price >= 0) {
        trailing_cell(money(state, k.price).c_str());
        if (k.cached != nullptr && k.cached->lowest < 0) {
            facet::ItemTooltip("%s", tr("No listing right now; the median sale of the day before."));
        } else {
            facet::ItemTooltip("%s", tr("The cheapest listing on the Steam Community Market, before Steam's fee."));
        }
        return;
    }
    if (k.marketable == 0) {
        trailing_cell(tr("Not marketable"), true);
        facet::ItemTooltip("%s", tr("This item cannot be sold on the market, so it has no market price."));
        return;
    }
    if (k.cached != nullptr && !k.cached->listed) {
        trailing_cell(tr("No listings"), true);
        facet::ItemTooltip("%s", tr("The market had no listing and no sale of this item when it was looked up."));
        return;
    }
    trailing_cell(state.item_pricing.running ? tr("Looking up price") : tr("No price yet"), true);
}

// The Status cell of the accounts table: nothing for a good check (the Checked column says when),
// a note for an account never checked or holding nothing, a pill for one that needs something.
void status_cell(const app::AppState& state, const AccountRow& r) {
    const app::AccountItems* entry = r.entry;
    if (state.item_check.running && state.item_check.current == r.account->id) {
        kit::RowCell cell;
        facet::StatusPill(trl("Checking now"),
                          {.tone = facet::Tone::Accent, .liveDot = true, .size = facet::ControlSize::Small});
        return;
    }
    if (entry == nullptr || entry->last == app::CheckResult::None || entry->last == app::CheckResult::Ok) {
        if (entry != nullptr && entry->last == app::CheckResult::Ok && !entry->missed_apps.empty()) {
            {
                kit::RowCell cell;
                facet::StatusPill(trl("Some games not read"),
                                  {.tone = facet::Tone::Warning, .size = facet::ControlSize::Small});
            }
            std::string games;
            for (std::uint32_t id : entry->missed_apps) {
                if (!games.empty()) games += ", ";
                games += tr_msg(state.item_catalog.app_name(id));
            }
            const std::string tip = trf("Steam did not hand out the inventory of {games}. The items shown are from the "
                                        "check before. Check again later.",
                                        games);
            facet::ItemTooltip("%s", tip.c_str());
            return;
        }
        const char* text = entry == nullptr || entry->last == app::CheckResult::None ? tr("Not checked yet")
                           : entry->items.empty()                                     ? tr("Empty inventory")
                                                                                      : nullptr;
        if (text != nullptr) {
            kit::RowCell cell;
            facet::StyledText(text, {.secondary = true});
        }
        return;
    }
    const char* label = trl("Could not be read");
    std::string tip = tr("Steam did not hand out the inventory. Check again later.");
    if (entry->last == app::CheckResult::SignIn) {
        label = trl("Sign in again");
        tip = tr("The saved sign-in no longer opens Steam Community. Sign the account in again on the Accounts screen, "
                 "then check again.");
    } else if (entry->last == app::CheckResult::Limited) {
        label = trl("Steam limited requests");
        tip = tr("Steam answered that too many inventories were asked for. Check again in a few minutes.");
    }
    if (entry->checked_unix > 0) {
        tip += "\n" + trf("The list shown was read {when}.", format_relative(entry->checked_unix));
    }
    if (!entry->error.empty()) tip += "\n" + trf("Details: {error}", tr_msg(entry->error));
    {
        kit::RowCell cell;
        facet::StatusPill(label, {.tone = facet::Tone::Warning, .size = facet::ControlSize::Small});
    }
    facet::ItemTooltip("%s", tip.c_str());
}

// Opens the CS2 screen on the account's inventory with `query` in its search, so the item is
// there once the account is connected.
void open_in_cs2(app::AppState& state, const std::string& account_id, const std::string& query) {
    if (!state.cs2_screen || state.cs2_screen->account_id != account_id) {
        discard_cs2_client(state);
        state.cs2_screen = std::make_unique<Cs2ScreenState>();
        state.cs2_screen->account_id = account_id;
    }
    state.selected_account_id = account_id;
    state.cs2_screen->tab = 1;
    state.cs2_screen->inv_query = query;
    kit::go_to(state, app::Screen::Cs2);
}

// --- Status -----------------------------------------------------------------------------------

// What runs in the background, what stopped, and how current the lists are.
void status_lines(app::AppState& state, const Model& m, const std::vector<std::string>& ids, int scoped) {
    const auto& check = state.item_check;
    const auto& pricing = state.item_pricing;
    bool any = false;
    if (check.running) {
        const std::string pill =
            trf("Checking inventories: {done} of {total}", check.done, check.total) + "###inventory-check";
        facet::StatusPill(pill.c_str(), {.tone = facet::Tone::Accent, .liveDot = true, .size = facet::ControlSize::Small});
        const core::Account* current = check.current.empty() ? nullptr : state.find_account(check.current);
        if (current != nullptr) {
            note(trf("Reading every game of {account}. One request every few seconds, so Steam keeps answering.",
                     kit::display_name(state, *current)));
        } else {
            note(tr("Waiting for the other background work to finish."));
        }
        any = true;
    } else if (!check.stopped.empty()) {
        if (facet::InlineAlert(trl("Check stopped##inventory-stopped"), nullptr, tr_msg(check.stopped).c_str(),
                               {.tone = facet::Tone::Warning, .actionLabel = trl("Check again")}) ==
            facet::InlineAlertAction::Action) {
            state.check_inventories(ids);
        }
        any = true;
    }
    if (pricing.running) {
        if (any) gap(facet::T().spacing.xs);
        const std::string pill =
            trf("Looking up prices: {done} of {total}", pricing.done, pricing.total) + "###inventory-pricing";
        facet::StatusPill(pill.c_str(), {.liveDot = true, .size = facet::ControlSize::Small});
        note(tr("One item every few seconds, the ones held most often first. The value grows as prices come in."));
        any = true;
    } else if (!pricing.stopped.empty()) {
        if (any) gap(facet::T().spacing.xs);
        if (facet::InlineAlert(trl("Price lookup stopped##pricing-stopped"), nullptr, tr_msg(pricing.stopped).c_str(),
                               {.tone = facet::Tone::Warning, .actionLabel = trl("Try again")}) ==
            facet::InlineAlertAction::Action) {
            state.price_items(false);
        }
        any = true;
    }
    if (!check.running && m.accounts_known > 0) {
        if (any) gap(facet::T().spacing.xs);
        note(trn("{known} of {n} inventory known.", "{known} of {n} inventories known.", scoped, m.accounts_known) +
             " " + trf("The oldest was checked {when}.", format_relative(m.oldest_check)));
    }
}

// Value, items, games and accounts of the scope and the game.
void tiles(app::AppState& state, const Model& m) {
    struct Tile {
        const char* label;
        double value;
        bool money;
        facet::DataState data = facet::DataState::Ready;
    };
    std::vector<Tile> list;
    const bool pricing = state.item_pricing.running;
    if (m.priced > 0 || pricing) {
        list.push_back({trl("Market value###inventory-value"), static_cast<double>(m.total_value) / 100.0, true,
                        m.priced == 0 ? facet::DataState::Loading : facet::DataState::Ready});
    }
    list.push_back({trl("Items###inventory-items"), static_cast<double>(m.total_items), false});
    list.push_back({trl("Kinds###inventory-kinds"), static_cast<double>(m.kinds_in_game), false});
    list.push_back({trl("Accounts with items###inventory-holders"), static_cast<double>(m.accounts_with_items), false});

    static std::string currency;
    currency = state.market_currency();
    facet::BeginGrid("##inventory-tiles", {.minCellWidth = 150.0F, .maxColumns = 4});
    for (const Tile& tile : list) {
        facet::GridNext();
        if (tile.money) {
            facet::StatTile(tile.label, tile.value,
                            {.formatter = [](char* buf, int size, double value, void*) {
                                 const std::string text =
                                     app::format_money(static_cast<std::int64_t>(value * 100.0 + 0.5), currency);
                                 return std::snprintf(buf, static_cast<std::size_t>(size), "%s", text.c_str());
                             },
                             .state = tile.data});
            if (m.priced > 0) {
                const std::string tip =
                    tr("The cheapest listing of each item on the Steam Community Market. A sale brings less, after "
                       "Steam's fee.") +
                    ("\n" + trn("{priced} of {n} kind has a price.", "{priced} of {n} kinds have a price.",
                                static_cast<std::int64_t>(m.kinds_in_game),
                                kit::format_count(static_cast<std::int64_t>(m.priced))));
                facet::ItemTooltip("%s", tip.c_str());
            }
        } else {
            facet::StatTile(tile.label, tile.value,
                            {.formatter = [](char* buf, int size, double value, void*) {
                                 const std::string text = kit::format_count(static_cast<long long>(value + 0.5));
                                 return std::snprintf(buf, static_cast<std::size_t>(size), "%s", text.c_str());
                             }});
        }
    }
    facet::EndGrid();
}

// --- Categories -------------------------------------------------------------------------------

// The game's small icon from its inventory page, or null while it loads or when it has none.
ID3D11ShaderResourceView* game_icon(const app::ItemCatalog& catalog, std::uint32_t app_id) {
    const auto it = catalog.apps.find(app_id);
    if (it == catalog.apps.end() || it->second.icon.empty()) return nullptr;
    return widgets::texture_for(it->second.icon);
}

std::string items_text(std::uint64_t count) {
    return trn("{n} item", "{n} items", static_cast<std::int64_t>(count));
}

std::string accounts_text(std::size_t count) {
    return trn("{n} account", "{n} accounts", static_cast<std::int64_t>(count));
}

std::string tradable_text(std::uint64_t count) {
    return trn("{n} tradable now", "{n} tradable now", static_cast<std::int64_t>(count));
}

// A picture of `size` at `min`: the texture when it is there, else `glyph` in labelTertiary.
void picture_or_glyph(ImDrawList* dl, ID3D11ShaderResourceView* tex, facet::Icon glyph, ImVec2 min, float size,
                      float radius) {
    if (tex != nullptr) {
        facet::DrawImage(dl, tex, min, ImVec2(min.x + size, min.y + size),
                         {.fit = facet::ImageFit::Cover, .radius = radius, .showStates = false});
        return;
    }
    facet::DrawIcon(dl, glyph, min, size, facet::ToU32(facet::T().colors.labelTertiary));
}

// One category of the list beside the grid: the game's icon, its name and, under it, how many
// items it holds and their value. The chosen one sits on the accent's subtle fill. Returns true
// when it is chosen (a click, Enter or Space).
bool category_row(const char* id, ID3D11ShaderResourceView* icon, facet::Icon glyph, const std::string& name,
                  const std::string& detail, bool selected) {
    const facet::Theme& t = facet::T();
    const float h = facet::Px(t.list.rowHeightLarge + t.spacing.sm);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(ImGui::GetContentRegionAvail().x, h));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float radius = facet::Px(t.radii.control);
    if (selected) {
        facet::FillRect(dl, min, max, facet::ToU32(t.colors.accentSubtle), radius);
    } else if (hovered) {
        facet::FillRect(dl, min, max, facet::ToU32(t.colors.fill[2]), radius);
    }
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        facet::StrokeRect(dl, min, max, facet::ToU32(t.colors.focusRing), radius, facet::Px(2.0F));
    }
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const float pad = facet::Px(t.spacing.sm);
    const float icon_side = facet::Px(24.0F);
    picture_or_glyph(dl, icon, glyph, ImVec2(min.x + pad, std::round((min.y + max.y - icon_side) * 0.5F)), icon_side,
                     facet::Px(4.0F));
    const float x = min.x + pad + icon_side + pad;
    const float w = std::max(0.0F, max.x - pad - x);
    facet::PushTextStyle(facet::TextStyle::Body);
    const float line1 = ImGui::GetTextLineHeight();
    const std::string top = truncate_to_width(name, w);
    facet::PopTextStyle();
    facet::PushTextStyle(facet::TextStyle::Footnote);
    const float line2 = ImGui::GetTextLineHeight();
    const std::string bottom = truncate_to_width(detail, w);
    facet::PopTextStyle();
    const float y = std::round((min.y + max.y - line1 - line2) * 0.5F);
    facet::PushTextStyle(facet::TextStyle::Body);
    dl->AddText(ImVec2(x, y), facet::ToU32(t.colors.label), top.c_str());
    facet::PopTextStyle();
    facet::PushTextStyle(facet::TextStyle::Footnote);
    dl->AddText(ImVec2(x, y + line1), facet::ToU32(t.colors.labelSecondary), bottom.c_str());
    facet::PopTextStyle();
    return pressed;
}

std::string category_detail(app::AppState& state, std::uint64_t count, std::int64_t value) {
    std::string text = items_text(count);
    if (value > 0) text += " \xC2\xB7 " + money(state, value);
    return text;
}

// The categories beside the grid, as a Steam inventory sorts items per game: every game first,
// then each game of the scope, most items first.
void category_rail(app::AppState& state, InventoryState& v, const Model& m) {
    if (!facet::BeginScrollArea("##inventory-categories", {.width = kRailUnits})) return;
    std::uint64_t all = 0;
    std::int64_t all_value = 0;
    for (const GameTotal& g : m.games) {
        all += g.count;
        all_value += g.value;
    }
    if (category_row("##all-games", nullptr, facet::Icon("layers"), tr("All games"),
                     category_detail(state, all, all_value), v.game == 0)) {
        v.game = 0;
    }
    for (const GameTotal& g : m.games) {
        ImGui::PushID(static_cast<int>(g.app_id));
        const std::string name = tr_msg(state.item_catalog.app_name(g.app_id));
        if (category_row("##game", game_icon(state.item_catalog, g.app_id), icons::inventory, name,
                         category_detail(state, g.count, g.value), v.game == g.app_id)) {
            v.game = g.app_id;
        }
        ImGui::PopID();
    }
    facet::EndScrollArea();
}

// The categories as a dropdown, where the page has no room for the list beside the grid, and on
// the Accounts view.
void game_dropdown(app::AppState& state, InventoryState& v, const Model& m) {
    std::vector<std::string> labels{trl("All games")};
    std::vector<std::string> counts;
    std::uint64_t all = 0;
    for (const GameTotal& g : m.games) all += g.count;
    counts.push_back(kit::format_count(static_cast<long long>(all)));
    int index = 0;
    for (std::size_t i = 0; i < m.games.size(); ++i) {
        labels.push_back(tr_msg(state.item_catalog.app_name(m.games[i].app_id)));
        counts.push_back(kit::format_count(static_cast<long long>(m.games[i].count)));
        if (m.games[i].app_id == v.game) index = static_cast<int>(i) + 1;
    }
    std::vector<facet::ChoiceItem> items;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        items.push_back({.label = labels[i].c_str(), .detail = counts[i].c_str()});
    }
    if (facet::Dropdown("##inventory-game", &index, std::span<const facet::ChoiceItem>(items), {.width = 220.0F})) {
        v.game = index == 0 ? 0 : m.games[static_cast<std::size_t>(index) - 1].app_id;
    }
}

// The order of the grid, which shares its sort with the table's columns.
void sort_dropdown(InventoryState& v) {
    struct Order {
        int column;
        bool descending;
    };
    static constexpr Order kOrders[] = {{4, true}, {3, true}, {2, true}, {0, false}};
    int index = 0;
    for (int i = 0; i < 4; ++i) {
        if (kOrders[i].column == v.item_sort_column && kOrders[i].descending == v.item_sort_descending) index = i;
    }
    const char* const labels[] = {trl("Highest value"), trl("Highest price"), trl("Most held"), trl("Name")};
    float width = 160.0F;
    for (const char* label : labels) width = std::max(width, kit::fit_width(label, facet::ControlSize::Inherit, true));
    if (facet::Dropdown("##inventory-sort", &index, labels, {.width = width})) {
        v.item_sort_column = kOrders[index].column;
        v.item_sort_descending = kOrders[index].descending;
    }
}

// The search's summary over the grid or the table: how many kinds and items matched, on how many
// accounts, worth how much.
void search_summary(app::AppState& state, const InventoryState& v, const Model& m) {
    if (v.query.empty() || m.shown.empty()) return;
    std::string line = trn("{n} kind", "{n} kinds", static_cast<std::int64_t>(m.shown.size())) + " \xC2\xB7 " +
                       items_text(m.shown_items) + " \xC2\xB7 " + accounts_text(m.shown_holders);
    if (m.shown_value > 0) line += " \xC2\xB7 " + money(state, m.shown_value);
    facet::Text(facet::TextStyle::Headline, "%s", line.c_str());
    gap(facet::T().spacing.sm);
}

// Why the grid or the table has no item.
const char* no_items_text(const InventoryState& v) {
    return v.query.empty() ? tr("No items in the checked inventories of this choice.")
                           : tr("No checked inventory holds an item with this name. Inventories not checked yet are "
                                "not searched.");
}

// --- The grid ---------------------------------------------------------------------------------

// Steam's name color ("4B69FF"), the item's quality or rarity; 0 when there is none.
ImU32 name_color(const std::string& hex) {
    if (hex.size() != 6) return 0;
    unsigned v = 0;
    for (char c : hex) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<unsigned>(c - 'A' + 10);
        else return 0;
    }
    return IM_COL32((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF, 255);
}

// The price line of a tile: the price of one, or why there is none.
std::string tile_price(app::AppState& state, const Kind& k, bool* secondary) {
    *secondary = k.price < 0;
    if (k.price >= 0) return money(state, k.price);
    if (k.marketable == 0) return tr("Not marketable");
    if (k.cached != nullptr && !k.cached->listed) return tr("No listings");
    return state.item_pricing.running ? tr("Looking up price") : tr("No price yet");
}

// One item tile: the picture, how many are held, the quality bar in Steam's name color, the name
// and the price. Returns true when it is activated (a click, Enter or Space).
bool item_tile(app::AppState& state, const Kind& k, ImVec2 size) {
    const facet::Theme& t = facet::T();
    const bool pressed = ImGui::InvisibleButton("##tile", size);
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float radius = facet::Px(t.radii.control);
    const float pad = facet::Px(t.spacing.sm);
    facet::FillRect(dl, min, max, facet::ToU32(held ? t.colors.fill[1] : hovered ? t.colors.fill[2] : t.colors.fill[3]),
                    radius);
    if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible) {
        facet::StrokeRect(dl, min, max, facet::ToU32(t.colors.focusRing), radius, facet::Px(2.0F));
    }
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    facet::PushTextStyle(facet::TextStyle::Caption);
    const float line = ImGui::GetTextLineHeight();
    facet::PopTextStyle();
    const float caption_h = line * 2.0F + facet::Px(t.spacing.xs);
    const float bar = facet::Px(3.0F);
    const ImU32 quality = name_color(k.item->color);

    // The picture, square, centered over the caption.
    const float pic_top = min.y + pad;
    const float pic_bottom = max.y - pad - caption_h - bar - facet::Px(t.spacing.xs);
    const float side = std::max(0.0F, std::min(max.x - min.x - pad * 2.0F, pic_bottom - pic_top));
    const ImVec2 p0(std::round((min.x + max.x - side) * 0.5F), std::round(pic_top + (pic_bottom - pic_top - side) * 0.5F));
    const std::string url = item_image_url(k.item->icon_url);
    ID3D11ShaderResourceView* tex = url.empty() ? nullptr : widgets::texture_for(url);
    if (tex != nullptr) {
        facet::DrawImage(dl, tex, p0, ImVec2(p0.x + side, p0.y + side), {.fit = facet::ImageFit::Contain, .showStates = false});
    } else {
        const float glyph = side * 0.4F;
        facet::DrawIcon(dl, facet::Icon("image"), ImVec2(p0.x + (side - glyph) * 0.5F, p0.y + (side - glyph) * 0.5F), glyph,
                        facet::ToU32(t.colors.labelTertiary));
    }

    // How many are held, on a pill in the corner.
    if (k.count > 1) {
        const std::string n = "\xC3\x97" + kit::format_count(static_cast<long long>(k.count));
        facet::PushTextStyle(facet::TextStyle::Caption);
        const ImVec2 ts = ImGui::CalcTextSize(n.c_str());
        const ImVec2 b0(min.x + pad * 0.5F, min.y + pad * 0.5F);
        const ImVec2 b1(b0.x + ts.x + pad, b0.y + ts.y + facet::Px(2.0F));
        facet::FillRect(dl, b0, b1, facet::ToU32(t.colors.bgElevated), (b1.y - b0.y) * 0.5F);
        dl->AddText(ImVec2(b0.x + pad * 0.5F, b0.y + facet::Px(1.0F)), facet::ToU32(t.colors.label), n.c_str());
        facet::PopTextStyle();
    }

    // The quality bar: the color is item data.
    const float bar_y = max.y - pad - caption_h - bar;
    if (quality != 0) {
        facet::FillRect(dl, ImVec2(min.x + pad, bar_y), ImVec2(max.x - pad, bar_y + bar), quality, bar * 0.5F);
        facet::StrokeRect(dl, ImVec2(min.x + pad, bar_y), ImVec2(max.x - pad, bar_y + bar),
                          facet::ToU32(t.colors.separator), bar * 0.5F, facet::HairlineThickness());
    }

    // Name and price.
    bool secondary = false;
    const std::string price = tile_price(state, k, &secondary);
    facet::PushTextStyle(facet::TextStyle::Caption);
    const float text_w = max.x - min.x - pad * 2.0F;
    const float y0 = max.y - pad - caption_h + facet::Px(t.spacing.xs);
    dl->AddText(ImVec2(min.x + pad, y0), facet::ToU32(t.colors.label),
                truncate_to_width(k.item->market_hash_name, text_w).c_str());
    dl->AddText(ImVec2(min.x + pad, y0 + line), facet::ToU32(secondary ? t.colors.labelSecondary : t.colors.label),
                truncate_to_width(price, text_w).c_str());
    facet::PopTextStyle();

    if (hovered) {
        std::string tip = k.item->market_hash_name + "\n" + tr_msg(state.item_catalog.app_name(k.app_id));
        if (!k.item->type.empty()) tip += " \xC2\xB7 " + k.item->type;
        tip += "\n" + items_text(k.count) + " \xC2\xB7 " + accounts_text(static_cast<std::size_t>(k.holders));
        if (k.tradable < k.count) tip += " \xC2\xB7 " + tradable_text(k.tradable);
        if (k.value >= 0) {
            tip += "\n" + trf("Worth {value}, {price} each", money(state, k.value), money(state, k.price));
        }
        facet::ItemTooltip("%s", tip.c_str());
    }
    return pressed;
}

// The header of one game's section in the grid: its icon, its name, and its item count and value.
void section_header(app::AppState& state, std::uint32_t app_id, std::uint64_t count, std::int64_t value,
                    float width) {
    const facet::Theme& t = facet::T();
    const float h = facet::Px(t.list.rowHeightLarge);
    ImGui::Dummy(ImVec2(width, h));
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float icon_side = facet::Px(24.0F);
    picture_or_glyph(dl, game_icon(state.item_catalog, app_id), icons::inventory,
                     ImVec2(min.x, std::round((min.y + max.y - icon_side) * 0.5F)), icon_side, facet::Px(4.0F));
    facet::PushTextStyle(facet::TextStyle::Headline);
    const float th = ImGui::GetTextLineHeight();
    dl->AddText(ImVec2(min.x + icon_side + facet::Px(t.spacing.sm), std::round((min.y + max.y - th) * 0.5F)),
                facet::ToU32(t.colors.label), tr_msg(state.item_catalog.app_name(app_id)).c_str());
    facet::PopTextStyle();
    const std::string detail = category_detail(state, count, value);
    facet::PushTextStyle(facet::TextStyle::Footnote);
    const ImVec2 ds = ImGui::CalcTextSize(detail.c_str());
    dl->AddText(ImVec2(max.x - ds.x, std::round((min.y + max.y - ds.y) * 0.5F)), facet::ToU32(t.colors.labelSecondary),
                detail.c_str());
    facet::PopTextStyle();
    dl->AddLine(ImVec2(min.x, max.y - 0.5F), ImVec2(max.x, max.y - 0.5F), facet::ToU32(t.colors.separator),
                facet::HairlineThickness());
}

// Why a grid of tiles drawn here and not Facet's item grid: under All games the items sit in one
// section per game, each under its header, as a Steam inventory sorts them; Facet's grid is one
// run of equal tiles. Only the rows in view are drawn, so thousands of items cost nothing.
void item_grid(app::AppState& state, InventoryState& v, const Model& m) {
    const facet::Theme& t = facet::T();
    search_summary(state, v, m);
    if (m.shown.empty()) {
        note(no_items_text(v));
        return;
    }
    struct Section {
        std::uint32_t app_id = 0;
        std::vector<std::size_t> items;
        std::uint64_t count = 0;
        std::int64_t value = 0;
    };
    std::vector<Section> sections;
    if (v.game != 0) {
        sections.push_back({v.game, m.shown});
    } else {
        std::unordered_map<std::uint32_t, std::size_t> at;
        for (const GameTotal& g : m.games) {
            at[g.app_id] = sections.size();
            sections.push_back({g.app_id, {}});
        }
        for (std::size_t i : m.shown) {
            if (const auto it = at.find(m.kinds[i].app_id); it != at.end()) sections[it->second].items.push_back(i);
        }
        std::erase_if(sections, [](const Section& s) { return s.items.empty(); });
    }
    for (Section& s : sections) {
        for (std::size_t i : s.items) {
            s.count += m.kinds[i].count;
            if (m.kinds[i].value > 0) s.value += m.kinds[i].value;
        }
    }

    if (!facet::BeginScrollArea("##inventory-grid")) return;
    // Why the window's width and not the available width: the scroll area leaves its bar's gutter
    // out of the available width only in some frames, and columns from it would jump.
    const float width = ImGui::GetWindowWidth() - facet::Px(kGutterUnits);
    const float gap_px = facet::Px(t.spacing.sm);
    const int cols = std::max(1, static_cast<int>((width + gap_px) / (facet::Px(kTileUnits) + gap_px)));
    const float tile_w = std::floor((width - gap_px * static_cast<float>(cols - 1)) / static_cast<float>(cols));
    const float tile_h = std::floor(tile_w * 1.3F);
    const bool headers = v.game == 0;
    const float header_h = facet::Px(t.list.rowHeightLarge);
    const float x0 = ImGui::GetCursorPosX();
    float y = ImGui::GetCursorPosY();
    const float view_top = ImGui::GetScrollY() - tile_h;
    const float view_bottom = ImGui::GetScrollY() + ImGui::GetWindowHeight() + tile_h;
    const Kind* open = nullptr;
    for (std::size_t si = 0; si < sections.size(); ++si) {
        const Section& sec = sections[si];
        if (headers) {
            if (si > 0) y += facet::Px(t.spacing.lg);
            if (y + header_h >= view_top && y <= view_bottom) {
                ImGui::SetCursorPos(ImVec2(x0, y));
                section_header(state, sec.app_id, sec.count, sec.value, width);
            }
            y += header_h + gap_px;
        }
        const int rows = static_cast<int>((sec.items.size() + static_cast<std::size_t>(cols) - 1) /
                                          static_cast<std::size_t>(cols));
        for (int r = 0; r < rows; ++r) {
            const float row_y = y + static_cast<float>(r) * (tile_h + gap_px);
            if (row_y + tile_h < view_top || row_y > view_bottom) continue;
            for (int c = 0; c < cols; ++c) {
                const std::size_t idx = static_cast<std::size_t>(r) * static_cast<std::size_t>(cols) +
                                        static_cast<std::size_t>(c);
                if (idx >= sec.items.size()) break;
                const Kind& k = m.kinds[sec.items[idx]];
                ImGui::SetCursorPos(ImVec2(x0 + static_cast<float>(c) * (tile_w + gap_px), row_y));
                ImGui::PushID(static_cast<int>(sec.items[idx]));
                if (item_tile(state, k, ImVec2(tile_w, tile_h))) open = &k;
                ImGui::PopID();
            }
        }
        y += static_cast<float>(rows) * (tile_h + gap_px) - gap_px;
    }
    ImGui::SetCursorPos(ImVec2(x0, y));
    ImGui::Dummy(ImVec2(width, facet::Px(t.spacing.sm)));
    facet::EndScrollArea();
    if (open != nullptr) {
        v.detail_open = true;
        v.detail_app = open->app_id;
        v.detail_name = open->item->market_hash_name;
    }
}

// --- Tables -----------------------------------------------------------------------------------

void items_table(app::AppState& state, InventoryState& v, const Model& m) {
    const facet::Theme& t = facet::T();
    search_summary(state, v, m);
    const float price_w = column_width(
        96.0F, {tr("Not marketable"), tr("No listings"), tr("Looking up price"), tr("No price yet")});
    facet::DataTableColumn columns[] = {
        {.label = trl("Item"), .width = 0.0F},
        {.label = trl("Accounts"), .width = column_width(72.0F, {tr("Accounts")}), .align = facet::Align::End},
        {.label = trl("Quantity"), .width = column_width(72.0F, {tr("Quantity")}), .align = facet::Align::End},
        {.label = trl("Price"), .width = price_w, .align = facet::Align::End},
        {.label = trl("Value"), .width = 104.0F, .align = facet::Align::End,
         .flags = ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending},
        {.label = "", .width = std::max(64.0F, kit::fit_width(trl("Details"), facet::ControlSize::Small)),
         .flags = ImGuiTableColumnFlags_NoSort},
    };
    kit::keep_main_column(columns, 180.0F);
    kit::refit_columns("##inventory-items", columns);
    if (!facet::BeginDataTable("##inventory-items", columns, static_cast<int>(m.shown.size()), nullptr,
                               {.sortable = true, .rowHeight = t.list.rowHeightLarge + t.spacing.sm,
                                .emptyText = no_items_text(v)})) {
        return;
    }
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsDirty) {
        if (specs->SpecsCount > 0) {
            v.item_sort_column = specs->Specs[0].ColumnIndex;
            v.item_sort_descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        }
        specs->SpecsDirty = false;
    }
    const Kind* open = nullptr;
    facet::RowRange range;
    while (facet::NextVisibleRows(&range)) {
        for (int i = range.first; i < range.last; ++i) {
            const Kind& k = m.kinds[m.shown[static_cast<std::size_t>(i)]];
            ImGui::PushID(i);
            if (facet::DataTableRow(i)) open = &k;
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                item_picture(*k.item, kIconUnits);
                cell.next();
                std::string second = tr_msg(state.item_catalog.app_name(k.app_id));
                if (!k.item->type.empty()) second += " \xC2\xB7 " + k.item->type;
                facet::BeginStack("##what", {.gap = facet::Gap::None});
                facet::TruncatedText(k.item->market_hash_name.c_str());
                facet::TruncatedText(second.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
                facet::EndStack();
            }
            if (ImGui::TableNextColumn()) trailing_cell(std::to_string(k.holders).c_str());
            if (ImGui::TableNextColumn()) {
                trailing_cell(kit::format_count(static_cast<long long>(k.count)).c_str());
                if (k.tradable < k.count) facet::ItemTooltip("%s", tradable_text(k.tradable).c_str());
            }
            if (ImGui::TableNextColumn()) price_cell(state, k);
            if (ImGui::TableNextColumn()) {
                if (k.value >= 0) {
                    trailing_cell(money(state, k.value).c_str());
                } else {
                    trailing_cell("\xE2\x80\x93", true);
                }
            }
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                if (facet::Button(trl("Details"),
                                  {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small})) {
                    open = &k;
                }
            }
            ImGui::PopID();
        }
    }
    facet::EndDataTable();
    if (open != nullptr) {
        v.detail_open = true;
        v.detail_app = open->app_id;
        v.detail_name = open->item->market_hash_name;
    }
}

void accounts_table(app::AppState& state, InventoryState& v, const Model& m) {
    float status = 190.0F;
    for (const char* text : {tr("Could not be read"), tr("Sign in again"), tr("Steam limited requests"),
                             tr("Some games not read"), tr("Checking now")}) {
        status = std::max(status, kit::fit_width(text, facet::ControlSize::Small));
    }
    facet::DataTableColumn columns[] = {
        {.label = trl("Account"), .width = 0.0F},
        {.label = trl("Games"), .width = 70.0F, .align = facet::Align::End},
        {.label = trl("Items"), .width = column_width(80.0F, {tr("Items")}), .align = facet::Align::End},
        {.label = trl("Value"), .width = 120.0F, .align = facet::Align::End},
        {.label = trl("Checked"), .width = column_width(110.0F, {tr("Checked")}), .align = facet::Align::End},
        {.label = trl("Status"), .width = status, .flags = ImGuiTableColumnFlags_NoSort},
        {.label = "", .width = std::max(100.0F, kit::fit_width(trl("Show items"), facet::ControlSize::Small)),
         .flags = ImGuiTableColumnFlags_NoSort},
    };
    kit::keep_main_column(columns, 150.0F);
    kit::refit_columns("##inventory-accounts", columns);
    if (!facet::BeginDataTable("##inventory-accounts", columns, static_cast<int>(m.accounts.size()), nullptr,
                               {.sortable = true, .emptyText = tr("No account to check here")})) {
        return;
    }
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsDirty) {
        if (specs->SpecsCount > 0) {
            v.account_sort_column = specs->Specs[0].ColumnIndex;
            v.account_sort_descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        }
        specs->SpecsDirty = false;
    }
    std::string show_id;
    facet::RowRange range;
    while (facet::NextVisibleRows(&range)) {
        for (int i = range.first; i < range.last; ++i) {
            const AccountRow& r = m.accounts[static_cast<std::size_t>(i)];
            ImGui::PushID(r.account->id.c_str());
            if (facet::DataTableRow(i) && r.items > 0) show_id = r.account->id;
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                facet::TruncatedText(kit::display_name(state, *r.account).c_str());
            }
            if (ImGui::TableNextColumn() && r.items >= 0) trailing_cell(std::to_string(r.games).c_str());
            if (ImGui::TableNextColumn() && r.items >= 0) trailing_cell(kit::format_count(r.items).c_str());
            if (ImGui::TableNextColumn() && r.items >= 0) {
                if (r.value > 0) {
                    trailing_cell(money(state, r.value).c_str());
                } else {
                    trailing_cell("\xE2\x80\x93", true);
                }
            }
            if (ImGui::TableNextColumn()) {
                trailing_cell(format_relative(r.entry != nullptr ? r.entry->checked_unix : 0).c_str());
            }
            if (ImGui::TableNextColumn()) status_cell(state, r);
            if (ImGui::TableNextColumn() && r.items > 0) {
                kit::RowCell cell;
                if (facet::Button(trl("Show items"),
                                  {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small})) {
                    show_id = r.account->id;
                }
            }
            ImGui::PopID();
        }
    }
    facet::EndDataTable();
    if (!show_id.empty()) {
        v.scope = "a:" + show_id;
        v.view = 0;
    }
}

// --- The holders drawer -----------------------------------------------------------------------

void holders_drawer(app::AppState& state, InventoryState& v, const std::vector<const core::Account*>& accounts) {
    if (!v.detail_open) return;
    const app::ItemCatalog& catalog = state.items_catalog();
    struct Holder {
        const core::Account* account;
        const app::CatalogItem* item;
        std::int64_t checked;
    };
    std::vector<Holder> holders;
    const app::CatalogItem* sample = nullptr;
    std::uint64_t total = 0;
    for (const core::Account* a : accounts) {
        const app::AccountItems* entry = catalog.find(a->id);
        if (entry == nullptr) continue;
        for (const app::CatalogItem& item : entry->items) {
            if (item.app_id != v.detail_app || item.market_hash_name != v.detail_name) continue;
            holders.push_back({a, &item, entry->checked_unix});
            if (sample == nullptr) sample = &item;
            total += item.count;
        }
    }
    if (sample == nullptr) {
        v.detail_open = false;
        return;
    }
    std::sort(holders.begin(), holders.end(),
              [](const Holder& l, const Holder& r) { return l.item->count > r.item->count; });

    const std::string title = sample->market_hash_name + "###inventory-holders";
    if (!facet::BeginDrawer(title.c_str(), &v.detail_open, {.extent = kDrawerUnits})) return;
    const facet::Theme& t = facet::T();

    // A stack centers runs, not items, so the facts move down by half of what the picture is
    // taller than they are (a fixed offset; a spacer would follow the last frame's sizes).
    const bool long_name = !sample->name.empty() && sample->name != sample->market_hash_name;
    float facts = facet::MeasureText(facet::TextStyle::Headline, "Ag").y;  // i18n: not shown
    if (!sample->type.empty()) facts += facet::MeasureText(facet::TextStyle::Body, "Ag").y;  // i18n: not shown
    if (long_name) facts += facet::MeasureText(facet::TextStyle::Footnote, "Ag").y;  // i18n: not shown
    facet::BeginStack("##item-head", {.orientation = facet::Orientation::Horizontal, .gap = facet::Gap::Section});
    item_picture(*sample, 96.0F);
    facet::BeginStack("##item-facts", {.gap = facet::Gap::None});
    ImGui::Dummy(ImVec2(0.0F, std::max(0.0F, (facet::Px(96.0F) - facts) * 0.5F)));
    facet::StyledText(tr_msg(catalog.app_name(sample->app_id)).c_str(), {.style = facet::TextStyle::Headline});
    if (!sample->type.empty()) facet::StyledText(sample->type.c_str(), {.secondary = true});
    if (long_name) facet::StyledText(sample->name.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
    facet::EndStack();
    facet::EndStack();
    gap(t.spacing.md);

    const app::ItemPrice* price = state.market_prices().find(state.market_currency(), sample->app_id,
                                                             sample->market_hash_name);
    const std::int64_t each = price != nullptr ? price->value() : -1;
    if (each >= 0) {
        facet::Text(facet::TextStyle::LargeTitle, "%s",
                    money(state, each * static_cast<std::int64_t>(total)).c_str());
        note(trn("{n} item at {price} each on the Steam Community Market (looked up {when}).",
                 "{n} items at {price} each on the Steam Community Market (looked up {when}).",
                 static_cast<std::int64_t>(total), money(state, each), format_relative(price->fetched_unix)));
    } else {
        facet::Text(facet::TextStyle::LargeTitle, "%s", items_text(total).c_str());
        note(sample->marketable == 0 && (price == nullptr || price->listed)
                 ? tr("This item cannot be sold on the market, so it has no market price.")
                 : tr("No price yet"));
    }
    if (sample->marketable > 0) {
        const std::string url = market_url(sample->app_id, sample->market_hash_name);
        facet::Link(trl("Open on the Steam Community Market"), {.url = url.c_str()});
    }
    gap(t.spacing.lg);

    // A CS2 item gets Open in CS2 in place of Checked, so the account names keep their room.
    const bool cs2 = sample->app_id == 730 && kit::screen_available(state, app::Screen::Cs2);
    std::vector<facet::DataTableColumn> columns = {
        {.label = trl("Account"), .width = 0.0F},
        {.label = trl("Quantity"), .width = column_width(72.0F, {tr("Quantity")}), .align = facet::Align::End},
        {.label = trl("Tradable"), .width = column_width(72.0F, {tr("Tradable")}), .align = facet::Align::End},
    };
    if (cs2) {
        columns.push_back({.label = "",
                           .width = std::max(96.0F, kit::fit_width(trl("Open in CS2"), facet::ControlSize::Small)),
                           .flags = ImGuiTableColumnFlags_NoSort});
    } else {
        columns.push_back(
            {.label = trl("Checked"), .width = column_width(96.0F, {tr("Checked")}), .align = facet::Align::End});
    }
    std::string open_id;
    kit::refit_columns(cs2 ? "##holders-cs2" : "##holders", columns);
    if (facet::BeginDataTable(cs2 ? "##holders-cs2" : "##holders", columns, static_cast<int>(holders.size()), nullptr,
                              {.readOnly = true})) {
        facet::RowRange range;
        while (facet::NextVisibleRows(&range)) {
            for (int i = range.first; i < range.last; ++i) {
                const Holder& h = holders[static_cast<std::size_t>(i)];
                ImGui::PushID(h.account->id.c_str());
                (void)facet::DataTableRow(i);
                if (ImGui::TableNextColumn()) {
                    kit::RowCell cell;
                    facet::TruncatedText(kit::display_name(state, *h.account).c_str());
                }
                if (ImGui::TableNextColumn()) trailing_cell(kit::format_count(h.item->count).c_str());
                if (ImGui::TableNextColumn()) trailing_cell(kit::format_count(h.item->tradable).c_str());
                if (!cs2 && ImGui::TableNextColumn()) trailing_cell(format_relative(h.checked).c_str());
                if (cs2 && ImGui::TableNextColumn()) {
                    kit::RowCell cell;
                    if (facet::Button(trl("Open in CS2"),
                                      {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small})) {
                        open_id = h.account->id;
                    }
                }
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }
    facet::EndDrawer();
    if (!open_id.empty()) {
        const std::string query = !sample->name.empty() ? sample->name : sample->market_hash_name;
        v.detail_open = false;
        open_in_cs2(state, open_id, query);
    }
}

// Rule 1: the search names items of the vault's accounts, so locking and switching vaults clear
// it. The harness runs this before every scene too.
void reset_inventory(app::AppState&) { inventory_state() = InventoryState{}; }

}  // namespace

InventoryState& inventory_state() {
    static InventoryState s;
    return s;
}

}  // namespace sam::ui::screens::inventory

namespace sam::ui::screens {

// Why tiles first and a table beside them: an inventory is recognized by its pictures, sorted per
// game as Steam sorts it, and the table answers "what is it worth, which account holds it" by
// sorting a column.
void draw_inventory(app::AppState& state) {
    using namespace inventory;
    const facet::Theme& t = facet::T();
    InventoryState& v = inventory_state();
    kit::PageScope page("inventory", {.scroll = false});

    const std::vector<const core::Account*> accounts = scoped_accounts(state, v.scope);
    std::vector<std::string> ids;
    for (const core::Account* a : accounts) ids.push_back(a->id);
    const Model& m = model(state, v, accounts);
    const bool known = m.accounts_known > 0 ||
                       std::any_of(accounts.begin(), accounts.end(), [&](const core::Account* a) {
                           const app::AccountItems* e = state.item_catalog.find(a->id);
                           return e != nullptr && e->last != app::CheckResult::None;
                       });
    const bool empty = accounts.empty() || (!known && !state.item_check.running);

    {
        kit::PageHeaderScope header(tr("Inventory"),
                                    {.context = tr("Items of every game on your accounts, from the last check of each "
                                                "inventory")});
        if (!empty) {
            if (state.item_check.running) {
                if (facet::Button(trl("Stop checking"), {.icon = facet::Icon("close")})) state.stop_inventory_check();
            } else if (facet::Button(trl("Check inventories"), {.icon = facet::Icon("refresh")})) {
                state.check_inventories(ids);
            }
        }
    }

    // The categories sit beside the items where the page has room for them; elsewhere (and on the
    // Accounts view) a dropdown stands in.
    const bool rail = v.view == 0 && m.games.size() >= 2 &&
                      ImGui::GetContentRegionAvail().x >= facet::Px(kRailMinUnits);
    if (m.games.size() < 2 && v.game != 0 && (m.games.empty() || m.games.front().app_id != v.game)) v.game = 0;

    // Why no tools over an empty state: its one action is the check, and there is nothing to
    // search yet. The account choice stays, since it sets what the check covers.
    facet::BeginFlow("##inventory-tools", {.gap = facet::Gap::Item});
    if (facet::FlowNext()) account_scope(state, v);
    if (v.scope != "*" && facet::FlowNext()) {
        if (facet::IconButton(trl("Show all accounts"), facet::Icon("close"),
                              {.variant = facet::ButtonVariant::Plain})) {
            v.scope = "*";
        }
    }
    if (!empty && facet::FlowNext()) {
        (void)facet::SearchField("##inventory-search", &v.query,
                                 {.placeholder = tr("Search items"), .width = 250.0F});
    }
    if (!empty && facet::FlowNext()) {
        const char* const views[] = {trl("Items"), trl("Accounts")};
        (void)facet::SegmentedControl("##inventory-view", &v.view, views, {.width = kit::segments_width(views)});
    }
    if (!empty && v.view == 0 && facet::FlowNext()) {
        const facet::ChoiceItem layouts[] = {
            {.label = trl("Grid"), .icon = facet::Icon("grid")},
            {.label = trl("List"), .icon = icons::table},
        };
        int layout = v.list_mode ? 1 : 0;
        if (facet::SegmentedControl("##inventory-layout", &layout, layouts,
                                    {.iconOnly = true, .width = kit::icon_segments_width(2)})) {
            v.list_mode = layout == 1;
        }
    }
    if (!empty && v.view == 0 && !v.list_mode && facet::FlowNext()) sort_dropdown(v);
    if (!empty && !rail && m.games.size() >= 2 && facet::FlowNext()) game_dropdown(state, v, m);
    if (!empty && !state.item_pricing.running && m.unpriced_marketable > 0 && facet::FlowNext()) {
        if (facet::Button(trl("Look up prices"),
                          {.variant = facet::ButtonVariant::Plain, .icon = facet::Icon("refresh")})) {
            state.price_items(false);
        }
        facet::ItemTooltip("%s", trn("{n} marketable kind has no market price yet.",
                                     "{n} marketable kinds have no market price yet.",
                                     static_cast<std::int64_t>(m.unpriced_marketable))
                                     .c_str());
    }
    facet::EndFlow();
    gap(t.spacing.sm);

    if (accounts.empty()) {
        center_next(kBlockWidth);
        (void)kit::empty_state(trl("No account to check here"),
                               {.message = tr("An inventory is read by the account's Steam ID. Refresh the accounts on "
                                           "the Accounts screen so the app learns them."),
                                .icon = icons::inventory,
                                .width = kBlockWidth});
        return;
    }
    if (empty) {
        center_next(kBlockWidth);
        if (kit::empty_state(trl("No inventory checked yet"),
                             {.message = tr("Check inventories reads the items of every game of each account from Steam "
                                         "Community (CS2, Team Fortress 2, Dota 2, trading cards and more), one "
                                         "request every few seconds, and keeps the list on this PC. Market prices "
                                         "follow, one item every few seconds. CS2 storage unit contents are not "
                                         "part of it."),
                              .icon = icons::inventory,
                              .action_label = trl("Check inventories"),
                              .action_icon = facet::Icon("refresh"),
                              .width = kBlockWidth})) {
            state.check_inventories(ids);
        }
        return;
    }

    status_lines(state, m, ids, static_cast<int>(accounts.size()));
    gap(t.spacing.md);
    tiles(state, m);
    gap(t.spacing.md);

    if (v.view == 1) {
        accounts_table(state, v, m);
    } else {
        if (rail) {
            category_rail(state, v, m);
            ImGui::SameLine(0.0F, facet::Px(t.spacing.lg));
        }
        // A group, so the lines of the items stay beside the categories.
        ImGui::BeginGroup();
        if (v.list_mode) {
            items_table(state, v, m);
        } else {
            item_grid(state, v, m);
        }
        ImGui::EndGroup();
    }
    holders_drawer(state, v, accounts);
}

}  // namespace sam::ui::screens

SAM_KIT_TRANSIENT_RESET(inventory_screen, &sam::ui::screens::inventory::reset_inventory)
