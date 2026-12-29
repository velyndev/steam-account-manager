#include "platform/desktop_icon.hpp"

#include <string>
#include <system_error>

#include <windows.h>
#include <ole2.h>  // WIN32_LEAN_AND_MEAN leaves it out of windows.h, and exdisp.h needs it
#include <exdisp.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace sam::platform {

namespace {

using Microsoft::WRL::ComPtr;

struct ComScope {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComScope() = default;
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};

bool is_known_folder(const std::filesystem::path& folder, REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    bool same = false;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) {
        std::error_code ec;
        same = std::filesystem::equivalent(folder, path, ec);
    }
    CoTaskMemFree(path);
    return same;
}

// The view that shows the desktop's icons; it shows both desktop folders as one.
ComPtr<IFolderView> desktop_view() {
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) return {};
    VARIANT location{};
    VARIANT root{};
    long hwnd = 0;
    ComPtr<IDispatch> desktop;
    // S_FALSE without a desktop, as when another program replaces Explorer.
    if (windows->FindWindowSW(&location, &root, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &desktop) != S_OK) return {};
    ComPtr<IServiceProvider> services;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> shell_view;
    ComPtr<IFolderView> view;
    if (FAILED(desktop.As(&services)) ||
        FAILED(services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
        FAILED(browser->QueryActiveShellView(&shell_view)) || FAILED(shell_view.As(&view))) {
        return {};
    }
    return view;
}

// Calls `use(view, item)` with the icon of `file`; false when there is none.
template <typename Use>
bool with_icon(const std::filesystem::path& file, Use use) {
    const ComPtr<IFolderView> view = desktop_view();
    ComPtr<IShellFolder> folder;
    if (view == nullptr || FAILED(view->GetFolder(IID_PPV_ARGS(&folder)))) return false;
    std::wstring name = file.filename().wstring();
    PIDLIST_RELATIVE item = nullptr;
    if (FAILED(folder->ParseDisplayName(nullptr, nullptr, name.data(), nullptr, &item, nullptr))) return false;
    const bool done = use(view.Get(), static_cast<PCUITEMID_CHILD>(item));
    CoTaskMemFree(item);
    return done;
}

}  // namespace

bool has_desktop_spot(const std::filesystem::path& file) {
    const std::filesystem::path folder = file.parent_path();
    if (!is_known_folder(folder, FOLDERID_Desktop) && !is_known_folder(folder, FOLDERID_PublicDesktop)) return false;
    const ComScope com;
    const ComPtr<IFolderView> view = desktop_view();
    return view != nullptr && view->GetAutoArrange() == S_FALSE;
}

std::optional<DesktopSpot> desktop_spot(const std::filesystem::path& file) {
    const ComScope com;
    POINT at{};
    if (!with_icon(file, [&](IFolderView* view, PCUITEMID_CHILD item) {
            return view->GetItemPosition(item, &at) == S_OK;
        })) {
        return std::nullopt;
    }
    return DesktopSpot{at.x, at.y};
}

bool move_desktop_icon(const std::filesystem::path& file, DesktopSpot spot) {
    const ComScope com;
    return with_icon(file, [&](IFolderView* view, PCUITEMID_CHILD item) {
        POINT to{spot.x, spot.y};
        return SUCCEEDED(view->SelectAndPositionItems(1, &item, &to, SVSI_POSITIONITEM));
    });
}

void tell_explorer(const std::filesystem::path& deleted, const std::filesystem::path& replaced) {
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW | SHCNF_FLUSH, deleted.c_str(), nullptr);
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, replaced.c_str(), nullptr);
}

}  // namespace sam::platform
