#include "platform/devtools.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <string_view>

namespace sam::platform {

namespace {

using json = nlohmann::json;

HINTERNET open_get(HINTERNET host, const std::wstring& path) {
    return WinHttpOpenRequest(host, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                              WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
}

bool exchange(HINTERNET request) {
    return WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
           WinHttpReceiveResponse(request, nullptr);
}

std::string read_body(HINTERNET request) {
    std::string out;
    char buf[4096];
    DWORD got = 0;
    while (WinHttpReadData(request, buf, sizeof(buf), &got) && got != 0) out.append(buf, got);
    return out;
}

// The path of webSocketDebuggerUrl, "ws://127.0.0.1:<port>/devtools/browser/<id>".
std::wstring browser_path(HINTERNET host) {
    const HINTERNET request = open_get(host, L"/json/version");
    if (request == nullptr) return {};
    const std::string body = exchange(request) ? read_body(request) : std::string{};
    WinHttpCloseHandle(request);

    const json j = json::parse(body, nullptr, false);
    if (!j.is_object()) return {};
    const std::string url = j.value("webSocketDebuggerUrl", "");
    const auto at = url.find("/devtools/");
    if (at == std::string::npos) return {};
    return std::wstring(url.begin() + static_cast<std::ptrdiff_t>(at), url.end());
}

}  // namespace

std::unique_ptr<DevTools> DevTools::connect(int port) {
    std::unique_ptr<DevTools> out(new DevTools());
    out->http_ = WinHttpOpen(L"sam", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0);
    if (out->http_ == nullptr) return nullptr;
    WinHttpSetTimeouts(out->http_, 1000, 500, 5000, 5000);
    out->host_ = WinHttpConnect(out->http_, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    if (out->host_ == nullptr) return nullptr;

    const std::wstring path = browser_path(out->host_);
    if (path.empty()) return nullptr;
    const HINTERNET request = open_get(out->host_, path);
    if (request == nullptr) return nullptr;
    if (WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
        exchange(request)) {
        out->socket_ = WinHttpWebSocketCompleteUpgrade(request, 0);
    }
    WinHttpCloseHandle(request);
    if (out->socket_ == nullptr) return nullptr;
    return out;
}

DevTools::~DevTools() {
    if (socket_ != nullptr) {
        WinHttpWebSocketShutdown(socket_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        WinHttpCloseHandle(socket_);
    }
    if (host_ != nullptr) WinHttpCloseHandle(host_);
    if (http_ != nullptr) WinHttpCloseHandle(http_);
}

std::optional<json> DevTools::call(const std::string& method, json params, const std::string& session) {
    const int id = ++last_id_;
    json command = {{"id", id}, {"method", method}, {"params", std::move(params)}};
    if (!session.empty()) command["sessionId"] = session;
    std::string text = command.dump();
    if (WinHttpWebSocketSend(socket_, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, text.data(),
                             static_cast<DWORD>(text.size())) != NO_ERROR) {
        return std::nullopt;
    }

    // Events can arrive before the answer; they carry no id.
    std::string message;
    char buf[4096];
    for (;;) {
        DWORD got = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        if (WinHttpWebSocketReceive(socket_, buf, sizeof(buf), &got, &type) != NO_ERROR ||
            type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            return std::nullopt;
        }
        message.append(buf, got);
        if (type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) continue;  // more to come
        const json answer = json::parse(message, nullptr, false);
        message.clear();
        if (!answer.is_object() || answer.value("id", 0) != id) continue;
        const auto result = answer.find("result");
        if (result == answer.end()) return std::nullopt;
        return *result;
    }
}

int free_local_port() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    int port = 0;
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int len = sizeof(addr);
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), len) == 0 &&
            getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
        closesocket(s);
    }
    WSACleanup();
    return port;
}

}  // namespace sam::platform
