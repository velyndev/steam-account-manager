#include "ui/shell/shell.hpp"

#include <cstdint>

#include <imgui.h>

#include "core/i18n/i18n.hpp"
#include "platform/paths.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/shell/tour.hpp"

namespace sam::ui::shell {

namespace {

State g_state;

// Registering a name again replaces its entry and puts the chord back to its default, so the
// chords and the enabled state it has now are carried over.
facet::ShortcutId add(const char* name, ImGuiKeyChord chord, const char* label, const char* group) {
    facet::ShortcutInfo now;
    const bool known = facet::GetShortcut(facet::FindShortcut(name), &now);
    const facet::ShortcutId id =
        facet::RegisterShortcut(name, chord, {.label = label, .group = group, .enabled = !known || now.enabled});
    if (known) facet::SetShortcutChords(id, now.primary, now.alternate);
    return id;
}

Shortcuts register_all() {
    const char* general = tr("General");
    const char* go_to = tr("Go to");
    Shortcuts r;
    r.palette = add("sam.palette", ImGuiMod_Ctrl | ImGuiKey_K, tr(kSearchEverything), general);
    r.shortcut_sheet = add("sam.shortcuts", ImGuiMod_Ctrl | ImGuiKey_Slash, tr("Keyboard shortcuts"), general);
    r.lock = add("sam.lock", ImGuiMod_Ctrl | ImGuiKey_L, tr("Lock vault"), general);
    r.privacy = add("sam.privacy", ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P, tr("Turn privacy mode on or off"),
                    general);
    r.accounts = add("sam.go.accounts", ImGuiMod_Ctrl | ImGuiKey_1, kit::screen_title(app::Screen::Accounts), go_to);
    r.authenticator = add("sam.go.authenticator", ImGuiMod_Ctrl | ImGuiKey_2,
                          kit::screen_title(app::Screen::Authenticator), go_to);
    r.confirmations = add("sam.go.confirmations", ImGuiMod_Ctrl | ImGuiKey_3,
                          kit::screen_title(app::Screen::Confirmations), go_to);
    r.trade_offers = add("sam.go.trade-offers", ImGuiMod_Ctrl | ImGuiKey_4,
                         kit::screen_title(app::Screen::TradeOffers), go_to);
    r.inventory = add("sam.go.inventory", ImGuiMod_Ctrl | ImGuiKey_5, kit::screen_title(app::Screen::Inventory), go_to);
    r.cs2 = add("sam.go.cs2", ImGuiMod_Ctrl | ImGuiKey_6, kit::screen_title(app::Screen::Cs2), go_to);
    r.add_account = add("sam.go.add-account", ImGuiMod_Ctrl | ImGuiKey_N, kit::screen_title(app::Screen::AddAccount),
                        go_to);
    r.settings = add("sam.go.settings", ImGuiMod_Ctrl | ImGuiKey_Comma, kit::screen_title(app::Screen::Settings), go_to);
    return r;
}

}  // namespace

const Shortcuts& shortcuts() {
    static std::uint32_t texts_from = i18n::generation();
    static Shortcuts s = register_all();
    if (const std::uint32_t now = i18n::generation(); now != texts_from) {
        texts_from = now;
        s = register_all();
    }
    return s;
}

State& state() {
    return g_state;
}

void reset_state() {
    g_state = State{};
}

// Why every shortcut is asked for each frame: Facet grants a chord's route from the frame
// after it was asked for, so a shortcut skipped in one frame would miss its key in the next.
void handle_shortcuts(app::AppState& app) {
    const Shortcuts& s = shortcuts();
    const bool on = app.unlocked && !tour::active();
    facet::SetShortcutEnabled(s.palette, on);
    facet::SetShortcutEnabled(s.shortcut_sheet, on);
    facet::SetShortcutEnabled(s.lock, on);
    facet::SetShortcutEnabled(s.privacy, on);
    facet::SetShortcutEnabled(s.accounts, on);
    facet::SetShortcutEnabled(s.authenticator, on);
    facet::SetShortcutEnabled(s.confirmations, on);
    facet::SetShortcutEnabled(s.trade_offers, on);
    facet::SetShortcutEnabled(s.inventory, on);
    facet::SetShortcutEnabled(s.cs2, on && kit::screen_available(app, app::Screen::Cs2));
    facet::SetShortcutEnabled(s.add_account, on);
    facet::SetShortcutEnabled(s.settings, on);

    State& st = state();
    if (facet::ShortcutPressed(s.palette)) st.palette_open = true;
    if (facet::ShortcutPressed(s.shortcut_sheet)) st.sheet_open = true;
    if (facet::ShortcutPressed(s.privacy)) toggle_privacy(app);
    if (facet::ShortcutPressed(s.accounts)) kit::go_to(app, app::Screen::Accounts);
    if (facet::ShortcutPressed(s.authenticator)) kit::go_to(app, app::Screen::Authenticator);
    if (facet::ShortcutPressed(s.confirmations)) kit::go_to(app, app::Screen::Confirmations);
    if (facet::ShortcutPressed(s.trade_offers)) kit::go_to(app, app::Screen::TradeOffers);
    if (facet::ShortcutPressed(s.inventory)) kit::go_to(app, app::Screen::Inventory);
    if (facet::ShortcutPressed(s.cs2)) kit::go_to(app, app::Screen::Cs2);
    if (facet::ShortcutPressed(s.add_account)) kit::go_to(app, app::Screen::AddAccount);
    if (facet::ShortcutPressed(s.settings)) kit::go_to(app, app::Screen::Settings);
    if (facet::ShortcutPressed(s.lock)) lock_vault(app);
}

void lock_vault(app::AppState& app) {
    if (!app.unlocked) return;
    // A pending vault write goes out under the master password before lock_vault forgets it.
    app.flush_pending_save();
    app.lock_vault();
    State& st = state();
    st.palette_open = false;
    st.sheet_open = false;
    st.vault_menu_open = false;
}

// The same as the Settings screen's privacy checkbox (settings.privacy_mode, then
// clear_session_secrets), plus a save, because the title bar has no Save button of its own.
void toggle_privacy(app::AppState& app) {
    app.settings.privacy_mode = !app.settings.privacy_mode;
    app.clear_session_secrets();
    app.save_settings();
}

bool can_refresh_all(const app::AppState& app) {
    return !app.settings.web_api_key.empty();
}

void refresh_all(app::AppState& app) {
    if (can_refresh_all(app)) app.refresh_account_data(false, true);
}

std::string active_vault_name(const app::AppState& app) {
    if (const app::VaultInfo* v = app.vault_registry.find(platform::active_vault_id())) return v->name;
    return {};
}

}  // namespace sam::ui::shell
