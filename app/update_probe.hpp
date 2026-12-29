#pragma once

#include <filesystem>

// --ui-capture <outdir> --probe update: the automatic update (app/auto_update.hpp) for real, on a
// copy of this exe in the output folder. The copy downloads a "new version" from a server in the
// probe, replaces itself while it runs, and starts the result. Nothing outside the folder changes.
#ifdef SAM_UI_CAPTURE

namespace sam::app::ui_capture {

enum class UpdateProbe {
    All,         // makes the copy, runs the two below and prints what they found
    OldVersion,  // the copy: every failure, then the update
    NewVersion,  // what the copy started after replacing itself
};

// The data folder is set and the job pump runs. Returns the exit code.
int run_update_probe(UpdateProbe part, const std::filesystem::path& out_dir);

}  // namespace sam::app::ui_capture

#endif  // SAM_UI_CAPTURE
