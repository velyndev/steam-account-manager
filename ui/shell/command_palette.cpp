#include <string>
#include <vector>

#include <imgui.h>

#include <facet/core/input.h>
#include <facet/widgets/navigation.h>
#include <facet/widgets/overlays.h>

#include "core/i18n/i18n.hpp"
#include "core/version.hpp"
#include "ui/icons.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/screens/add_account_screen.hpp"
#include "ui/shell/shell.hpp"
#include "ui/shell/tour.hpp"
#include "ui/widgets/export_accounts.hpp"
#include "ui/widgets/translations.hpp"

namespace sam::ui::shell {

namespace {

enum class Kind {
    Screen,
    AddAccount,
    ExportAccounts,
    ExportEverything,
    ImportAccounts,
    RefreshAll,
    Appearance,
    Privacy,
    Lock,
    Shortcuts,
    Tour,
    Repository,
    Settings,
    Account,
};

struct Command {
    Kind kind;
    app::Screen screen = app::Screen::Accounts;
    screens::SettingsCategory category = screens::SettingsCategory::General;
    std::string account_id;
    std::string label;
    std::string detail;
    facet::Icon icon;
    const char* group = nullptr;
    bool disabled = false;
};

std::string chord_text(facet::ShortcutId id) {
    facet::ShortcutInfo info;
    if (!facet::GetShortcut(id, &info) || info.primary == ImGuiKey_None) return {};
    char buf[64];
    facet::ChordToText(info.primary, buf, sizeof(buf));
    return buf;
}

// Only real actions of the app: the screens, the global actions of the title bar and the
// sidebar, the Settings categories safe mode leaves visible, and every account of the vault.
std::vector<Command> build(const app::AppState& app) {
    const Shortcuts& s = shortcuts();
    std::vector<Command> c;
    auto screen = [&](app::Screen sc, facet::ShortcutId id) {
        if (!kit::screen_available(app, sc)) return;
        c.push_back({.kind = Kind::Screen,
                     .screen = sc,
                     .label = kit::screen_label(sc),
                     .detail = chord_text(id),
                     .icon = kit::screen_icon(sc),
                     .group = tr("Go to")});
    };
    screen(app::Screen::Accounts, s.accounts);
    screen(app::Screen::Authenticator, s.authenticator);
    screen(app::Screen::Confirmations, s.confirmations);
    screen(app::Screen::TradeOffers, s.trade_offers);
    screen(app::Screen::Inventory, s.inventory);
    screen(app::Screen::Cs2, s.cs2);
    screen(app::Screen::Settings, s.settings);

    c.push_back({.kind = Kind::AddAccount,
                 .label = trl("Add account"),
                 .detail = chord_text(s.add_account),
                 .icon = facet::Icon("plus"),
                 .group = tr("Actions")});
    const bool has_accounts = !app.vault.accounts.empty();
    c.push_back({.kind = Kind::ExportAccounts,
                 .label = trl("Export accounts"),
                 .detail = has_accounts ? tr("Bundle or maFiles") : tr("No accounts"),
                 .icon = facet::Icon("upload"),
                 .group = tr("Actions"),
                 .disabled = !has_accounts});
    c.push_back({.kind = Kind::ExportEverything,
                 .label = trl("Export everything"),
                 .detail = has_accounts ? tr("Move to another PC") : tr("No accounts"),
                 .icon = facet::Icon("upload"),
                 .group = tr("Actions"),
                 .disabled = !has_accounts});
    c.push_back({.kind = Kind::ImportAccounts,
                 .label = trl("Import everything or a bundle"),
                 .icon = facet::Icon("download"),
                 .group = tr("Actions")});
    const bool can_refresh = can_refresh_all(app);
    c.push_back({.kind = Kind::RefreshAll,
                 .label = trl("Refresh all accounts"),
                 .detail = can_refresh ? "" : tr("Needs a Steam Web API key"),
                 .icon = facet::Icon("refresh"),
                 .group = tr("Actions"),
                 .disabled = !can_refresh});
    c.push_back({.kind = Kind::Appearance,
                 .label = trl("Language and theme"),
                 .icon = facet::Icon("settings"),
                 .group = tr("Actions")});
    c.push_back({.kind = Kind::Privacy,
                 .label = app.settings.privacy_mode ? trl("Turn privacy mode off") : trl("Turn privacy mode on"),
                 .detail = chord_text(s.privacy),
                 .icon = facet::Icon("eye-off"),
                 .group = tr("Actions")});
    c.push_back({.kind = Kind::Lock,
                 .label = trl("Lock vault"),
                 .detail = chord_text(s.lock),
                 .icon = facet::Icon("lock"),
                 .group = tr("Actions")});
    c.push_back({.kind = Kind::Shortcuts,
                 .label = trl("Keyboard shortcuts"),
                 .detail = chord_text(s.shortcut_sheet),
                 .icon = facet::Icon("keyboard"),
                 .group = tr("Actions")});
    c.push_back({.kind = Kind::Tour,
                 .label = trl("Start the tour"),
                 .detail = tr("Shows the main screens"),
                 .icon = facet::Icon("info"),
                 .group = tr("Actions")});
    c.push_back({.kind = Kind::Repository,
                 .label = trl("Open the project page on GitHub"),
                 .detail = trf("Version {version}", sam::kVersion),
                 .icon = facet::Icon("external-link"),
                 .group = tr("Actions")});

    // The palette searches the whole label, also the part after "##" that it does not draw: with the
    // English title there, an entry is found by its English words in every language. trl() labels
    // carry theirs already.
    for (const kit::SettingsCategoryInfo& cat : kit::settings_categories()) {
        if (kit::settings_category_hidden(app, cat.category)) continue;
        c.push_back({.kind = Kind::Settings,
                     .category = cat.category,
                     .label = trf("Settings: {category}", tr(cat.title)) + "###Settings: " + cat.title,  // i18n: not shown
                     .icon = facet::Icon("settings"),
                     .group = tr("Settings")});
    }

    for (const core::Account& a : app.vault.accounts) {
        Command cmd{.kind = Kind::Account, .account_id = a.id, .group = tr("Accounts")};
        cmd.label = kit::display_name(app, a);
        if (!a.web.persona_name.empty() && !kit::login_hidden(app, a)) cmd.detail = a.login;
        cmd.icon = facet::Icon("user");
        c.push_back(std::move(cmd));
    }
    return c;
}

void run(app::AppState& app, const Command& cmd) {
    switch (cmd.kind) {
        case Kind::Screen: kit::go_to(app, cmd.screen); break;
        case Kind::AddAccount: kit::go_to(app, app::Screen::AddAccount); break;
        case Kind::ExportAccounts: widgets::request_export_accounts({}); break;
        case Kind::ExportEverything: widgets::request_export_everything(); break;
        case Kind::ImportAccounts: screens::open_bundle_import(app); break;
        case Kind::RefreshAll: refresh_all(app); break;
        case Kind::Appearance: widgets::open_appearance_menu(); break;
        case Kind::Privacy: toggle_privacy(app); break;
        case Kind::Lock: lock_vault(app); break;
        case Kind::Shortcuts: state().sheet_open = true; break;
        case Kind::Tour: tour::start(app); break;
        case Kind::Repository: open_repository(); break;
        case Kind::Settings: kit::open_settings(app, cmd.category); break;
        case Kind::Account: kit::open_account(app, cmd.account_id); break;
    }
}

}  // namespace

void draw_command_palette(app::AppState& app) {
    State& st = state();
    if (!app.unlocked) {
        st.palette_open = false;
        st.sheet_open = false;
        return;
    }
    if (st.palette_open) {
        const std::vector<Command> commands = build(app);
        std::vector<facet::ChoiceItem> items;
        items.reserve(commands.size());
        for (const Command& cmd : commands) {
            items.push_back({.label = cmd.label.c_str(),
                             .icon = cmd.icon,
                             .detail = cmd.detail.empty() ? nullptr : cmd.detail.c_str(),
                             .group = cmd.group,
                             .disabled = cmd.disabled});
        }
        int picked = -1;
        const bool chosen = facet::CommandPalette("##command-palette", &st.palette_open, &picked, items,
                                                  {.placeholder = tr(kSearchEverything)});
#ifdef SAM_UI_CAPTURE
        if (st.pending_palette_frames >= 0 && --st.pending_palette_frames < 0) {
            ImGui::GetIO().AddInputCharactersUTF8(st.pending_palette_query.c_str());
        }
#endif
        if (chosen && picked >= 0 && picked < static_cast<int>(commands.size())) {
            run(app, commands[static_cast<std::size_t>(picked)]);
        }
    }
    facet::ShortcutSheet(trl("Keyboard shortcuts"), &st.sheet_open);
}

}  // namespace sam::ui::shell
