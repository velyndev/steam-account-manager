#pragma once

#include <string>

#include "app/app_state.hpp"

// The optional updater (Settings::auto_update). It continues where the release check ends: a newer
// release is downloaded in the background, checked against the SHA-256 GitHub lists for it, and put
// in place of the exe when the app closes, which then opens again as the new version. Without it, or
// when one of these steps fails, the "Update available" dialog with its link to the releases page does
// the job as before.
//
// All of it belongs to the UI thread; only the download runs on a worker.
namespace sam::app::auto_update {

enum class Phase {
    Idle,
    Downloading,
    Ready,   // goes in when the app closes
    Failed,  // the user has to update by hand
};

enum class Problem {
    None,
    Folder,    // the exe's folder cannot be written to
    Download,  // GitHub did not deliver the file
    Checksum,  // the file is not the one GitHub lists
    Install,   // Windows did not let the exe be replaced
};

struct Status {
    Phase phase = Phase::Idle;
    Problem problem = Problem::None;
    std::string version;  // the release tag
};
const Status& status();
// What went wrong and what helps, in English for tr().
const char* problem_text(Problem problem);

// Once per frame of the main loop: starts the download of a release the check found, and drops one
// that waits when the option was turned off or the release skipped.
void tick(AppState& state);

// After Phase::Failed.
void try_again();

// Closes the app, installs, and opens the new version on the same vault.
void restart_now(AppState& state);

// --- Called by win_main ------------------------------------------------------------------------

// Once the app runs: says so after an update, and deletes the exe it replaced (see clean_up_and_exit).
void finish_start(AppState& state);

// The last step of closing: installs a download that is Ready, and starts the exe again as `after`
// asks for.
void finish_close(AfterClose after);

// The same when the user signs out or Windows shuts down: nothing starts, and the replaced exe is
// deleted at the next logon.
void finish_session_end();

// A process with this argument has no window. It deletes the replaced exe once nothing runs from it,
// gives the new one its place on the desktop, and ends. It is for an update after which the app stays
// closed: otherwise the old exe would lie there until the app is opened again.
inline constexpr const wchar_t* kCleanUpArg = L"--clean-up-update";
void clean_up_and_exit();

// Steps of finish_close, here for the update probe. install_on_close is true when it put a new exe in
// place just now. start_again brings the old exe back when the new one does not start.
bool install_on_close();
void start_again(const std::wstring& args);

#ifdef SAM_UI_CAPTURE
void capture_set_status(Status status);
// What finish_close passes to the new version instead of "--switch", which would open the real app.
void capture_set_restart_args(std::wstring args);
#endif

}  // namespace sam::app::auto_update
