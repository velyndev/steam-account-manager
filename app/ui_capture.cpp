#ifdef SAM_UI_CAPTURE

#include "app/ui_capture.hpp"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#include <windows.h>
#include <shellapi.h>
#include <crtdbg.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_internal.h>

#include <facet/core/anim.h>
#include <facet/core/context.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/containers.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_WINDOWS_UTF8
#pragma warning(push, 0)
#pragma warning(disable : 4996)
#include <stb_image_write.h>
#pragma warning(pop)

#include "app/app_state.hpp"
#include "app/auto_update.hpp"
#include "app/item_catalog.hpp"
#include "app/job_pump.hpp"
#include "app/ui_capture_internal.hpp"
#include "app/update_probe.hpp"
#include "app/vault_registry.hpp"
#include "core/account_store/store.hpp"
#include "core/crypto/secure_string.hpp"
#include "core/http/client.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/steam_market/price_overview.hpp"
#include "core/time_aligner.hpp"
#include "core/trade/inventory.hpp"
#include "platform/paths.hpp"
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit/transient.hpp"
#include "ui/language.hpp"
#include "ui/main_window.hpp"
#include "ui/screens/settings_screen.hpp"
#include "ui/screens/unlock/locked_card.hpp"
#include "ui/theme.hpp"
#include "ui/widgets/avatar_cache.hpp"
#include "ui/widgets/export_accounts.hpp"
#include "ui/widgets/rank_image.hpp"

using Microsoft::WRL::ComPtr;

namespace sam::app::ui_capture {

namespace {

constexpr float kTimeStep = 1.0F / 60.0F;
// --probe: the frames written after the change, and how much narrower the display gets.
constexpr int kProbeFrames = 4;
constexpr float kProbeResizePixels = 160.0F;

std::vector<CaptureScene>& registered_scenes() {
    static std::vector<CaptureScene> scenes;
    return scenes;
}

// Items Dear ImGui registered in the recorded frame (the item hooks at the end of this file).
struct SeenItem {
    ImGuiID id = 0;
    ImRect rect;
    std::string window;
    ImRect clip;            // what of the window shows, when the item was submitted
    bool pans = false;      // the window scrolls sideways, so an item past its edge can be reached
};
bool g_record_items = false;
std::vector<SeenItem> g_seen_items;
// The texts, badges and other display items of the frame.
std::vector<SeenItem> g_seen_texts;
std::unordered_map<ImGuiID, std::string> g_item_labels;

// Prints every text of the frame just rendered that was cut with an ellipsis, with its place: in
// a longer language these are the labels that need more room. Reads the glyphs back from the
// vertices, because a cut happens in many places (Facet's controls, tables, plain text) and all of
// them end up there.
void report_cut_texts(const char* scene) {
    struct Glyph {
        ImWchar code;
        float u1, v1;
    };
    const auto key = [](float u, float v) {
        return (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(u)) << 32) | std::bit_cast<std::uint32_t>(v);
    };
    std::unordered_map<std::uint64_t, Glyph> glyphs;
    ImFontAtlasBuilder* builder = ImGui::GetIO().Fonts->Builder;
    for (int i = 0; i < builder->BakedPool.Size; ++i) {
        for (const ImFontGlyph& g : builder->BakedPool[i].Glyphs) {
            if (g.Visible) glyphs[key(g.U0, g.V0)] = {static_cast<ImWchar>(g.Codepoint), g.U1, g.V1};
        }
    }
    const ImDrawData* data = ImGui::GetDrawData();
    for (const ImDrawList* list : data->CmdLists) {
        std::string run;
        ImVec2 start;
        float end = 0.0F;
        float bottom = 0.0F;
        for (int i = 0; i + 3 < list->VtxBuffer.Size;) {
            const ImDrawVert& a = list->VtxBuffer[i];
            const ImDrawVert& c = list->VtxBuffer[i + 2];
            const auto it = glyphs.find(key(a.uv.x, a.uv.y));
            if (it == glyphs.end() || c.uv.x != it->second.u1 || c.uv.y != it->second.v1) {
                run.clear();
                ++i;
                continue;
            }
            const float height = c.pos.y - a.pos.y;
            const bool same_line = a.pos.x >= end - 2.0F && a.pos.x < end + 14.0F && std::abs(c.pos.y - bottom) < 12.0F;
            if (run.empty() || !same_line) {
                run.clear();
                start = a.pos;
            } else if (a.pos.x > end + 2.0F) {
                run += ' ';
            }
            char text[5];
            ImTextCharToUtf8(text, it->second.code);
            run += text;
            end = c.pos.x;
            bottom = height > 4.0F ? c.pos.y : bottom;
            if (it->second.code == 0x2026) {
                std::printf("cut %s %.0f,%.0f %s\n", scene, start.x, start.y, run.c_str());
                run.clear();
            }
            i += 4;
        }
    }
}

// Prints every control of the recorded frame that reaches past the side of its window, and every
// text that a control covers in part: both are rows without the room their texts need.
void report_tight_items(const char* scene) {
    const auto label_of = [](ImGuiID id) {
        const auto it = g_item_labels.find(id);
        return it != g_item_labels.end() ? it->second : std::string();
    };
    const float slack = facet::Px(4.0F);  // a focus ring reaches a little past its control
    for (const SeenItem& item : g_seen_items) {
        if (item.pans || !item.clip.Overlaps(ImRect(item.clip.Min.x, item.rect.Min.y, item.clip.Max.x, item.rect.Max.y))) {
            continue;
        }
        if (item.rect.Max.x > item.clip.Max.x + slack || item.rect.Min.x < item.clip.Min.x - slack) {
            std::printf("clip %s %.0f,%.0f %s\n", scene, item.rect.Min.x, item.rect.Min.y, label_of(item.id).c_str());
        }
    }
    for (const SeenItem& item : g_seen_items) {
        const bool covers = std::any_of(g_seen_texts.begin(), g_seen_texts.end(), [&](const SeenItem& text) {
            const ImRect& a = item.rect;
            const ImRect& b = text.rect;
            const float height = std::min(a.Max.y, b.Max.y) - std::max(a.Min.y, b.Min.y);
            // In part: the text reaches out of the control at one side and the control out of the text at
            // the other. A row around its text, or a text wider than what it stands on, is fine.
            const bool in_part = (a.Min.x + slack < b.Min.x && a.Max.x + slack < b.Max.x && a.Max.x > b.Min.x + slack) ||
                                 (b.Min.x + slack < a.Min.x && b.Max.x + slack < a.Max.x && b.Max.x > a.Min.x + slack);
            return item.window == text.window && height > slack && in_part;
        });
        if (covers) {
            std::printf("over %s %.0f,%.0f %s\n", scene, item.rect.Min.x, item.rect.Min.y, label_of(item.id).c_str());
        }
    }
}

// Two different rectangles with one id in one frame: Dear ImGui treats them as one item, so
// hovering, clicking and keyboard focus go to the wrong one. Dear ImGui only notices this while
// one of them is hovered, which a capture never does.
void report_shared_ids(std::vector<std::string>& usage_errors) {
    std::unordered_map<ImGuiID, std::vector<const SeenItem*>> by_id;
    for (const SeenItem& item : g_seen_items) by_id[item.id].push_back(&item);
    for (const auto& [id, items] : by_id) {
        // One item can be registered twice, by its ItemAdd (with its navigation rectangle, a focus
        // ring larger) and by its ButtonBehavior: rectangles that overlap are that one item.
        std::vector<const SeenItem*> distinct;
        for (const SeenItem* item : items) {
            const bool same = std::any_of(distinct.begin(), distinct.end(), [&](const SeenItem* d) {
                return d->window == item->window && d->rect.Overlaps(item->rect);
            });
            if (!same) distinct.push_back(item);
        }
        if (distinct.size() < 2) continue;
        const auto label = g_item_labels.find(id);
        char text[512];
        std::snprintf(text, sizeof(text), "in window '%s': %zu items share the id 0x%08X%s%s, at (%.0f,%.0f) and (%.0f,%.0f)",
                      distinct[0]->window.c_str(), distinct.size(), id, label != g_item_labels.end() ? " labelled " : "",
                      label != g_item_labels.end() ? label->second.c_str() : "", distinct[0]->rect.Min.x,
                      distinct[0]->rect.Min.y, distinct[1]->rect.Min.x, distinct[1]->rect.Min.y);
        usage_errors.emplace_back(text);
    }
}

// set_switch_hook: what --probe switch does for the scene being captured.
void (*g_switch_hook)(AppState& state) = nullptr;

enum class Probe { None, Resize, Select, Switch, Tab, TabBack, Unlock, UnlockWrong, Cursor, Export, ExportMaFiles, ExportEverything, Inventory, Tour, Update, UpdateOld, UpdateNew, UpdateQuestion };

struct Options {
    std::filesystem::path out_dir;
    std::string scene;
    bool light = true;
    bool dark = true;
    int width = 1280;
    int height = 800;
    float scale = 1.0F;
    bool gpu = false;
    bool cuts = false;  // report the texts that end in an ellipsis
    std::string language = "en";
    Probe probe = Probe::None;
};

std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string path_utf8(const std::filesystem::path& p) {
    return to_utf8(p.wstring());
}

void bind_console() {
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err != nullptr && err != INVALID_HANDLE_VALUE) return;
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}

