#pragma once

#include "app/app_state.hpp"

namespace sam::ui::screens {

// The items of every account in every game, from the last check of each inventory, with their
// Steam Community Market value (app::ItemCatalog, app::ItemPriceCache).
void draw_inventory(app::AppState& state);

}  // namespace sam::ui::screens
