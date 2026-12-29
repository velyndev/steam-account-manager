#include "app/translations.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <span>
#include <system_error>
#include <unordered_map>
#include <utility>

#include <windows.h>

#include <nlohmann/json.hpp>

#include "app/job_pump.hpp"
#include "app/resource.h"
#include "core/http/client.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/version.hpp"
#include "platform/fs.hpp"
#include "platform/paths.hpp"

namespace sam::app::translations {

namespace {

constexpr std::string_view kRawBase =
    "https://raw.githubusercontent.com/velyndev/steam-account-manager/main/translations/";
constexpr std::size_t kMaxFile = 4 * 1024 * 1024;
// GitHub refuses longer links (HTTP 414 at about 8 KiB).
constexpr std::size_t kMaxIssueUrl = 7000;

std::atomic<bool> g_downloaded{false};
std::mutex g_file_mutex;  // the downloaded files, written by a worker and read by the UI thread

std::filesystem::path folder() { return platform::data_dir() / L"translations"; }

std::filesystem::path file_of(const std::string& code, const char* ending) { return folder() / (code + ending); }

std::string read_text(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > kMaxFile) return {};
    try {
        const std::vector<std::uint8_t> bytes = platform::read_binary_file(path);
        return {bytes.begin(), bytes.end()};
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("translations: reading {} failed: {}", path.filename().string(), ex.what());
        return {};
    }
}

void write_text(const std::filesystem::path& path, std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    platform::atomic_write_file(
        path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), false);
}

// The file built into the exe; the resources are numbered in the order of i18n::languages().
std::string_view built_in(const std::string& code) {
    const std::span<const i18n::Language> all = i18n::languages();
    for (std::size_t i = 1; i < all.size(); ++i) {
        if (code != all[i].code) continue;
        const HMODULE exe = GetModuleHandleW(nullptr);
        const HRSRC found = FindResourceW(exe, MAKEINTRESOURCEW(IDR_TRANSLATION_BASE + i), RT_RCDATA);
        const HGLOBAL loaded = found != nullptr ? LoadResource(exe, found) : nullptr;
        const void* data = loaded != nullptr ? LockResource(loaded) : nullptr;
        if (data == nullptr) break;
        return {static_cast<const char*>(data), SizeofResource(exe, found)};
    }
    return {};
}

// The etag of the downloaded file, "" when there is none or another version fetched it.
std::string downloaded_etag(const std::string& code) {
    const nlohmann::json j = nlohmann::json::parse(read_text(file_of(code, ".json")), nullptr, false);
    const auto text = [&j](const char* key) {
        const auto it = j.is_object() ? j.find(key) : j.end();
        return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    return text("version") == sam::kVersion ? text("etag") : std::string();
}

std::vector<i18n::PoEntry> downloaded(const std::string& code) {
    std::lock_guard lock(g_file_mutex);
    if (downloaded_etag(code).empty()) return {};
    return i18n::parse_po(read_text(file_of(code, ".po")));
}

std::string key_of(const i18n::PoEntry& e) { return e.context + '\x04' + e.id; }

std::string url_encode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if ((u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back(kHex[u >> 4]);
            out.push_back(kHex[u & 15]);
        }
    }
    return out;
}

}  // namespace

std::string windows_language() {
    ULONG count = 0;
    ULONG size = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size > 1) {
        std::wstring names(size, L'\0');
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, names.data(), &size)) {
            std::string first;
            for (const wchar_t c : names) {
                if (c == L'\0') break;
                first.push_back(static_cast<char>(c));  // language names are ASCII
            }
            return i18n::match_language(first);
        }
    }
    return "en";
}

std::string resolve(std::string_view setting) {
    if (setting.empty()) return windows_language();
    return i18n::find_language(setting) != nullptr || setting == i18n::kPseudoLanguage ? std::string(setting) : "en";
}

void show(const std::string& code) {
    const std::vector<i18n::PoEntry> layers[] = {i18n::parse_po(built_in(code)), downloaded(code), corrections(code)};
    i18n::install(code, layers);
}

