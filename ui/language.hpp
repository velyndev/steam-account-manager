#pragma once

#include <string>

#include "app/app_state.hpp"

// The language of the UI: loads the translations and gives Facet's built-in texts and the fonts
// the same language.

namespace sam::ui::language {

// Shows Settings::language now. Between frames only: at startup after facet::Init, and
// before_frame().
void apply(const app::Settings& settings);

// Call before ImGui::NewFrame: applies a language chosen in the last frame, a downloaded
// translation file and changed corrections.
void before_frame(const app::AppState& state);

// Call at the start of a frame: gives the labels in front of the fields of forms and dialogs a
// column that fits them in the shown language.
void fit_label_column(const app::AppState& state);

// Chooses a language ("" follows Windows) and saves the choice. It shows from the next frame.
void choose(app::AppState& state, const std::string& code);
// The corrections of the shown language changed.
void reload();

}  // namespace sam::ui::language
