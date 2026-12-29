#include "ui/kit/page.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <imgui_internal.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>

#include "core/i18n/i18n.hpp"
#include "ui/kit/layout.hpp"

namespace sam::ui::kit {

namespace {

struct PageFrame {
    bool scroll = false;
    bool area_open = false;
};

constexpr int kMaxPageDepth = 4;
PageFrame g_pages[kMaxPageDepth];
int g_page_depth = 0;

// Units: x at the sides, y above and below.
ImVec2 page_padding() {
    const facet::Theme& t = facet::T();
    const bool compact = facet::AvailableWidthClass() == facet::WidthClass::Compact;
    const float side = compact ? t.spacing.lg : t.spacing.xxl;
    const float top = compact ? t.spacing.lg : t.spacing.xl;
    return ImVec2(side, top);
}

constexpr ImGuiWindowFlags kBodyFlags =
    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground;

}  // namespace

// Why a scroll area around a body (kit::begin_body) for a page that scrolls: the area gives
// Facet's overlay bars and smooth wheel, the body gives the padding on all four sides and a
// width that does not follow the area's scroll bar. A page that does not scroll is a child
// window of the free size, which needs neither.
void begin_page(const char* id, const PageOptions& options) {
    ImGui::PushID(id != nullptr ? id : "page");
    PageFrame frame;
    frame.scroll = options.scroll;
    const ImVec2 pad = page_padding();
    if (options.scroll) {
        frame.area_open = facet::BeginScrollArea("##page-scroll");
        begin_body({.pad_x = pad.x, .pad_y = pad.y});
    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, facet::Px(pad));
        ImGui::BeginChild("##page-body", ImVec2(0.0F, 0.0F),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, kBodyFlags);
        ImGui::PopStyleVar();
    }
    if (g_page_depth < kMaxPageDepth) g_pages[g_page_depth] = frame;
    ++g_page_depth;
}

void end_page() {
    if (g_page_depth <= 0) return;
    --g_page_depth;
    const PageFrame frame = g_page_depth < kMaxPageDepth ? g_pages[g_page_depth] : PageFrame{};
    if (frame.scroll) {
        end_body();
        if (frame.area_open) facet::EndScrollArea();
    } else {
        ImGui::EndChild();
    }
    ImGui::PopID();
}

// Why the actions are a top-aligned row placed on the title's center: every action is a control
// of one height, so aligning their tops gives them one baseline whatever their icons are and
// whatever a popover anchored to one of them does to Dear ImGui's last item, and the row sits
// on the middle of the title block. The spacer keeps the actions at the trailing edge.
//
// Whether the actions stand beside the title or under it follows from their widths: a language
// with longer words needs more room than another. The actions are measured in every frame, for the
// next one; a header without a measure (its first frame, or a new language) lays its actions out
// unseen, so they never show in the wrong place. The widest the header has been counts, not what it
// needs right now: the context line changes while something is checked, and the page under the
// header must not jump up and down with it.
namespace {
ImVec2 g_header_origin;
float g_header_title_bottom = 0.0F;
ImGuiID g_header_width_key = 0;
float g_header_text_px = 0.0F;
bool g_header_beside = false;
bool g_header_unseen = false;
}  // namespace

void begin_page_header(const char* title, const PageHeaderOptions& options) {
    g_header_origin = ImGui::GetCursorScreenPos();
    // The measure is one of the current language and scale.
    const std::uint32_t language = i18n::generation();
    const float scale = facet::Scale();
    g_header_width_key = ImHashData(&language, sizeof(language), ImGui::GetID("##page-header-width"));
    g_header_width_key = ImHashData(&scale, sizeof(scale), g_header_width_key);
    const float needed_px = ImGui::GetStateStorage()->GetFloat(g_header_width_key, -1.0F);
    g_header_unseen = needed_px < 0.0F;
    const float avail_units = facet::AvailableWidthUnits();
    // Title and context as one tight block: the context line belongs to the title.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0F));
    facet::Text(facet::TextStyle::Title1, "%s", title != nullptr ? title : "");
    if (options.context != nullptr && options.context[0] != '\0') {
        facet::StyledText(options.context, {.style = facet::TextStyle::Footnote, .secondary = true});
    }
    ImGui::PopStyleVar();
    g_header_title_bottom = ImGui::GetItemRectMax().y;
    g_header_text_px = std::max(
        facet::MeasureText(facet::TextStyle::Title1, title != nullptr ? title : "").x,
        options.context != nullptr ? facet::MeasureText(facet::TextStyle::Footnote, options.context).x : 0.0F);
    g_header_beside = needed_px <= avail_units * scale;
    if (g_header_unseen) ImGui::PushClipRect(ImVec2(0.0F, 0.0F), ImVec2(0.0F, 0.0F), false);
    if (!g_header_beside) {
        ImGui::SetCursorScreenPos(ImVec2(g_header_origin.x, g_header_title_bottom + facet::Px(facet::T().spacing.md)));
        facet::BeginStack("##page-actions", {.orientation = facet::Orientation::Horizontal,
                                             .gap = facet::Gap::Item,
                                             .align = facet::LayoutAlign::Start});
        return;
    }
    const float title_h = g_header_title_bottom - g_header_origin.y;
    const float control = facet::ControlHeight(facet::ControlSize::Inherit);
    ImGui::SetCursorScreenPos(
        ImVec2(g_header_origin.x, g_header_origin.y + std::max(0.0F, std::floor((title_h - control) * 0.5F))));
    facet::BeginStack("##page-header", {.orientation = facet::Orientation::Horizontal,
                                        .gap = facet::Gap::Item,
                                        .align = facet::LayoutAlign::Start,
                                        .width = avail_units});
    facet::StackSpacer();
    facet::BeginStack("##page-actions", {.orientation = facet::Orientation::Horizontal,
                                         .gap = facet::Gap::Item,
                                         .align = facet::LayoutAlign::Start});
}

void end_page_header() {
    facet::EndStack();
    const float actions_px = ImGui::GetItemRectSize().x;
    const float needed_px =
        actions_px > 0.0F ? g_header_text_px + facet::Px(facet::T().spacing.lg) + actions_px : 0.0F;
    ImGuiStorage* storage = ImGui::GetStateStorage();
    storage->SetFloat(g_header_width_key, std::max(needed_px, storage->GetFloat(g_header_width_key, 0.0F)));
    if (g_header_beside) facet::EndStack();
    if (g_header_unseen) ImGui::PopClipRect();
    const float bottom = std::max(g_header_title_bottom, ImGui::GetItemRectMax().y);
    ImGui::SetCursorScreenPos(ImVec2(g_header_origin.x, bottom));
    const float gap = facet::Px(facet::T().spacing.lg);
    ImGui::Dummy(ImVec2(0.0F, gap));
}

}  // namespace sam::ui::kit
