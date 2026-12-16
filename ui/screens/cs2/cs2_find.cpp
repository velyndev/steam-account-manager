// Find items on the CS2 screen: which account holds an item, from the last inventory of every
// account (app::ItemCatalog). Searching needs no Game Coordinator connection; Check inventories
// reads them from Steam Community in the background.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/overlays.h>

#include "app/item_catalog.hpp"
#include "ui/icons.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/actions.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/row.hpp"
#include "ui/kit/transient.hpp"
#include "ui/screens/cs2/cs2_internal.hpp"
#include "ui/screens/cs2_screen.hpp"
#include "ui/util.hpp"

namespace sam::ui::screens::cs2 {

namespace {

constexpr float kBlockWidth = 520.0F;  // units; the centered empty states, as on the rest of the screen

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void gap(float units) { ImGui::Dummy(ImVec2(0.0F, facet::Px(units))); }

// The accounts the scope covers, in the order of the Accounts list (the groups in their order,
// then the ungrouped ones); only accounts with a Steam ID, since an inventory is read by it.
std::vector<const core::Account*> scoped_accounts(const app::AppState& state, const std::string& scope) {
    std::vector<const core::Account*> out;
    const auto& groups = state.vault.groups;
    auto known = [&groups](const std::string& id) {
        return std::any_of(groups.begin(), groups.end(), [&id](const core::Group& g) { return g.id == id; });
    };
    auto take = [&out](const core::Account& a) {
        if (a.steam_id_64 != 0) out.push_back(&a);
    };
    for (const core::Group& g : groups) {
        if (scope != "*" && scope != g.id) continue;
        for (const core::Account& a : state.vault.accounts) {
            if (a.group_id == g.id) take(a);
        }
    }
    if (scope == "*" || scope == "-") {
        for (const core::Account& a : state.vault.accounts) {
            if (a.group_id.empty() || !known(a.group_id)) take(a);
        }
    }
    return out;
}

// The scope dropdown: every account, each group, the ungrouped ones. Hidden in a vault without
// groups, where "every account" is the only scope.
void scope_picker(const app::AppState& state, FindState& f) {
    const auto& groups = state.vault.groups;
    if (groups.empty()) {
        f.scope = "*";
        return;
    }
    std::vector<std::string> keys{"*"};
    std::vector<std::string> labels{"All accounts"};
    for (const core::Group& g : groups) {
        keys.push_back(g.id);
        labels.push_back(g.name);
    }
    keys.push_back("-");
    labels.push_back("Ungrouped");
    int index = 0;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == f.scope) index = static_cast<int>(i);
    }
    std::vector<const char*> items;
    for (const std::string& l : labels) items.push_back(l.c_str());
    if (facet::Dropdown("##find-scope", &index, std::span<const char* const>(items), {.width = 180.0F})) {
        f.scope = keys[static_cast<std::size_t>(index)];
    }
}

// Opens the account on the One account view, on its inventory with `query` in the search, so
// the item is there once the account is connected.
void open_account(app::AppState& state, const std::string& account_id, const std::string& query) {
    FindState& f = find_state();
    f.active = false;
    if (!state.cs2_screen || state.cs2_screen->account_id != account_id) {
        discard_cs2_client(state);
        state.cs2_screen = std::make_unique<Cs2ScreenState>();
        state.cs2_screen->account_id = account_id;
    }
    state.selected_account_id = account_id;
    if (!query.empty()) {
        state.cs2_screen->tab = 1;
        state.cs2_screen->inv_query = query;
    }
}

