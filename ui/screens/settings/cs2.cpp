// Settings > CS2: the Game Coordinator feature and everything that depends on it.

#include <array>

#include <facet/widgets/layout.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "ui/screens/settings/categories.hpp"

namespace sam::ui::screens::settings {

// Why one dependent group: every option here needs the live Game Coordinator connection, so
// turning the feature off disables them together.
void draw_cs2(Page& p) {
    auto& g = p.s.cs2_gc;
    const auto& d = p.d.cs2_gc;
    section(p, N_("Game Coordinator"));
    toggle_row(p, N_("CS2 Game Coordinator"), &g.enabled, d.enabled,
               N_("Shows the CS2 screen and allows a live Game Coordinator connection for inventory, missions and "
                  "weekly drops. Off closes any open connection."),
               "cs2 gc game coordinator inventory tab connection");  // i18n: not shown
    if (begin_dependent(p, "##gc", g.enabled)) {
        bool* shown[] = {&g.show_weekly_drop, &g.show_weekly_mission, &g.show_inventory, &g.show_storage_units};
        const bool defaults[] = {d.show_weekly_drop, d.show_weekly_mission, d.show_inventory, d.show_storage_units};
        bool modified = false;
        for (int i = 0; i < 4; ++i) modified = modified || *shown[i] != defaults[i];
        if (begin_row(p, N_("Show on the CS2 screen"),
                      {.description = N_("The parts of the CS2 screen you use."),
                       .keywords = "weekly drop mission inventory storage units casket card show",
                       .modified = modified,
                       .reset = true})) {
            const facet::ChoiceItem parts[] = {{trl("Weekly drop")}, {trl("Weekly mission")}, {trl("Inventory")},
                                               {trl("Storage units")}};
            std::array<bool, 4> checked{};
            for (int i = 0; i < 4; ++i) checked[static_cast<std::size_t>(i)] = *shown[i];
            if (facet::CheckboxGroup("##value", checked, parts)) {
                for (int i = 0; i < 4; ++i) *shown[i] = checked[static_cast<std::size_t>(i)];
            }
            if (end_row()) {
                for (int i = 0; i < 4; ++i) *shown[i] = defaults[i];
            }
        }
        toggle_row(p, N_("Mark the weekly drop claimed automatically"), &g.auto_mark_claimed, d.auto_mark_claimed,
                   N_("Keeps the weekly drop marker in step with the Game Coordinator while connected. Off leaves it "
                      "to you."),
                   "weekly drop claimed marker automatic");  // i18n: not shown
        toggle_row(p, N_("Game Coordinator refresh at launch"), &g.auto_pull_on_startup, d.auto_pull_on_startup,
                   N_("Refreshes all accounts and their Game Coordinator data at startup, signing in where needed. "
                      "Skips anything still cached. Funds are never fetched."),
                   "auto pull startup refresh gc");  // i18n: not shown
        number_row(p, N_("Keep Game Coordinator data for"), &g.cache_hours, d.cache_hours, 1, 24, N_("h"),
                   N_("Automatic refreshes skip accounts refreshed within this time."),
                   "gc cache hours ttl lifetime");  // i18n: not shown
        end_dependent(p);
    }
}

}  // namespace sam::ui::screens::settings
