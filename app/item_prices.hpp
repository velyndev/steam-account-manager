#pragma once

// What items are worth on the Steam Community Market: a cache of market prices shared by every
// vault (prices are public, so it is a plain JSON file in the data folder), filled one item at a
// time by AppState::price_items through core/steam_market. A price counts as current for a day;
// older ones are still shown until a new lookup replaces them.

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sam::app {

struct ItemPrice {
    std::int64_t lowest = -1;  // hundredths, the cheapest listing when looked up; -1 when none
    std::int64_t median = -1;  // hundredths, the median sale of that day; -1 when none
    bool listed = true;        // false: the market knew no listing or sale of the item
    std::int64_t fetched_unix = 0;

    // The price an item is valued at: the cheapest listing, else the median sale; -1 for none.
    std::int64_t value() const { return lowest >= 0 ? lowest : median; }
};

// Prices kept per currency, item game and market name. Not thread-safe: the UI thread owns it,
// workers get copies of what they need.
class ItemPriceCache {
public:
    static constexpr std::int64_t kMaxAgeSeconds = 24 * 3600;
    // Prices older than this are dropped when the file is written, so it does not grow forever.
    static constexpr std::int64_t kKeepSeconds = 30 * 24 * 3600;

    void load(const std::filesystem::path& file);
    // Atomic write; failures are logged and ignored.
    void save(const std::filesystem::path& file) const;

    const ItemPrice* find(std::string_view currency, std::uint32_t app_id, std::string_view market_hash_name) const;
    void put(std::string_view currency, std::uint32_t app_id, std::string_view market_hash_name,
             const ItemPrice& price);
    // True when the item has a price in `currency` newer than kMaxAgeSeconds.
    bool fresh(std::string_view currency, std::uint32_t app_id, std::string_view market_hash_name,
               std::int64_t now_unix) const;

    // A new value, unique in the process, after every change.
    std::uint64_t revision = 0;

private:
    std::unordered_map<std::string, std::unordered_map<std::string, ItemPrice>> by_currency_;
};

}  // namespace sam::app
