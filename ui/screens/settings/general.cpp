// Settings > General: what happens at Windows logon, elevation, updates, clipboard and auto-lock.

#include <windows.h>

#include <imgui.h>

#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/vault_registry.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "platform/paths.hpp"
#include "ui/kit/feedback.hpp"
#include "ui/main_window.hpp"
#include "ui/screens/settings/categories.hpp"
#include "ui/screens/settings_sections.hpp"

namespace sam::ui::screens::settings {

namespace {

struct GeneralState {
    bool restart_open = false;  // "Restart as administrator?" after turning elevation on
    bool drop_open = false;     // "Close to drop administrator?" after turning it off
    bool task_ok = true;        // the last sync of the logon task succeeded
};

GeneralState& general_state() {
    static GeneralState s;
    return s;
}

}  // namespace

void reset_general_transient() {
    general_state().restart_open = false;
    general_state().drop_open = false;
}

namespace {

// The logon action changes the Task Scheduler task at once. Background refresh also needs the
// DPAPI cache and refresh on launch, so it turns both on, or does not happen at all.
void set_logon_action(Page& p, app::LogonAction action) {
    app::AppState& state = p.state;
    const app::LogonAction prev = p.s.logon_action;
    p.s.logon_action = action;
    if (action == app::LogonAction::BackgroundRefresh) {
        p.s.refresh_on_launch = true;
        saved().refresh_on_launch = true;
        if (settings_detail::write_master_pw_cache(state)) p.s.remember_master_password = true;
        if (!p.s.remember_master_password) {
            SAM_LOG_ERROR("startup: background refresh needs the master-password cache");
            p.s.logon_action = prev;
            kit::show_toast(state,
                            tr("Background refresh needs the saved master password, and it could not be "
                               "written. See the log for the error."),
                            {.tone = widgets::ToastTone::Destructive});
        } else if (state.vault_registry.vaults.size() > 1) {
            app::set_auto_open(state.vault_registry, platform::active_vault_id());
        }
    }
    general_state().task_ok = state.sync_logon_task();
    commit_now(state);
}

// Why one row with the dropdown and its consequences under it: the action, the admin
// requirement and the DPAPI warning are one decision, so they stay together.
void draw_startup(Page& p) {
    app::AppState& state = p.state;
    GeneralState& g = general_state();
    section(p, N_("Startup"), N_("What happens when you sign in to Windows."));

    if (begin_row(p, N_("At Windows logon"),
                  {.description = N_("Background refresh runs hidden, notifies about new bans and cooldowns, "
                                     "then exits. Needs administrator. Applies to every vault."),
                   .keywords = "logon login boot autostart task scheduler background refresh startup windows",
                   .modified = p.s.logon_action != p.d.logon_action,
                   .immediate = true})) {
        const char* const actions[] = {trl("Do nothing"), trl("Refresh accounts in the background"),
                                       trl("Open the app")};
        int index = static_cast<int>(p.s.logon_action);
        ImGui::BeginDisabled(!state.is_elevated);
        if (facet::Dropdown("##value", &index, actions, {.width = dropdown_width(actions, 300.0F)})) {
            set_logon_action(p, static_cast<app::LogonAction>(index));
        }
        ImGui::EndDisabled();
        if (!state.is_elevated && !p.s.run_as_admin) {
            facet::StyledText(tr("Needs administrator: turn on \"Run as administrator\" below."),
                              {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
        } else if (state.is_elevated && !g.task_ok) {
            facet::InlineAlert("##task-failed", nullptr,
                               tr("Windows Task Scheduler refused the logon task. The log has the error code."),
                               {.tone = facet::Tone::Destructive});
        }
        if (p.s.logon_action == app::LogonAction::BackgroundRefresh) {
            facet::InlineAlert("##dpapi", nullptr,
                               tr("The master password is saved with Windows DPAPI so the background run can "
                                  "open the vault unattended. Anyone signed in as you on this PC can then open "
                                  "the vault without the password."),
                               {.tone = facet::Tone::Warning});
        }
        end_row();
    }

    if (begin_dependent(p, "##logon-open", p.s.logon_action == app::LogonAction::OpenApp)) {
        ImGui::BeginDisabled(!state.is_elevated);
        if (begin_row(p, N_("Start minimized"),
                      {.description = N_("Only at logon: the window opens minimized to the taskbar. Manual "
                                         "launches always open normally. Applies to every vault."),
                       .keywords = "minimized taskbar logon tray hidden",
                       .modified = p.s.start_minimized != p.d.start_minimized,
                       .immediate = true})) {
            if (facet::Toggle("##value", &p.s.start_minimized)) {
                g.task_ok = state.sync_logon_task();
                commit_now(state);
            }
            end_row();
        }
        ImGui::EndDisabled();
        end_dependent(p);
    }
}

void draw_administrator(Page& p) {
    app::AppState& state = p.state;
    GeneralState& g = general_state();
    section(p, N_("Administrator"));

    if (begin_row(p, N_("Run as administrator"),
                  {.description = N_("Shows a UAC prompt at every launch. Only the logon task and an elevated "
                                     "Steam need it. Takes effect at the next launch. Applies to every vault."),
                   .keywords = "admin elevation elevated uac runas privileges",
                   .modified = p.s.run_as_admin != p.d.run_as_admin,
                   .immediate = true})) {
        if (facet::Toggle("##value", &p.s.run_as_admin)) {
            commit_now(state);
            if (p.s.run_as_admin && !state.is_elevated) g.restart_open = true;
            if (!p.s.run_as_admin && state.is_elevated) g.drop_open = true;
        }
        if (p.s.run_as_admin && !state.is_elevated) {
            // The notice without Facet's built-in action, which fills the notice's width; the button
            // under it fits its label at every width.
            facet::InlineAlert("##restart-admin", nullptr, tr("Restart as administrator to apply."),
                               {.tone = facet::Tone::Accent});
            if (fit_button(trl("Restart as administrator"))) restart_elevated(state);
        }
        end_row();
    }

    if (facet::ConfirmDialog(trl("Restart as administrator?"), &g.restart_open,
                             tr("A running app cannot gain administrator rights, so this takes effect at the "
                                "next launch. Restart now?"),
                             {.confirmLabel = trl("Restart now"), .cancelLabel = trl("Later")}) ==
        facet::DialogResult::Confirmed) {
        restart_elevated(state);
    }
    if (facet::ConfirmDialog(trl("Close to drop administrator?"), &g.drop_open,
                             tr("This session stays elevated: an elevated app cannot restart itself as a normal "
                                "one. Close the app and open it again, and it starts without the UAC prompt."),
                             {.confirmLabel = trl("Close the app"), .cancelLabel = trl("Keep it open")}) ==
        facet::DialogResult::Confirmed) {
        state.after_close = app::AfterClose::StayClosed;
        PostMessageW(state.main_hwnd, WM_CLOSE, 0, 0);
    }
}

void draw_clipboard_lock(Page& p) {
    section(p, N_("Clipboard and auto-lock"));
    number_row(p, N_("Clear copied secrets after"), &p.s.clipboard_clear_seconds, p.d.clipboard_clear_seconds, 10,
               120, N_("s"), N_("Copied passwords and Steam Guard codes are wiped from the clipboard after this long."),
               "clipboard clear copy password code wipe seconds");  // i18n: not shown
    number_row(p, N_("Lock the vault after"), &p.s.auto_lock_minutes, p.d.auto_lock_minutes, 0, 240, N_("min"),
               N_("Locks the vault after this long without input. 0 never locks it."),
               "auto lock idle timeout minutes inactivity");  // i18n: not shown
}

void draw_help(Page& p) {
    section(p, N_("Help"));
    if (begin_row(p, N_("Tour of the app"),
                  {.description = N_("Shows the main screens and what they are for."),
                   .keywords = "tour guide help introduction tutorial welcome first steps"})) {
        if (fit_button(trl("Start the tour"))) start_tour(p.state);
        end_row();
    }
}

}  // namespace

// Why this order: logon behaviour is the decision people come here for; elevation follows
// because the logon task needs it; the clipboard and auto-lock are set once and forgotten. The
// tour is needed once, if ever.
void draw_general(Page& p) {
    draw_startup(p);
    draw_administrator(p);
    draw_clipboard_lock(p);
    draw_help(p);
}

}  // namespace sam::ui::screens::settings
