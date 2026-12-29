#include "app/update_probe.hpp"

#ifdef SAM_UI_CAPTURE

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "app/app_state.hpp"
#include "app/auto_update.hpp"
#include "app/job_pump.hpp"
#include "core/crypto/sha256.hpp"
#include "core/update_check.hpp"
#include "core/update_install.hpp"
#include "core/version.hpp"
#include "platform/fs.hpp"
#include "platform/process.hpp"

namespace sam::app::ui_capture {

namespace {

namespace fs = std::filesystem;
namespace install = core::update_install;
using auto_update::Phase;
using auto_update::Problem;
using Bytes = std::vector<std::uint8_t>;

fs::path copy_folder(const fs::path& out_dir) { return out_dir / L"update-app"; }

// One line per check, printed by the first process at the end.
class Report {
public:
    Report(const fs::path& out_dir, const char* part) : part_(part), file_(out_dir / (std::string(part) + ".txt")) {}
    void check(const char* what, bool ok) {
        file_ << "ui-capture: update: " << (ok ? "ok      " : "FAILED  ") << part_ << ": " << what << std::endl;
        failed_ += ok ? 0 : 1;
    }
    int failed() const { return failed_; }

private:
    std::string part_;
    std::ofstream file_;
    int failed_ = 0;
};

// Writes a version into the exe's version resource (VS_FIXEDFILEINFO: its signature, then its
// structure version, then the file version).
void set_version(Bytes& exe, std::uint16_t major, std::uint16_t minor, std::uint16_t patch) {
    constexpr std::uint8_t kStart[] = {0xBD, 0x04, 0xEF, 0xFE, 0x00, 0x00, 0x01, 0x00};
    const std::uint32_t version[] = {static_cast<std::uint32_t>(major) << 16 | minor,
                                     static_cast<std::uint32_t>(patch) << 16};
    for (std::size_t i = 0; i + 16 <= exe.size(); ++i) {
        if (std::memcmp(&exe[i], kStart, sizeof(kStart)) == 0) std::memcpy(&exe[i + 8], version, sizeof(version));
    }
}

// Still an exe with a version, but for a processor that does not exist, so it does not start.
Bytes unstartable(Bytes exe) {
    std::uint32_t header = 0;
    std::memcpy(&header, &exe[0x3C], sizeof(header));
    exe[header + 4] = 0x34;
    exe[header + 5] = 0x12;
    return exe;
}

void write_file(const fs::path& path, const Bytes& bytes) {
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// HTTP on 127.0.0.1: /file sends `body`, /moved redirects there under another host name (as GitHub
// does for a release file), /half breaks off in the middle, anything else is a 404.
class Server {
public:
    Bytes body;  // set only while no request runs
    std::atomic<int> requests{0};

    Server() {
        WSADATA data;
        (void)WSAStartup(MAKEWORD(2, 2), &data);
        socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(at);
        bind(socket_, reinterpret_cast<sockaddr*>(&at), size);
        listen(socket_, 8);
        getsockname(socket_, reinterpret_cast<sockaddr*>(&at), &size);
        port_ = ":" + std::to_string(ntohs(at.sin_port));
        thread_ = std::thread([this] { serve(); });
    }
    ~Server() {
        closesocket(socket_);
        thread_.join();
        WSACleanup();
    }
    std::string url(const char* path) const { return "http://127.0.0.1" + port_ + path; }

private:
    void serve() {
        for (;;) {
            const SOCKET s = accept(socket_, nullptr, nullptr);
            if (s == INVALID_SOCKET) return;
            ++requests;
            char request[4096] = {};
            recv(s, request, sizeof(request) - 1, 0);
            const bool half = std::strstr(request, "GET /half") != nullptr;
            const bool known = half || std::strstr(request, "GET /file") != nullptr;
            const bool moved = std::strstr(request, "GET /moved") != nullptr;
            const std::string head = moved   ? "HTTP/1.1 302 Found\r\nLocation: http://localhost" + port_ +
                                                 "/file\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                                     : known ? "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) +
                                                 "\r\nConnection: close\r\n\r\n"
                                             : "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(s, head.data(), static_cast<int>(head.size()), 0);
            const int length = static_cast<int>(body.size() / (half ? 2 : 1));
            if (known) send(s, reinterpret_cast<const char*>(body.data()), length, 0);
            shutdown(s, SD_SEND);
            while (recv(s, request, sizeof(request), 0) > 0) {}
            closesocket(s);
        }
    }

    SOCKET socket_ = INVALID_SOCKET;
    std::string port_;
    std::thread thread_;
};

fs::path beside(const fs::path& exe, const wchar_t* ending) { return fs::path(exe.wstring() + ending); }

bool gone_within(const fs::path& file, ULONGLONG ms) {
    const ULONGLONG began = GetTickCount64();
    while (fs::exists(file) && GetTickCount64() - began < ms) Sleep(20);
    return !fs::exists(file);
}

int old_version(const fs::path& out_dir) {
    Report r(out_dir, "old version");
    const fs::path exe = install::running_exe();
    if (exe.parent_path() != copy_folder(out_dir)) {
        std::fprintf(stderr, "ui-capture: error: this part of the probe only runs from the copy it replaces\n");
        return 1;
    }
    const fs::path staged = beside(exe, L".update");
    const fs::path previous = beside(exe, L".previous");
    const Bytes old_bytes = platform::read_binary_file(exe);
    const Bytes new_bytes = platform::read_binary_file(out_dir / L"new-version.exe");
    const std::string old_sha = crypto::sha256_hex(old_bytes);
    const std::string new_sha = crypto::sha256_hex(new_bytes);
    const std::string tag = "v" + std::string(sam::kVersion);

    Server server;
    server.body = new_bytes;
    AppState state;

    const auto wait = [&] {
        const ULONGLONG began = GetTickCount64();
        do {
            job_pump::drain(state);
            auto_update::tick(state);
            Sleep(5);
        } while (auto_update::status().phase == Phase::Downloading && GetTickCount64() - began < 30000);
    };
    // A release check found this; what an earlier one left is dropped first, as by the switch.
    const auto release = [&](const std::string& version, const char* path, const std::string& sha) {
        state.settings.auto_update = false;
        auto_update::tick(state);
        state.settings.auto_update = true;
        {
            std::lock_guard lk(state.update_mutex);
            state.update_result = core::update_check::Result{version, true, server.url(path), sha, server.body.size()};
        }
        wait();
    };
    const auto is = [&](Phase phase, Problem problem = Problem::None) {
        return auto_update::status().phase == phase && auto_update::status().problem == problem;
    };
    const auto untouched = [&] {
        return install::is_installed(exe, old_sha) && !fs::exists(staged) && !fs::exists(previous);
    };

    // GitHub's answer for a release, cut down to what matters; `name`, `digest` and `url` of the exe.
    const auto parsed = [](const std::string& name, const std::string& digest, const std::string& url) {
        const std::string json =
            R"({"tag_name": "v3.0.0", "assets": [{"name": "steam-account-manager.exe.sha256", "size": 64, "digest": null,)"
            R"( "browser_download_url": "https://github.com/o/r/releases/download/v3.0.0/steam-account-manager.exe.sha256"},)"
            R"( {"name": ")" + name + R"(", "size": 10064896, "digest": )" + digest +
            R"(, "browser_download_url": ")" + url + R"("}]})";
        return core::update_check::parse_release(json, "o/r", "2.0.5").value_or(core::update_check::Result{});
    };
    const std::string name = "steam-account-manager.exe";
    const std::string url = "https://github.com/o/r/releases/download/v3.0.0/" + name;
    const std::string sum(64, 'a');
    const std::string digest = "\"sha256:" + sum + "\"";
    const auto good = parsed(name, digest, url);
    r.check("GitHub's answer: exe, size and checksum are read",
            good.newer_than_current && good.exe_url == url && good.exe_sha256 == sum && good.exe_size == 10064896);
    const auto refused = [](const core::update_check::Result& p) {
        return p.newer_than_current && p.exe_url.empty() && p.exe_sha256.empty() && p.exe_size == 0;
    };
    r.check("GitHub's answer: no exe, no checksum or a foreign address gives the version only",
            refused(parsed("other.exe", digest, url)) && refused(parsed(name, "null", url)) &&
                refused(parsed(name, "\"md5:1234\"", url)) &&
                refused(parsed(name, digest, "https://github.com/someone/else/releases/download/v3.0.0/" + name)) &&
                refused(parsed(name, digest, "http://github.com/o/r/releases/download/v3.0.0/" + name)));

    r.check("the exe starts out as version 1.0.0", install::file_version(exe) == "1.0.0");

    {
        std::lock_guard lk(state.update_mutex);
        state.update_result = core::update_check::Result{tag, true, server.url("/file"), new_sha, server.body.size()};
    }
    wait();
    r.check("switched off: nothing is requested", is(Phase::Idle) && server.requests == 0 && untouched());
    state.settings.version_check_skip_until = tag;
    release(tag, "/file", new_sha);
    r.check("skipped version: nothing is requested", is(Phase::Idle) && server.requests == 0 && untouched());
    state.settings.version_check_skip_until.clear();

    release(tag, "/missing", new_sha);
    r.check("file missing on the server", is(Phase::Failed, Problem::Download) && untouched());
    release(tag, "/half", new_sha);
    r.check("download breaks off", auto_update::status().phase == Phase::Failed && untouched());
    release(tag, "/file", std::string(64, 'a'));
    r.check("other checksum than the release", is(Phase::Failed, Problem::Checksum) && untouched());
    release(tag, "/file", "");
    r.check("release without a checksum", auto_update::status().phase == Phase::Failed && untouched());
    release("v99.0.0", "/file", new_sha);
    r.check("exe of another version than the release", is(Phase::Failed, Problem::Checksum) && untouched());

    fs::create_directory(beside(exe, L".test"));
    release(tag, "/file", new_sha);
    r.check("folder refuses new files", is(Phase::Failed, Problem::Folder) && untouched());
    fs::remove(beside(exe, L".test"));

    release(tag, "/file", new_sha);
    r.check("download is kept, hidden, next to the exe",
            is(Phase::Ready) && install::is_staged(exe, new_sha) &&
                (GetFileAttributesW(staged.c_str()) & FILE_ATTRIBUTE_HIDDEN) != 0 && install::is_installed(exe, old_sha));
    state.settings.auto_update = false;
    wait();
    r.check("switching it off deletes the download", is(Phase::Idle) && untouched());

    release(tag, "/file", new_sha);
    SetFileAttributesW(staged.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::ofstream(staged, std::ios::binary | std::ios::app) << "x";
    auto_update::install_on_close();
    r.check("download changed on disk: not installed", untouched());

    // The same release again, as the next start sees it.
    const auto next_start = [&] {
        auto_update::capture_set_status({});
        wait();
    };
    const int before = server.requests;
    next_start();
    r.check("the next start says so and does not download again",
            is(Phase::Failed, Problem::Install) && server.requests == before);
    auto_update::try_again();
    wait();
    r.check("\"Try again\" downloads it again", is(Phase::Ready) && server.requests == before + 1);
    next_start();
    r.check("a kept download is used without another request", is(Phase::Ready) && server.requests == before + 1);

    const auto while_locked = [&](const fs::path& file) {
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        auto_update::install_on_close();
        CloseHandle(h);
    };
    while_locked(exe);
    r.check("exe held by another program: the old one stays", install::is_installed(exe, old_sha) && !fs::exists(previous));
    release(tag, "/file", new_sha);
    while_locked(staged);
    r.check("new file held by another program: the old one comes back",
            install::is_installed(exe, old_sha) && !fs::exists(previous));
    install::discard_staged(exe);

    server.body = unstartable(new_bytes);
    release(tag, "/file", crypto::sha256_hex(server.body));
    auto_update::install_on_close();
    const bool replaced = install::is_installed(exe, crypto::sha256_hex(server.body));
    auto_update::start_again(L"--ui-capture");
    r.check("a new exe that does not start: the old one comes back", replaced && untouched());

    server.body = new_bytes;
    release(tag, "/moved", new_sha);
    r.check("the update is ready, over a redirect to another host", is(Phase::Ready));
    auto_update::finish_close(AfterClose::TakenOver);
    r.check("another process of the app takes over: nothing is replaced",
            install::is_installed(exe, old_sha) && install::is_staged(exe, new_sha) && !fs::exists(previous));
    // Closing the app starts the new version, here as the next part of this probe.
    auto_update::capture_set_restart_args(L"--ui-capture \"" + out_dir.wstring() + L"\" --probe update-new");
    auto_update::finish_close(AfterClose::Usual);
    r.check("closing replaces the running exe and keeps the old one for now",
            install::is_installed(exe, new_sha) && install::is_installed(previous, old_sha) && !fs::exists(staged) &&
                (GetFileAttributesW(exe.c_str()) & FILE_ATTRIBUTE_HIDDEN) == 0);
    r.check("installing twice changes nothing", !auto_update::install_on_close() &&
                                                    install::is_installed(exe, new_sha) &&
                                                    install::is_installed(previous, old_sha));
    // The new version starts while this one is still there.
    Sleep(2500);
    return r.failed() == 0 ? 0 : 1;
}

int new_version(const fs::path& out_dir) {
    Report r(out_dir, "new version");
    const fs::path exe = install::running_exe();
    r.check("it started from the same path", exe.parent_path() == copy_folder(out_dir));
    r.check("it is the new exe", install::file_version(exe) == sam::kVersion);
    r.check("it sees that it replaced 1.0.0", install::previous_version(exe) == "1.0.0");
    AppState state;
    auto_update::finish_start(state);
    r.check("the old process still runs, so its file stays", fs::exists(beside(exe, L".previous")));
    r.check("the old exe is deleted while the new version runs", gone_within(beside(exe, L".previous"), 10000));
    r.check("nothing else is left next to the exe", !fs::exists(beside(exe, L".update")));
    std::ofstream(out_dir / L"new-version-done.txt") << r.failed();
    return 0;
}

// After an update that leaves the app closed, or at the next logon: a process without a window.
bool closed_app(const fs::path& out_dir, const fs::path& exe) {
    Report r(out_dir, "closed app");
    const fs::path previous = beside(exe, L".previous");
    fs::copy_file(exe, previous, fs::copy_options::overwrite_existing);
    // Held like the exe of a process that still runs.
    const HANDLE held =
        CreateFileW(previous.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const auto pid = platform::process::launch(exe, auto_update::kCleanUpArg);
    const HANDLE cleaner = pid ? OpenProcess(SYNCHRONIZE, FALSE, *pid) : nullptr;
    r.check("a process without a window waits for the old one to end",
            cleaner != nullptr && WaitForSingleObject(cleaner, 1500) == WAIT_TIMEOUT && fs::exists(previous));
    CloseHandle(held);
    r.check("then it deletes the old exe", gone_within(previous, 5000));
    r.check("and ends", cleaner != nullptr && WaitForSingleObject(cleaner, 10000) == WAIT_OBJECT_0);
    if (cleaner != nullptr) CloseHandle(cleaner);
    r.check("the new exe is still there", fs::exists(exe));
    return r.failed() == 0;
}

int run_all(const fs::path& out_dir) {
    const fs::path folder = copy_folder(out_dir);
    const fs::path copy = folder / L"steam-account-manager.exe";
    std::error_code ec;
    for (const fs::path& old : {folder, out_dir / L"old version.txt", out_dir / L"new version.txt",
                                out_dir / L"closed app.txt", out_dir / L"new-version-done.txt"}) {
        fs::remove_all(old, ec);
    }
    fs::create_directories(folder);
    const fs::path self = install::running_exe();
    for (const auto& e : fs::directory_iterator(self.parent_path())) {
        if (e.path().extension() == L".dll") fs::copy_file(e.path(), folder / e.path().filename());
    }
    Bytes bytes = platform::read_binary_file(self);
    write_file(out_dir / L"new-version.exe", bytes);
    set_version(bytes, 1, 0, 0);
    write_file(copy, bytes);

    const auto pid = platform::process::launch(copy, L"--ui-capture \"" + out_dir.wstring() + L"\" --probe update-old");
    DWORD code = 1;
    if (const HANDLE p = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, *pid) : nullptr) {
        WaitForSingleObject(p, 120000);
        GetExitCodeProcess(p, &code);
        CloseHandle(p);
    }
    const ULONGLONG began = GetTickCount64();
    std::string failed_after = "1";
    while (code == 0 && GetTickCount64() - began < 20000) {
        if (std::ifstream done(out_dir / L"new-version-done.txt"); done >> failed_after) break;
        Sleep(100);
    }
    const bool closed_ok = code == 0 && closed_app(out_dir, copy);
    for (const wchar_t* part : {L"old version.txt", L"new version.txt", L"closed app.txt"}) {
        std::ifstream in(out_dir / part);
        for (std::string line; std::getline(in, line);) std::printf("%s\n", line.c_str());
    }
    const bool ok = code == 0 && failed_after == "0" && closed_ok;
    std::printf("ui-capture: update: %s\n", ok ? "every check passed" : "FAILED");
    std::fflush(stdout);
    return ok ? 0 : 1;
}

}  // namespace

int run_update_probe(UpdateProbe part, const fs::path& out_dir) {
    switch (part) {
        case UpdateProbe::OldVersion: return old_version(out_dir);
        case UpdateProbe::NewVersion: return new_version(out_dir);
        case UpdateProbe::All: break;
    }
    return run_all(out_dir);
}

}  // namespace sam::app::ui_capture

#endif  // SAM_UI_CAPTURE