// One line on the state of the check: running with its progress, stopped by Steam, or how many
// inventories of the scope are known and how old the oldest one is.
void check_line(app::AppState& state, const std::vector<const core::Account*>& accounts,
                const std::vector<std::string>& ids, const app::ItemCatalog& catalog) {
    const auto& check = state.item_check;
    if (check.running) {
        std::string pill = "Checking inventories, " + std::to_string(check.done) + " of " +
                           std::to_string(check.total) + "###find-check";
        facet::StatusPill(pill.c_str(), {.tone = facet::Tone::Accent, .liveDot = true, .size = facet::ControlSize::Small});
        const core::Account* current = check.current.empty() ? nullptr : state.find_account(check.current);
        if (current != nullptr) {
            note("Reading %s. One account every few seconds, so Steam keeps answering.",
                 kit::display_name(state, *current).c_str());
        } else {
            note("Waiting for the other background work to finish.");
        }
        return;
    }
    if (!check.stopped.empty()) {
        if (facet::InlineAlert("Check stopped##find-stopped", nullptr, check.stopped.c_str(),
                               {.tone = facet::Tone::Warning, .actionLabel = "Check again"}) ==
            facet::InlineAlertAction::Action) {
            state.check_inventories(ids);
        }
        gap(facet::T().spacing.xs);
    }
    int known = 0;
    std::int64_t oldest = 0;
    for (const core::Account* a : accounts) {
        const app::AccountItems* entry = catalog.find(a->id);
        if (entry == nullptr || entry->checked_unix == 0) continue;
        ++known;
        if (oldest == 0 || entry->checked_unix < oldest) oldest = entry->checked_unix;
    }
    if (known == 0) return;
    note("%d of %d inventories known. The oldest was checked %s.", known, static_cast<int>(accounts.size()),
         format_relative(oldest).c_str());
}

// The Status cell: nothing for a good check (the Checked column says when), a note for an
// account that was never checked or holds nothing, a pill for one that needs something.
void status_cell(const app::AppState& state, const core::Account& a, const app::AccountItems* entry) {
    if (state.item_check.running && state.item_check.current == a.id) {
        kit::RowCell cell;
        facet::StatusPill("Checking now", {.tone = facet::Tone::Accent, .liveDot = true, .size = facet::ControlSize::Small});
        return;
    }
    if (entry == nullptr || entry->last == app::CheckResult::None || entry->last == app::CheckResult::Ok) {
        const char* text = entry == nullptr || entry->last == app::CheckResult::None ? "Not checked yet"
                           : entry->items.empty()                                     ? "Empty inventory"
                                                                                      : nullptr;
        if (text != nullptr) {
            kit::RowCell cell;
            facet::StyledText(text, {.secondary = true});
        }
        return;
    }
    const char* label = "Could not be read";
    std::string tip = "Steam did not hand out the inventory. Check again later.";
    if (entry->last == app::CheckResult::SignIn) {
        label = "Sign in again";
        tip = "The saved sign-in no longer opens Steam Community. Sign the account in again on the Accounts screen, "
              "then check again.";
    } else if (entry->last == app::CheckResult::Limited) {
        label = "Steam limited requests";
        tip = "Steam answered that too many inventories were asked for. Check again in a few minutes.";
    }
    if (entry->checked_unix > 0) tip += "\nThe list shown is from " + format_relative(entry->checked_unix) + ".";
    if (!entry->error.empty()) tip += "\nSteam: " + entry->error;
    {
        kit::RowCell cell;
        facet::StatusPill(label, {.tone = facet::Tone::Warning, .size = facet::ControlSize::Small});
    }
    facet::ItemTooltip("%s", tip.c_str());
}

