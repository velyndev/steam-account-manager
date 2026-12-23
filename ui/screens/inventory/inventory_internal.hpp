#pragma once

// The Inventory screen's state, shared with its capture scenes.

#include <cstdint>
#include <string>

namespace sam::ui::screens::inventory {

struct InventoryState {
    int view = 0;              // 0 the items, 1 the accounts
    bool list_mode = false;    // the items as a table instead of tiles
    std::string query;
    // "*" every account, "a:<id>" one account
    std::string scope = "*";
    std::uint32_t game = 0;    // 0 every game, else the app id the lists are narrowed to
    int item_sort_column = 4;  // the Value column, highest first
    bool item_sort_descending = true;
    int account_sort_column = 0;
    bool account_sort_descending = false;
    // The item whose holders the drawer shows: its game and market name.
    bool detail_open = false;
    std::uint32_t detail_app = 0;
    std::string detail_name;
};

InventoryState& inventory_state();

}  // namespace sam::ui::screens::inventory
