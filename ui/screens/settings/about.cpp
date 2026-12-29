// Settings > About: the app, its version and repository, the update check, the license and the
// third-party notices.

#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <imgui.h>

#include <facet/core/text.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/selection.h>

#include "app/auto_update.hpp"
#include "app/job_pump.hpp"
#include "core/i18n/i18n.hpp"
#include "core/update_check.hpp"
#include "core/version.hpp"
#include "ui/kit/row.hpp"
#include "ui/main_window.hpp"
#include "ui/screens/settings/categories.hpp"

namespace sam::ui::screens::settings {

namespace {

enum class CheckState { Idle, Checking, UpToDate, Available, Failed };

struct AboutState {
    CheckState check = CheckState::Idle;
    std::string latest;  // the tag of the newer release
};

AboutState& about_state() {
    static AboutState s;
    return s;
}

// "owner/repo" from the repository URL, as the release check takes it.
std::string owner_repo() {
    std::string_view url = kRepoUrl;
    constexpr std::string_view kHost = "https://github.com/";
    if (url.substr(0, kHost.size()) == kHost) url.remove_prefix(kHost.size());
    return std::string(url);
}

// Runs the same release query as the check at launch, on the job pump, and keeps the answer for
// this screen. The shell learns of it for its notice and for automatic updates, but its dialog does
// not open: the answer shows right here.
void check_now(app::AppState& state) {
    about_state().check = CheckState::Checking;
    app::AppState* st = &state;
    app::job_pump::submit([st, repo = owner_repo()] {
        const auto r = core::update_check::fetch_latest_release(repo, kVersion);
        st->post_ui_callback([st, r] {
            AboutState& a = about_state();
            if (r && r->newer_than_current) {
                std::lock_guard lk(st->update_mutex);
                st->update_result = r;
                st->update_modal_dismissed_this_session = true;
            }
            if (!r) {
                a.check = CheckState::Failed;
            } else if (r->newer_than_current) {
                a.check = CheckState::Available;
                a.latest = r->latest_tag;
            } else {
                a.check = CheckState::UpToDate;
            }
        });
    });
}

// Why rows: the app's facts sit in the same grouped card as every other section, so the page
// reads as one list; the name is the section heading.
void draw_app(Page& p) {
    section(p, kAppName.data());
    if (begin_row(p, N_("Version"), {.description = N_("The release you are running."), .keywords = "version release about"})) {
        const std::string version(kVersion);
        {
            kit::RowCell cell({.min_height = 28.0F});
            facet::Text(facet::TextStyle::Body, "%s", version.c_str());
        }
        end_row();
    }
    if (begin_row(p, N_("Source code"), {.description = N_("The project page on GitHub, with releases and issues."),
                                     .keywords = "github source repository project"})) {
        const std::string repo(kRepoUrl);
        {
            kit::RowCell cell({.min_height = 28.0F});
            facet::Link(trl("Open on GitHub"), {.url = repo.c_str()});
        }
        end_row();
    }
    if (begin_row(p, N_("License"), {.description = N_("Open source under the MIT License."),
                                 .keywords = "license mit open source copyright"})) {
        const std::string url = std::string(kRepoUrl) + "/blob/main/LICENSE";
        {
            kit::RowCell cell({.min_height = 28.0F});
            facet::Link(trl("Read the license"), {.url = url.c_str()});
        }
        end_row();
    }
    if (begin_row(p, N_("Third-party notices"),
                  {.description = N_("The libraries this app is built with, and their licenses."),
                   .keywords = "third party notices licenses libraries credits open source"})) {
        const std::string url = std::string(kRepoUrl) + "/blob/main/THIRD_PARTY_NOTICES.md";
        {
            kit::RowCell cell({.min_height = 28.0F});
            facet::Link(trl("Read the notices"), {.url = url.c_str()});
        }
        end_row();
    }
}

// How far the automatic update is, under its switch.
void draw_update_status(Page& p) {
    namespace updater = app::auto_update;
    const updater::Status& u = updater::status();
    if (!p.s.check_updates_on_launch) {
        facet::StatusPill(trl("Paused while the check at launch is off"),
                          {.tone = facet::Tone::Warning, .icon = facet::Icon("warning"),
                           .size = facet::ControlSize::Small});
        return;
    }
    switch (u.phase) {
        case updater::Phase::Idle: break;
        case updater::Phase::Downloading:
            facet::StatusPill((trf("Downloading {version}", u.version) + "###update-state").c_str(),
                              {.tone = facet::Tone::Accent, .icon = facet::Icon("download"),
                               .size = facet::ControlSize::Small});
            break;
        case updater::Phase::Ready:
            facet::StatusPill((trf("{version} is ready", u.version) + "###update-state").c_str(),
                              {.tone = facet::Tone::Success, .icon = facet::Icon("success"),
                               .size = facet::ControlSize::Small});
            if (fit_button(trl("Restart now"))) updater::restart_now(p.state);
            break;
        case updater::Phase::Failed:
            facet::StatusPill((trf("{version} was not installed", u.version) + "###update-state").c_str(),
                              {.tone = facet::Tone::Destructive, .icon = facet::Icon("error"),
                               .size = facet::ControlSize::Small});
            facet::StyledText(tr(updater::problem_text(u.problem)), {.secondary = true, .wrap = true});
            if (fit_button(trl("Try again"))) updater::try_again();
            break;
    }
}

void draw_updates(Page& p) {
    AboutState& a = about_state();
    section(p, N_("Updates"));
    toggle_row(p, N_("Check for updates at launch"), &p.s.check_updates_on_launch, p.d.check_updates_on_launch,
               N_("Asks GitHub for a newer release when the app starts. No account data is sent. Applies to every "
                  "vault."),
               "update version release github new");  // i18n: not shown
    if (begin_row(p, N_("Install updates automatically"),
                  {.description = N_("Downloads a new version from GitHub. When you close the app, the new one replaces "
                                     "it and opens. Off: you are only told about it."),
                   .keywords = "auto update automatic download install replace exe",
                   .modified = p.s.auto_update != p.d.auto_update,
                   .immediate = true})) {
        bool on = p.s.auto_update;
        if (facet::Toggle("##value", &on)) {
            if (on) ask_auto_update();
            else set_now(p.state, [](app::Settings& s) { s.auto_update = false; });
        }
        if (p.s.auto_update) draw_update_status(p);
        end_row();
    }
    if (begin_row(p, N_("Check now"), {.description = N_("Asks GitHub for the newest release right away."),
                                   .keywords = "update check version release now"})) {
        if (fit_button(trl("Check for updates"), {.loading = a.check == CheckState::Checking})) check_now(p.state);
        ImGui::SameLine();
        switch (a.check) {
            case CheckState::Idle:
            case CheckState::Checking: break;
            case CheckState::UpToDate:
                facet::StatusPill(trl("Up to date"), {.tone = facet::Tone::Success, .icon = facet::Icon("success"),
                                                 .size = facet::ControlSize::Small});
                break;
            case CheckState::Failed:
                facet::StatusPill(trl("Could not reach GitHub"), {.tone = facet::Tone::Destructive,
                                                             .icon = facet::Icon("error"),
                                                             .size = facet::ControlSize::Small});
                break;
            case CheckState::Available: {
                const std::string text = trf("{version} is available", a.latest) + "###update-available";
                facet::StatusPill(text.c_str(), {.tone = facet::Tone::Accent, .icon = facet::Icon("download"),
                                                 .size = facet::ControlSize::Small});
                const std::string releases = std::string(kRepoUrl) + "/releases/latest";
                facet::Link(trl("Open the release page"), {.url = releases.c_str()});
                break;
            }
        }
        end_row();
    }
}

}  // namespace

void draw_about(Page& p) {
    draw_app(p);
    draw_updates(p);
}

}  // namespace sam::ui::screens::settings
