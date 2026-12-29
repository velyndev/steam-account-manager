#pragma once

// Small layout helpers the screens share: a button that keeps its own width, a bounded column and
// the padded body of a scrolling pane.

#include <span>

#include <facet/widgets/buttons.h>

namespace sam::ui::kit {

// The width in units a Facet button of `label` (its visible part, "##" and "###" honoured) needs
// at `size`, with room for a leading icon when `icon` is set. Measures with the current font
// and scale; writes nothing.
float fit_width(const char* label, facet::ControlSize size = facet::ControlSize::Inherit, bool icon = false);

// The width in units for a facet::SegmentedControl in a Facet flow, with these labels or with
// `count` icons. Without a set width the control shrinks to what is left of the line, so the flow
// never moves it to the next one.
float segments_width(std::span<const char* const> labels);
float icon_segments_width(int count);

// facet::Button that fits its label even where an item width is pushed (a settings row, a grid
// cell, a column), where a width of 0 would fill the column. options.width other than 0 is
// used as given. Returns true on activation, like facet::Button.
bool fit_button(const char* label, facet::ButtonOptions options = {});

// A column of at most `max_units` units: a child region as wide as min(available, max_units),
// centered in the available width when `centered` is set, else at the leading edge, as tall
// as its content (it never scrolls; the page around it does). Content widths (kFill, field
// defaults) follow the column. Pushes an id from `id`. Always pair with end_column, or use
// ColumnScope.
void begin_column(const char* id, float max_units, bool centered = true);
void end_column();

class [[nodiscard]] ColumnScope {
public:
    explicit ColumnScope(float max_units, bool centered = true, const char* id = "##column") {
        begin_column(id, max_units, centered);
    }
    ~ColumnScope() { end_column(); }
    ColumnScope(const ColumnScope&) = delete;
    ColumnScope& operator=(const ColumnScope&) = delete;
};

// The last row of a dialog or a flow: a status text at the start and buttons at the trailing end.
// The items submitted between begin and end are the buttons (a Facet horizontal stack: no
// ImGui::SameLine). The status (Footnote, labelSecondary; null for none) wraps in the width the
// buttons leave, so a longer language never pushes a button out of the window; with `working` a
// spinner stands before it. Pushes no id; keeps the width of the buttons in the last frame under
// `id`, per language and scale, and lays them out unseen in the first. Always pair with
// end_action_line.
void begin_action_line(const char* id, const char* status = nullptr, bool working = false);
void end_action_line();

struct BodyOptions {
    float pad_x = 0.0F;  // units at the leading and the trailing side
    float pad_y = 0.0F;  // units above and below
};

// The content of a scrolling pane (a Facet scroll area, a list-detail pane, an inspector) with
// padding on every side. It is laid out in the pane itself, not in a child window, so it is
// never a frame behind its content. Its width follows the pane's size alone, not the available
// width: a Facet scroll area keeps a gutter free beside its bar while it scrolls and lays its
// content out without the gutter in single frames, and content that filled the available width
// would reflow in such a frame and back in the next. The body keeps that gutter free in every
// frame, with pad_x beside it, so it looks the same whether the pane scrolls or not. Call it
// first in the pane. Pushes no id and keeps no state. Always pair with end_body, or use
// BodyScope.
void begin_body(const BodyOptions& options = {});
void end_body();

class [[nodiscard]] BodyScope {
public:
    explicit BodyScope(const BodyOptions& options = {}) { begin_body(options); }
    ~BodyScope() { end_body(); }
    BodyScope(const BodyScope&) = delete;
    BodyScope& operator=(const BodyScope&) = delete;
};

}  // namespace sam::ui::kit
