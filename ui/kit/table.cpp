#include "ui/kit/table.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

#include <imgui.h>
#include <imgui_internal.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>

#include "core/i18n/i18n.hpp"

namespace sam::ui::kit {

float column_units(const char* header, float units, std::initializer_list<const char*> cells) {
    const float arrow = facet::MeasureText(facet::TextStyle::Footnote, "").y + facet::Px(facet::T().spacing.xs);
    float widest = facet::MeasureText(facet::TextStyle::Footnote, header).x + arrow;
    for (const char* cell : cells) widest = std::max(widest, facet::MeasureText(facet::TextStyle::Body, cell).x);
    return std::max(units, std::ceil(widest / facet::Scale()));
}

void keep_main_column(std::span<facet::DataTableColumn> columns, float min_units) {
    // A cell has the table's padding at both sides and a gap to the next one.
    const float around = facet::T().spacing.md * 2.0F;
    float left = facet::AvailableWidthUnits();
    facet::DataTableColumn* main = nullptr;
    for (facet::DataTableColumn& column : columns) {
        left -= column.width + around;
        if (main == nullptr && column.width <= 0.0F) main = &column;
    }
    if (main != nullptr && left < min_units) main->width = min_units;
}

void refit_columns(const char* table_id, std::span<const facet::DataTableColumn> columns) {
    static std::unordered_map<ImGuiID, std::uint32_t> fitted;  // the i18n::generation() of each table's widths
    const ImGuiID id = ImGui::GetID(table_id);
    const auto [entry, first] = fitted.try_emplace(id, i18n::generation());
    const bool language_changed = !first && entry->second != i18n::generation();
    entry->second = i18n::generation();
    ImGuiTable* table = ImGui::TableFindByID(id);
    if (table == nullptr || table->ColumnsCount != static_cast<int>(columns.size())) return;
    for (std::size_t i = 0; i < columns.size(); ++i) {
        ImGuiTableColumn& column = table->Columns[static_cast<int>(i)];
        const bool had_none = (column.Flags & ImGuiTableColumnFlags_WidthStretch) != 0;  // in the last frame
        if (columns[i].width > 0.0F && (language_changed || had_none)) column.WidthRequest = facet::Px(columns[i].width);
    }
}

}  // namespace sam::ui::kit