int fail(const std::string& message) {
    std::fprintf(stderr, "ui-capture: error: %s\n", message.c_str());
    std::fflush(stderr);
    SAM_LOG_ERROR("ui-capture: {}", message);
    return 1;
}

// A capture run has nobody in front of it. A failed assertion must end the run with its text
// on stderr; a dialog would sit on the desktop and block the run and everything queued behind
// it until someone clicks.
void make_failures_non_interactive() {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int kind : {_CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
}

// Dear ImGui's recoverable usage errors (an unbalanced Begin/End, SetCursorPos past the
// window end without an item after it, ...). The harness turns their assert off and collects
// them here, so the scene still renders and the run reports each one with its window.
void on_imgui_usage_error(ImGuiContext* ctx, void* user_data, const char* msg) {
    auto* errors = static_cast<std::vector<std::string>*>(user_data);
    const char* window = (ctx != nullptr && ctx->CurrentWindow != nullptr) ? ctx->CurrentWindow->Name : "?";
    std::string text = std::string("in window '") + window + "': " + (msg != nullptr ? msg : "");
    std::replace(text.begin(), text.end(), '\n', ' ');
    if (std::find(errors->begin(), errors->end(), text) == errors->end()) errors->push_back(std::move(text));
}

bool parse_options(Options& opt, std::string& error) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        error = "cannot parse the command line";
        return false;
    }
    std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);

    bool have_dir = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        const bool has_value = i + 1 < args.size();
        if (a == L"--ui-capture" && has_value) {
            opt.out_dir = std::filesystem::absolute(args[++i]);
            have_dir = true;
        } else if (a == L"--scene" && has_value) {
            opt.scene = to_utf8(args[++i]);
        } else if (a == L"--theme" && has_value) {
            const std::wstring t = args[++i];
            if (t == L"light") {
                opt.light = true;
                opt.dark = false;
            } else if (t == L"dark") {
                opt.light = false;
                opt.dark = true;
            } else if (t == L"both") {
                opt.light = opt.dark = true;
            } else {
                error = "--theme takes light, dark or both";
                return false;
            }
        } else if (a == L"--size" && has_value) {
            int w = 0;
            int h = 0;
            if (std::swscanf(args[++i].c_str(), L"%dx%d", &w, &h) != 2 || w < 64 || h < 64 || w > 8192 ||
                h > 8192) {
                error = "--size takes WIDTHxHEIGHT, each 64 to 8192";
                return false;
            }
            opt.width = w;
            opt.height = h;
        } else if (a == L"--scale" && has_value) {
            const float s = std::wcstof(args[++i].c_str(), nullptr);
            if (!(s >= 0.5F && s <= 4.0F)) {
                error = "--scale takes a number from 0.5 to 4";
                return false;
            }
            opt.scale = s;
        } else if (a == L"--lang" && has_value) {
            opt.language = to_utf8(args[++i]);
            if (i18n::find_language(opt.language) == nullptr && opt.language != i18n::kPseudoLanguage) {
                error = "--lang takes a language of translations/ (de, pt-BR, ...), en or qps";
                return false;
            }
        } else if (a == L"--gpu") {
            opt.gpu = true;
        } else if (a == L"--cuts") {
            opt.cuts = true;
        } else if (a == L"--probe" && has_value) {
            const std::wstring p = args[++i];
            if (p == L"resize") {
                opt.probe = Probe::Resize;
            } else if (p == L"select") {
                opt.probe = Probe::Select;
            } else if (p == L"switch") {
                opt.probe = Probe::Switch;
            } else if (p == L"tab") {
                opt.probe = Probe::Tab;
            } else if (p == L"tab-back") {
                opt.probe = Probe::TabBack;
            } else if (p == L"unlock") {
                opt.probe = Probe::Unlock;
            } else if (p == L"unlock-wrong") {
                opt.probe = Probe::UnlockWrong;
            } else if (p == L"cursor") {
                opt.probe = Probe::Cursor;
            } else if (p == L"export") {
                opt.probe = Probe::Export;
            } else if (p == L"export-mafiles") {
                opt.probe = Probe::ExportMaFiles;
            } else if (p == L"export-everything") {
                opt.probe = Probe::ExportEverything;
            } else if (p == L"inventory") {
                opt.probe = Probe::Inventory;
            } else if (p == L"tour") {
                opt.probe = Probe::Tour;
            } else if (p == L"update") {
                opt.probe = Probe::Update;
            } else if (p == L"update-old") {
                opt.probe = Probe::UpdateOld;
            } else if (p == L"update-new") {
                opt.probe = Probe::UpdateNew;
            } else if (p == L"update-question") {
                opt.probe = Probe::UpdateQuestion;
            } else {
                error = "--probe takes resize, select, switch, tab, tab-back, unlock, unlock-wrong, cursor, "
                        "export, export-mafiles, export-everything, inventory, tour, update or update-question";
                return false;
            }
        } else {
            error = "unknown or incomplete argument: " + to_utf8(a);
            return false;
        }
    }
    if (!have_dir) {
        error = "usage: --ui-capture <outdir> [--scene <id>[,<id>...]] [--theme light|dark|both] "
                "[--size 1280x800] [--scale 1.0] [--lang en] [--gpu] [--probe resize|select|switch|tab|tab-back|unlock|unlock-wrong|cursor|"
                "export|export-mafiles|export-everything|inventory|tour|update|update-question]";
        return false;
    }
    return true;
}

std::vector<CaptureScene> all_scenes() {
    std::vector<CaptureScene> scenes = builtin_scenes();
    std::vector<CaptureScene> extra = registered_scenes();
    std::sort(extra.begin(), extra.end(),
              [](const CaptureScene& a, const CaptureScene& b) { return std::strcmp(a.id, b.id) < 0; });
    for (const CaptureScene& s : extra) {
        const bool taken = std::any_of(scenes.begin(), scenes.end(),
                                       [&](const CaptureScene& t) { return std::strcmp(t.id, s.id) == 0; });
        if (!taken) scenes.push_back(s);
    }
    return scenes;
}

struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11RenderTargetView> view;
    ComPtr<ID3D11Texture2D> staging;
};

bool create_gpu(Gpu& gpu, const Options& opt, std::string& error) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    const D3D_DRIVER_TYPE type = opt.gpu ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP;
    HRESULT hr = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                                   gpu.device.GetAddressOf(), nullptr, gpu.context.GetAddressOf());
    if (FAILED(hr)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "D3D11CreateDevice failed (0x%08lX)", static_cast<unsigned long>(hr));
        error = buf;
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(opt.width);
    desc.Height = static_cast<UINT>(opt.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = gpu.device->CreateTexture2D(&desc, nullptr, gpu.target.GetAddressOf());
    if (SUCCEEDED(hr)) hr = gpu.device->CreateRenderTargetView(gpu.target.Get(), nullptr, gpu.view.GetAddressOf());
    if (SUCCEEDED(hr)) {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = gpu.device->CreateTexture2D(&desc, nullptr, gpu.staging.GetAddressOf());
    }
    if (FAILED(hr)) {
        error = "cannot create the offscreen render target";
        return false;
    }
    return true;
}

bool read_pixels(Gpu& gpu, const Options& opt, std::vector<unsigned char>& rgba) {
    gpu.context->CopyResource(gpu.staging.Get(), gpu.target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(gpu.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const std::size_t row = static_cast<std::size_t>(opt.width) * 4;
    rgba.resize(row * static_cast<std::size_t>(opt.height));
    const auto* src = static_cast<const unsigned char*>(mapped.pData);
    for (int y = 0; y < opt.height; ++y) {
        std::memcpy(rgba.data() + row * static_cast<std::size_t>(y),
                    src + static_cast<std::size_t>(mapped.RowPitch) * static_cast<std::size_t>(y), row);
    }
    gpu.context->Unmap(gpu.staging.Get(), 0);
    for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return true;
}

void render_frame(Gpu& gpu, AppState& state) {
    ImGui::GetIO().DeltaTime = kTimeStep;
    ui::language::before_frame(state);
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    facet::NewFrame();
    job_pump::drain(state);
    ui::draw(state);
    facet::EndFrame();
    ImGui::Render();

    const ImVec4& bg = facet::T().colors.bg;
    const float clear[4] = {bg.x, bg.y, bg.z, 1.0F};
    ID3D11RenderTargetView* views[] = {gpu.view.Get()};
    gpu.context->OMSetRenderTargets(1, views, nullptr);
    gpu.context->ClearRenderTargetView(gpu.view.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// --probe inventory: the Inventory screen's data without Steam. Folds made-up assets of three
// games, stores them for two accounts and a failed check for one of them, keeps the items of a
// game a later check could not read, writes the file into the output folder and reads it back,
// reads a catalog row written before 2.0.4, drops a removed account, parses an inventory page's
// list of games and market price texts, and asks for a check of an account without a saved
// sign-in (marked without a request). Prints what each step found.
void run_inventory_probe(AppState& state, const Options& opt) {
    auto asset = [](std::uint32_t app, const char* market, std::uint32_t amount, bool tradable, bool marketable) {
        core::trade::InventoryItem it;
        it.app_id = app;
        it.market_hash_name = market;
        it.name = market;
        it.type = "Probe item";
        it.amount = amount;
        it.tradable = tradable;
        it.marketable = marketable;
        return it;
    };
    const std::vector<core::trade::InventoryItem> assets = {
        asset(730, "Lantern Case", 1, true, true),   asset(730, "Lantern Case", 1, false, false),
        asset(730, "Lantern Case", 5, true, true),   asset(440, "Refined Metal", 12, true, true),
        asset(440, "Lantern Case", 1, true, true),   asset(kSteamApp, "Gems", 400, true, false)};
    const std::vector<CatalogItem> kinds = fold_items(assets);
    std::printf("ui-capture: inventory: %zu assets folded into %zu kinds:", assets.size(), kinds.size());
    for (const CatalogItem& k : kinds) {
        std::printf(" %u/%s x%u (%u tradable, %u marketable);", k.app_id, k.market_hash_name.c_str(), k.count,
                    k.tradable, k.marketable);
    }
    std::printf("\n");

    const std::string a = ui_capture::demo_account_id(0);
    const std::string b = ui_capture::demo_account_id(1);
    ItemCatalog catalog;
    catalog.store_app(440, {"Team Fortress 2", ""});
    catalog.store_items(a, kinds, {}, 1000);
    catalog.store_items(b, kinds, {}, 2000);
    catalog.store_failure(b, CheckResult::Failed, "http 500", 3000);
    // A later check of a that could not read TF2: the TF2 items of the first check stay.
    std::vector<CatalogItem> cs2_only;
    for (const CatalogItem& k : kinds) {
        if (k.app_id == 730) cs2_only.push_back(k);
    }
    catalog.store_items(a, cs2_only, {440}, 4000);
    catalog.store_items("removed-account", kinds, {}, 1500);
    const std::filesystem::path file = opt.out_dir / L"probe-item-catalog.json";
    const bool saved = catalog.save(file);
    ItemCatalog back;
    back.load(file);
    const AccountItems* ra = back.find(a);
    const AccountItems* rb = back.find(b);
    std::size_t tf2_kept = 0;
    if (ra != nullptr) {
        for (const CatalogItem& k : ra->items) tf2_kept += k.app_id == 440 ? 1 : 0;
    }
    std::printf("ui-capture: inventory: saved %s, read back %zu account(s); first: %zu kinds checked at %lld, "
                "%zu missed game(s), %zu TF2 kind(s) kept from the check before; second: last check %s at %lld, "
                "earlier list of %zu kinds from %lld kept; game 440 named '%s', game 570 named '%s'\n",
                saved ? "yes" : "no", back.accounts.size(), ra != nullptr ? ra->items.size() : 0,
                ra != nullptr ? static_cast<long long>(ra->checked_unix) : -1LL,
                ra != nullptr ? ra->missed_apps.size() : 0, tf2_kept,
                rb != nullptr && rb->last == CheckResult::Failed ? "failed" : "not failed",
                rb != nullptr ? static_cast<long long>(rb->tried_unix) : -1LL, rb != nullptr ? rb->items.size() : 0,
                rb != nullptr ? static_cast<long long>(rb->checked_unix) : -1LL, back.app_name(440).c_str(),
                back.app_name(570).c_str());
    back.keep_only({a, b});
    std::printf("ui-capture: inventory: after dropping removed accounts %zu remain\n", back.accounts.size());

    {
        const std::filesystem::path old_file = opt.out_dir / L"probe-item-catalog-2.0.3.json";
        const std::string old_text =
            R"({"version":1,"accounts":{"x":{"checked":5,"tried":5,"last":"ok","error":"",)"
            R"("items":[["Harbor Case","Harbor Case","Base Grade Container",3,2]]}}})";
        std::FILE* f = _wfopen(old_file.c_str(), L"wb");
        if (f != nullptr) {
            std::fwrite(old_text.data(), 1, old_text.size(), f);
            std::fclose(f);
        }
        ItemCatalog old;
        old.load(old_file);
        const AccountItems* rx = old.find("x");
        std::printf("ui-capture: inventory: a 2.0.3 row reads as app %u, %u of %u tradable\n",
                    rx != nullptr && !rx->items.empty() ? rx->items[0].app_id : 0U,
                    rx != nullptr && !rx->items.empty() ? rx->items[0].tradable : 0U,
                    rx != nullptr && !rx->items.empty() ? rx->items[0].count : 0U);
    }

    {
        const std::string page =
            "<script>var g_steamID = \"1\"; var g_rgAppContextData = {\"730\":{\"appid\":730,\"name\":\"Counter-Strike "
            "2\",\"icon\":\"https:\\/\\/cdn.example\\/730.jpg\",\"asset_count\":12,\"rgContexts\":{\"2\":{\"asset_count\""
            ":12,\"id\":\"2\",\"name\":\"Backpack\"}}},\"753\":{\"appid\":753,\"name\":\"Steam \\\"Community\\\" "
            "{items}\",\"asset_count\":3,\"rgContexts\":{\"1\":{\"asset_count\":0,\"id\":\"1\",\"name\":\"Gifts\"},\"6\":"
            "{\"asset_count\":3,\"id\":\"6\",\"name\":\"Community\"}}},\"440\":{\"appid\":440,\"name\":\"Team Fortress "
            "2\",\"asset_count\":0,\"rgContexts\":{\"2\":{\"asset_count\":0,\"id\":\"2\",\"name\":\"Backpack\"}}}};\n"
            "var g_bViewingOwnProfile = 1;</script>";
        const auto apps = core::trade::parse_inventory_apps(page);
        std::printf("ui-capture: inventory: games list parsed %s, %zu game(s) with items:", apps.ok ? "yes" : "no",
                    apps.apps.size());
        for (const auto& g : apps.apps) {
            std::printf(" %u '%s' (contexts", g.app_id, g.name.c_str());
            for (const auto& c : g.contexts) std::printf(" %u:%u", c.id, c.asset_count);
            std::printf(");");
        }
        const auto none = core::trade::parse_inventory_apps("<script>var g_rgAppContextData = [];</script>");
        const auto missing = core::trade::parse_inventory_apps("<html>Sign in</html>");
        std::printf(" empty account: %s with %zu; page without the list: %s\n", none.ok ? "ok" : "failed",
                    none.apps.size(), missing.ok ? "ok" : "failed");
    }

    {
        const char* const samples[] = {"$2.10",      "1,96\xE2\x82\xAC",       "174,19 \xD1\x80\xD1\x83\xD0\xB1.",
                                       "\xC2\xA5 340", "\xC2\xA5 338.79",       "\xE2\x82\xA9 2,800",
                                       "\xE2\x82\xA9 2,795.42", "1.234,56\xE2\x82\xAC", "R$ 12,5",
                                       "\xE2\x82\xB9 1,75,000", "Free"};
        std::printf("ui-capture: inventory: market amounts in hundredths:");
        for (const char* t : samples) {
            const auto v = steam_market::parse_amount(t);
            std::printf(" [%s]=%lld", t, v ? static_cast<long long>(*v) : -1LL);
        }
        std::printf("; USD is currency %d, EUR %d, KRW %d\n", steam_market::currency_id("USD"),
                    steam_market::currency_id("EUR"), steam_market::currency_id("KRW"));
    }

    core::Account* c = state.find_account(ui_capture::demo_account_id(2));
    if (c != nullptr) {
        c->refresh_token.clear();
        c->steam_login_secure.clear();
        state.item_catalog = ItemCatalog{};
        state.item_catalog_loaded = true;
        state.check_inventories({c->id});
        const AccountItems* rc = state.item_catalog.find(c->id);
        std::printf("ui-capture: inventory: account without a saved sign-in: %s, check running: %s\n",
                    rc != nullptr && rc->last == CheckResult::SignIn ? "marked Sign in again" : "not marked",
                    state.item_check.running ? "yes" : "no");
    }
    std::fflush(stdout);
}

// --probe export and export-mafiles: Export accounts writes for real into the output folder, every
// account ticked, the recovery code and the proxy left out. The frames drawn while the worker
// encrypts are counted (an export on this thread would draw none). The bundle is read back and
// merged into a copy of the vault, to show what it carries and what an import keeps.
void run_export_probe(AppState& state, Gpu& gpu, const Options& opt, bool mafiles) {
    namespace exp = ui::widgets::export_capture;
    constexpr const char* kPassphrase = "probe passphrase";
    state.vault.mailbox.enabled = true;
    state.vault.mailbox.host = "imap.example.test";
    state.vault.mailbox.username = "codes@example.test";
    state.vault.mailbox.password = crypto::make_secure("placeholder");
    for (std::size_t i = 0; i < state.vault.accounts.size() && i < 2; ++i) {
        state.vault.accounts[i].proxy = crypto::make_secure("socks5://user:placeholder@127.0.0.1:1080");
    }
    ui::widgets::request_export_accounts(
        {}, mafiles ? ui::widgets::ExportFormat::MaFiles : ui::widgets::ExportFormat::Bundle);
    exp::set_parts(true, true, false, true, false);
    exp::set_passphrase(kPassphrase, kPassphrase);
    render_frame(gpu, state);

    std::error_code ec;
    const std::filesystem::path target = opt.out_dir / (mafiles ? L"probe-mafiles" : L"probe.samvault");
    if (mafiles) std::filesystem::create_directories(target, ec);
    exp::start(state, target);
    int drawn = 0;
    const ULONGLONG began = GetTickCount64();
    while (!exp::finished() && GetTickCount64() - began < 60000) {
        render_frame(gpu, state);
        ++drawn;
    }
    std::printf("ui-capture: export: %d frame(s) drawn in %llu ms while the worker wrote, %s\n", drawn,
                static_cast<unsigned long long>(GetTickCount64() - began), exp::finished() ? "finished" : "still working");

    if (mafiles) {
        int files = 0;
        int with_authenticator = 0;
        for (const auto& e : std::filesystem::directory_iterator(target, ec)) files += e.path().extension() == L".maFile";
        for (const core::Account& a : state.vault.accounts) with_authenticator += a.sda.has_value() ? 1 : 0;
        std::printf("ui-capture: export: %d maFile(s) for %d account(s) with an authenticator\n", files,
                    with_authenticator);
        std::fflush(stdout);
        return;
    }
    try {
        core::Vault bundle = core::store::load_bundle(target, crypto::make_secure(kPassphrase));
        int sda = 0, codes = 0, proxies = 0, passwords = 0, tokens = 0;
        for (const core::Account& a : bundle.accounts) {
            sda += a.sda.has_value() ? 1 : 0;
            codes += a.sda.has_value() && !a.sda->revocation_code.empty() ? 1 : 0;
            proxies += a.proxy.empty() ? 0 : 1;
            passwords += a.password.empty() ? 0 : 1;
            tokens += a.refresh_token.empty() ? 0 : 1;
        }
        std::printf("ui-capture: export: bundle holds %zu of %zu account(s): %d password(s), %d authenticator(s), %d "
                    "recovery code(s), %d with tokens, %d proxy, mailbox %s\n",
                    bundle.accounts.size(), state.vault.accounts.size(), passwords, sda, codes, tokens, proxies,
                    bundle.mailbox.configured() ? "included" : "left out");
        core::Vault merged = state.vault;
        int codes_before = 0, codes_after = 0, proxies_after = 0;
        for (const core::Account& a : merged.accounts) codes_before += a.sda.has_value() && !a.sda->revocation_code.empty();
        const core::store::MergeReport report = core::store::merge_into(merged, std::move(bundle));
        for (const core::Account& a : merged.accounts) {
            codes_after += a.sda.has_value() && !a.sda->revocation_code.empty() ? 1 : 0;
            proxies_after += a.proxy.empty() ? 0 : 1;
        }
        std::printf("ui-capture: export: importing it over the same vault replaced %zu account(s) and kept %d of %d "
                    "recovery code(s) and %d proxy\n",
                    report.overwritten, codes_after, codes_before, proxies_after);
    } catch (const std::exception& ex) {
        std::printf("ui-capture: export: reading the bundle back failed: %s\n", ex.what());
    }
    std::fflush(stdout);
}

// --probe export-everything: Export everything writes for real into the output folder (every
// account, every part, the settings and the mailbox). The bundle is read back, and its settings
// are taken over by a state whose settings were changed, as Import everything does.
void run_export_everything_probe(AppState& state, Gpu& gpu, const Options& opt) {
    namespace exp = ui::widgets::export_capture;
    constexpr const char* kPassphrase = "probe passphrase";
    state.vault.mailbox.enabled = true;
    state.vault.mailbox.host = "imap.example.test";
    state.vault.mailbox.username = "codes@example.test";
    state.vault.mailbox.password = crypto::make_secure("placeholder");
    state.settings.sign_in_method = SignInMethod::Driver;
    state.settings.web_api_key = "PROBEKEY";
    state.settings.ui_scale = 1.25F;
    ui::widgets::request_export_everything();
    exp::set_passphrase(kPassphrase, kPassphrase);
    render_frame(gpu, state);
    const std::filesystem::path target = opt.out_dir / L"probe-everything";
    exp::start(state, target);
    const ULONGLONG began = GetTickCount64();
    while (!exp::finished() && GetTickCount64() - began < 60000) render_frame(gpu, state);
    std::error_code ec;
    std::filesystem::path file;
    int mafiles = 0;
    for (const auto& e : std::filesystem::directory_iterator(target, ec)) {
        if (e.path().extension() == L".samvault") file = e.path();
    }
    for (const auto& e : std::filesystem::directory_iterator(target / L"maFiles", ec)) {
        mafiles += e.path().extension() == L".maFile" ? 1 : 0;
    }
    std::printf("ui-capture: export-everything: folder holds %s and %d maFile(s) in maFiles\n",
                file.empty() ? "no bundle" : path_utf8(file.filename()).c_str(), mafiles);
    std::printf("ui-capture: export-everything: the folder resolves to its bundle (as a dropped folder does): %s\n",
                !file.empty() && core::store::bundle_in(target) == file ? "yes" : "no");
    try {
        core::Vault bundle = core::store::load_bundle(file, crypto::make_secure(kPassphrase));
        int sda = 0, codes = 0, passwords = 0, tokens = 0;
        for (const core::Account& a : bundle.accounts) {
            sda += a.sda.has_value() ? 1 : 0;
            codes += a.sda.has_value() && !a.sda->revocation_code.empty() ? 1 : 0;
            passwords += a.password.empty() ? 0 : 1;
            tokens += a.refresh_token.empty() ? 0 : 1;
        }
        std::printf("ui-capture: export-everything: bundle holds %zu of %zu account(s): %d password(s), %d "
                    "authenticator(s), %d recovery code(s), %d with tokens; %zu group(s), %zu tag(s); mailbox %s; "
                    "settings %zu bytes\n",
                    bundle.accounts.size(), state.vault.accounts.size(), passwords, sda, codes, tokens,
                    bundle.groups.size(), bundle.tags.size(), bundle.mailbox.configured() ? "included" : "left out",
                    bundle.settings.size());
        state.settings.sign_in_method = SignInMethod::TokenInject;
        state.settings.web_api_key.clear();
        state.settings.ui_scale = 1.0F;
        const bool applied = state.apply_backup_settings(bundle.settings);
        std::printf("ui-capture: export-everything: settings taken over: %s; sign-in method %s, API key %s, "
                    "interface size %.2f\n",
                    applied ? "yes" : "no",
                    state.settings.sign_in_method == SignInMethod::Driver ? "Driver again" : "still Token",
                    state.settings.web_api_key == "PROBEKEY" ? "back" : "missing", state.settings.ui_scale);
    } catch (const std::exception& ex) {
        std::printf("ui-capture: export-everything: reading the bundle back failed: %s\n", ex.what());
    }
    std::fflush(stdout);
}

// The tour under the keyboard and the mouse: every step forward and back, the ways out of it, what
// stays blocked and what keeps working meanwhile, and how a new installation gets it.
void run_tour_probe(AppState& state, Gpu& gpu) {
    ImGuiIO& io = ImGui::GetIO();
    const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) render_frame(gpu, state);
    };
    const auto key = [&](ImGuiKey k) {
        io.AddKeyEvent(k, true);
        frames(2);
        io.AddKeyEvent(k, false);
        frames(12);
    };
    const auto click = [&](ImVec2 at) {
        io.AddMousePosEvent(at.x, at.y);
        frames(3);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frames(12);
    };
    const auto report = [&](const char* after) {
        std::printf("ui-capture: tour: %-34s step %2d, screen %d, seen %s\n", after, ui::capture_tour_step(),
                    static_cast<int>(state.current_screen), state.settings.tour_seen ? "yes" : "no");
    };
    const float y = facet::Px(20.0F);
    const auto window_buttons = [&] {
        int minimize = 0;
        int maximize = 0;
        int close = 0;
        int caption = 0;
        for (float x = 0.0F; x < io.DisplaySize.x; x += 1.0F) {
            const facet::FrameHit hit = facet::AppFrameHitTest(ImVec2(x, y));
            minimize += hit == facet::FrameHit::MinimizeButton ? 1 : 0;
            maximize += hit == facet::FrameHit::MaximizeButton ? 1 : 0;
            close += hit == facet::FrameHit::CloseButton ? 1 : 0;
            caption += hit == facet::FrameHit::Caption ? 1 : 0;
        }
        std::printf("ui-capture: tour: title bar pixels: minimize %d, maximize %d, close %d, drag area %d\n", minimize,
                    maximize, close, caption);
    };

    state.settings.tour_seen = false;
    window_buttons();
    report("welcome dialog");
    key(ImGuiKey_Enter);
    report("Enter");
    window_buttons();
    click(ImVec2(io.DisplaySize.x - facet::Px(40.0F), io.DisplaySize.y - facet::Px(40.0F)));
    report("click beside the bubble");
    click(ImVec2(facet::Px(40.0F), io.DisplaySize.y - facet::Px(24.0F)));
    report("click on Settings under the dimming");
    click(ImVec2(io.DisplaySize.x * 0.5F, y));
    report("click on the search field");
    std::printf("ui-capture: tour: a popup is open: %s\n",
                ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) ? "yes" : "no");
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    key(ImGuiKey_Comma);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    frames(2);
    report("Ctrl+comma");
    for (int i = 0; i < 3; ++i) {
        key(ImGuiKey_Enter);
        report("Enter");
    }
    io.AddKeyEvent(ImGuiMod_Shift, true);
    key(ImGuiKey_Tab);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    key(ImGuiKey_Enter);
    report("Shift+Tab, Enter (Back)");
    for (int i = 0; i < 12 && ui::capture_tour_step() >= 0; ++i) key(ImGuiKey_Enter);
    report("Enter to the end");

    state.settings.tour_seen = false;
    state.current_screen = Screen::Settings;
    ui::start_tour(state);
    frames(12);
    key(ImGuiKey_Enter);
    key(ImGuiKey_Enter);
    report("started on Settings, two steps");
    key(ImGuiKey_Escape);
    report("Escape");

    state.settings.tour_seen = false;
    ui::start_tour(state);
    frames(12);
    report("welcome dialog again");
    click(ImVec2(facet::Px(40.0F), io.DisplaySize.y * 0.5F));
    report("click beside the welcome dialog");
    key(ImGuiKey_Escape);
    report("Escape in the welcome dialog");

    // A new installation: the introduction to the translations first, then the tour, then an update.
    state.settings.tour_seen = false;
    state.settings.translations_intro_seen = false;
    state.current_screen = Screen::AddAccount;
    frames(12);
    key(ImGuiKey_Escape);
    frames(120);
    report("new installation, on Add account");
    state.current_screen = Screen::Accounts;
    int waited = 0;
    while (ui::capture_tour_step() == -2 && waited < 300) {
        frames(1);
        ++waited;
    }
    std::printf("ui-capture: tour: opened by itself on Accounts after %d frame(s)\n", waited);
    report("new installation, on Accounts");
    frames(12);
    key(ImGuiKey_Escape);
    frames(120);
    report("skipped, two seconds later");

    // The vault locks itself while the dialog is up: the tour comes back with the vault.
    state.settings.tour_seen = false;
    ui::start_tour(state);
    frames(12);
    state.unlocked = false;
    frames(4);
    report("locked in the welcome dialog");
    state.unlocked = true;
    state.current_screen = Screen::Accounts;
    frames(60);
    report("unlocked, one second later");
    key(ImGuiKey_Enter);
    report("Enter");
    const auto back_to = [&](const char* after) {
        report(after);
        state.settings.tour_seen = false;
        ui::start_tour(state);
        frames(12);
        key(ImGuiKey_Enter);
        frames(30);
    };
    // The pointer on the buttons, found where the bubble puts them on the first step.
    frames(30);
    const ImGuiWindow* card = ImGui::FindWindowByName("##tour-bubble-0");
    if (card != nullptr) {
        const float in = facet::Px(16.0F + 12.0F);
        const ImRect r = card->Rect();
        click(ImVec2(r.Max.x - in, r.Max.y - in));
        report("click on Next");
        back_to("started again");
        click(ImVec2(r.Max.x - in, r.Min.y + in));
        report("click on the X");
        back_to("started again");
        click(ImVec2(r.Min.x + in + facet::Px(8.0F), r.Max.y - in));
        report("click on Skip tour");
    }

    // Who gets it by itself, read from a settings file in the capture's own data folder.
    const std::filesystem::path file = platform::settings_path();
    std::error_code ec;
    const auto loaded = [&](const char* what) {
        AppState started;
        started.load_settings();
        std::printf("ui-capture: tour: %-34s seen %s\n", what, started.settings.tour_seen ? "yes" : "no");
    };
    std::filesystem::remove(file, ec);
    loaded("no settings file");
    {
        AppState started;
        started.load_settings();
        started.save_global_settings();
    }
    loaded("saved, closed before the tour");
    {
        AppState started;
        started.load_settings();
        started.settings.tour_seen = true;
        started.save_global_settings();
    }
    loaded("saved after the tour");
    std::ofstream(file) << R"({"theme_mode": 1, "translations_intro_seen": true})";
    loaded("file of an older version");
    std::fflush(stdout);
}

// The one-time question about automatic updates (scene update-question): who is asked, after which
// dialogs, what each answer saves, and which dialog follows.
void run_update_question_probe(AppState& state, Gpu& gpu) {
    ImGuiIO& io = ImGui::GetIO();
    const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) render_frame(gpu, state);
    };
    const auto escape = [&] {
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frames(2);
        io.AddKeyEvent(ImGuiKey_Escape, false);
        frames(40);
    };
    const auto report = [&](const char* after) {
        const ImGuiWindow* top = ImGui::GetTopMostPopupModal();
        const char* open = top != nullptr ? top->Name : "none";
        std::printf("ui-capture: question: %-40s open: %-30s asked %-3s automatic %-3s check at launch %s\n", after,
                    open, state.settings.auto_update_asked ? "yes" : "no",
                    state.settings.auto_update ? "on" : "off", state.settings.check_updates_on_launch ? "on" : "off");
    };
    // The buttons sit at the trailing end of the dialog's last row; `from_right` is where in units.
    const auto click = [&](float from_right) {
        const ImGuiWindow* top = ImGui::GetTopMostPopupModal();
        if (top == nullptr) return;
        io.AddMousePosEvent(top->Rect().Max.x - facet::Px(from_right), top->Rect().Max.y - facet::Px(34.0F));
        frames(3);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        frames(2);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        frames(40);
    };
    constexpr float kTurnOn = 50.0F;
    constexpr float kByHand = 157.0F;
    const auto ask_again = [&] {
        state.settings.auto_update = false;
        state.settings.auto_update_asked = false;
        state.update_modal_dismissed_this_session = false;
        ui::reset_shell_state();
        frames(40);
    };
    const auto know_update = [&](bool known) {
        std::lock_guard lk(state.update_mutex);
        state.update_result.reset();
        if (known) state.update_result = core::update_check::Result{"v9.9.9-demo", true};
    };

    report("an older version was updated");
    escape();
    report("Escape");
    frames(120);
    report("two seconds later");
    ask_again();
    click(kByHand);
    report("Keep updating by hand");
    state.settings.check_updates_on_launch = false;
    ask_again();
    click(kTurnOn);
    report("Turn on");
    state.settings.auto_update = false;
    ui::ask_auto_update();
    frames(40);
    report("the switch in Settings");
    escape();
    report("Escape");

    know_update(true);
    state.settings.translations_intro_seen = false;
    ask_again();
    report("translations not introduced yet");
    escape();
    report("Escape");
    click(kByHand);
    report("Keep updating by hand, update known");
    escape();
    ask_again();
    click(kTurnOn);
    report("Turn on, update known");

    know_update(false);
    ask_again();
    state.unlocked = false;
    frames(10);
    report("the vault locks meanwhile");
    state.unlocked = true;
    state.current_screen = Screen::Accounts;
    frames(40);
    report("unlocked again");

    const std::filesystem::path file = platform::settings_path();
    std::error_code ec;
    const auto loaded = [&](const char* what) {
        AppState started;
        started.load_settings();
        std::printf("ui-capture: question: %-40s will ask: %-3s automatic %s\n", what,
                    started.settings.auto_update_asked ? "no" : "yes", started.settings.auto_update ? "on" : "off");
        started.save_global_settings();
    };
    std::filesystem::remove(file, ec);
    loaded("new installation, first start");
    loaded("new installation, second start");
    std::ofstream(file) << R"({"theme_mode": 1, "tour_seen": true})";
    loaded("file of an older version");
    loaded("closed without an answer");
    std::ofstream(file) << R"({"auto_update": true, "auto_update_asked": true})";
    loaded("turned on");
    std::fflush(stdout);
}

