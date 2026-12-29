#include "ui/kit/format.hpp"

#include "core/i18n/i18n.hpp"

namespace sam::ui::kit {

std::string format_count(std::int64_t value) {
    return i18n::format_number(value);
}

}  // namespace sam::ui::kit