// Right-aligned text in a table cell, like the headers of number columns.
void trailing_cell(const char* text) {
    const float w = facet::MeasureText(facet::TextStyle::Body, text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    kit::RowCell cell;
    facet::StyledText(text);
}

bool open_button() {
    kit::RowCell cell;
    return facet::Button("Open", {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small});
}

// Every account of the scope with what is known of its inventory; the view while the search is
// empty.
void accounts_table(app::AppState& state, const std::vector<const core::Account*>& accounts,
                    const app::ItemCatalog& catalog) {
    FindState& f = find_state();
    struct Row {
        const core::Account* account;
        const app::AccountItems* entry;
        long long count;
    };
    std::vector<Row> rows;
    for (const core::Account* a : accounts) {
        const app::AccountItems* entry = catalog.find(a->id);
        long long count = -1;
        if (entry != nullptr && entry->checked_unix > 0) {
            count = 0;
            for (const app::CatalogItem& item : entry->items) count += item.count;
        }
        rows.push_back({a, entry, count});
    }
    static const facet::DataTableColumn kColumns[] = {
        {.label = "Account", .width = 0.0F},
        {.label = "Items", .width = 80.0F, .align = facet::Align::End},
        {.label = "Checked", .width = 120.0F, .align = facet::Align::End},
        {.label = "Status", .width = 250.0F},
        {.label = "", .width = 64.0F, .flags = ImGuiTableColumnFlags_NoSort},
    };
    if (!facet::BeginDataTable("##find-accounts", kColumns, static_cast<int>(rows.size()), nullptr,
                               {.sortable = true, .emptyText = "No account in this scope."})) {
        return;
    }
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
        f.account_sort_column = specs->Specs[0].ColumnIndex;
        f.account_sort_descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        specs->SpecsDirty = false;
    }
    const int column = f.account_sort_column;
    const bool descending = f.account_sort_descending;
    // Column 0 keeps the order of the Accounts list; the others sort, with that order on ties.
    if (column == 1 || column == 2) {
        std::stable_sort(rows.begin(), rows.end(), [&](const Row& l, const Row& r) {
            const long long a = column == 1 ? l.count : (l.entry != nullptr ? l.entry->checked_unix : 0);
            const long long b = column == 1 ? r.count : (r.entry != nullptr ? r.entry->checked_unix : 0);
            return descending ? a > b : a < b;
        });
    } else if (column == 0 && descending) {
        std::reverse(rows.begin(), rows.end());
    }
    std::string open_id;
    facet::RowRange range;
    while (facet::NextVisibleRows(&range)) {
        for (int i = range.first; i < range.last; ++i) {
            const Row& r = rows[static_cast<std::size_t>(i)];
            ImGui::PushID(r.account->id.c_str());
            if (facet::DataTableRow(i)) open_id = r.account->id;
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                facet::TruncatedText(kit::display_name(state, *r.account).c_str());
            }
            if (ImGui::TableNextColumn() && r.count >= 0) trailing_cell(kit::format_count(r.count).c_str());
            if (ImGui::TableNextColumn()) {
                const std::string when = r.entry != nullptr && r.entry->checked_unix > 0
                                             ? format_relative(r.entry->checked_unix)
                                             : std::string("Never");
                trailing_cell(when.c_str());
            }
            if (ImGui::TableNextColumn()) status_cell(state, *r.account, r.entry);
            if (ImGui::TableNextColumn() && open_button()) open_id = r.account->id;
            ImGui::PopID();
        }
    }
    facet::EndDataTable();
    if (!open_id.empty()) open_account(state, open_id, std::string());
}

struct Match {
    const app::CatalogItem* item;
    const core::Account* account;
    std::int64_t checked;
};

// The matches of the search. The catalog part (the item and its account id) is rebuilt only
// when the search or the catalog changed; the account pointers are looked up every frame, so a
// vault edit never leaves one behind.
struct CatalogMatch {
    const app::CatalogItem* item;
    std::string account_id;
    std::int64_t checked;
};

std::vector<Match> matches(const std::vector<const core::Account*>& accounts, const app::ItemCatalog& catalog) {
    static std::vector<CatalogMatch> cached;
    static std::string cached_query;
    static std::uint64_t cached_revision = ~0ULL;
    const std::string q = lower(find_state().query);
    if (q != cached_query || catalog.revision != cached_revision) {
        cached.clear();
        for (const auto& [id, entry] : catalog.accounts) {
            if (entry.checked_unix == 0) continue;
            for (const app::CatalogItem& item : entry.items) {
                if (lower(item.market_hash_name).find(q) == std::string::npos &&
                    lower(item.name).find(q) == std::string::npos) {
                    continue;
                }
                cached.push_back({&item, id, entry.checked_unix});
            }
        }
        cached_query = q;
        cached_revision = catalog.revision;
    }
    std::unordered_map<std::string, const core::Account*> in_scope;
    for (const core::Account* a : accounts) in_scope.emplace(a->id, a);
    std::vector<Match> out;
    for (const CatalogMatch& m : cached) {
        const auto it = in_scope.find(m.account_id);
        if (it != in_scope.end()) out.push_back({m.item, it->second, m.checked});
    }
    return out;
}

