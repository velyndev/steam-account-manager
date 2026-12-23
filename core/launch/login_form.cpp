#include "core/launch/login_form.hpp"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <vector>

#include <windows.h>
#include <objbase.h>
#include <UIAutomationClient.h>

namespace sam::launch::login_form {

namespace {

using Rect = Elt::Rect;

// The Sign in button: the first button below the password field whose middle lies in the
// field's column. A button beside the field (a show-password toggle) or in another column (the
// QR code side) is not it; on a tie the left one wins ("Sign in" before "Exit Steam").
std::optional<Elt> find_submit(const Elt& doc, const Rect& field) {
    std::optional<Elt> best;
    long best_top = LONG_MAX;
    long best_left = LONG_MAX;
    for (Elt& b : doc.descendants_by_control_type(UIA_ButtonControlTypeId)) {
        const auto r = b.bounds();
        if (!r) continue;
        if (r->top < field.bottom - 2) continue;
        const long middle = (r->left + r->right) / 2;
        if (middle < field.left || middle > field.right) continue;
        if (r->top < best_top || (r->top == best_top && r->left < best_left)) {
            best = b;
            best_top = r->top;
            best_left = r->left;
        }
    }
    return best;
}

// The older "Remember me" toggle: a focusable Group between the password field and the Sign in
// button, in the field's column and no taller than the field.
std::optional<Elt> find_remember_group(const Elt& doc, const Rect& field, const std::optional<Rect>& submit) {
    const long field_height = field.bottom - field.top;
    for (Elt& g : doc.descendants_by_control_type(UIA_GroupControlTypeId)) {
        const auto r = g.bounds();
        if (!r) continue;
        if (r->top < field.bottom - 2) continue;
        if (submit && r->bottom > submit->top + 2) continue;
        if (r->bottom - r->top > field_height) continue;
        if (r->left < field.left - 2 || r->left > field.right) continue;
        return g;
    }
    return std::nullopt;
}

}  // namespace

bool has_password_field(const Elt& doc) {
    return doc.first_password_descendant().has_value();
}

std::optional<Form> find(const Elt& doc) {
    auto password = doc.first_password_descendant();
    if (!password) return std::nullopt;

    // The account name: the nearest other field before the password field in tree order, else
    // the first other field.
    std::optional<Elt> before;
    std::optional<Elt> first_other;
    bool past_password = false;
    for (Elt& e : doc.descendants_by_control_type(UIA_EditControlTypeId)) {
        if (e.is_password()) {
            past_password = true;
            continue;
        }
        if (!first_other) first_other = e;
        if (!past_password) before = e;
    }
    std::optional<Elt> account = before ? before : first_other;
    if (!account) return std::nullopt;

    Form form{*account, *password, std::nullopt, std::nullopt, std::nullopt};
    const auto field = password->bounds();
    if (field) form.submit = find_submit(doc, *field);

    auto boxes = doc.descendants_by_control_type(UIA_CheckBoxControlTypeId);
    if (!boxes.empty()) {
        form.remember_checkbox = boxes.front();
    } else if (field) {
        std::optional<Rect> submit_rect;
        if (form.submit) submit_rect = form.submit->bounds();
        form.remember_group = find_remember_group(doc, *field, submit_rect);
    }
    return form;
}

std::optional<Elt> find_add_account(const Elt& doc) {
    auto links = doc.descendants_by_control_type(UIA_HyperlinkControlTypeId);
    std::vector<Elt> plain;
    for (Elt& link : links) {
        if (link.descendants_by_control_type(UIA_ButtonControlTypeId).empty()) plain.push_back(link);
    }
    if (plain.size() != 1) return std::nullopt;
    if (links.size() >= 2) return plain.front();
    // One link alone counts only beside a list of accounts, so a help link on another screen is
    // never taken for it.
    if (!doc.first_descendant_by_control_type(UIA_ListControlTypeId)) return std::nullopt;
    if (doc.descendants_by_control_type(UIA_ButtonControlTypeId).empty()) return std::nullopt;
    return plain.front();
}

std::optional<Elt> find_enter_code_instead(const Elt& doc) {
    if (doc.first_descendant_by_control_type(UIA_EditControlTypeId)) return std::nullopt;
    if (doc.first_descendant_by_control_type(UIA_ButtonControlTypeId)) return std::nullopt;
    if (doc.first_descendant_by_control_type(UIA_ListControlTypeId)) return std::nullopt;
    if (doc.first_descendant_by_control_type(UIA_CheckBoxControlTypeId)) return std::nullopt;
    long lowest = LONG_MIN;
    for (Elt& img : doc.descendants_by_control_type(UIA_ImageControlTypeId)) {
        if (const auto r = img.bounds()) lowest = std::max(lowest, r->bottom);
    }
    if (lowest == LONG_MIN) return std::nullopt;
    std::vector<Elt> below;
    for (Elt& text : doc.descendants_by_control_type(UIA_TextControlTypeId)) {
        const auto r = text.bounds();
        if (r && r->top >= lowest - 2) below.push_back(text);
    }
    if (below.size() < 2) return std::nullopt;
    return below.front();
}

bool press(const Elt& e, bool mouse, HWND window) {
    if (!mouse) {
        Elt target = e;
        return target.invoke() || target.do_default_action();
    }
    const auto r = e.bounds();
    if (!r) return false;
    const POINT at{(r->left + r->right) / 2, (r->top + r->bottom) / 2};
    if (window != nullptr) {
        const HWND there = WindowFromPoint(at);
        if (there == nullptr || GetAncestor(there, GA_ROOT) != GetAncestor(window, GA_ROOT)) return false;
    }
    POINT old{};
    const bool had_old = GetCursorPos(&old) != FALSE;
    if (!SetCursorPos(static_cast<int>(at.x), static_cast<int>(at.y))) return false;
    INPUT in[2]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1] = in[0];
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    const UINT sent = SendInput(2, in, sizeof(INPUT));
    Sleep(30);
    if (had_old) SetCursorPos(old.x, old.y);
    return sent == 2;
}

std::vector<Elt> find_code_boxes(const Elt& doc) {
    struct Box {
        Elt e;
        Rect r;
    };
    std::vector<Box> boxes;
    for (Elt& e : doc.descendants_by_control_type(UIA_EditControlTypeId)) {
        if (e.is_password()) continue;
        const auto r = e.bounds();
        if (!r) continue;
        const long w = r->right - r->left;
        const long h = r->bottom - r->top;
        // A box for one character is about as wide as it is tall; an account name field is not.
        if (h <= 0 || w * 5 > h * 8) continue;
        boxes.push_back({e, *r});
    }
    std::vector<const Box*> best;
    for (const Box& anchor : boxes) {
        std::vector<const Box*> row;
        for (const Box& b : boxes) {
            if (std::labs(b.r.top - anchor.r.top) <= 4) row.push_back(&b);
        }
        if (row.size() > best.size()) best = std::move(row);
    }
    if (best.size() < 5) return {};
    std::sort(best.begin(), best.end(), [](const Box* l, const Box* r) { return l->r.left < r->r.left; });
    std::vector<Elt> out;
    for (const Box* b : best) out.push_back(b->e);
    return out;
}

}  // namespace sam::launch::login_form
