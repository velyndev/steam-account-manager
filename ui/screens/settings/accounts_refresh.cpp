// Settings > Accounts and refresh: when account data is fetched, how long it stays fresh, the
// sources it comes from (the Web API key and the GCPD scraper), and the store prices of the games.

#include <span>
#include <vector>

#include <imgui.h>

#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>

#include "app/library_prices.hpp"

#include "core/i18n/i18n.hpp"
#include "ui/screens/settings/categories.hpp"

namespace sam::ui::screens::settings {

namespace {

constexpr const char* kApiKeyUrl = "https://steamcommunity.com/dev/apikey";

void draw_refresh(Page& p) {
    section(p, N_("Refresh"), N_("Batch refreshes skip accounts whose data is newer than the cache lifetime. Refreshing "
                                 "one account by hand always fetches."));
    toggle_row(p, N_("Refresh at launch"), &p.s.refresh_on_launch, p.d.refresh_on_launch,
               N_("Fetches Steam data for every account when the vault opens, skipping fresh ones."),
               "refresh launch startup open fetch");  // i18n: not shown
    number_row(p, N_("Keep Steam data for"), &p.s.steam_cache_hours, p.d.steam_cache_hours, 1, 24, N_("h"),
               N_("Bans, summaries, level and games newer than this are not fetched again by batch refreshes."),
               "cache ttl lifetime hours stale fresh");  // i18n: not shown
    toggle_row(p, N_("Refresh while the app is open"), &p.s.auto_refresh_enabled, p.d.auto_refresh_enabled,
               N_("On a timer, refreshes accounts whose Steam or Game Coordinator data expired. Never runs the "
                  "funds or GCPD scrapes."),
               "auto refresh puller timer background periodic");  // i18n: not shown
    if (begin_dependent(p, "##auto-refresh", p.s.auto_refresh_enabled)) {
        number_row(p, N_("Check every"), &p.s.auto_refresh_minutes, p.d.auto_refresh_minutes, 10, 720, N_("min"),
                   N_("How often the timer looks for expired accounts."),
                   "auto refresh interval minutes");  // i18n: not shown
        end_dependent(p);
    }
}

// Why the key row carries its link: the one question about the key is where it comes from.
void draw_sources(Page& p) {
    section(p, N_("Data sources"));

    if (begin_row(p, N_("Steam Web API key"),
                  {.description = N_("Needed for bans, Steam level and owned games. Saved in this vault's settings."),
                   .keywords = "api key web steam token bans level games apikey",
                   .modified = !p.s.web_api_key.empty(),
                   .reset = true})) {
        facet::SecureField("##value", &p.s.web_api_key,
                           {.placeholder = tr("32 characters from steamcommunity.com/dev/apikey"), .width = cap(360.0F)});
        facet::Link(trl("Get a key on steamcommunity.com"), {.url = kApiKeyUrl});
        if (end_row()) p.s.web_api_key.clear();
    }

    toggle_row(p, N_("GCPD scraper"), &p.s.gcpd_enabled, p.d.gcpd_enabled,
               N_("Reads Premier rating, Wingman rank, CS2 level and cooldown from your account's CS2 pages on Steam. "
                  "Needs a sign-in with the password (Add account, Sign in with password)."),
               "gcpd scrape scraper premier wingman prime cooldown rank");  // i18n: not shown
}

// Why one region for every price: values of different accounts are only comparable, and only add
// up, in one currency.
void draw_prices(Page& p) {
    section(p, N_("Prices"),
            N_("What the games of each account cost in the Steam store (the library value), and what its items sell "
               "for on the Steam Community Market (the Inventory screen)."));
    auto& lib = p.s.library;
    toggle_row(p, N_("Look up game prices"), &lib.look_up, p.d.library.look_up,
               N_("After a refresh lists new games, asks the Steam store for their prices. Prices are kept for a week "
                  "and shared by every vault."),
               "price prices store library value games paid free cost worth");  // i18n: not shown
    toggle_row(p, N_("Look up item prices"), &lib.look_up_items, p.d.library.look_up_items,
               N_("After an inventory check on the Inventory screen, asks the Steam Community Market for the price of "
                  "each marketable item, one item every few seconds. Prices are kept for a day and shared by every "
                  "vault."),
               "price prices market item items inventory value worth sell keys cases");  // i18n: not shown
    if (begin_row(p, N_("Store region"),
                  {.description = N_("The store the prices come from, and so the currency of game and item prices."),
                   .keywords = "region country currency store price dollar euro pound",
                   .modified = lib.region != p.d.library.region,
                   .reset = true})) {
        const auto regions = app::price_regions();
        std::vector<const char*> labels;
        int index = 0;
        for (int i = 0; i < static_cast<int>(regions.size()); ++i) {
            labels.push_back(trl(regions[static_cast<std::size_t>(i)].label));
            if (lib.region == regions[static_cast<std::size_t>(i)].code) index = i;
        }
        if (facet::Dropdown("##value", &index, std::span<const char* const>(labels),
                            {.width = dropdown_width(labels, 260.0F)})) {
            lib.region = regions[static_cast<std::size_t>(index)].code;
        }
        if (end_row()) lib.region = p.d.library.region;
    }
}

}  // namespace

// Why this order: when data is fetched is changed more often than where it comes from, and the
// key is entered once. Prices come last: they build on the games the refresh lists.
void draw_accounts_refresh(Page& p) {
    draw_refresh(p);
    draw_sources(p);
    draw_prices(p);
}

}  // namespace sam::ui::screens::settings