// The rows of the accounts that hold an item the search matches, one per item and account.
void items_table(app::AppState& state, const std::vector<const core::Account*>& accounts,
                 const app::ItemCatalog& catalog) {
    FindState& f = find_state();
    std::vector<Match> rows = matches(accounts, catalog);

    // A summary first: the one item and its total, or how many kinds matched.
    long long total = 0;
    std::unordered_set<std::string> kinds;
    std::unordered_set<const core::Account*> holders;
    for (const Match& m : rows) {
        total += m.item->count;
        kinds.insert(m.item->market_hash_name);
        holders.insert(m.account);
    }
    if (!rows.empty()) {
        const std::string on = std::to_string(holders.size()) + (holders.size() == 1 ? " account" : " accounts");
        if (kinds.size() == 1) {
            facet::Text(facet::TextStyle::Headline, "%s: %s on %s", rows.front().item->market_hash_name.c_str(),
                        kit::format_count(total).c_str(), on.c_str());
        } else {
            facet::Text(facet::TextStyle::Headline, "%s kinds of items, %s in all, on %s",
                        kit::format_count(static_cast<long long>(kinds.size())).c_str(),
                        kit::format_count(total).c_str(), on.c_str());
        }
        gap(facet::T().spacing.sm);
    }

    static const facet::DataTableColumn kColumns[] = {
        {.label = "Item", .width = 0.0F},
        {.label = "Account", .width = 200.0F},
        {.label = "Quantity", .width = 90.0F, .align = facet::Align::End},
        {.label = "Checked", .width = 120.0F, .align = facet::Align::End},
        {.label = "", .width = 64.0F, .flags = ImGuiTableColumnFlags_NoSort},
    };
    if (!facet::BeginDataTable("##find-items", kColumns, static_cast<int>(rows.size()), nullptr,
                               {.sortable = true,
                                .emptyText = "No checked inventory holds an item with this name. Inventories not "
                                             "checked yet are not searched."})) {
        return;
    }
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
        f.item_sort_column = specs->Specs[0].ColumnIndex;
        f.item_sort_descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        specs->SpecsDirty = false;
    }
    const int column = f.item_sort_column;
    const bool descending = f.item_sort_descending;
    std::unordered_map<const core::Account*, std::string> names;
    for (const Match& m : rows) {
        if (names.count(m.account) == 0) names[m.account] = lower(kit::display_name(state, *m.account));
    }
    std::stable_sort(rows.begin(), rows.end(), [&](const Match& l, const Match& r) {
        int by = 0;
        if (column == 1) by = names[l.account].compare(names[r.account]);
        if (column == 2 && l.item->count != r.item->count) by = l.item->count < r.item->count ? -1 : 1;
        if (column == 3 && l.checked != r.checked) by = l.checked < r.checked ? -1 : 1;
        if (by == 0) by = l.item->market_hash_name.compare(r.item->market_hash_name);
        if (by == 0) by = names[l.account].compare(names[r.account]);
        return descending ? by > 0 : by < 0;
    });

    const Match* open = nullptr;
    facet::RowRange range;
    while (facet::NextVisibleRows(&range)) {
        for (int i = range.first; i < range.last; ++i) {
            const Match& m = rows[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            if (facet::DataTableRow(i)) open = &m;
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                facet::TruncatedText(m.item->market_hash_name.c_str());
                if (!m.item->type.empty()) facet::ItemTooltip("%s", m.item->type.c_str());
            }
            if (ImGui::TableNextColumn()) {
                kit::RowCell cell;
                facet::TruncatedText(kit::display_name(state, *m.account).c_str());
            }
            if (ImGui::TableNextColumn()) {
                trailing_cell(kit::format_count(m.item->count).c_str());
                if (m.item->tradable < m.item->count) {
                    facet::ItemTooltip("%s of them can be traded now", kit::format_count(m.item->tradable).c_str());
                }
            }
            if (ImGui::TableNextColumn()) trailing_cell(format_relative(m.checked).c_str());
            if (ImGui::TableNextColumn() && open_button()) open = &m;
            ImGui::PopID();
        }
    }
    facet::EndDataTable();
    if (open != nullptr) {
        const std::string query = !open->item->name.empty() ? open->item->name : open->item->market_hash_name;
        open_account(state, open->account->id, query);
    }
}

}  // namespace

