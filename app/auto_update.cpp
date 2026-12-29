#include "app/auto_update.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include <windows.h>

#include "app/job_pump.hpp"
#include "core/http/client.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/update_check.hpp"
#include "core/update_install.hpp"
#include "core/version.hpp"
#include "platform/desktop_icon.hpp"
#include "platform/fs.hpp"
#include "platform/paths.hpp"
#include "platform/process.hpp"
#include "platform/startup_task.hpp"
#include "ui/screens/settings_screen.hpp"

namespace sam::app::auto_update {

namespace install = core::update_install;
using core::update_check::semver_less;

namespace {

// Far above the real size (10 MB in 2.0.5); a larger file is not this app.
constexpr std::size_t kMaxExe = 200 * 1024 * 1024;

Status g_status;
std::string g_sha256;  // of the download g_status is about, as GitHub gave it to this process
bool g_replaced = false;
std::wstring g_restart_args = L"--switch";

// Holds the tag of a release that could not be put in place, so the next start says so instead of
// downloading it again. Not a setting: it is written while the app closes, when the settings can
// hold changes the user did not save.
std::filesystem::path failed_path() { return platform::data_dir() / L"update_failed.txt"; }

std::string read_failed() {
    std::error_code ec;
    if (!std::filesystem::exists(failed_path(), ec)) return {};
    try {
        const std::vector<std::uint8_t> bytes = platform::read_binary_file(failed_path());
        return {bytes.begin(), bytes.end()};
    } catch (const std::exception&) {
        return {};
    }
}

void remember_failed(const std::string& tag) {
    try {
        platform::atomic_write_file(
            failed_path(), std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(tag.data()), tag.size()),
            false);
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("update: the failure could not be noted: {}", ex.what());
    }
}

void forget_failed() {
    std::error_code ec;
    std::filesystem::remove(failed_path(), ec);
}

// On a worker. Ends in Ready or Failed.
Status fetch(const core::update_check::Result& release) {
    const std::string& tag = release.latest_tag;
    const auto failed = [&](Problem p) { return Status{.phase = Phase::Failed, .problem = p, .version = tag}; };
    const Status ready{.phase = Phase::Ready, .version = tag};

    const std::filesystem::path exe = install::running_exe();
    if (read_failed() == tag) return failed(Problem::Install);
    // The exe is the new one already when it was replaced while this process was starting.
    if (install::is_installed(exe, release.exe_sha256)) return ready;
    if (!install::can_replace(exe)) {
        SAM_LOG_WARN("update: the folder of the exe is not writable");
        return failed(Problem::Folder);
    }
    if (install::is_staged(exe, release.exe_sha256)) return ready;
    if (release.exe_url.empty() || release.exe_size == 0 || release.exe_size > kMaxExe) {
        SAM_LOG_WARN("update: release {} has no exe that can be checked", tag);
        return failed(Problem::Download);
    }

    http::Request req;
    req.url = release.exe_url;
    req.user_agent = "steam-account-manager/" + std::string(sam::kVersion);
    req.timeout_seconds = 60;
    req.connect_timeout_seconds = 10;
    const http::Response resp = http::request(req);
    if (resp.transport_error || resp.status != 200) {
        SAM_LOG_WARN("update: downloading {} failed (status {})", tag, resp.status);
        return failed(Problem::Download);
    }
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(resp.body.data()),
                                              resp.body.size());
    if (!install::stage(exe, tag, release.exe_sha256, bytes)) return failed(Problem::Checksum);
    SAM_LOG_INFO("update: {} is downloaded and checked ({} bytes)", tag, bytes.size());
    return ready;
}

void toast(AppState& state, std::string message) {
    ui::widgets::ToastItem t;
    t.id = "auto-update";
    t.message = std::move(message);
    t.tone = ui::widgets::ToastTone::Success;
    t.on_click_action = ui::widgets::ToastClickAction::Settings;
    t.settings_category = static_cast<int>(ui::screens::SettingsCategory::About);
    t.expires_at_unix = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count() +
                        state.settings.notifications.toast_duration_seconds;
    state.toasts.push(std::move(t));
}

// The next start opens the vault that is open now.
void keep_vault() {
    if (const std::string vault = platform::active_vault_id(); !vault.empty()) platform::write_pending_vault(vault);
}

// Deletes the exe an update replaced and moves the new one's icon to its place on the desktop. The old
// file goes first, since it holds that place, and it can only go once the closing process is gone.
// `pause` waits; false from it means to stop.
void clean_up(const std::filesystem::path& exe, const std::function<bool(std::chrono::milliseconds)>& pause) {
    using namespace std::chrono_literals;
    std::optional<platform::DesktopSpot> spot;
    if (platform::has_desktop_spot(exe)) {
        // Explorer shows the renamed file after a moment, or never when an older version hid it.
        for (int i = 0; i < 30 && !spot; ++i) {
            spot = platform::desktop_spot(install::previous_file(exe));
            if (!spot && !pause(100ms)) return;
        }
    }
    for (int i = 0; !install::remove_previous(exe); ++i) {
        if (i == 300 || !pause(100ms)) return;
    }
    platform::tell_explorer(install::previous_file(exe), exe);
    // Explorer can still give the new file a place of its own after the first move, so it has to stay
    // where it belongs for a second.
    for (int i = 0, kept = 0; spot && i < 25 && kept < 5; ++i) {
        if (platform::desktop_spot(exe) == spot) {
            ++kept;
        } else {
            kept = 0;
            platform::move_desktop_icon(exe, *spot);
        }
        if (!pause(200ms)) return;
    }
}

}  // namespace

