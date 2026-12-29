// The Storage units tab and the move queue: the units on the left, the open unit on the right
// with its contents or the inventory to add from, and the queue of one-at-a-time moves.

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "core/strings.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/layout.hpp"
#include "ui/screens/cs2/cs2_internal.hpp"

namespace sam::ui::screens::cs2 {

namespace {

constexpr int kUnitCapacity = 1000;  // items one CS2 storage unit holds

std::vector<const cs2_gc::DisplayItem*> search(const std::vector<cs2_gc::DisplayItem>& items, const std::string& q) {
    return filter_items(items, {.query = &q});
}

// The unit as an object: its name and, in one row of fixed height, either how full it is or
// the progress of the moves running on it, so nothing under the card moves when a batch
// starts. Failures of the last batch stay marked on their tiles; the caption says so once.
void unit_card(app::AppState& state, Cs2ScreenState& s, const cs2_gc::DisplayItem& unit) {
    (void)state;
    facet::BeginCard((unit.name + "###unit-card").c_str(), {.icon = facet::Icon("layers")});
    const bool running = batch_running(s);
    const int failed = ops_failed(s);
    if (running) {
        const int total = static_cast<int>(s.ops.size());
        const int finished = ops_finished(s);
        const std::string label = trf("Moving items: {count} of {total} done", kit::format_count(finished),
                                      kit::format_count(total)) + "###fill";
        facet::ProgressBar(label.c_str(), total > 0 ? static_cast<float>(finished) / static_cast<float>(total) : 0.0F);
    } else if (unit.item_count >= 0) {
        const std::string label = trf("{count} of {total} items, {free} free", kit::format_count(unit.item_count),
                                      kit::format_count(kUnitCapacity),
                                      kit::format_count(std::max(0, kUnitCapacity - unit.item_count))) + "###fill";
        const float frac = static_cast<float>(unit.item_count) / static_cast<float>(kUnitCapacity);
        facet::ProgressBar(label.c_str(), frac, {.tone = frac >= 0.95F ? facet::Tone::Warning : facet::Tone::Accent});
    } else {
        facet::ProgressBar(trl("Item count unknown###fill"), 0.0F);
    }
    // The caption line is always there.
    const Cs2MoveOp* current = nullptr;
    for (const Cs2MoveOp& op : s.ops)
        if (op.status == Cs2MoveOp::Status::Running) current = &op;
    if (running && current != nullptr) {
        note(trf("Moving {item}.", current->name) + " " + tr("CS2 moves one item at a time."));
    } else if (!running && failed > 0) {
        note(trn("{n} item could not be moved. Hover the marked tile to see why.",
                 "{n} items could not be moved. Hover a marked tile to see why.", failed));
        ImGui::SameLine();
        if (facet::Button(trl("Dismiss"), {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small})) {
            s.ops.clear();
            s.failed_items.clear();
        }
    } else if (running) {
        note(tr("Waiting for CS2."));
    } else if (!s.unit_loading && unit.item_count > static_cast<int>(s.unit_contents.size())) {
        note(trf("Showing {count} of {total} items. CS2 sent only part of the unit.",
                 kit::format_count(static_cast<std::int64_t>(s.unit_contents.size())),
                 kit::format_count(unit.item_count)));
    } else {
        note(unit.item_count >= kUnitCapacity * 95 / 100 ? tr("Nearly full.") : tr("CS2 moves one item at a time."));
    }
    if (running) {
        const bool queued = std::any_of(s.ops.begin(), s.ops.end(),
                                        [](const Cs2MoveOp& op) { return op.status == Cs2MoveOp::Status::Queued; });
        if (queued) {
            // Beside the note where the card has the room, else under it.
            ImGui::SameLine();
            const float width_px = facet::Px(kit::fit_width(trl("Stop after this item"), facet::ControlSize::Small));
            if (ImGui::GetContentRegionAvail().x < width_px) ImGui::NewLine();
            if (facet::Button(trl("Stop after this item"), {.variant = facet::ButtonVariant::Plain, .size = facet::ControlSize::Small}))
                cancel_queued(s);
        }
    }
    facet::EndCard();
}

// The open unit: what is in it (move out) or what can go in (store), one segmented switch
// between them, because both act on the same unit and share the action row.
void unit_detail(app::AppState& state, Cs2ScreenState& s) {
    const cs2_gc::DisplayItem* unit = find_unit(s, s.open_unit);
    if (unit == nullptr) {
        facet::EmptyState(trl("Choose a storage unit"),
                          {.message = tr("Its contents open here. Select items to move them out, or switch to the "
                                         "inventory to store items in it."),
                           .icon = facet::Icon("layers")});
        return;
    }
    unit_card(state, s, *unit);
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.sm)));
    const std::vector<const cs2_gc::DisplayItem*> contents = search(s.unit_contents, s.unit_query);
    const std::vector<const cs2_gc::DisplayItem*> inventory = search(s.snapshot.items, s.unit_query);
    // One count per unit: the one CS2 reports for the unit, which the list and the card show too.
    const int in_unit = unit->item_count >= 0 ? unit->item_count : static_cast<int>(s.unit_contents.size());
    const std::string in_label = trf("In this unit ({count})", kit::format_count(in_unit)) + "###in-unit";
    const std::string add_label =
        trf("Add from inventory ({count})", kit::format_count(static_cast<std::int64_t>(s.snapshot.items.size()))) +
        "###add";
    const facet::ChoiceItem views[] = {{.label = in_label.c_str()}, {.label = add_label.c_str()}};

    facet::BeginFlow("##unit-tools");
    if (facet::FlowNext()) (void)facet::SegmentedControl("##view", &s.unit_view, views);
    if (facet::FlowNext()) (void)facet::SearchField("##unit-search", &s.unit_query, {.placeholder = tr("Search items"), .width = 220.0F});
    facet::EndFlow();

    const bool out_view = s.unit_view == 0;
    const std::vector<const cs2_gc::DisplayItem*>& shown = out_view ? contents : inventory;
    ImGuiSelectionBasicStorage& sel = out_view ? s.unit_selection : s.add_selection;
    const std::vector<const cs2_gc::DisplayItem*> picked = selected_items(shown, sel);
    const int n = static_cast<int>(picked.size());
    const int room = unit->item_count >= 0 ? kUnitCapacity - unit->item_count : kUnitCapacity;
    const bool running = batch_running(s);

    // The action row sits above the grid so it stays in view however long the grid is: the
    // primary action first, then what is selected.
    const std::string label = (out_view ? (n > 0 ? trf("Move {count} to inventory", kit::format_count(n))
                                                 : std::string(tr("Move to inventory")))
                                        : (n > 0 ? trf("Store {count} in this unit", kit::format_count(n))
                                                 : std::string(tr("Store in this unit")))) +
                              "###move";
    ImGui::BeginDisabled(n == 0 || running || s.phase != Cs2Phase::Connected || (!out_view && n > room) ||
                         (out_view && s.unit_loading));
    if (facet::Button(label.c_str(), {.variant = facet::ButtonVariant::Primary})) {
        enqueue_moves(s, unit->id, !out_view, picked);
        sel.Clear();
        pump(state, s);
    }
    ImGui::EndDisabled();
    if (n > 0) {
        ImGui::SameLine();
        if (facet::Button(trl("Clear selection"), {.variant = facet::ButtonVariant::Plain})) sel.Clear();
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (n > 0)
        note(trf("{count} selected", kit::format_count(n)));
    else
        note(out_view ? tr("Select items to move them to the inventory") : tr("Select items to store them in this unit"));
    if (!out_view && n > room)
        note(trn("Only {n} more item fits in this unit.", "Only {n} more items fit in this unit.", room));
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));

    const bool searching = !s.unit_query.empty();
    // The grid takes the rest of the pane, but at least two rows: in a short window the pane
    // scrolls instead of squeezing the grid to a sliver.
    const float grid_h = std::max(ImGui::GetContentRegionAvail().y / facet::Px(1.0F), 290.0F);
    if (out_view) {
        const std::string unit_error = sentence(s.unit_error);
        (void)item_tiles("##unit-grid", contents,
                         {.selection = &s.unit_selection,
                          .mark = &op_mark,
                          .state = &s,
                          .data = s.unit_loading ? facet::DataState::Loading
                                                 : (s.unit_error.empty() ? facet::DataState::Ready : facet::DataState::Error),
                          .empty_text = searching ? tr("No item in this unit matches the search.") : tr("This storage unit is empty."),
                          .error_text = unit_error.empty() ? nullptr : unit_error.c_str(),
                          .height = grid_h});
    } else {
        (void)item_tiles("##add-grid", inventory,
                         {.selection = &s.add_selection,
                          .mark = &op_mark,
                          .state = &s,
                          .empty_text = searching ? tr("No inventory item matches the search.")
                                                  : tr("No inventory item can be stored."),
                          .height = grid_h});
    }
}

}  // namespace

