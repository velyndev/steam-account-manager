#pragma once

// Export accounts: the one dialog behind every export (an account's menus, a selection, the delete
// dialog, the Authenticator, the command palette and Settings, Vaults and storage). It writes an
// encrypted bundle for this app or encrypted maFiles for SDA. The file or folder is chosen on the
// UI thread; the key derivation and the writing run on a worker, so the window keeps drawing.

#include <filesystem>
#include <string>
#include <vector>

#include "app/app_state.hpp"

namespace sam::ui::widgets {

enum class ExportFormat { Bundle = 0, MaFiles = 1 };

// Opens the dialog in `format` with the accounts of `ids` ticked; empty ticks every account.
void request_export_accounts(std::vector<std::string> ids, ExportFormat format = ExportFormat::Bundle);

// Draws the dialog while it is open. The shell calls it every frame while a vault is unlocked;
// locking and switching vaults close it.
void draw_export_accounts(app::AppState& state);

#ifdef SAM_UI_CAPTURE
namespace export_capture {
void set_passphrase(const char* passphrase, const char* confirm);
void set_parts(bool password, bool authenticator, bool recovery_code, bool tokens, bool proxy);
// Runs the export to `target` (the bundle file, or the folder for maFiles) as the primary button
// does once the file dialog returns.
void start(app::AppState& state, const std::filesystem::path& target);
bool working();
bool finished();
// The dialog as it looks while the worker encrypts, and once it is done (no file is written).
void show_working();
void show_done(const std::filesystem::path& saved, int written, int failed, std::vector<std::string> problems);
}  // namespace export_capture
#endif

}  // namespace sam::ui::widgets
