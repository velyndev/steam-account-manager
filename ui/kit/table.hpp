#pragma once

// Column widths of Facet data tables that hold translated texts.

#include <initializer_list>
#include <span>

#include <facet/widgets/display.h>

namespace sam::ui::kit {

// The width a column needs in units: `units`, or more when its header with the sort arrow or one
// of its fixed `cells` is longer. Header and cells are texts as drawn (tr(), not trl()).
float column_units(const char* header, float units, std::initializer_list<const char*> cells = {});

// A column without a width takes what the others leave, which is nothing in a narrow window. This
// gives the first such column of `columns` a width of `min_units` where less would be left; the
// table then scrolls sideways. Call before refit_columns.
void keep_main_column(std::span<facet::DataTableColumn> columns, float min_units);

// Dear ImGui keeps the column widths a table started with; after a change of language, or once a
// column gets a width it did not have, this gives the table with this id the widths of `columns`.
// Call right before facet::BeginDataTable, with the same id and the same columns. Columns without
// a width keep sharing the rest.
void refit_columns(const char* table_id, std::span<const facet::DataTableColumn> columns);

}  // namespace sam::ui::kit