// List and detail: the units are few and named, so a list on the left picks one, and the
// right side is the one unit being worked on. In a narrow window only one pane shows.
void draw_storage(app::AppState& state, core::Account& acct, Cs2ScreenState& s) {
    (void)acct;
    const bool loading = s.phase == Cs2Phase::Connecting || !s.has_snapshot;
    const auto& units = s.snapshot.units;
    if (!loading && units.empty()) {
        facet::EmptyState(trl("No storage units"),
                          {.message = tr("This inventory has no storage unit. Storage units are bought in CS2 and show "
                                         "up here after the next refresh."),
                           .icon = facet::Icon("layers")});
        return;
    }

    facet::BeginListDetail("##units", &s.units_detail_open, {.listWidth = 240.0F});
    if (facet::BeginListPane()) {
        (void)facet::SectionHeader(trl("Storage units"));
        std::vector<std::string> details;
        std::vector<facet::ChoiceItem> rows;
        details.reserve(units.size());
        for (const cs2_gc::DisplayItem& u : units)
            details.push_back(u.item_count >= 0 ? item_count_text(u.item_count) : std::string());
        for (std::size_t i = 0; i < units.size(); ++i) {
            const bool full = units[i].item_count >= kUnitCapacity * 95 / 100;
            rows.push_back({.label = units[i].name.c_str(),
                            .icon = full ? facet::Icon("warning") : facet::Icon{},
                            .detail = details[i].empty() ? nullptr : details[i].c_str()});
        }
        int index = -1;
        for (std::size_t i = 0; i < units.size(); ++i)
            if (units[i].id == s.open_unit) index = static_cast<int>(i);
        // As tall as the units (up to the pane), so the list ends where its rows end.
        const float row_h = ImGui::GetFrameHeightWithSpacing();
        const int fit = std::max(3, static_cast<int>(ImGui::GetContentRegionAvail().y / row_h) - 1);
        const int visible = std::clamp(static_cast<int>(units.size()), 3, fit);
        const bool locked = batch_running(s) || s.pending == Cs2Pending::LoadUnit;
        if (facet::ListBox("##unit-list", &index, rows,
                           {.visibleRows = visible,
                            .state = loading ? facet::DataState::Loading : facet::DataState::Ready,
                            .readOnly = locked}) &&
            index >= 0) {
            open_unit(s, units[static_cast<std::size_t>(index)].id);
            s.unit_view = 0;
            s.units_detail_open = true;
        }
        if (locked && batch_running(s))
            note_wrapped(tr("Units can be switched when the move finishes."));
        facet::EndListPane();
    }
    if (facet::BeginDetailPane()) {
        if (loading) {
            facet::Skeleton({.lines = 2});
            facet::Skeleton({.shape = facet::SkeletonShape::Rect, .height = 160.0F});
        } else if (facet::BeginScrollArea("##unit-scroll")) {
            unit_detail(state, s);
            facet::EndScrollArea();
        }
        facet::EndDetailPane();
    }
    facet::EndListDetail();
}

}  // namespace sam::ui::screens::cs2
