#include "ui/kit/navigation.hpp"

#include <windows.h>

#include <iterator>

#include "core/i18n/i18n.hpp"
#include "platform/paths.hpp"
#include "ui/icons.hpp"

namespace sam::ui::kit {

namespace {

constexpr SettingsCategoryInfo kCategories[] = {
    {screens::SettingsCategory::General, N_("General"), false},
    {screens::SettingsCategory::Appearance, N_("Appearance"), false},
    {screens::SettingsCategory::AccountsRefresh, N_("Accounts and refresh"), false},
    {screens::SettingsCategory::SteamGuard, N_("Steam Guard"), false},
    {screens::SettingsCategory::SignInLaunch, N_("Sign-in and launch"), false},
    {screens::SettingsCategory::Cs2, N_("CS2"), false},
    {screens::SettingsCategory::Trading, N_("Trading"), false},
    {screens::SettingsCategory::Notifications, N_("Notifications"), false},
    {screens::SettingsCategory::Network, N_("Network"), false},
    {screens::SettingsCategory::PrivacySecurity, N_("Privacy and security"), false},
    {screens::SettingsCategory::VaultsStorage, N_("Vaults and storage"), false},
    {screens::SettingsCategory::About, N_("About"), false},
    {screens::SettingsCategory::Cleaner, N_("Cleaner"), true},
    {screens::SettingsCategory::HwidSpoofer, N_("HWID spoofer"), true},
    {screens::SettingsCategory::Loaders, N_("CS2 loaders"), true},
};

// SettingsCategory values index this list (pending_settings_category, toasts).
static_assert(std::size(kCategories) == static_cast<std::size_t>(screens::kSettingsCategoryCount));

const char* english_title(app::Screen screen) {
    switch (screen) {
        case app::Screen::Unlock: return "";
        case app::Screen::Accounts: return N_("Accounts");
        case app::Screen::Authenticator: return N_("Authenticator");
        case app::Screen::Confirmations: return N_("Confirmations");
        case app::Screen::TradeOffers: return N_("Trade offers");
        case app::Screen::Inventory: return N_("Inventory");
        case app::Screen::Cs2: return N_("CS2");
        case app::Screen::AddAccount: return N_("Add account");
        case app::Screen::Settings: return N_("Settings");
    }
    return "";
}

}  // namespace

void go_to(app::AppState& state, app::Screen screen) {
    if (!screen_available(state, screen)) screen = app::Screen::Accounts;
    state.current_screen = screen;
    if (screen == app::Screen::AddAccount) state.selected_account_id.clear();
    if (screen != app::Screen::Accounts && !state.selection_mode) state.selected_account_ids.clear();
}

void open_settings(app::AppState& state, screens::SettingsCategory category) {
    go_to(state, app::Screen::Settings);
    if (settings_category_hidden(state, category)) category = screens::SettingsCategory::General;
    state.pending_settings_category = static_cast<int>(category);
}

void open_account(app::AppState& state, const std::string& account_id) {
    state.selected_account_id = account_id;
    state.current_screen = app::Screen::Accounts;
}

void switch_vault(app::AppState& state, const std::string& vault_id) {
    if (vault_id.empty() || vault_id == platform::active_vault_id()) return;
    // The relaunched instance waits for this one's mutex to free, then opens the pending vault.
    platform::write_pending_vault(vault_id);
    state.after_close = app::AfterClose::Relaunch;
    if (state.main_hwnd) PostMessageW(state.main_hwnd, WM_CLOSE, 0, 0);
}

bool screen_available(const app::AppState& state, app::Screen screen) {
    switch (screen) {
        case app::Screen::Unlock: return false;
        case app::Screen::Cs2: return state.settings.cs2_gc.enabled;
        default: return true;
    }
}

const char* screen_title(app::Screen screen) {
    return tr(english_title(screen));
}

const char* screen_label(app::Screen screen) {
    return trl(english_title(screen));
}

facet::Icon screen_icon(app::Screen screen) {
    switch (screen) {
        case app::Screen::Unlock: return facet::Icon("lock");
        case app::Screen::Accounts: return facet::Icon("user");
        case app::Screen::Authenticator: return icons::authenticator;
        case app::Screen::Confirmations: return icons::confirmations;
        case app::Screen::TradeOffers: return icons::trade;
        case app::Screen::Inventory: return icons::inventory;
        case app::Screen::Cs2: return icons::crosshair;
        case app::Screen::AddAccount: return facet::Icon("plus");
        case app::Screen::Settings: return facet::Icon("settings");
    }
    return {};
}

std::span<const SettingsCategoryInfo> settings_categories() {
    return kCategories;
}

const char* settings_category_title(screens::SettingsCategory category) {
    for (const SettingsCategoryInfo& c : kCategories) {
        if (c.category == category) return tr(c.title);
    }
    return "";
}

bool settings_category_hidden(const app::AppState& state, screens::SettingsCategory category) {
    for (const SettingsCategoryInfo& c : kCategories) {
        if (c.category == category) return c.unsafe && state.settings.safe_mode;
    }
    return false;
}

}  // namespace sam::ui::kit