const Status& status() { return g_status; }

const char* problem_text(Problem problem) {
    switch (problem) {
        case Problem::None: break;
        case Problem::Folder:
            return N_("The folder this app is in cannot be written to. Move the app to a folder of your own, or "
                      "update by hand.");
        case Problem::Download: return N_("The new version could not be downloaded from GitHub.");
        case Problem::Checksum:
            return N_("The downloaded file is not the one GitHub lists for this release, so it was not used.");
        case Problem::Install:
            return N_("Windows did not let the app replace its exe. A virus scanner can be the reason.");
    }
    return "";
}

void tick(AppState& state) {
    if (g_status.phase == Phase::Downloading) return;
    core::update_check::Result release;
    {
        std::lock_guard lk(state.update_mutex);
        if (state.update_result) release = *state.update_result;
    }
    if (release.latest_tag.empty()) return;
    if (!state.settings.auto_update || release.latest_tag == state.settings.version_check_skip_until) {
        // Forgotten, so turning the option on again starts over.
        if (g_status.phase != Phase::Idle) {
            install::discard_staged(install::running_exe());
            forget_failed();
            g_status = {};
        }
        return;
    }
    if (release.latest_tag == g_status.version) return;

    g_status = {.phase = Phase::Downloading, .version = release.latest_tag};
    g_sha256 = release.exe_sha256;
    AppState* st = &state;
    job_pump::submit_urgent([st, release = std::move(release)] {
        st->post_ui_callback([st, result = fetch(release)] {
            g_status = result;
            if (result.phase == Phase::Ready && st->settings.auto_update) {
                toast(*st, en("{version} is downloaded. Closing the app installs it and opens the new version.",
                              result.version));
            }
        });
    });
}

void try_again() {
    if (g_status.phase != Phase::Failed) return;
    forget_failed();
    g_status = {};
}

void restart_now(AppState& state) {
    keep_vault();
    state.after_close = AfterClose::Relaunch;
    if (state.main_hwnd != nullptr) PostMessageW(state.main_hwnd, WM_CLOSE, 0, 0);
}

void finish_start(AppState& state) {
    const std::filesystem::path exe = install::running_exe();
    if (semver_less(install::previous_version(exe), sam::kVersion)) {
        SAM_LOG_INFO("update: now running {}", sam::kVersion);
        toast(state, en("Updated to version {version}.", sam::kVersion));
        forget_failed();
    }
    std::error_code ec;
    if (std::filesystem::exists(install::previous_file(exe), ec)) {
        job_pump::submit([exe] { clean_up(exe, job_pump::interruptible_sleep); });
    }
    // A download that is of no use any more: the user updated by hand or turned the option off.
    if (!state.settings.auto_update || !semver_less(sam::kVersion, install::staged_version(exe))) {
        install::discard_staged(exe);
    }
}

void finish_close(AfterClose after) {
    if (after == AfterClose::TakenOver) return;
    const bool installed = install_on_close();
    if (installed && after == AfterClose::Usual) {
        keep_vault();
        after = AfterClose::Relaunch;
    }
    if (after == AfterClose::Relaunch) {
        start_again(g_restart_args);
    } else if (installed) {
        start_again(kCleanUpArg);
    }
}

void finish_session_end() {
    if (install_on_close() && !platform::startup_task::run_once_at_logon(kCleanUpArg)) {
        SAM_LOG_WARN("update: the old exe stays until the app is opened again");
    }
}

void clean_up_and_exit() {
    clean_up(install::running_exe(), [](std::chrono::milliseconds time) {
        Sleep(static_cast<DWORD>(time.count()));
        return true;
    });
}

bool install_on_close() {
    if (g_replaced) return false;
    const std::filesystem::path exe = install::running_exe();
    install::remove_previous(exe);
    if (g_status.phase != Phase::Ready) return false;
    if (!install::install(exe, g_sha256)) {
        remember_failed(g_status.version);
        install::discard_staged(exe);
        return false;
    }
    g_replaced = true;
    SAM_LOG_INFO("update: {} is in place of {}", g_status.version, sam::kVersion);
    return true;
}

void start_again(const std::wstring& args) {
    const std::filesystem::path exe = install::running_exe();
    if (platform::process::launch(exe, args)) return;
    SAM_LOG_ERROR("update: starting the exe again failed");
    if (!g_replaced || !install::undo(exe)) return;
    g_replaced = false;
    remember_failed(g_status.version);
    (void)platform::process::launch(exe, args);
}

#ifdef SAM_UI_CAPTURE
void capture_set_status(Status status) { g_status = std::move(status); }
void capture_set_restart_args(std::wstring args) { g_restart_args = std::move(args); }
#endif

}  // namespace sam::app::auto_update
