#include <algorithm>
#include <mutex>
#include <string>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>

#include "core/i18n/i18n.hpp"
#include "core/version.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/shell/shell.hpp"
#include "ui/shell/tour.hpp"
#include "ui/util.hpp"
#include "ui/widgets/translations.hpp"

namespace sam::ui::shell {

// The "Update available" dialog. It opens by itself once per session while a newer release is
// known and not skipped, and again from the sidebar's update notice. Escape, the close button
// and the scrim count as "Remind me later".
void draw_update_dialog(app::AppState& app) {
    State& st = state();
    std::string latest;
    {
        std::lock_guard lk(app.update_mutex);
        if (app.update_result) latest = app.update_result->latest_tag;
    }
    if (!app.unlocked || latest.empty()) {
        st.update_open = false;
        return;
    }
    if (!st.update_offered && !app.update_modal_dismissed_this_session && !widgets::translations_intro_pending(app) &&
        !tour::pending(app) && latest != app.settings.version_check_skip_until) {
        st.update_offered = true;
        st.update_open = true;
    }
    const bool was_open = st.update_open;
    bool decided = false;
    // As wide as its three buttons need in the language of the UI.
    const facet::Theme& t = facet::T();
    const float actions = kit::fit_width(trl("Remind me later")) + kit::fit_width(trl("Skip this version")) +
                          kit::fit_width(trl("Open releases page")) + 2.0F * (t.spacing.md + t.spacing.xl);
    if (facet::BeginModal(trl("Update available"), &st.update_open,
                          {.width = std::max(t.overlay.modalWidth, actions)})) {
        facet::StyledText(trf("Steam Account Manager {version} is available. You are on version {current}.", latest,
                              sam::kVersion).c_str(),
                          {.wrap = true});
        ImGui::Spacing();
        facet::BeginStack("##update-actions", {.orientation = facet::Orientation::Horizontal,
                                               .width = facet::AvailableWidthUnits()});
        if (facet::Button(trl("Remind me later"), {.variant = facet::ButtonVariant::Plain})) decided = true;
        facet::StackSpacer();
        if (facet::Button(trl("Skip this version"))) {
            app.settings.version_check_skip_until = latest;
            app.save_settings();
            decided = true;
        }
        if (facet::Button(trl("Open releases page"), {.variant = facet::ButtonVariant::Primary})) {
            open_url(std::string(sam::kRepoUrl) + "/releases");
            decided = true;
        }
        facet::EndStack();
        facet::EndModal();
    }
    if (decided) st.update_open = false;
    if (was_open && !st.update_open) app.update_modal_dismissed_this_session = true;
}

void render_toasts(app::AppState& app) {
    app.toasts.render([&app](const widgets::ToastItem& t) {
        if (t.on_click_action == widgets::ToastClickAction::Settings) {
            app.current_screen = app::Screen::Settings;
            app.pending_settings_category = t.settings_category;
            return;
        }
        if (t.account_id.empty()) return;
        kit::open_account(app, t.account_id);
    });
}

}  // namespace sam::ui::shell
