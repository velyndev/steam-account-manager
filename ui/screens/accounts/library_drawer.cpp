// The games of one account with their store prices, in a drawer from the account detail: the
// value of the library at full store price, then the games, most expensive first.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <imgui.h>

#include <facet/core/icons.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/library_prices.hpp"
#include "core/i18n/i18n.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/row.hpp"
#include "ui/kit/table.hpp"
#include "ui/screens/accounts/accounts_internal.hpp"
#include "ui/util.hpp"

namespace sam::ui::screens::accounts {

namespace {

constexpr float kDrawerUnits = 560.0F;

enum class Filter { Paid = 0, All = 1 };

struct Row {
    const core::OwnedGame* game = nullptr;
    const app::CachedPrice* price = nullptr;  // null: not looked up yet
};

// The sort key of a price column: paid games by full price, then free, then the rest.
long long price_rank(const Row& r) {
    if (r.price == nullptr) return -3;
    switch (r.price->kind) {
        case steam_store::PriceKind::Priced: return r.price->initial;
        case steam_store::PriceKind::Free: return -1;
        default: return -2;
    }
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void gap(float units) {
    ImGui::Dummy(ImVec2(0.0F, std::max(0.0F, facet::Px(units) - ImGui::GetStyle().ItemSpacing.y)));
}

const char* region_label(std::string_view code) {
    for (const app::PriceRegion& r : app::price_regions()) {
        if (code == r.code) return tr(r.label);
    }
    return tr("United States (USD)");
}

// Right-aligned text in a table cell, like the headers of number columns.
void trailing_cell(const char* text, bool secondary) {
    const float w = facet::MeasureText(facet::TextStyle::Body, text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    kit::RowCell cell;
    facet::StyledText(text, {.secondary = secondary});
}

void price_cell(const Row& r) {
    if (r.price == nullptr) {
        trailing_cell(tr("Not looked up"), true);
        return;
    }
    switch (r.price->kind) {
        case steam_store::PriceKind::Priced: {
            const std::string text = app::format_money(r.price->initial, r.price->currency);
            trailing_cell(text.c_str(), false);
            if (r.price->final < r.price->initial) {
                facet::ItemTooltip("%s", trf("On sale today for {price}",
                                             app::format_money(r.price->final, r.price->currency)).c_str());
            }
            break;
        }
        case steam_store::PriceKind::Free: trailing_cell(tr("Free"), true); break;
        case steam_store::PriceKind::NoPrice:
            trailing_cell(tr("No store price"), true);
            facet::ItemTooltip("%s", tr("In the store, but not sold on its own: only in a package, or no longer sold."));
            break;
        case steam_store::PriceKind::NotInStore:
            trailing_cell(tr("Not in the store"), true);
            facet::ItemTooltip("%s", tr("The store of this region does not list it: removed, or never sold there."));
            break;
    }
}

// The value, what it counts and where the prices come from. Why the value is the focal point:
// it is the one number the drawer is opened for.
void summary(app::AppState& state, const app::LibraryValue& v, std::string_view region) {
    const facet::Theme& t = facet::T();
    if (v.paid > 0) {
        const std::string total = app::format_money(v.total, v.currency);
        facet::Text(facet::TextStyle::LargeTitle, "%s", total.c_str());
    } else {
        facet::Text(facet::TextStyle::LargeTitle, "%s", v.known() ? tr("No paid games") : tr("Not looked up"));
    }
    const std::string caption = trf("At full store price, {region}.", region_label(region));
    facet::StyledText(caption.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
    gap(t.spacing.sm);

    const std::string counts =
        v.unknown > 0 ? trf("{paid} paid, {free} free, {no_price} without a store price, {unknown} not looked up",
                            kit::format_count(v.paid), kit::format_count(v.free), kit::format_count(v.no_price),
                            kit::format_count(v.unknown))
                      : library_counts(v);
    facet::StyledText(counts.c_str(), {.wrap = true});
    facet::StyledText(tr("Steam lists games, not DLC, and free games only once they were played. The price is "
                         "today's store price, not what was paid, and a game received for free counts as paid."),
                      {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    gap(t.spacing.md);

    const auto& lookup = state.price_lookup;
    if (lookup.running) {
        const std::string text = trf("Looking up prices: {done} of {total}", kit::format_count(lookup.done),
                                     kit::format_count(lookup.total)) + "###price-lookup";
        facet::StatusPill(text.c_str(), {.liveDot = true, .size = facet::ControlSize::Small});
    } else if (!lookup.error.empty()) {
        if (facet::InlineAlert(trl("Some prices are missing##price-error"), nullptr,
                               (trf("The store lookup stopped: {error}", tr_msg(lookup.error)) + " " +
                                tr("Try again in a few minutes.")).c_str(),
                               {.tone = facet::Tone::Warning, .actionLabel = trl("Try again")}) ==
            facet::InlineAlertAction::Action) {
            state.look_up_library_prices(false);
        }
    } else {
        const std::int64_t newest = state.prices.newest(region);
        if (newest > 0) {
            const std::string when = trf("Prices looked up {time}.", format_relative(newest));
            facet::StyledText(when.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
        }
        if (!state.settings.library.look_up) {
            facet::StyledText(tr("Automatic price lookups are off (Settings, Accounts and refresh)."),
                              {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
        }
        ImGui::BeginDisabled(lookup.running);
        if (kit::fit_button(v.unknown > 0 ? trl("Look up the missing prices") : trl("Look up all prices again"),
                            {.icon = facet::Icon("refresh"), .size = facet::ControlSize::Small})) {
            state.look_up_library_prices(v.unknown == 0);
        }
        ImGui::EndDisabled();
    }
}

// The count and the hours, for the list without prices (Library value hidden in Appearance).
void plain_summary(const core::Account& a) {
    const facet::Theme& t = facet::T();
    const auto n = static_cast<std::int64_t>(a.library.games.size());
    facet::Text(facet::TextStyle::LargeTitle, "%s", trn("{n} game", "{n} games", n).c_str());
    if (a.web.total_playtime_minutes > 0) {
        const std::string hours = trn("{n} hour played", "{n} hours played", a.web.total_playtime_minutes / 60);
        facet::StyledText(hours.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
    }
    gap(t.spacing.sm);
    facet::StyledText(tr("Steam lists games, not DLC, and free games only once they were played."),
                      {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    gap(t.spacing.md);
}

// `priced`: with the Price column and the Paid / All filter (Library value shown); without,
// every game by hours.
void games_table(app::AppState& state, const core::Account& a, std::string_view region, bool priced) {
    ScreenState& s = screen();
    const char* const filters[] = {trl("Paid"), trl("All games")};
    facet::BeginStack("##library-tools", {.orientation = facet::Orientation::Horizontal, .gap = facet::Gap::Item,
                                          .align = facet::LayoutAlign::Center});
    if (priced) facet::SegmentedControl("##library-filter", &s.library_filter, filters);
    facet::SearchField("##library-search", &s.library_query, {.placeholder = tr("Search games"), .width = 220.0F});
    facet::EndStack();
    gap(facet::T().spacing.sm);

    const bool paid_only = priced && s.library_filter == static_cast<int>(Filter::Paid);
    std::vector<Row> rows;
    rows.reserve(a.library.games.size());
    const std::string query = lower(s.library_query);
    for (const core::OwnedGame& g : a.library.games) {
        Row r{&g, priced ? state.prices.find(region, g.appid) : nullptr};
        const bool paid = r.price != nullptr && r.price->kind == steam_store::PriceKind::Priced;
        if (paid_only && !paid) continue;
        if (!query.empty() && lower(g.name).find(query) == std::string::npos) continue;
        rows.push_back(r);
    }

    const facet::DataTableColumn priced_columns[] = {
        {.label = trl("Game"), .width = 0.0F},
        {.label = trl("Hours"), .width = kit::column_units(tr("Hours"), 64.0F), .align = facet::Align::End},
        {.label = trl("Price"),
         .width = kit::column_units(tr("Price"), 120.0F, {tr("Not looked up"), tr("No store price"), tr("Not in the store")}),
         .align = facet::Align::End,
         .flags = ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending},
    };
    const facet::DataTableColumn plain_columns[] = {
        {.label = trl("Game"), .width = 0.0F},
        {.label = trl("Hours"), .width = kit::column_units(tr("Hours"), 72.0F), .align = facet::Align::End,
         .flags = ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending},
    };
    const char* empty = paid_only && query.empty() ? tr("No paid games found. Switch to All games to see the rest.")
                                                   : tr("No game matches the search.");
    int& sort_column = priced ? s.library_sort_column : s.library_plain_sort_column;
    bool& sort_descending = priced ? s.library_sort_descending : s.library_plain_sort_descending;
    const std::span<const facet::DataTableColumn> columns =
        priced ? std::span<const facet::DataTableColumn>(priced_columns)
               : std::span<const facet::DataTableColumn>(plain_columns);
    const char* table_id = priced ? "##library-games" : "##library-games-plain";
    kit::refit_columns(table_id, columns);
    if (facet::BeginDataTable(table_id, columns,
                              static_cast<int>(rows.size()), nullptr, {.sortable = true, .emptyText = empty})) {
        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
            sort_column = specs->Specs[0].ColumnIndex;
            sort_descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
            specs->SpecsDirty = false;
        }
        const int column = sort_column;
        const bool descending = sort_descending;
        std::stable_sort(rows.begin(), rows.end(), [&](const Row& l, const Row& r) {
            if (column == 1 && l.game->playtime_minutes != r.game->playtime_minutes) {
                return descending ? l.game->playtime_minutes > r.game->playtime_minutes
                                  : l.game->playtime_minutes < r.game->playtime_minutes;
            }
            if (column == 2 && price_rank(l) != price_rank(r)) {
                return descending ? price_rank(l) > price_rank(r) : price_rank(l) < price_rank(r);
            }
            const int byName = lower(l.game->name).compare(lower(r.game->name));
            return column == 0 && descending ? byName > 0 : byName < 0;
        });
        facet::RowRange range;
        while (facet::NextVisibleRows(&range)) {
            for (int i = range.first; i < range.last; ++i) {
                const Row& r = rows[static_cast<std::size_t>(i)];
                ImGui::PushID(static_cast<int>(r.game->appid));
                facet::DataTableRow(i);
                if (ImGui::TableNextColumn()) {
                    kit::RowCell cell;
                    const std::string name = r.game->name.empty() ? trf("App {id}", r.game->appid) : r.game->name;
                    facet::TruncatedText(name.c_str());
                }
                if (ImGui::TableNextColumn() && r.game->playtime_minutes > 0) {
                    const std::string hours =
                        r.game->playtime_minutes < 60 ? std::string("<1") : kit::format_count(r.game->playtime_minutes / 60);
                    trailing_cell(hours.c_str(), false);
                }
                if (priced && ImGui::TableNextColumn()) price_cell(r);
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }
}

}  // namespace

std::string library_counts(const app::LibraryValue& v) {
    const std::string paid = kit::format_count(v.paid);
    const std::string free = kit::format_count(v.free);
    if (v.no_price == 0) return trf("{paid} paid, {free} free", paid, free);
    return trf("{paid} paid, {free} free, {no_price} without a store price", paid, free, kit::format_count(v.no_price));
}

void request_library(app::AppState& state, const core::Account& account) {
    select_for_dialog(state, account.id);
    ScreenState& s = screen();
    s.library_open = true;
    s.library_id = account.id;
    s.library_query.clear();
    // Without prices the Paid filter has nothing to go by.
    if (!state.settings.info.show_library_value) s.library_filter = static_cast<int>(Filter::All);
}

void draw_library_drawer(app::AppState& state) {
    ScreenState& s = screen();
    if (!s.library_open) return;
    core::Account* a = state.find_account(s.library_id);
    if (a == nullptr) {
        s.library_open = false;
        return;
    }
    const std::string title = trf("Games of {account}", kit::display_name(state, *a)) + "###library";
    if (!facet::BeginDrawer(title.c_str(), &s.library_open, {.extent = kDrawerUnits})) return;

    const std::string_view region = app::valid_price_region(state.settings.library.region);
    if (a->library.games.empty()) {
        const bool hidden = a->library.hidden;
        facet::EmptyState(hidden ? trl("The library is private") : trl("No games yet"),
                          {.message = hidden ? tr("Steam shows the games of this account only to the account itself. "
                                                  "Sign it in once with its password (Add account, Sign in with password), so "
                                                  "the next refresh can use its own session.")
                                             : tr("Refresh the account to load its games. The list needs the Steam "
                                                  "Web API key (Settings, Accounts and refresh)."),
                           .icon = facet::Icon("grid")});
    } else {
        const bool priced = state.settings.info.show_library_value;
        if (priced) {
            const app::LibraryValue* v = state.library_value_of(a->id);
            summary(state, v != nullptr ? *v : app::LibraryValue{}, region);
            gap(facet::T().spacing.lg);
        } else {
            plain_summary(*a);
        }
        games_table(state, *a, region, priced);
    }
    facet::EndDrawer();
}

}  // namespace sam::ui::screens::accounts
