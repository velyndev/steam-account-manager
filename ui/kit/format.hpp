#pragma once

// Number formatting shared by every screen (brief rule 8: numbers with thousands separators).

#include <cstdint>
#include <string>

namespace sam::ui::kit {

// `value` with the thousands separator of the shown language: 11280 -> "11,280" in English,
// "11.280" in German.
std::string format_count(std::int64_t value);

}  // namespace sam::ui::kit