// The theme goes into the settings too: controls show it, and the UI applies them again.
void apply_capture_look(Settings& settings, bool dark) {
    settings.theme_mode = dark ? ThemeMode::Dark : ThemeMode::Light;
    ui::theme::apply_appearance(settings, false);
}

bool write_png(const std::filesystem::path& file, const Options& opt, const std::vector<unsigned char>& pixels) {
    const std::string file_utf8 = path_utf8(file);
    return stbi_write_png(file_utf8.c_str(), opt.width, opt.height, 4, pixels.data(), opt.width * 4) != 0;
}

// `file` is where the caller writes the settled picture; the probe frames get its name with
// -f0, -f1, ... in front of the extension.
bool capture_one(Gpu& gpu, const Options& opt, const CaptureScene& scene, bool dark,
                 const std::filesystem::path& file, std::vector<unsigned char>& pixels, std::string& error,
                 std::vector<std::string>& usage_errors) {
    AppState state;
    state.load_settings();
    state.settings.language = opt.language;
    state.settings.update_translations = false;
    state.settings.translations_intro_seen = true;
    state.settings.tour_seen = true;
    state.vault_registry = load_registry();
    state.needs_vault_pick = false;
    platform::set_active_vault_id("");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // The shell keeps Facet's widget state in data_dir()/ui_state.ini, here the throwaway
    // capture folder. Each scene starts without one, so no scene sees another's state.
    {
        std::error_code ini_ec;
        std::filesystem::remove(platform::data_dir() / L"ui_state.ini", ini_ec);
    }
    ui::configure_ini_file();
    ui::reset_shell_state();
    auto_update::capture_set_status({});
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    ImGui::GetCurrentContext()->ErrorCallback = &on_imgui_usage_error;
    ImGui::GetCurrentContext()->ErrorCallbackUserData = &usage_errors;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
    io.ConfigInputTextCursorBlink = false;
    io.DisplaySize = ImVec2(static_cast<float>(opt.width), static_cast<float>(opt.height));
    io.DisplayFramebufferScale = ImVec2(1.0F, 1.0F);
    io.DeltaTime = kTimeStep;
    io.AddFocusEvent(true);
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);

    facet::SetFollowSystemMotion(false);
    facet::SetFollowSystemContrast(false);
    {
        facet::Theme theme = facet::T();
        theme.motion.reduceMotion = true;
        facet::SetTheme(theme, false);
    }
    facet::SetScaleMode(facet::ScaleMode::FollowDpi);
    facet::SetDpiScale(opt.scale);
    apply_capture_look(state.settings, dark);

    bool ok = true;
    if (!ImGui_ImplDX11_Init(gpu.device.Get(), gpu.context.Get())) {
        error = "ImGui_ImplDX11_Init failed";
        ok = false;
    }
    facet::InitDesc desc;
    desc.device = gpu.device.Get();
    desc.context = gpu.context.Get();
    if (ok && !facet::Init(desc)) {
        error = "facet::Init failed";
        ok = false;
    }
    if (ok) {
        ui::fonts::attach_fallbacks();
        if (i18n::current_language() != opt.language) ui::language::apply(state.settings);
        SAM_LOG_INFO("ui-capture: {} ({}), fonts: {}", scene.id, dark ? "dark" : "light",
                     facet::FontOriginName(facet::ActiveFontOrigin()));
        // Every scene starts without the dialogs, drawers and popovers an earlier scene opened.
        ui::kit::reset_transient_ui(state);
        g_switch_hook = nullptr;
        scene.setup(state);
        apply_capture_look(state.settings, dark);
        // The select probe settles the scene with no account selected and selects it afterwards.
        std::string selected;
        if (opt.probe == Probe::Select) std::swap(selected, state.selected_account_id);
        const int frames = std::max(2, scene.settle_frames);
        for (int f = 0; f < frames; ++f) {
            const bool last = f == frames - 1;
            if (last) {
                g_seen_items.clear();
                g_seen_texts.clear();
                g_item_labels.clear();
                g_record_items = true;
                ImGui::GetCurrentContext()->TestEngineHookItems = true;
            }
            render_frame(gpu, state);
            if (last) {
                ImGui::GetCurrentContext()->TestEngineHookItems = false;
                g_record_items = false;
                report_shared_ids(usage_errors);
                if (opt.cuts) {
                    report_cut_texts(scene.id);
                    report_tight_items(scene.id);
                }
            }
        }
        if (!read_pixels(gpu, opt, pixels)) {
            error = "reading the render target back failed";
            ok = false;
        }
        if (ok && opt.probe != Probe::None) {
            // The render target keeps its size, so a narrower display draws in its left part.
            if (opt.probe == Probe::Resize) io.DisplaySize.x = std::max(64.0F, io.DisplaySize.x - kProbeResizePixels);
            if (opt.probe == Probe::Select) state.selected_account_id = selected;
            if (opt.probe == Probe::Switch && g_switch_hook != nullptr) {
                g_switch_hook(state);
            } else if (opt.probe == Probe::Switch) {
                // The next account after the scene's own, in vault order, of the same kind (with or
                // without an authenticator), so the screen shows the same parts for another account.
                const auto& accounts = state.vault.accounts;
                const auto here = std::find_if(accounts.begin(), accounts.end(),
                                               [&](const core::Account& a) { return a.id == state.selected_account_id; });
                if (here != accounts.end()) {
                    const std::size_t start = static_cast<std::size_t>(here - accounts.begin());
                    for (std::size_t k = 1; k < accounts.size(); ++k) {
                        const core::Account& next = accounts[(start + k) % accounts.size()];
                        if (next.sda.has_value() == here->sda.has_value()) {
                            state.selected_account_id = next.id;
                            break;
                        }
                    }
                }
            }
            if (opt.probe == Probe::Tab || opt.probe == Probe::TabBack) {
                // Between Trading and Notifications: the scene's own category is the one it is named after.
                using ui::screens::SettingsCategory;
                const bool trading = std::strstr(scene.id, "trading") != nullptr;
                const SettingsCategory here = trading ? SettingsCategory::Trading : SettingsCategory::Notifications;
                const SettingsCategory other = trading ? SettingsCategory::Notifications : SettingsCategory::Trading;
                state.pending_settings_category = static_cast<int>(other);
                if (opt.probe == Probe::TabBack) {
                    for (int f = 0; f < frames; ++f) render_frame(gpu, state);
                    state.pending_settings_category = static_cast<int>(here);
                }
            }
            if (opt.probe == Probe::Cursor) {
                // The cursor the UI asks for over each window button and over the lock button,
                // found along the middle of the title bar with the app frame's own hit test.
                const float y = facet::Px(20.0F);
                const char* names[] = {"minimize", "maximize", "close"};
                const facet::FrameHit hits[] = {facet::FrameHit::MinimizeButton, facet::FrameHit::MaximizeButton,
                                                facet::FrameHit::CloseButton};
                for (int b = 0; b < 3; ++b) {
                    float first = -1.0F;
                    float last = -1.0F;
                    for (float x = 0.0F; x < io.DisplaySize.x; x += 1.0F) {
                        if (facet::AppFrameHitTest(ImVec2(x, y)) == hits[b]) {
                            if (first < 0.0F) first = x;
                            last = x;
                        }
                    }
                    if (first < 0.0F) {
                        std::printf("ui-capture: cursor %s: button not found\n", names[b]);
                        continue;
                    }
                    io.AddMousePosEvent((first + last) * 0.5F, y);
                    for (int f = 0; f < 3; ++f) render_frame(gpu, state);
                    std::printf("ui-capture: cursor over %s at x=%.0f: %d (0 arrow, 7 hand)\n", names[b],
                                (first + last) * 0.5F, static_cast<int>(ImGui::GetMouseCursor()));
                }
                std::fflush(stdout);
            }
            if (opt.probe == Probe::Unlock || opt.probe == Probe::UnlockWrong) {
                // The locked card unlocks for real, and the frames drawn while it works are counted:
                // a card that worked on this thread would draw none.
                namespace card = ui::screens::unlock::capture;
                card::unlocking(state, opt.probe == Probe::Unlock ? kDemoMasterPassword : "not-the-password");
                render_frame(gpu, state);
                card::release();
                int drawn = 0;
                const ULONGLONG began = GetTickCount64();
                while (card::working() && !state.unlocked && GetTickCount64() - began < 60000) {
                    render_frame(gpu, state);
                    ++drawn;
                }
                std::printf("ui-capture: %s: %d frame(s) drawn in %llu ms while the card worked, vault %s\n", scene.id,
                            drawn, static_cast<unsigned long long>(GetTickCount64() - began),
                            state.unlocked ? "open" : "still locked");
                std::fflush(stdout);
            }
            if (opt.probe == Probe::ExportEverything) run_export_everything_probe(state, gpu, opt);
            if (opt.probe == Probe::Export || opt.probe == Probe::ExportMaFiles) {
                run_export_probe(state, gpu, opt, opt.probe == Probe::ExportMaFiles);
            }
            if (opt.probe == Probe::Inventory) run_inventory_probe(state, opt);
            if (opt.probe == Probe::Tour) run_tour_probe(state, gpu);
            if (opt.probe == Probe::UpdateQuestion) run_update_question_probe(state, gpu);
            std::vector<unsigned char> frame;
            for (int f = 0; ok && f < kProbeFrames; ++f) {
                render_frame(gpu, state);
                std::filesystem::path name = file;
                name.replace_extension();
                name += L"-f" + std::to_wstring(f) + L".png";
                if (!read_pixels(gpu, opt, frame) || !write_png(name, opt, frame)) {
                    error = "writing a probe frame failed";
                    ok = false;
                }
            }
        }
    }

    facet::Shutdown();
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    gpu.context->ClearState();
    gpu.context->Flush();
    state.flush_pending_save();
    return ok;
}

}  // namespace

