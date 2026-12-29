#pragma once

// The tour of the app: a welcome dialog, then one bubble after the other that points at a control
// of the sidebar or the title bar and says what it is for, with the screen it belongs to behind
// it. Opens by itself once on a new installation, and again from Settings > General and the
// command palette. Internal to the shell, like shell.hpp.

#include "app/app_state.hpp"

namespace sam::ui::shell::tour {

// What a bubble can point at.
enum class Mark : int {
    Accounts,
    SteamGuard,  // Authenticator and Confirmations
    Trading,     // Trade offers and Inventory
    Cs2,
    Search,
    Privacy,     // the privacy and the lock button
    Settings,
    AddAccount,
    TitleItems,  // everything at the trailing end of the title bar: no bubble, but no input either
    Count,
};

// The last item is what `what` stands for, or a part of it: the marks of one frame add up.
void mark(Mark what);

void start(app::AppState& app);
// Open right now: the shortcuts rest and only the tour takes input.
bool active();
// Open, or still to come on this installation, so dialogs that open by themselves wait.
bool pending(const app::AppState& app);
// Every frame, after everything it covers, inside the app frame.
void draw(app::AppState& app);

}  // namespace sam::ui::shell::tour
