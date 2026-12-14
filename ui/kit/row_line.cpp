#include "ui/kit/row_line.hpp"

#include <algorithm>

#include <imgui_internal.h>

#include <facet/core/scale.h>
#include <facet/widgets/layout.h>

namespace sam::ui::kit::detail {

namespace {

// The table whose current row the cursor is in, when the current window is that table's
// inner window (a DataTableRow cell); null elsewhere.
ImGuiTable* current_table_row() {
    ImGuiTable* table = ImGui::GetCurrentTable();
    if (table == nullptr || table->InnerWindow != ImGui::GetCurrentWindow()) return nullptr;
    if (table->CurrentColumn < 0) return nullptr;
    return table;
}

// How many lines the current id scope has opened before this one in this frame. The count is
// kept in the window storage under the scope's id, with the frame it belongs to.
int line_ordinal(ImGuiWindow* w) {
    const ImGuiID scope = w->IDStack.back();
    const ImGuiID frame_key = scope ^ 0x4C4E4652U;
    const ImGuiID count_key = scope ^ 0x4C4E434EU;
    const int frame = ImGui::GetFrameCount();
    const int count = w->StateStorage.GetInt(frame_key, -1) == frame ? w->StateStorage.GetInt(count_key, 0) : 0;
    w->StateStorage.SetInt(frame_key, frame);
    w->StateStorage.SetInt(count_key, count + 1);
    return count;
}

// The lines that are open, and whether each has opened a line inside itself.
constexpr int kMaxLineDepth = 8;
bool g_has_inner[kMaxLineDepth] = {};
int g_line_depth = 0;

}  // namespace

float current_row_height() {
    if (ImGuiTable* table = current_table_row()) return table->RowMinHeight;
    return ImGui::GetCurrentWindow()->DC.CurrLineSize.y;
}

// Why every item is a run of its own: a Facet stack places each run (the items between two
// spacers) at the center of the stack's cross size from the run's size in the last frame, while
// the items inside one run follow Dear ImGui's line layout (tops aligned, text pushed down to the
// row's baseline). One item per run, the stack as tall as the row and started at the row's top
// edge, puts every item on the row's center, whatever its height. The text offset is zeroed so
// no text item is pushed down to a baseline on top of that.
RowLine::RowLine(const char* id, float content_px, float min_line_units, facet::Gap gap) {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    saved_offset_ = w->DC.CurrLineTextBaseOffset;
    w->DC.CurrLineTextBaseOffset = 0.0F;
    float line = std::max(content_px, facet::Px(min_line_units));
    // The stack keeps its measurements under its id; table columns push no id of their own, so
    // the column keeps the cells of one row apart. On a list row it is the cell's place in the
    // order the row opens its cells in, not where the cell starts: a cell placed from a width (a
    // trailing one) starts elsewhere whenever that width or the row's width changes, and would
    // be a new stack without measurements each time.
    if (ImGuiTable* table = current_table_row()) {
        ImGui::PushID(table->CurrentColumn);
        line = std::max(line, table->RowMinHeight);
        w->DC.CursorPos.y = table->RowPosY1;
    } else {
        ImGui::PushID(line_ordinal(w));
        line = std::max(line, w->DC.CurrLineSize.y);
    }
    // A line is shown once its stack has the heights of a frame before; a line with lines
    // inside it needs two, because the inner ones stand low in their first frame and the outer
    // one measures them there. The keys are the stack's id, salted so they share nothing with
    // what else the window stores.
    ImGuiStorage* store = ImGui::GetStateStorage();
    frames_key_ = ImGui::GetID(id) ^ 0x524F574CU;
    inner_key_ = ImGui::GetID(id) ^ 0x524F5749U;
    const int frames = store->GetInt(frames_key_, 0);
    unseen_ = frames < (store->GetBool(inner_key_, false) ? 2 : 1);
    if (frames < 2) store->SetInt(frames_key_, frames + 1);
    if (g_line_depth > 0 && g_line_depth <= kMaxLineDepth) g_has_inner[g_line_depth - 1] = true;
    if (g_line_depth < kMaxLineDepth) g_has_inner[g_line_depth] = false;
    ++g_line_depth;
    if (unseen_) ImGui::PushClipRect(ImVec2(0.0F, 0.0F), ImVec2(0.0F, 0.0F), false);
    facet::BeginStack(id, {.orientation = facet::Orientation::Horizontal,
                           .gap = gap,
                           .align = facet::LayoutAlign::Center,
                           .height = line / facet::Scale()});
}

void RowLine::next() {
    ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset = 0.0F;
    facet::StackSpacer();
}

RowLine::~RowLine() {
    facet::EndStack();
    if (unseen_) ImGui::PopClipRect();
    --g_line_depth;
    if (g_line_depth >= 0 && g_line_depth < kMaxLineDepth && g_has_inner[g_line_depth]) {
        ImGui::GetStateStorage()->SetBool(inner_key_, true);
    }
    ImGui::PopID();
    ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset = saved_offset_;
}

}  // namespace sam::ui::kit::detail
