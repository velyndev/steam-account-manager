#pragma once

// Steam's sign-in form, found by what it is: a password field, the account name field before
// it, and the Sign in button below it. login_driver uses it when the login window's controls no
// longer come in the counts it knows (a Steam update can wrap the fields in groups or add a
// button), so one changed layout does not leave the window untouched. No logging and no Steam
// state here, so a test can run it against any Chromium page.

#include <optional>
#include <vector>

#include <windows.h>

#include "platform/ui_automation.hpp"

namespace sam::launch::login_form {

using Elt = sam::platform::uia::Session::Element;

struct Form {
    Elt account;
    Elt password;
    std::optional<Elt> remember_checkbox;  // "Remember me" as a CheckBox control
    std::optional<Elt> remember_group;     // or as a Group that holds an Image while checked
    std::optional<Elt> submit;             // nullopt: submit with Enter in the password field
};

// True when `doc` has a password field at any depth: the sign-in screen, whatever its layout.
bool has_password_field(const Elt& doc);

// The form in `doc`, or nullopt when it has no password field or no account name field.
std::optional<Form> find(const Elt& doc);

// The Steam Guard code boxes, left to right: the largest set of five or more one-character text
// fields side by side (the client of late 2026 draws the code entry so). Empty when `doc` has
// none.
std::vector<Elt> find_code_boxes(const Elt& doc);

// The account picker's "Add account" entry: the one link without a button inside, among two or
// more links (the older picker) or in a list of accounts (the picker of late 2026: each account a
// button in a list row, the add entry a single link in the last row).
std::optional<Elt> find_add_account(const Elt& doc);

// "Enter a code instead" on the screen that asks to approve the sign-in in the Steam Mobile App.
// Steam draws it and the help link after it as plain text, so it is found by place: on a screen
// without fields, buttons or lists, the first of two or more texts below the lowest picture (the
// phone panel). Nullopt on any other screen.
std::optional<Elt> find_enter_code_instead(const Elt& doc);

// Presses an element: Invoke, else the default action. With `mouse`, a left click in its middle
// instead, for an element whose patterns do nothing (Steam's plain-text links): only when the
// point lies on `window` (when given), so a window in front of it never gets the click; the
// cursor goes back where it was.
bool press(const Elt& e, bool mouse, HWND window = nullptr);

}  // namespace sam::launch::login_form