void set_switch_hook(void (*hook)(AppState& state)) { g_switch_hook = hook; }

bool register_scene(const CaptureScene& scene) {
    registered_scenes().push_back(scene);
    return true;
}

int run(const wchar_t* cmd_line) {
    (void)cmd_line;
    bind_console();
    // Scenes show a demo path where Export accounts suggests a place, not this PC's folders.
    ui::widgets::export_capture::set_documents_dir(L"C:\\Users\\Demo\\Documents");
    make_failures_non_interactive();

    Options opt;
    std::string error;
    if (!parse_options(opt, error)) return fail(error);

    const std::vector<CaptureScene> scenes = all_scenes();
    std::vector<CaptureScene> selected;
    if (opt.scene.empty()) selected = scenes;
    for (std::size_t at = 0; at < opt.scene.size();) {
        const std::size_t end = std::min(opt.scene.find(',', at), opt.scene.size());
        const std::string id = opt.scene.substr(at, end - at);
        const auto it = std::find_if(scenes.begin(), scenes.end(), [&](const CaptureScene& s) { return id == s.id; });
        if (it == scenes.end()) return fail("no scene with id '" + id + "'");
        selected.push_back(*it);
        at = end + 1;
    }
    if (selected.empty()) return fail("no scene to capture");

    std::error_code ec;
    std::filesystem::create_directories(opt.out_dir, ec);
    if (ec) return fail("cannot create " + path_utf8(opt.out_dir) + ": " + ec.message());
    // The new version starts while the old one still uses its data folder.
    const std::filesystem::path data_dir =
        opt.out_dir / (opt.probe == Probe::UpdateOld   ? L"update-old-data"
                       : opt.probe == Probe::UpdateNew ? L"update-new-data"
                                                       : L"capture-data");
    std::filesystem::remove_all(data_dir, ec);
    if (std::filesystem::exists(data_dir)) return fail("cannot clear " + path_utf8(data_dir));
    std::filesystem::create_directories(data_dir, ec);
    if (!platform::set_data_dir_override(data_dir)) return fail("the data folder was resolved too early");

    sam::log::init(platform::log_dir());
    SAM_LOG_INFO("ui-capture: data dir {}", path_utf8(data_dir));

    if (opt.probe == Probe::Update || opt.probe == Probe::UpdateOld || opt.probe == Probe::UpdateNew) {
        job_pump::start_workers(2);
        const int code = run_update_probe(opt.probe == Probe::Update      ? UpdateProbe::All
                                          : opt.probe == Probe::UpdateOld ? UpdateProbe::OldVersion
                                                                          : UpdateProbe::NewVersion,
                                          opt.out_dir);
        job_pump::stop_workers();
        sam::log::shutdown();
        return code;
    }

    http::cancel_all();
    time_aligner::use_fixed_clock(kDemoClockUnix);
    job_pump::start_workers(2);

    int exit_code = 0;
    if (!prepare_demo_data(error)) {
        exit_code = fail("seeding the demo vaults failed: " + error);
    }

    Gpu gpu;
    if (exit_code == 0 && !create_gpu(gpu, opt, error)) exit_code = fail(error);

    if (exit_code == 0) {
        ui::icons::load(gpu.device.Get());
        ui::widgets::avatar_cache::init(gpu.device.Get());
        ui::widgets::rank_image::init(gpu.device.Get());

        std::vector<unsigned char> pixels;
        int written = 0;
        for (const CaptureScene& scene : selected) {
            for (const bool dark : {false, true}) {
                if ((dark && !opt.dark) || (!dark && !opt.light)) continue;
                const std::string name = std::string(scene.id) + (dark ? "-dark" : "-light") + ".png";
                const std::filesystem::path file = opt.out_dir / std::filesystem::path(name);
                std::string scene_error;
                std::vector<std::string> usage_errors;
                const bool captured = capture_one(gpu, opt, scene, dark, file, pixels, scene_error, usage_errors);
                // The picture is still written below: these are bugs in the UI code of this
                // scene, and seeing the frame helps to find them.
                for (const std::string& usage_error : usage_errors) {
                    exit_code = fail(name + ": Dear ImGui usage error " + usage_error);
                }
                if (!captured) {
                    exit_code = fail(name + ": " + scene_error);
                    continue;
                }
                const std::string file_utf8 = path_utf8(file);
                if (!write_png(file, opt, pixels)) {
                    exit_code = fail("cannot write " + file_utf8);
                    continue;
                }
                ++written;
                std::printf("wrote %s\n", file_utf8.c_str());
                std::fflush(stdout);
                SAM_LOG_INFO("ui-capture: wrote {}", file_utf8);
            }
        }
        // Texts a screen asked for that the language file lacks: a call the script does not see, or
        // a file that is out of step.
        for (const std::string& text : i18n::take_missing()) {
            std::printf("ui-capture: no %s text: %s\n", opt.language.c_str(), text.c_str());
        }
        std::printf("ui-capture: %d file(s) written, %s\n", written, exit_code == 0 ? "ok" : "FAILED");
        std::fflush(stdout);

        ui::widgets::rank_image::shutdown();
        ui::widgets::avatar_cache::shutdown();
        ui::icons::shutdown();
    }

    job_pump::stop_workers();
    sam::log::shutdown();
    return exit_code;
}

}  // namespace sam::app::ui_capture

