#include "ui/kit/layout.hpp"

#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>

namespace sam::ui::kit {

float fit_width(const char* label, facet::ControlSize size, bool icon) {
    if (label == nullptr) label = "";
    const char* end = label;
    while (*end != 0 && !(end[0] == '#' && end[1] == '#')) ++end;
    const facet::ControlSize resolved = facet::ResolveControlSize(size);
    const facet::TextStyle style = facet::ControlTextStyle(resolved);
    const float unit = facet::Px(1.0F);
    const float text = facet::MeasureText(style, label, end).x / unit;
    const auto& sp = facet::T().spacing;
    const float pad = resolved == facet::ControlSize::Small ? sp.sm : (resolved == facet::ControlSize::Large ? sp.lg : sp.md);
    const float icon_units = icon ? facet::MeasureText(style, "M").y / unit + sp.sm : 0.0F;
    return std::ceil(text + pad * 2.0F + icon_units + 1.0F);
}

bool fit_button(const char* label, facet::ButtonOptions options) {
    if (options.width == 0.0F) options.width = fit_width(label, options.size, options.icon.IsValid());
    return facet::Button(label, options);
}

void begin_column(const char* id, float max_units, bool centered) {
    const float avail = facet::AvailableWidthUnits();
    const float width = std::max(1.0F, std::min(avail, max_units));
    if (centered && avail > width) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + facet::Px((avail - width) * 0.5F));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
    ImGui::BeginChild(id != nullptr ? id : "##column", ImVec2(facet::Px(width), 0.0F),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
}

void end_column() {
    ImGui::EndChild();
}

namespace {

struct BodyFrame {
    ImGuiWindow* window = nullptr;
    float work_max = 0.0F;
    float parent_work_max = 0.0F;
    float content_max = 0.0F;
    float indent = 0.0F;
    float pad_y = 0.0F;
};

constexpr int kMaxBodyDepth = 4;
BodyFrame g_bodies[kMaxBodyDepth];
int g_body_depth = 0;

}  // namespace

// Why the window's layout edges are written directly: Dear ImGui has no call that moves the
// trailing edge of the layout, only child windows and tables do it, and both size themselves
// from the frame before. Facet's scroll area moves the same three edges for its gutter.
void begin_body(const BodyOptions& options) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    BodyFrame frame;
    frame.window = w;
    frame.work_max = w->WorkRect.Max.x;
    frame.parent_work_max = w->ParentWorkRect.Max.x;
    frame.content_max = w->ContentRegionRect.Max.x;
    frame.indent = std::round(facet::Px(options.pad_x));
    frame.pad_y = std::round(facet::Px(options.pad_y));

    // The pane's trailing content edge as Dear ImGui sets it at Begin, before any gutter, and the
    // gutter of a Facet scroll area (facet::BeginScrollArea): the bar's inset, its hovered width
    // and the gap to the content, less the padding the pane already has.
    const facet::ScrollTokens& bar = facet::T().scroll;
    const float edge = w->ContentRegionRect.Min.x + w->Size.x - w->WindowPadding.x * 2.0F - w->DecoOuterSizeX1 -
                       w->DecoOuterSizeX2;
    const float gutter = std::round(facet::Px(bar.barInset) + facet::Px(bar.barThicknessHover) + facet::Px(bar.barGap)) -
                         w->WindowPadding.x;
    const float right = std::floor(edge - std::max(0.0F, std::round(gutter)) - frame.indent);
    w->WorkRect.Max.x = right;
    w->ParentWorkRect.Max.x = right;
    w->ContentRegionRect.Max.x = right;

    if (frame.indent > 0.0F) ImGui::Indent(frame.indent);
    if (frame.pad_y > 0.0F) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + frame.pad_y);
    if (g_body_depth < kMaxBodyDepth) g_bodies[g_body_depth] = frame;
    ++g_body_depth;
}

void end_body() {
    if (g_body_depth <= 0) return;
    --g_body_depth;
    const BodyFrame frame = g_body_depth < kMaxBodyDepth ? g_bodies[g_body_depth] : BodyFrame{};
    // The cursor already stands one item spacing under the last item.
    if (frame.pad_y > 0.0F) {
        ImGui::Dummy(ImVec2(0.0F, std::max(0.0F, frame.pad_y - ImGui::GetStyle().ItemSpacing.y)));
    }
    if (frame.indent > 0.0F) ImGui::Unindent(frame.indent);
    if (frame.window != nullptr) {
        frame.window->WorkRect.Max.x = frame.work_max;
        frame.window->ParentWorkRect.Max.x = frame.parent_work_max;
        frame.window->ContentRegionRect.Max.x = frame.content_max;
    }
}

}  // namespace sam::ui::kit