FindState& find_state() {
    static FindState s;
    return s;
}

namespace {

// Rule 1: the search names items of the vault's accounts, so locking and switching vaults clear
// it; the view goes back to One account. The harness runs this before every scene too.
void reset_find(app::AppState&) { find_state() = FindState{}; }

}  // namespace

// Why a table and not item tiles: the question is "which account, and how many", so the rows
// pair an item with an account and its count; the pictures would need a request per item.
void draw_find_items(app::AppState& state) {
    const facet::Theme& t = facet::T();
    FindState& f = find_state();
    const app::ItemCatalog& catalog = state.items_catalog();
    const std::vector<const core::Account*> accounts = scoped_accounts(state, f.scope);
    std::vector<std::string> ids;
    for (const core::Account* a : accounts) ids.push_back(a->id);
    bool any_known = false;
    for (const core::Account* a : accounts) {
        const app::AccountItems* entry = catalog.find(a->id);
        any_known = any_known || (entry != nullptr && entry->last != app::CheckResult::None);
    }
    const bool empty = accounts.empty() || (!any_known && !state.item_check.running);

    // Why no tools over an empty state: its one action is the check, and there is nothing to
    // search yet. The scope stays when groups exist, since it sets what the check covers.
    facet::BeginFlow("##find-tools", {.gap = facet::Gap::Item});
    if (!empty && facet::FlowNext()) {
        (void)facet::SearchField("##find-search", &f.query,
                                 {.placeholder = "Search items, for example a case name", .width = 320.0F});
    }
    if (!state.vault.groups.empty() && facet::FlowNext()) scope_picker(state, f);
    if (!empty && facet::FlowNext()) {
        if (state.item_check.running) {
            if (facet::Button("Stop checking", {.icon = facet::Icon("close")})) state.stop_inventory_check();
        } else {
            ImGui::BeginDisabled(accounts.empty());
            if (facet::Button("Check inventories", {.icon = facet::Icon("refresh")})) state.check_inventories(ids);
            ImGui::EndDisabled();
        }
    }
    facet::EndFlow();
    gap(t.spacing.sm);
    check_line(state, accounts, ids, catalog);
    gap(t.spacing.md);

    if (accounts.empty()) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.0F, (ImGui::GetContentRegionAvail().x - facet::Px(kBlockWidth)) * 0.5F));
        (void)kit::empty_state("No account to check here",
                               {.message = "An inventory is read by the account's Steam ID. Refresh the accounts on "
                                           "the Accounts screen so the app learns them.",
                                .icon = icons::crosshair,
                                .width = kBlockWidth});
        return;
    }
    if (!any_known && !state.item_check.running) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(0.0F, (ImGui::GetContentRegionAvail().x - facet::Px(kBlockWidth)) * 0.5F));
        if (kit::empty_state("No inventory checked yet",
                             {.message = "Check inventories reads the CS2 inventory of each account from Steam "
                                         "Community, one account every few seconds, and keeps the list on this PC. "
                                         "Searching it needs no connection to CS2. Storage unit contents are not "
                                         "part of it.",
                              .icon = facet::Icon("search"),
                              .action_label = "Check inventories",
                              .action_icon = facet::Icon("refresh"),
                              .width = kBlockWidth})) {
            state.check_inventories(ids);
        }
        return;
    }
    if (f.query.empty()) {
        accounts_table(state, accounts, catalog);
    } else {
        items_table(state, accounts, catalog);
    }
}

}  // namespace sam::ui::screens::cs2

SAM_KIT_TRANSIENT_RESET(cs2_find, &sam::ui::screens::cs2::reset_find)