// Dear ImGui's item hooks (IMGUI_ENABLE_TEST_ENGINE, Debug builds): the screenshot mode records
// the items of one frame through them to find shared ids. Off unless it turned
// TestEngineHookItems on, so a Debug build used normally never calls them.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item_data) {
    using namespace sam::app::ui_capture;
    if (!g_record_items || id == 0 || ctx->CurrentWindow == nullptr) return;
    const ImGuiWindow* window = ctx->CurrentWindow;
    const ImGuiTable* table = ctx->CurrentTable;
    const bool pans = (window->Flags & ImGuiWindowFlags_HorizontalScrollbar) != 0 ||
                      (table != nullptr && (table->Flags & ImGuiTableFlags_ScrollX) != 0);
    const SeenItem seen{id, bb, window->Name, window->ClipRect, pans};
    // Display items (text, badges, skeletons) take an anonymous id on purpose and are never
    // hovered or focused as items; only what can be navigated to can conflict.
    if (item_data != nullptr &&
        (item_data->ItemFlags & (ImGuiItemFlags_AllowDuplicateId | ImGuiItemFlags_NoNav)) != 0) {
        g_seen_texts.push_back(seen);
        return;
    }
    // A window registers itself; that is not an item of its content.
    if (id == window->ID) return;
    g_seen_items.push_back(seen);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    using namespace sam::app::ui_capture;
    if (g_record_items && label != nullptr) g_item_labels[id] = label;
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) {
    return nullptr;
}

#endif  // SAM_UI_CAPTURE
