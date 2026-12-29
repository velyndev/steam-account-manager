#include "platform/browser.hpp"

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>

#include <windows.h>
#include <shlwapi.h>

#include <nlohmann/json.hpp>

#include "platform/devtools.hpp"
#include "platform/paths.hpp"

namespace sam::platform {

namespace {

using json = nlohmann::json;

// Chromium browsers, which all take the same switches. Edge first: it comes with Windows.
constexpr const wchar_t* kBrowsers[] = {L"msedge.exe", L"chrome.exe",  L"brave.exe",
                                        L"vivaldi.exe", L"opera.exe"};

constexpr auto kStartLimit = std::chrono::seconds(20);

std::wstring to_lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

// Asks Windows instead of reading its registry keys: Windows 11 26H2 moved the choice from
// UserChoice to UserChoiceLatest and leaves the old key empty.
std::filesystem::path default_browser() {
    WCHAR buf[2048];
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (FAILED(AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_EXECUTABLE, L"https", nullptr, buf, &len))) {
        return {};
    }
    return buf;
}

std::filesystem::path installed_browser(const std::wstring& exe) {
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + exe;
    for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        WCHAR buf[2048];
        DWORD size = sizeof(buf);
        if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr,
                         buf, &size) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring path = buf;
        std::erase(path, L'"');
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) return path;
    }
    return {};
}

std::filesystem::path find_browser() {
    const auto chosen = default_browser();
    const std::wstring name = to_lower(chosen.filename().wstring());
    if (std::find(std::begin(kBrowsers), std::end(kBrowsers), name) != std::end(kBrowsers)) return chosen;
    for (const wchar_t* exe : kBrowsers) {
        if (auto path = installed_browser(exe); !path.empty()) return path;
    }
    return {};
}

bool start(const std::filesystem::path& exe, const std::filesystem::path& profile, int port) {
    std::wstring command = L"\"" + exe.wstring() + L"\" --user-data-dir=\"" + profile.wstring() +
                           L"\" --remote-debugging-port=" + std::to_wstring(port) +
                           L" --no-first-run --no-default-browser-check about:blank";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        exe.parent_path().c_str(), &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool place_cookies(DevTools& browser, const std::vector<LoginCookie>& cookies) {
    json list = json::array();
    for (const auto& c : cookies) {
        // The flags Steam sets itself. An address instead of a domain keeps it to that one host.
        json entry = {{"url", "https://" + c.host + "/"}, {"name", c.name},    {"value", c.value},
                      {"path", "/"},                      {"secure", true},    {"httpOnly", true},
                      {"sameSite", "None"}};
        if (c.expires_unix != 0) entry["expires"] = c.expires_unix;
        list.push_back(std::move(entry));
    }
    return browser.call("Storage.setCookies", {{"cookies", std::move(list)}}).has_value();
}

std::string first_tab(DevTools& browser) {
    const auto targets = browser.call("Target.getTargets", json::object());
    if (!targets || !targets->contains("targetInfos")) return {};
    for (const auto& t : (*targets)["targetInfos"]) {
        if (t.value("type", "") == "page") return t.value("targetId", "");
    }
    return {};
}

bool show(DevTools& browser, const std::string& tab, const std::string& url) {
    const auto attached = browser.call("Target.attachToTarget", {{"targetId", tab}, {"flatten", true}});
    if (!attached) return false;
    const std::string session = attached->value("sessionId", "");
    if (session.empty() || !browser.call("Page.navigate", {{"url", url}}, session)) return false;
    browser.call("Page.bringToFront", json::object(), session);
    return true;
}

}  // namespace

SignedInWindow open_signed_in_window(const std::string& url, const std::vector<LoginCookie>& cookies,
                                     const std::function<bool()>& pause) {
    const auto exe = find_browser();
    const int port = free_local_port();
    if (exe.empty() || port == 0) return SignedInWindow::NoBrowser;

    // One at a time: until its browser holds the folder open, the sweep would take a new profile
    // for a closed one.
    static std::mutex mutex;
    const std::scoped_lock lock(mutex);
    sweep_browser_cache();
    const auto profile = browser_cache_dir() / std::to_wstring(GetTickCount64());
    std::error_code ec;
    std::filesystem::create_directories(profile, ec);
    if (ec || !start(exe, profile, port)) return SignedInWindow::NoBrowser;

    const auto end = std::chrono::steady_clock::now() + kStartLimit;
    std::unique_ptr<DevTools> browser;
    std::string tab;
    while (std::chrono::steady_clock::now() < end) {
        if (!browser) browser = DevTools::connect(port);
        if (browser) tab = first_tab(*browser);
        if (!tab.empty()) break;
        if (!pause()) return SignedInWindow::Refused;
    }
    if (tab.empty() || !place_cookies(*browser, cookies)) return SignedInWindow::Refused;
    return show(*browser, tab, url) ? SignedInWindow::Opened : SignedInWindow::Refused;
}

}  // namespace sam::platform
