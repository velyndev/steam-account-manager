#include "ui/fonts.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include <facet/core/text.h>
#include <facet/core/theme.h>

namespace sam::ui::fonts {

namespace {

constexpr char kFallbackPrefix[] = "sam-fallback ";

struct FallbackFace {
    const char* file;
    int face_index;
    const char* bold = nullptr;  // drawn in Semibold and Bold while the UI is in this face's language
};

constexpr FallbackFace kChinese{"msyh.ttc", 0, "msyhbd.ttc"};
constexpr FallbackFace kKorean{"malgun.ttf", 0, "malgunbd.ttf"};
constexpr FallbackFace kJapanese{"YuGothM.ttc", 0, "YuGothB.ttc"};
constexpr FallbackFace kSymbols{"seguisym.ttf", 0};
constexpr FallbackFace kMath{"cambria.ttc", 1};

// Which faces are merged, in order: the first one with a glyph draws it. Chinese, Japanese and
// Korean share code points but not letter shapes, so the UI language's own face comes first.
struct Order {
    FallbackFace faces[5];
    int count;
    int native;  // the first `native` faces belong to the UI language and use their bold file
};

Order order_for(std::string_view language) {
    if (language == "ja") return {{kJapanese, kChinese, kKorean, kSymbols, kMath}, 5, 1};
    if (language == "ko") return {{kKorean, kChinese, kSymbols, kMath}, 4, 1};
    return {{kChinese, kKorean, kSymbols, kMath}, 4, language == "zh-CN" ? 1 : 0};
}

std::string g_language = "en";

std::filesystem::path windows_font_path(const char* filename) {
    const char* win_dir = std::getenv("WINDIR");
    std::filesystem::path root = win_dir ? std::filesystem::path(win_dir) : std::filesystem::path("C:\\Windows");
    return root / "Fonts" / filename;
}

std::vector<std::uint8_t> read_font_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return {};
    const auto size = static_cast<std::streamsize>(in.tellg());
    if (size <= 0) return {};
    in.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

std::vector<std::uint8_t>& cached_font_bytes(const char* filename) {
    static std::map<std::string, std::vector<std::uint8_t>> cache;
    auto it = cache.find(filename);
    if (it == cache.end()) {
        it = cache.emplace(filename, read_font_file(windows_font_path(filename))).first;
    }
    return it->second;
}

bool has_fallbacks(const ImFont* font) {
    for (const ImFontConfig* src : font->Sources) {
        if (src != nullptr && std::strncmp(src->Name, kFallbackPrefix, sizeof(kFallbackPrefix) - 1) == 0) {
            return true;
        }
    }
    return false;
}

void merge_into(ImFontAtlas* atlas, ImFont* font, bool bold) {
    const Order order = order_for(g_language);
    for (int i = 0; i < order.count; ++i) {
        const FallbackFace& face = order.faces[i];
        const char* file = bold && i < order.native && face.bold != nullptr ? face.bold : face.file;
        std::vector<std::uint8_t>& bytes = cached_font_bytes(file);
        if (bytes.empty()) continue;
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.DstFont = font;
        cfg.FontDataOwnedByAtlas = false;
        cfg.FontNo = static_cast<ImU32>(face.face_index);
        std::snprintf(cfg.Name, sizeof(cfg.Name), "%s%s", kFallbackPrefix, file);
        atlas->AddFontFromMemoryTTF(bytes.data(), static_cast<int>(bytes.size()), 0.0F, &cfg);
    }
}

ImFont* or_default(ImFont* font) {
    if (font != nullptr || ImGui::GetCurrentContext() == nullptr) return font;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.FontDefault != nullptr) return io.FontDefault;
    return io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr;
}

}  // namespace

void attach_fallbacks() {
    if (ImGui::GetCurrentContext() == nullptr) return;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (atlas == nullptr || atlas->Locked) return;
    for (const facet::FontWeight weight :
         {facet::FontWeight::Regular, facet::FontWeight::Semibold, facet::FontWeight::Bold}) {
        for (const bool display : {false, true}) {
            ImFont* font = facet::WeightFont(weight, display);
            if (font != nullptr && !has_fallbacks(font)) merge_into(atlas, font, weight != facet::FontWeight::Regular);
        }
    }
}

void set_language(std::string_view code) {
    const auto native = [](std::string_view c) { return c == "ja" || c == "ko" || c == "zh-CN" ? c : std::string_view(); };
    const bool same = native(code) == native(g_language);
    g_language = code;
    if (same || ImGui::GetCurrentContext() == nullptr) return;
    facet::SetFontSet({});  // the same system fonts again, without the faces merged into them
    attach_fallbacks();
}

ImFont* badge() { return or_default(facet::WeightFont(facet::FontWeight::Bold)); }

}  // namespace sam::ui::fonts
