#pragma once

#include <string>

#include "app/app_state.hpp"

// The optional updater (Settings::auto_update). It continues where the release check ends: a newer
// release is downloaded in the background, checked against the SHA-256 GitHub lists for it, and put
// in place of the exe when the app closes. Without it, or when one of these steps fails, the
// "Update available" dialog with its link to the releases page does the job as before.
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

// Once the app runs: says so after an update, and deletes the exe it replaced.
void finish_start(AppState& state);

// Installs a download that is Ready. The last step of closing, and when Windows shuts down.
// Calling it again does nothing.
void install_on_close();

// The last step of closing with a restart: starts the exe with `args`. When it was just replaced and
// the new one does not start, the old one comes back.
void start_again(const std::wstring& args);

#ifdef SAM_UI_CAPTURE
void capture_set_status(Status status);
#endif

}  // namespace sam::app::auto_update
