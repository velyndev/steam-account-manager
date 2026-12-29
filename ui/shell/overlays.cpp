#include <algorithm>
#include <mutex>
#include <string>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>

#include "app/auto_update.hpp"
#include "core/i18n/i18n.hpp"
#include "core/version.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/main_window.hpp"
#include "ui/screens/settings/page.hpp"
#include "ui/shell/shell.hpp"
#include "ui/shell/tour.hpp"
#include "ui/util.hpp"
#include "ui/widgets/translations.hpp"

namespace sam::ui::shell {

namespace {

bool question_pending(const app::AppState& app) { return !app.settings.auto_update_asked || state().auto_update_open; }

}  // namespace

// Why a dialog and not only the switch in Settings: this app downloaded no programs before, so
// nobody turns it on without having read in red what it changes. It opens by itself once for users
// from before the option existed, after the dialogs that come first; new ones find it in Settings.
void draw_auto_update_question(app::AppState& app) {
    State& st = state();
    if (!app.unlocked) st.auto_update_open = false;
    else if (!app.settings.auto_update_asked && !widgets::translations_intro_pending(app) && !tour::pending(app)) {
        st.auto_update_open = true;
    }
    const bool was_open = st.auto_update_open;
    enum class Answer { None, ByHand, TurnOn } answer = Answer::None;
    const facet::Theme& t = facet::T();
    if (facet::BeginModal(trl("Install updates automatically?"), &st.auto_update_open,
                          {.width = std::min(520.0F, ImGui::GetMainViewport()->WorkSize.x / facet::Scale() - 48.0F)})) {
        facet::StyledText(tr("New versions are then downloaded in the background. When you close the app, the new one "
                             "replaces it and opens. Your vaults and settings stay as they are."),
                          {.wrap = true});
        ImGui::Spacing();
        (void)facet::InlineAlert(
            trl("Until now, this app never downloaded programs"), nullptr,
            tr("With this on, it downloads its new exe from GitHub and runs it without asking you each time. The file "
               "is checked against the checksum on GitHub, but it is not signed: whoever can publish a release of this "
               "project can then run a program on your PC."),
            {.tone = facet::Tone::Destructive});
        ImGui::Spacing();
        facet::StyledText(tr("With this off, you are only told about a new version. You can change this at any time in "
                             "Settings > About."),
                          {.secondary = true, .wrap = true});
        ImGui::Spacing();
        screens::settings::align_trailing(kit::fit_width(trl("Keep updating by hand")) +
                                          kit::fit_width(trl("Turn on")) + t.spacing.md);
        if (kit::fit_button(trl("Keep updating by hand"))) answer = Answer::ByHand;
        ImGui::SameLine(0.0F, facet::Px(t.spacing.md));
        if (kit::fit_button(trl("Turn on"), {.variant = facet::ButtonVariant::Primary})) answer = Answer::TurnOn;
        facet::EndModal();
    }
    if (answer != Answer::None) st.auto_update_open = false;
    if (!was_open || st.auto_update_open) return;
    screens::settings::set_now(app, [on = answer == Answer::TurnOn](app::Settings& s) {
        s.auto_update_asked = true;
        if (!on) return;
        s.auto_update = true;
        // It starts from what this check finds.
        s.check_updates_on_launch = true;
    });
}

// The "Update available" dialog. It opens by itself once per session while a newer release is
// known and not skipped, and again from the sidebar's update notice. Escape, the close button
// and the scrim count as "Remind me later". With automatic updates it only opens by itself when
// one of them failed; from the notice it says how far the update is.
void draw_update_dialog(app::AppState& app) {
    namespace updater = app::auto_update;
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
    const updater::Status& update = updater::status();
    const bool automatic = app.settings.auto_update && update.version == latest;
    const bool failed = automatic && update.phase == updater::Phase::Failed;
    const bool ready = automatic && update.phase == updater::Phase::Ready;
    const bool downloading = automatic && update.phase == updater::Phase::Downloading;
    if (!st.update_offered && !app.update_modal_dismissed_this_session && !widgets::translations_intro_pending(app) &&
        !tour::pending(app) && !question_pending(app) && (failed || !app.settings.auto_update) &&
        latest != app.settings.version_check_skip_until) {
        st.update_offered = true;
        st.update_open = true;
    }
    const bool was_open = st.update_open;
    bool decided = false;
    const facet::Theme& t = facet::T();
    const char* later = ready ? trl("Later") : downloading ? trl("Close") : trl("Remind me later");
    const char* go = ready ? trl("Restart now") : trl("Open releases page");
    // As wide as its three buttons need in the language of the UI.
    const float actions = kit::fit_width(later) + kit::fit_width(trl("Skip this version")) + kit::fit_width(go) +
                          2.0F * (t.spacing.md + t.spacing.xl);
    if (facet::BeginModal(trl("Update available"), &st.update_open,
                          {.width = std::max(t.overlay.modalWidth, actions)})) {
        const std::string text =
            ready ? trf("{version} is downloaded. Closing the app installs it and opens the new version.", latest)
            : downloading ? trf("{version} is being downloaded. After that, closing the app installs it and opens the "
                                "new version.", latest)
                          : trf("Steam Account Manager {version} is available. You are on version {current}.", latest,
                                sam::kVersion);
        facet::StyledText(text.c_str(), {.wrap = true});
        if (ready || downloading) {
            // What changes, before it installs.
            const std::string page = std::string(sam::kRepoUrl) + "/releases/tag/" + latest;
            facet::Link(trl("Open the release page"), {.url = page.c_str()});
        }
        ImGui::Spacing();
        if (failed) {
            (void)facet::InlineAlert(trl("The automatic update did not work"), nullptr,
                                     tr(updater::problem_text(update.problem)), {.tone = facet::Tone::Warning});
            ImGui::Spacing();
        }
        facet::BeginStack("##update-actions", {.orientation = facet::Orientation::Horizontal,
                                               .width = facet::AvailableWidthUnits()});
        if (facet::Button(later, {.variant = facet::ButtonVariant::Plain})) decided = true;
        facet::StackSpacer();
        if (facet::Button(trl("Skip this version"))) {
            app.settings.version_check_skip_until = latest;
            app.save_settings();
            decided = true;
        }
        if (facet::Button(go, {.variant = facet::ButtonVariant::Primary})) {
            if (ready) updater::restart_now(app);
            else open_url(std::string(sam::kRepoUrl) + "/releases");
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

namespace sam::ui {

void ask_auto_update() { shell::state().auto_update_open = true; }

#ifdef SAM_UI_CAPTURE
void capture_open_update() { shell::state().update_open = true; }
#endif

}  // namespace sam::ui
