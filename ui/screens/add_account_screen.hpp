#pragma once

#include "app/app_state.hpp"

namespace sam::ui::screens {

void draw_add_account(app::AppState& state);

// Shows Add account on its Import a bundle step, for the import entries outside the screen (the
// command palette, Settings, Vaults and storage).
void open_bundle_import(app::AppState& state);

// Hosted on the Accounts screen so they render in both list and grid mode.
// Triggered by AppState::notes_edit_requested / account_edit_requested.
void draw_edit_notes_modal(app::AppState& state);
void draw_edit_account_modal(app::AppState& state);

}  // namespace sam::ui::screens
