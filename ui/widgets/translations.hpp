#pragma once

// Everything the user does with the translations: choosing a language, the one-time introduction,
// and correcting a text.

#include "app/app_state.hpp"

namespace sam::ui::widgets {

// The flag button of the title bar with its popover: theme, language and the way to a correction.
void draw_appearance_menu(app::AppState& state);
void open_appearance_menu();

// The introduction (until it was closed once) and the correction dialog. Call every frame, locked
// or not, at the same place in the id stack.
void draw_translation_dialogs(app::AppState& state);
// Whether the introduction still waits to be read, so other dialogs that open by themselves wait.
bool translations_intro_pending(const app::AppState& state);
void open_translation_corrections();

// Language tiles (flag, own name, check mark) filling the available width; the first one follows
// Windows. Choosing one applies and saves it.
void draw_language_tiles(app::AppState& state, int columns);

#ifdef SAM_UI_CAPTURE
// Opens the correction dialog searching for `query`, with the first match selected.
void capture_open_corrections(const char* query);
#endif

}  // namespace sam::ui::widgets