void fetch(const AppState& state, const std::string& code) {
    if (!state.settings.update_translations || code == "en" || i18n::find_language(code) == nullptr) return;
    job_pump::submit_urgent([code] {
        http::Request req;
        req.url = std::string(kRawBase) + code + ".po";
        req.user_agent = "steam-account-manager/" + std::string(sam::kVersion);
        req.timeout_seconds = 15;
        req.connect_timeout_seconds = 5;
        req.max_retries = 0;
        {
            std::lock_guard lock(g_file_mutex);
            if (const std::string etag = downloaded_etag(code); !etag.empty()) req.headers["If-None-Match"] = etag;
        }
        const http::Response resp = http::request(req);
        if (resp.status == 304) return;
        if (resp.transport_error || resp.status != 200 || resp.body.size() > kMaxFile) {
            SAM_LOG_INFO("translations: no newer {} file (status {})", code, resp.status);
            return;
        }
        if (i18n::parse_po(resp.body).empty()) {
            SAM_LOG_WARN("translations: the {} file from the repository has no texts; keeping the old one", code);
            return;
        }
        std::string etag;
        for (const auto& [name, value] : resp.headers) {
            if (name.size() == 4 && _stricmp(name.c_str(), "etag") == 0) etag = value;
        }
        if (etag.empty()) etag = "none";
        try {
            std::lock_guard lock(g_file_mutex);
            const bool changed = read_text(file_of(code, ".po")) != resp.body || downloaded_etag(code).empty();
            write_text(file_of(code, ".po"), resp.body);
            write_text(file_of(code, ".json"), nlohmann::json{{"etag", etag}, {"version", sam::kVersion}}.dump());
            if (changed) g_downloaded.store(true);
            SAM_LOG_INFO("translations: {} file fetched ({} bytes, {})", code, resp.body.size(),
                         changed ? "changed" : "unchanged");
        } catch (const std::exception& ex) {
            SAM_LOG_WARN("translations: saving the {} file failed: {}", code, ex.what());
        }
    });
}

bool take_downloaded() { return g_downloaded.exchange(false); }

std::vector<i18n::PoEntry> shipped(const std::string& code) {
    std::vector<i18n::PoEntry> out = i18n::parse_po(built_in(code));
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < out.size(); ++i) {
        index.emplace(key_of(out[i]), i);
        if (out[i].fuzzy || !i18n::usable(out[i], code)) out[i].str.clear();
    }
    for (i18n::PoEntry& e : downloaded(code)) {
        const auto it = index.find(key_of(e));
        if (it != index.end() && !e.fuzzy && i18n::usable(e, code)) out[it->second].str = std::move(e.str);
    }
    return out;
}

std::vector<i18n::PoEntry> corrections(const std::string& code) {
    return i18n::parse_po(read_text(file_of(code, ".corrections.po")));
}

bool save_corrections(const std::string& code, const std::vector<i18n::PoEntry>& entries, std::string* error) {
    try {
        const std::filesystem::path path = file_of(code, ".corrections.po");
        if (entries.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        } else {
            write_text(path, i18n::write_po(entries));
        }
        return true;
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("translations: saving the corrections failed: {}", ex.what());
        if (error != nullptr) *error = ex.what();
        return false;
    }
}

std::string issue_url(const std::string& code, const std::vector<i18n::PoEntry>& entries, bool* complete) {
    const i18n::Language* language = i18n::find_language(code);
    const std::string base = std::string(sam::kRepoUrl) + "/issues/new?title=" +
                             url_encode(std::string("Translation: ") + (language != nullptr ? language->english_name : code)) +
                             "&body=";
    const std::string url = base + url_encode("```po\n" + i18n::write_po(entries) + "```\n");
    if (complete != nullptr) *complete = url.size() <= kMaxIssueUrl;
    if (url.size() <= kMaxIssueUrl) return url;
    return base + url_encode("Paste the corrections here (they are in the clipboard).\n");
}

std::string edit_url(const std::string& code) {
    return std::string(sam::kRepoUrl) + "/edit/main/translations/" + code + ".po";
}

}  // namespace sam::app::translations
