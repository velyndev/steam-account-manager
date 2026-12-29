#pragma once

// Export accounts: the one dialog behind every export (an account's menus, a selection, the delete
// dialog, the Authenticator, the command palette and Settings, Vaults and storage). It writes an
// encrypted bundle for this app or encrypted maFiles for SDA. The place is shown before saving (a
// dated name in the Documents folder) and Change picks another in the Windows dialog, which runs
// on a thread of its own; the key derivation and the writing run on a worker. So the window keeps
// drawing even where the Windows dialog hangs.

#include <filesystem>
#include <string>
#include <vector>

#include "app/app_state.hpp"

namespace sam::ui::widgets {

// Everything: one dated folder with the bundle (accounts, their parts, settings, mailbox) and a
// maFiles folder for SDA in it, written in one go under one passphrase (Export everything).
enum class ExportFormat { Bundle = 0, MaFiles = 1, Everything = 2 };

// Opens the dialog in `format` with the accounts of `ids` ticked; empty ticks every account.
void request_export_accounts(std::vector<std::string> ids, ExportFormat format = ExportFormat::Bundle);
// Opens it as Export everything, for moving to another PC: every account with every part, the
// vault's settings and its mailbox ticked (each can still be unticked), saved as one folder with
// the bundle and the maFiles.
void request_export_everything();

// Draws the dialog while it is open. The shell calls it every frame while a vault is unlocked;
// locking and switching vaults close it.
void draw_export_accounts(app::AppState& state);

#ifdef SAM_UI_CAPTURE
namespace export_capture {
// The folder the suggested place starts in, instead of the real Documents folder.
void set_documents_dir(const std::filesystem::path& dir);
void set_passphrase(const char* passphrase, const char* confirm);
void set_parts(bool password, bool authenticator, bool recovery_code, bool tokens, bool proxy);
// Runs the export to `target` (the bundle file, or the folder for maFiles) as the primary button
// does with the place shown.
void start(app::AppState& state, const std::filesystem::path& target);
bool working();
bool finished();
// The dialog as it looks while the worker encrypts, and once it is done (no file is written).
void show_working();
void show_done(const std::filesystem::path& saved, int written, int failed, std::string failed_login = {},
               std::string problem = {});
}  // namespace export_capture
#endif

}  // namespace sam::ui::widgets
