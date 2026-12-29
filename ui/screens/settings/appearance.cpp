// Settings > Appearance: theme, accent and scale (a live preview until Save), then what the
// account views show.

#include <array>
#include <span>
#include <vector>

#include <imgui.h>

#include <facet/core/theme.h>
#include <facet/widgets/composites.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "ui/language.hpp"
#include "ui/screens/settings/categories.hpp"
#include "ui/theme.hpp"
#include "ui/widgets/translations.hpp"

namespace sam::ui::screens::settings {

namespace {

// The theme controls apply at once (Facet blends to the new look); the values stay pending
// until Save, and Discard re-applies the saved look.
void draw_theme(Page& p) {
    section(p, N_("Look"), N_("Applies to every vault."));

    if (begin_row(p, N_("Theme"),
                  {.description = N_("Light, dark, or follow the Windows app mode while the app runs."),
                   .keywords = "dark light mode system colors night",
                   .modified = p.s.theme_mode != p.d.theme_mode,
                   .reset = true})) {
        facet::ThemeMode mode = theme::to_facet(p.s.theme_mode);
        if (facet::ThemeModeControl("##value", &mode)) p.s.theme_mode = theme::from_facet(mode);
        if (end_row()) {
            p.s.theme_mode = p.d.theme_mode;
            theme::apply_appearance(p.s, true);
        }
    }

    if (begin_row(p, N_("Accent color"),
                  {.description = N_("Colors the selection, the main button of each view and the keyboard focus."),
                   .keywords = "accent color colour highlight tint",
                   .modified = p.s.ui_accent != p.d.ui_accent,
                   .reset = true})) {
        bool theme_default = p.s.ui_accent.empty();
        ImVec4 accent = theme::parse_accent(p.s.ui_accent).value_or(facet::T().colors.accent);
        if (facet::AccentPicker("##value", &theme_default, &accent)) {
            p.s.ui_accent = theme_default ? std::string{} : theme::format_accent(accent);
        }
        if (end_row()) {
            p.s.ui_accent = p.d.ui_accent;
            theme::apply_appearance(p.s, true);
        }
    }

    if (begin_row(p, N_("Interface size"),
                  {.description = N_("Scales text and controls on top of the display scaling of Windows."),
                   .keywords = "scale zoom size dpi bigger smaller text font",
                   .modified = p.s.ui_scale != p.d.ui_scale,
                   .reset = true})) {
        facet::UiScaleControl("##value", &p.s.ui_scale, app::kUiScaleMin, app::kUiScaleMax, {.width = cap(320.0F)});
        if (end_row()) {
            p.s.ui_scale = p.d.ui_scale;
            theme::apply_appearance(p.s, true);
        }
    }
}

// The same choice as the flag button in the title bar, for people who look for it here.
void draw_language(Page& p) {
    section(p, N_("Language"), N_("Applies to every vault."));

    if (begin_row(p, N_("App language"),
                  {.description = N_("Steam and CS2 item names stay as Steam gives them."),
                   .keywords = "language translation deutsch espanol francais italiano polski portugues turkce russian "
                               "ukrainian chinese japanese korean locale",  // i18n: not shown
                   .immediate = true})) {
        std::vector<facet::ChoiceItem> items{{.label = trl("Same as Windows")}};
        int index = 0;
        for (const i18n::Language& l : i18n::languages()) {
            if (p.s.language == l.code) index = static_cast<int>(items.size());
            items.push_back({.label = l.native_name});
        }
        if (facet::Dropdown("##value", &index, items, {.width = cap(240.0F)})) {
            language::choose(p.state, index == 0 ? "" : i18n::languages()[static_cast<std::size_t>(index - 1)].code);
        }
        end_row();
    }
    if (i18n::current_language() != "en" &&
        begin_row(p, N_("Correct a translation"),
                  {.description = N_("The translations are AI generated and can contain mistakes. Fix a text for yourself "
                                     "and send it to the project."),
                   .keywords = "language translation mistake wrong typo contribute github"})) {
        if (fit_button(trl("Find a text"))) widgets::open_translation_corrections();
        end_row();
    }
    toggle_row(p, N_("Update translations"), &p.s.update_translations, p.d.update_translations,
               N_("Fetches corrected texts from GitHub at launch and when you change the language. No account data is sent."),
               "language translation download github online");  // i18n: not shown
}

// Checkbox groups for the account facts: three rows instead of fourteen, grouped by where the
// data comes from, because that is also what each group needs to work.
template <std::size_t N>
void info_group(Page& p, const char* label, const char* description, const char* keywords,
                const std::array<bool*, N>& values, const std::array<bool, N>& defaults,
                const std::array<facet::ChoiceItem, N>& items) {
    bool modified = false;
    for (std::size_t i = 0; i < N; ++i) modified = modified || *values[i] != defaults[i];
    if (!begin_row(p, label, {.description = description, .keywords = keywords, .modified = modified, .reset = true})) {
        return;
    }
    std::array<bool, N> checked{};
    for (std::size_t i = 0; i < N; ++i) checked[i] = *values[i];
    if (facet::CheckboxGroup("##value", checked, items)) {
        for (std::size_t i = 0; i < N; ++i) *values[i] = checked[i];
    }
    if (end_row()) {
        for (std::size_t i = 0; i < N; ++i) *values[i] = defaults[i];
    }
}

void draw_account_views(Page& p) {
    section(p, N_("Account views"));

    if (begin_row(p, N_("Accounts layout"),
                  {.description = N_("List shows groups and rows beside the selected account. Table shows every "
                                     "account in sortable columns."),
                   .keywords = "list table columns rows view layout grid",
                   .modified = p.s.accounts_view != p.d.accounts_view,
                   .immediate = true})) {
        // Index 1 is the table layout (AccountsViewMode::Table).
        const char* const views[] = {trl("List"), trl("Table")};
        int index = p.s.accounts_view == app::AccountsViewMode::List ? 0 : 1;
        if (facet::SegmentedControl("##value", &index, views, {.width = cap(240.0F)})) {
            p.s.accounts_view = index == 0 ? app::AccountsViewMode::List : app::AccountsViewMode::Table;
            commit_now(p.state);
        }
        end_row();
    }
    toggle_row(p, N_("Show avatars"), &p.s.show_avatars, p.d.show_avatars,
               N_("Shows each account's Steam avatar. Off shows initials and downloads no pictures."),
               "avatar picture image profile photo initials");  // i18n: not shown
    toggle_row(p, N_("Hide account notes"), &p.s.hide_notes, p.d.hide_notes,
               N_("Hides notes everywhere they are shown. They stay editable when you edit the account."),
               "notes hide private");  // i18n: not shown

    const auto& d = p.d.info;
    auto& i = p.s.info;
    info_group<5>(p, N_("Ban status"),
                  N_("Needs a Steam Web API key (Accounts and refresh). VAC live comes from the CS2 Game Coordinator."),
                  "vac game community trade ban live",  // i18n: not shown
                  {&i.show_vac, &i.show_game_ban, &i.show_community_ban, &i.show_trade_ban, &i.show_vac_live},
                  {d.show_vac, d.show_game_ban, d.show_community_ban, d.show_trade_ban, d.show_vac_live},
                  {facet::ChoiceItem{trl("VAC ban")}, facet::ChoiceItem{trl("Game ban")},
                   facet::ChoiceItem{trl("Community ban")}, facet::ChoiceItem{trl("Trade ban")},
                   facet::ChoiceItem{trl("VAC live")}});
    info_group<5>(p, N_("Steam profile"),
                  N_("Level and games need the Web API key. External funds come from Refresh spend for all "
                     "accounts, which signs in to each one. Library value needs Owned games and the store prices."),
                  "steam level owned games id steamid funds spent wallet library value price",  // i18n: not shown
                  {&i.show_steam_level, &i.show_owned_games, &i.show_steam_id, &i.show_external_funds,
                   &i.show_library_value},
                  {d.show_steam_level, d.show_owned_games, d.show_steam_id, d.show_external_funds,
                   d.show_library_value},
                  {facet::ChoiceItem{trl("Steam level")}, facet::ChoiceItem{trl("Owned games")},
                   facet::ChoiceItem{trl("Steam ID")}, facet::ChoiceItem{trl("External funds")},
                   facet::ChoiceItem{trl("Library value")}});
    info_group<5>(p, N_("CS2 standing"),
                  N_("Ranks need the GCPD scraper or the Game Coordinator; cooldown and the weekly drop need the "
                     "Game Coordinator. Prime is exact once an account has connected to the Game Coordinator "
                     "itself, and estimated from level and XP until then."),
                  "premier rating wingman rank prime cooldown weekly drop xp cs2",  // i18n: not shown
                  {&i.show_premier, &i.show_wingman, &i.show_prime, &i.show_cooldown, &i.show_weekly_drop},
                  {d.show_premier, d.show_wingman, d.show_prime, d.show_cooldown, d.show_weekly_drop},
                  {facet::ChoiceItem{trl("Premier rating")}, facet::ChoiceItem{trl("Wingman rank")},
                   facet::ChoiceItem{trl("Prime")}, facet::ChoiceItem{trl("Cooldown")},
                   facet::ChoiceItem{trl("Weekly drop")}});
}

void draw_list_rows(Page& p) {
    section(p, N_("List rows"), N_("Markers on the rows of the list layout."));
    auto& l = p.s.list_view;
    const auto& d = p.d.list_view;
    toggle_row(p, N_("Cooldown marker"), &l.show_cooldown_marker, d.show_cooldown_marker,
               N_("Marks rows whose account is on a CS2 cooldown."), "cooldown marker row list");  // i18n: not shown
    toggle_row(p, N_("Unread events marker"), &l.show_unread_badge, d.show_unread_badge,
               N_("Marks rows with unread ban or cooldown events."),
               "unread badge events notification row list");  // i18n: not shown
    toggle_row(p, N_("Weekly drop marker"), &l.show_weekly_drop_marker, d.show_weekly_drop_marker,
               N_("Marks rows whose weekly XP drop is claimed."),
               "weekly drop claimed marker row list");  // i18n: not shown
    toggle_row(p, N_("Hide login names in rows"), &l.hide_account_name, d.hide_account_name,
               N_("Leaves the login out of list rows. The Steam name still shows."),
               "hide login account name row list");  // i18n: not shown
}

}  // namespace

// Why this order: the look of the whole app first (it previews at once), then what the account
// views show, from the layout down to single markers.
void draw_appearance(Page& p) {
    draw_theme(p);
    draw_language(p);
    draw_account_views(p);
    draw_list_rows(p);
}

}  // namespace sam::ui::screens::settings
