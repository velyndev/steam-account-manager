// Settings > Trading: confirming sent offers, the rate limits of the trade endpoints, and the
// saved destination trade links.

#include <algorithm>
#include <array>
#include <string>

#include <imgui.h>

#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>

#include "core/i18n/i18n.hpp"
#include "ui/kit/table.hpp"
#include "ui/screens/settings/categories.hpp"

namespace sam::ui::screens::settings {

namespace {

void draw_offers(Page& p) {
    auto& t = p.s.trade;
    const auto& d = p.d.trade;
    section(p, N_("Offers"));
    toggle_row(p, N_("Confirm sent offers automatically"), &t.auto_confirm_sent, d.auto_confirm_sent,
               N_("Approves the mobile confirmation of offers you send from this app. Incoming offers always wait "
                  "for you."),
               "auto confirm sent offers mobile confirmation trade");  // i18n: not shown
    number_row(p, N_("Wait between refreshes of one account##trade"), &t.per_account_cooldown_seconds,
               d.per_account_cooldown_seconds, 0, 300, N_("s"),
               N_("The shortest gap between two offer refreshes of one account."),
               "trade cooldown refresh rate limit");  // i18n: not shown
    number_row(p, N_("Wait between inventory loads"), &t.inventory_cooldown_seconds, d.inventory_cooldown_seconds, 0, 600,
               N_("s"), N_("Steam limits inventory loads the most, so they get their own, longer wait."),
               "inventory cooldown load rate limit");  // i18n: not shown
    number_row(p, N_("Delay between accounts when trading"), &t.refresh_stagger_ms, d.refresh_stagger_ms, 1500, 10000, N_("ms"),
               N_("Spreads work over several accounts out, so Steam does not rate limit your IP."),
               "stagger delay accounts milliseconds rate limit");  // i18n: not shown
}

// Units: the header plus up to six rows, so a short list does not leave a tall empty table.
float table_height(int rows) {
    return rows == 0 ? 120.0F : 40.0F + 36.0F * static_cast<float>(std::min(rows, 6));
}

// Why a table for saved links: each link has a name, a URL and two actions, which is a row.
void draw_links(Page& p) {
    auto& t = p.s.trade;
    section(p, N_("Trade links"), N_("Destinations for offers you send, shared with Trade offers."));
    if (begin_row(p, N_("Default destination"),
                  {.description = N_("Filled in when you start a new offer."),
                   .keywords = "trade link url destination default partner",
                   .immediate = true})) {
        facet::TextField("##value", &t.default_destination_trade_url,
                         {.placeholder = "https://steamcommunity.com/tradeoffer/new/?partner=...", .clearButton = true});
        if (ImGui::IsItemDeactivatedAfterEdit() || (!ImGui::IsItemActive() && ImGui::IsItemEdited())) {
            commit_now(p.state);
        }
        end_row();
    }

    if (!block(p, N_("Saved trade links"), N_("The links you saved while sending offers."),
               "saved trade links list")) return;  // i18n: not shown
    // The actions column holds its two buttons in every language.
    const float action_width = std::max(fit_width(trl("Default"), facet::ControlSize::Small),
                                        fit_width(trl("Make default"), facet::ControlSize::Small)) +
                               fit_width(trl("Remove"), facet::ControlSize::Small) + 40.0F;
    const facet::DataTableColumn columns[] = {{.label = trl("Name"), .width = 160.0F},
                                              {.label = trl("Link")},
                                              {.label = "##actions", .width = std::max(220.0F, action_width)}};
    int remove = -1;
    int make_default = -1;
    const int rows = static_cast<int>(t.saved_trade_urls.size());
    const float height = table_height(rows);
    kit::refit_columns("##saved-links", columns);
    if (facet::BeginDataTable("##saved-links", columns, rows, nullptr,
                              {.emptyText = tr("No saved links yet. Save one while sending an offer on Trade offers."),
                               .height = height})) {
        facet::RowRange range;
        while (facet::NextVisibleRows(&range)) {
            for (int i = range.first; i < range.last; ++i) {
                const app::SavedTradeLink& link = t.saved_trade_urls[static_cast<std::size_t>(i)];
                ImGui::PushID(i);
                facet::DataTableRow(i);
                ImGui::TableNextColumn();
                facet::TruncatedText(link.name.empty() ? tr("Unnamed") : link.name.c_str());
                ImGui::TableNextColumn();
                facet::TruncatedText(link.url.c_str());
                ImGui::TableNextColumn();
                const bool is_default = link.url == t.default_destination_trade_url;
                ImGui::BeginDisabled(is_default);
                if (fit_button(is_default ? trl("Default") : trl("Make default"), {.size = facet::ControlSize::Small})) {
                    make_default = i;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (fit_button(trl("Remove"), {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small})) {
                    remove = i;
                }
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }
    if (make_default >= 0) {
        t.default_destination_trade_url = t.saved_trade_urls[static_cast<std::size_t>(make_default)].url;
        commit_now(p.state);
    }
    if (remove >= 0) {
        t.saved_trade_urls.erase(t.saved_trade_urls.begin() + remove);
        commit_now(p.state);
    }
}

}  // namespace

void draw_trading(Page& p) {
    draw_offers(p);
    draw_links(p);
}

}  // namespace sam::ui::screens::settings
