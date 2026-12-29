#include "core/update_install.hpp"

#include <exception>
#include <system_error>
#include <vector>

#include <windows.h>

#include "core/crypto/sha256.hpp"
#include "core/log.hpp"
#include "core/update_check.hpp"
#include "platform/fs.hpp"

namespace sam::core::update_install {

namespace fs = std::filesystem;

namespace {

fs::path beside(const fs::path& exe, const wchar_t* ending) {
    fs::path out = exe;
    out += ending;
    return out;
}
fs::path staged_path(const fs::path& exe) { return beside(exe, L".update"); }

bool is_there(const fs::path& path) {
    std::error_code ec;
    return fs::exists(path, ec);
}

void remove_quietly(const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec);
}

bool has_checksum(const fs::path& path, std::string_view sha256) {
    if (sha256.empty() || !is_there(path)) return false;
    try {
        return crypto::sha256_hex(platform::read_binary_file(path)) == sha256;
    } catch (const std::exception&) {
        return false;
    }
}

// A virus scanner can hold a file for a moment, so a refused rename is tried again for a second.
bool move(const fs::path& from, const fs::path& to) {
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH | MOVEFILE_REPLACE_EXISTING)) return true;
        const DWORD error = GetLastError();
        const bool busy = error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED;
        if (!busy || attempt == 10) {
            SAM_LOG_ERROR("update: renaming to {} failed (error {})", to.filename().string(), error);
            return false;
        }
        Sleep(100);
    }
}

bool same_version(std::string_view a, std::string_view b) {
    // semver_less is false for text it cannot read, so the last two keep unreadable ones apart.
    return !update_check::semver_less(a, b) && !update_check::semver_less(b, a) &&
           update_check::semver_less("0.0.0", a) && update_check::semver_less("0.0.0", b);
}

}  // namespace

fs::path running_exe() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

std::string file_version(const fs::path& exe) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (size == 0) return {};
    std::vector<std::uint8_t> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || info == nullptr) {
        return {};
    }
    return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
           std::to_string(HIWORD(info->dwFileVersionLS));
}

bool can_replace(const fs::path& exe) {
    constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const HANDLE self = CreateFileW(exe.c_str(), DELETE, kShareAll, nullptr, OPEN_EXISTING, 0, nullptr);
    if (self == INVALID_HANDLE_VALUE) return false;
    CloseHandle(self);
    const HANDLE probe = CreateFileW(beside(exe, L".test").c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (probe == INVALID_HANDLE_VALUE) return false;
    CloseHandle(probe);
    return true;
}

bool stage(const fs::path& exe, std::string_view tag, std::string_view sha256, std::span<const std::uint8_t> bytes) {
    const fs::path file = staged_path(exe);
    try {
        if (crypto::sha256_hex(bytes) != sha256) {
            SAM_LOG_ERROR("update: the download does not match its checksum");
            return false;
        }
        platform::atomic_write_file(file, bytes, false);
    } catch (const std::exception& ex) {
        SAM_LOG_ERROR("update: keeping the download failed: {}", ex.what());
        return false;
    }
    // A release whose exe still carried the old version would be installed again on every start.
    if (const std::string version = file_version(file); !same_version(version, tag)) {
        SAM_LOG_ERROR("update: release {} holds an exe of version '{}'", tag, version);
        remove_quietly(file);
        return false;
    }
    SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_HIDDEN);
    return true;
}

bool is_staged(const fs::path& exe, std::string_view sha256) { return has_checksum(staged_path(exe), sha256); }
std::string staged_version(const fs::path& exe) { return file_version(staged_path(exe)); }
void discard_staged(const fs::path& exe) { remove_quietly(staged_path(exe)); }
bool is_installed(const fs::path& exe, std::string_view sha256) { return has_checksum(exe, sha256); }

fs::path previous_file(const fs::path& exe) { return beside(exe, L".previous"); }

bool install(const fs::path& exe, std::string_view sha256) {
    if (is_installed(exe, sha256)) return true;
    const fs::path fresh = staged_path(exe);
    const fs::path previous = previous_file(exe);
    if (!is_staged(exe, sha256)) {
        SAM_LOG_ERROR("update: the kept download is gone or has changed; it is not used");
        return false;
    }
    if (!move(exe, previous)) return false;
    if (!move(fresh, exe)) {
        if (!move(previous, exe)) SAM_LOG_ERROR("update: the exe is left as {}", previous.filename().string());
        return false;
    }
    // The old file is not hidden: on the desktop, a hidden file would lose its icon's place, which the
    // new exe takes over when the old file is deleted, moments later.
    SetFileAttributesW(exe.c_str(), FILE_ATTRIBUTE_NORMAL);
    return true;
}

bool undo(const fs::path& exe) {
    const fs::path previous = previous_file(exe);
    if (!is_there(previous) || !move(previous, exe)) return false;
    SetFileAttributesW(exe.c_str(), FILE_ATTRIBUTE_NORMAL);
    return true;
}

std::string previous_version(const fs::path& exe) { return file_version(previous_file(exe)); }

bool remove_previous(const fs::path& exe) {
    remove_quietly(previous_file(exe));
    return !is_there(previous_file(exe));
}

}  // namespace sam::core::update_install
