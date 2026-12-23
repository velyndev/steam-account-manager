#include "core/launch/login_driver.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <windows.h>
#include <objbase.h>
#include <UIAutomationClient.h>

#include "core/crypto/secure_string.hpp"
#include "core/launch/code_clipboard.hpp"
#include "core/launch/launch_gen.hpp"
#include "core/launch/login_form.hpp"
#include "core/log.hpp"
#include "core/sda/totp.hpp"
#include "core/time_aligner.hpp"
#include "platform/process.hpp"
#include "platform/registry.hpp"
#include "platform/ui_automation.hpp"

namespace sam::launch::login_driver {

namespace {

using namespace std::chrono_literals;
using Elt = sam::platform::uia::Session::Element;

constexpr auto kWindowPollInterval = 100ms;
constexpr auto kClassifyInterval   = 100ms;
constexpr auto kOverallTimeout     = 90s;
constexpr int  kMaxPickerAttempts  = 3;
constexpr auto kPickerRetryDelay   = 1s;
constexpr int  kMaxConfirmAttempts = 4;
constexpr auto kConfirmRetryDelay  = 1500ms;
constexpr auto kStuckBeforeDump    = 5s;
constexpr auto kNoWindowReport     = 20s;

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                       nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(std::wstring_view s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                       nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n, nullptr, nullptr);
    return out;
}

void zero_wstring(std::wstring& s) noexcept {
    if (!s.empty()) {
        sam::crypto::zero_buffer(s.data(), s.size() * sizeof(wchar_t));
    }
}

// Every steamwebhelper.exe, whatever started it. The launch shut Steam down first, so each one
// belongs to the Steam this run started, also when that steam.exe restarted itself (it does
// after installing an update) and the helpers hang off the new process instead of `pid`.
std::vector<std::uint32_t> find_webhelpers() {
    return sam::platform::process::find_by_image_name(L"steamwebhelper.exe");
}

struct EnumCtx {
    const std::vector<std::uint32_t>* pids;
    std::vector<HWND>* out;
};

BOOL CALLBACK enum_windows_proc(HWND hwnd, LPARAM lp) {
    if (!IsWindowVisible(hwnd)) return TRUE;
    auto* ctx = reinterpret_cast<EnumCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    for (auto p : *ctx->pids) {
        if (p == pid) { ctx->out->push_back(hwnd); break; }
    }
    return TRUE;
}

std::vector<HWND> enumerate_windows_for_pids(const std::vector<std::uint32_t>& pids) {
    std::vector<HWND> out;
    if (pids.empty()) return out;
    EnumCtx ctx{&pids, &out};
    EnumWindows(enum_windows_proc, reinterpret_cast<LPARAM>(&ctx));
    return out;
}

std::wstring get_window_title(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) return {};
    std::wstring out(static_cast<std::size_t>(len) + 1, L'\0');
    const int n = GetWindowTextW(h, out.data(), len + 1);
    out.resize(n < 0 ? 0 : static_cast<std::size_t>(n));
    return out;
}

HWND find_login_window() {
    const auto helpers = find_webhelpers();
    if (helpers.empty()) return nullptr;
    const auto windows = enumerate_windows_for_pids(helpers);
    for (HWND h : windows) {
        const std::wstring title = get_window_title(h);
        if ((title.find(L"Steam") != std::wstring::npos && title.size() > 5)
            || title == L"蒸汽平台登录") {
            return h;
        }
    }
    return nullptr;
}

// Logged once when no window looked like the sign-in window for a while: what Steam had open,
// so a log shows whether the window was missing or carried a title the driver does not know.
void log_open_windows(std::uint32_t pid) {
    const auto helpers = find_webhelpers();
    const auto windows = enumerate_windows_for_pids(helpers);
    SAM_LOG_INFO("login_driver: no sign-in window yet (steam.exe pid={}, {} webhelper processes, {} windows)",
                 pid, helpers.size(), windows.size());
    for (HWND h : windows) {
        SAM_LOG_INFO("login_driver: open window '{}'", wide_to_utf8(get_window_title(h)));
    }
}

void send_enter() {
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_RETURN;
    in[1] = in[0];
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

void send_unicode_char(wchar_t ch) {
    INPUT in[2]{};
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wScan = static_cast<WORD>(ch);
    in[0].ki.dwFlags = KEYEVENTF_UNICODE;
    in[1] = in[0];
    in[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

// LoginForm: the sign-in screen in a layout the counts below do not know, found by its
// password field (login_form.hpp).
// CodeBoxes: the Steam Guard code entry drawn as one-character text fields (login_form.hpp).
// MobileConfirm: the screen that asks to approve the sign-in in the Steam Mobile App, with
// "Enter a code instead" under it.
enum class WindowState { None, Loading, Login, LoginForm, Selection, Code, CodeBoxes, MobileConfirm, Error, Invalid };

const char* to_str(WindowState s) {
    switch (s) {
        case WindowState::None:      return "None";
        case WindowState::Loading:   return "Loading";
        case WindowState::Login:     return "Login";
        case WindowState::LoginForm: return "LoginForm";
        case WindowState::Selection: return "Selection";
        case WindowState::Code:      return "Code";
        case WindowState::CodeBoxes: return "CodeBoxes";
        case WindowState::MobileConfirm: return "MobileConfirm";
        case WindowState::Error:     return "Error";
        case WindowState::Invalid:   return "Invalid";
    }
    return "?";
}

void dump_subtree(const Elt& el, int depth, int& budget) {
    if (budget <= 0 || depth > 12) return;
    --budget;

    SAM_LOG_INFO("login_driver: tree d={} ct={} pw={} class='{}' id='{}' name='{}'", depth, el.control_type(),
                 el.is_password() ? 1 : 0, wide_to_utf8(el.class_name()), wide_to_utf8(el.automation_id()),
                 wide_to_utf8(el.name()));
    for (auto& child : el.all_children()) {
        dump_subtree(child, depth + 1, budget);
    }
}

// The exact counts are the layouts seen so far and stay first. A password field anywhere comes
// before "Loading" and the picker and error guesses: a sign-in screen whose fields sit in groups
// has few direct children and links, and would pass for one of those.
WindowState classify(const Elt& doc) {
    auto children = doc.all_children();
    if (children.empty()) return WindowState::Invalid;

    int n_edit = 0, n_button = 0, n_group = 0, n_image = 0, n_text = 0;
    for (const auto& c : children) {
        switch (c.control_type()) {
            case UIA_EditControlTypeId:   ++n_edit;   break;
            case UIA_ButtonControlTypeId: ++n_button; break;
            case UIA_GroupControlTypeId:  ++n_group;  break;
            case UIA_ImageControlTypeId:  ++n_image;  break;
            case UIA_TextControlTypeId:   ++n_text;   break;
            default: break;
        }
    }

    SAM_LOG_DEBUG("login_driver: tree children={} edit={} button={} group={} image={} text={}",
                  children.size(), n_edit, n_button, n_group, n_image, n_text);

    if (n_edit == 0 && n_button == 5 && n_group == 0 && n_image == 3 && n_text == 5) {
        return WindowState::Code;
    }
    if (n_edit == 2 && n_button == 1) return WindowState::Login;
    if (login_form::has_password_field(doc)) return WindowState::LoginForm;
    // The code boxes may sit in groups, so they are looked for at any depth.
    if (!login_form::find_code_boxes(doc).empty()) return WindowState::CodeBoxes;
    if (login_form::find_add_account(doc)) return WindowState::Selection;
    if (login_form::find_enter_code_instead(doc)) return WindowState::MobileConfirm;
    if (children.size() == 2) return WindowState::Loading;

    if (n_edit == 0 && n_image >= 2 && n_button > 0 && n_text == 0) return WindowState::Selection;
    if (n_edit == 0 && n_button == 1 && n_text == 2 && n_image == 1) return WindowState::Error;
    if (n_edit == 0 && n_button >= 2 && n_image >= 1 && n_text > 0) return WindowState::Error;
    return WindowState::Invalid;
}

bool drive_login_state(const Elt& doc, const Credentials& creds) {
    auto children = doc.all_children();
    std::vector<Elt> edits, buttons, groups, checkboxes;
    for (auto& c : children) {
        switch (c.control_type()) {
            case UIA_EditControlTypeId:     edits.push_back(c);      break;
            case UIA_ButtonControlTypeId:   buttons.push_back(c);    break;
            case UIA_GroupControlTypeId:    groups.push_back(c);     break;
            case UIA_CheckBoxControlTypeId: checkboxes.push_back(c); break;
            default: break;
        }
    }
    if (edits.size() < 2 || buttons.empty()) return false;

    Elt& sign_in = buttons[0];
    sign_in.wait_until_enabled(2000ms);
    if (!sign_in.is_enabled()) return false;

    {
        std::wstring user = utf8_to_wide(sam::crypto::view(creds.login));
        edits[0].wait_until_enabled(2000ms);
        edits[0].set_value(user);
        zero_wstring(user);
    }
    {
        std::wstring pass = utf8_to_wide(sam::crypto::view(creds.password));
        edits[1].wait_until_enabled(2000ms);
        edits[1].set_value(pass);
        zero_wstring(pass);
    }

    if (!checkboxes.empty()) {
        Elt& cb = checkboxes[0];
        const auto state = cb.toggle_state();
        const bool need_toggle =
            state ? (*state != creds.remember_password) : creds.remember_password;
        if (need_toggle) {
            cb.focus();
            cb.wait_until_enabled(500ms);
            cb.toggle();
        }
    } else if (!groups.empty()) {

        const bool checked =
            groups[0].first_child_by_control_type(UIA_ImageControlTypeId).has_value();
        if (creds.remember_password != checked) {
            groups[0].focus();
            groups[0].wait_until_enabled(500ms);
            groups[0].invoke();
        }
    } else {
        SAM_LOG_WARN("login_driver: remember-me: no CheckBox or Group child found");
    }

    sign_in.focus();
    sign_in.wait_until_enabled(500ms);
    return sign_in.invoke();
}

// The sign-in screen found by its password field: fill both fields, set "Remember me", then press
// Sign in, or Enter in the password field when no button sits below it.
bool drive_login_form(const Elt& doc, const Credentials& creds) {
    auto form = login_form::find(doc);
    if (!form) return false;
    SAM_LOG_INFO("login_driver: sign-in form found by its password field (submit={}, remember={})",
                 form->submit ? "button" : "enter",
                 form->remember_checkbox ? "checkbox" : form->remember_group ? "group" : "none");

    {
        // A refreshed sign-in shows the account name filled in and disabled.
        std::wstring user = utf8_to_wide(sam::crypto::view(creds.login));
        form->account.wait_until_enabled(2000ms);
        if (form->account.is_enabled()) form->account.set_value(user);
        zero_wstring(user);
    }
    {
        std::wstring pass = utf8_to_wide(sam::crypto::view(creds.password));
        form->password.wait_until_enabled(2000ms);
        const bool ok = form->password.set_value(pass);
        zero_wstring(pass);
        if (!ok) return false;
    }

    if (form->remember_checkbox) {
        Elt& cb = *form->remember_checkbox;
        const auto state = cb.toggle_state();
        const bool need_toggle = state ? (*state != creds.remember_password) : creds.remember_password;
        if (need_toggle) {
            cb.focus();
            cb.wait_until_enabled(500ms);
            cb.toggle();
        }
    } else if (form->remember_group) {
        Elt& g = *form->remember_group;
        // The check mark is a picture somewhere inside the toggle while it is on.
        const bool checked = g.first_descendant_by_control_type(UIA_ImageControlTypeId).has_value();
        if (creds.remember_password != checked) {
            g.focus();
            g.wait_until_enabled(500ms);
            if (!g.invoke()) g.do_default_action();
        }
    } else {
        SAM_LOG_WARN("login_driver: remember-me: no CheckBox or Group found");
    }

    if (form->submit) {
        Elt& submit = *form->submit;
        submit.wait_until_enabled(2000ms);
        if (submit.is_enabled()) {
            submit.focus();
            if (submit.invoke() || submit.do_default_action()) return true;
        }
        SAM_LOG_WARN("login_driver: Sign in button did not respond; pressing Enter instead");
    }
    form->password.focus();
    std::this_thread::sleep_for(50ms);
    send_enter();
    return true;
}

bool drive_code_state(const Elt& doc, std::string_view shared_secret) {
    if (shared_secret.empty()) {
        SAM_LOG_INFO("login_driver: 2FA prompt but no stored secret");
        return false;
    }
    auto buttons = doc.children_by_control_type(UIA_ButtonControlTypeId);
    if (buttons.size() < 5) return false;

    const std::string code = sam::sda::generate_code(
        shared_secret, sam::time_aligner::aligned_now());
    if (code.size() < 5) {
        SAM_LOG_WARN("login_driver: TOTP generation failed");
        return false;
    }

    constexpr int  kMaxAttemptsPerDigit = 3;
    constexpr auto kSlotSettleTimeout   = 500ms;
    constexpr auto kSlotPollInterval    = 20ms;

    for (std::size_t i = 0; i < 5; ++i) {
        bool digit_ok = false;
        for (int attempt = 0; attempt < kMaxAttemptsPerDigit && !digit_ok; ++attempt) {
            buttons[i].focus();
            buttons[i].invoke();
            std::this_thread::sleep_for(20ms);
            send_unicode_char(static_cast<wchar_t>(code[i]));

            using clk = std::chrono::steady_clock;
            const auto deadline = clk::now() + kSlotSettleTimeout;
            while (clk::now() < deadline) {
                if (!buttons[i].all_children().empty()) { digit_ok = true; break; }
                std::this_thread::sleep_for(kSlotPollInterval);
            }
            if (!digit_ok) {
                SAM_LOG_DEBUG("login_driver: 2FA digit {} attempt {} dropped; retrying",
                              i, attempt + 1);
            }
        }
        if (!digit_ok) {
            SAM_LOG_WARN("login_driver: 2FA digit {} failed after {} attempts",
                         i, kMaxAttemptsPerDigit);
            return false;
        }
    }
    return true;
}

// The code entry as text fields: one digit into each box. The page moves on by itself once every
// box holds a character.
bool drive_code_boxes(const Elt& doc, std::string_view shared_secret) {
    if (shared_secret.empty()) {
        SAM_LOG_INFO("login_driver: 2FA prompt but no stored secret");
        return false;
    }
    auto boxes = login_form::find_code_boxes(doc);
    if (boxes.empty()) return false;
    const std::string code = sam::sda::generate_code(shared_secret, sam::time_aligner::aligned_now());
    if (code.size() < 5) {
        SAM_LOG_WARN("login_driver: TOTP generation failed");
        return false;
    }
    if (boxes.size() != code.size()) {
        SAM_LOG_WARN("login_driver: {} code boxes for a {}-character code", boxes.size(), code.size());
    }
    const std::size_t n = std::min(boxes.size(), code.size());
    for (std::size_t i = 0; i < n; ++i) {
        const std::wstring digit(1, static_cast<wchar_t>(code[i]));
        if (!boxes[i].set_value(digit)) {
            // A box that refuses the value gets the key instead.
            boxes[i].focus();
            std::this_thread::sleep_for(20ms);
            send_unicode_char(digit[0]);
        }
        std::this_thread::sleep_for(30ms);
    }
    return true;
}

// The first try presses through UI Automation; later tries click with the mouse, for a Steam
// build whose entries ignore the automation press.
bool drive_selection_state(const Elt& doc, int attempt, HWND window) {
    auto add = login_form::find_add_account(doc);
    if (!add) {

        auto groups = doc.children_by_control_type(UIA_GroupControlTypeId);
        if (groups.empty()) return false;
        auto& g = groups.back();
        g.focus();
        return g.invoke();
    }
    add->focus();
    add->wait_until_enabled(500ms);
    if (attempt > 1) SetForegroundWindow(window);
    return login_form::press(*add, attempt > 1, window);
}

void worker_body(std::uint64_t gen, std::uint32_t pid, Credentials creds) {
    sam::platform::uia::Session uia;
    if (!uia.ok()) {
        SAM_LOG_ERROR("login_driver: UIA session init failed");
        sam::launch::code_clipboard::copy_code_to_clipboard(creds.shared_secret);
        return;
    }

    using clk = std::chrono::steady_clock;
    const auto deadline = clk::now() + kOverallTimeout;

    auto superseded = [gen]() { return !launch_gen::is_current(gen); };
    // A token launch signs in without the form when Steam takes the token.
    auto signed_in_by_token = [&creds]() {
        if (!creds.fallback_for_token || creds.expected_account_id == 0) return false;
        const auto au = sam::platform::registry::read_active_user();
        return au && *au == creds.expected_account_id;
    };

    HWND login_hwnd = nullptr;
    const auto started = clk::now();
    bool reported_windows = false;
    while (clk::now() < deadline) {
        if (superseded()) {
            SAM_LOG_INFO("login_driver: superseded by newer run; exiting");
            return;
        }
        if (signed_in_by_token()) {
            SAM_LOG_INFO("login_driver: Steam signed in with the token; nothing to type");
            return;
        }
        if (auto h = find_login_window()) { login_hwnd = h; break; }
        if (!reported_windows && clk::now() - started >= kNoWindowReport) {
            reported_windows = true;
            log_open_windows(pid);
        }
        std::this_thread::sleep_for(kWindowPollInterval);
    }
    if (!login_hwnd) {
        SAM_LOG_WARN("login_driver: login window did not appear within {}s",
                     std::chrono::duration_cast<std::chrono::seconds>(kOverallTimeout).count());
        sam::launch::code_clipboard::copy_code_to_clipboard(creds.shared_secret);
        return;
    }
    SAM_LOG_INFO("login_driver: login window acquired hwnd=0x{:x}",
                 reinterpret_cast<std::uintptr_t>(login_hwnd));

    bool entered_creds = false;
    bool entered_code  = false;
    bool dumped_tree   = false;
    int  picker_attempts = 0;
    int  confirm_attempts = 0;
    std::optional<clk::time_point> last_confirm_attempt;
    std::optional<clk::time_point> last_picker_attempt;
    std::optional<clk::time_point> invalid_since;
    while (clk::now() < deadline) {
        if (superseded()) {
            SAM_LOG_INFO("login_driver: superseded by newer run; exiting");
            return;
        }

        if (!entered_creds && signed_in_by_token()) {
            SAM_LOG_INFO("login_driver: Steam signed in with the token; nothing to type");
            return;
        }
        if (entered_creds) {
            const auto au = sam::platform::registry::read_active_user();
            if (au && *au != 0 &&
                (creds.expected_account_id == 0 || *au == creds.expected_account_id)) {
                SAM_LOG_INFO("login_driver: login confirmed (ActiveUser={})", *au);
                if (!superseded() && creds.on_login_confirmed) {
                    try {
                        creds.on_login_confirmed(
                            [gen] { return launch_gen::is_current(gen); });
                    } catch (...) {
                        SAM_LOG_ERROR("login_driver: on_login_confirmed threw");
                    }
                }
                return;
            }
        }

        if (!IsWindow(login_hwnd)) {
            login_hwnd = find_login_window();
            if (!login_hwnd) { std::this_thread::sleep_for(kClassifyInterval); continue; }
        }

        auto win = uia.from_hwnd(login_hwnd);
        if (!win) { std::this_thread::sleep_for(kClassifyInterval); continue; }
        win->focus();

        auto doc = win->first_descendant_by_control_type(UIA_DocumentControlTypeId);
        if (!doc) { std::this_thread::sleep_for(kClassifyInterval); continue; }

        const WindowState s = classify(*doc);
        SAM_LOG_DEBUG("login_driver: state={}", to_str(s));
        if (s != WindowState::Invalid) invalid_since.reset();

        switch (s) {
            case WindowState::Login:
                if (!entered_creds) {
                    if (drive_login_state(*doc, creds)) {
                        entered_creds = true;
                        SAM_LOG_INFO("login_driver: credentials submitted");
                    }
                }
                break;
            case WindowState::LoginForm:
                if (!entered_creds) {
                    if (drive_login_form(*doc, creds)) {
                        entered_creds = true;
                        SAM_LOG_INFO("login_driver: credentials submitted");
                    }
                }
                break;
            case WindowState::Code:
                if (!entered_code) {
                    if (drive_code_state(*doc, creds.shared_secret)) {
                        entered_code = true;
                        SAM_LOG_INFO("login_driver: 2FA code submitted");
                    } else if (creds.shared_secret.empty()) {
                        return;
                    } else {

                        entered_code = true;
                        SAM_LOG_WARN("login_driver: 2FA entry failed after "
                                     "retries; finish in Steam manually");
                    }
                }
                break;
            case WindowState::CodeBoxes:
                if (!entered_code) {
                    if (drive_code_boxes(*doc, creds.shared_secret)) {
                        entered_code = true;
                        SAM_LOG_INFO("login_driver: 2FA code submitted");
                    } else if (creds.shared_secret.empty()) {
                        return;
                    }
                }
                break;
            case WindowState::MobileConfirm: {
                // With the shared secret the code is ours to type; without it the user approves
                // on the phone and the driver waits.
                if (creds.shared_secret.empty() || entered_code) break;
                const auto now = clk::now();
                if (confirm_attempts >= kMaxConfirmAttempts) break;
                if (last_confirm_attempt && now - *last_confirm_attempt < kConfirmRetryDelay) break;
                last_confirm_attempt = now;
                ++confirm_attempts;
                if (auto link = login_form::find_enter_code_instead(*doc)) {
                    // Steam draws the link as plain text, which ignores the automation press.
                    const bool mouse = confirm_attempts > 1 || link->control_type() == UIA_TextControlTypeId;
                    if (mouse) SetForegroundWindow(login_hwnd);
                    const bool pressed = login_form::press(*link, mouse, login_hwnd);
                    SAM_LOG_INFO("login_driver: mobile approval screen: {} 'enter a code instead' (try {})",
                                 pressed ? "pressed" : "could not press", confirm_attempts);
                }
                break;
            }
            case WindowState::Selection: {

                const auto now = clk::now();
                if (picker_attempts >= kMaxPickerAttempts) break;
                if (last_picker_attempt && now - *last_picker_attempt < kPickerRetryDelay) break;
                last_picker_attempt = now;
                ++picker_attempts;
                if (drive_selection_state(*doc, picker_attempts, login_hwnd)) {
                    SAM_LOG_INFO("login_driver: account picker: opened Add Account");
                } else if (picker_attempts >= kMaxPickerAttempts) {
                    SAM_LOG_WARN("login_driver: account picker: could not open Add "
                                 "Account; click + in Steam to continue");
                }
                break;
            }
            case WindowState::Error:
                SAM_LOG_WARN("login_driver: Steam reported an error; bailing");
                return;
            case WindowState::Invalid: {

                const auto now = clk::now();
                if (!invalid_since) invalid_since = now;
                if (!dumped_tree && now - *invalid_since >= kStuckBeforeDump) {
                    dumped_tree = true;
                    SAM_LOG_INFO("login_driver: unrecognised screen; dumping UI tree");
                    int budget = 150;
                    dump_subtree(*doc, 0, budget);
                }
                break;
            }
            case WindowState::Loading:
            case WindowState::None:
                break;
        }

        std::this_thread::sleep_for(kClassifyInterval);
    }

    SAM_LOG_WARN("login_driver: overall timeout reached");
}

}  // namespace

bool run_async(std::uint32_t steam_pid, Credentials creds) {
    return run_async(steam_pid, std::move(creds), launch_gen::begin());
}

bool run_async(std::uint32_t steam_pid, Credentials creds, std::uint64_t gen) {
    if (creds.fallback_for_token) {
        SAM_LOG_INFO("login_driver: standing by in case Steam does not take the token");
    }
    std::thread([gen, pid = steam_pid, c = std::move(creds)]() mutable {
        try {
            worker_body(gen, pid, std::move(c));
        } catch (...) {
            SAM_LOG_ERROR("login_driver: worker threw");
        }
    }).detach();
    return true;
}

}  // namespace sam::launch::login_driver
