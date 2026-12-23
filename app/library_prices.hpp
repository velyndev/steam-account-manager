#pragma once

// What the games of an account are worth in the store: a cache of store prices shared by
// every account and vault (prices are public, so it is a plain JSON file in the data folder),
// and the value of one library computed from it.

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/account_store/account.hpp"
#include "core/steam_store/prices.hpp"

namespace sam::app {

// The store regions offered for prices, each with the currency its prices come in.
struct PriceRegion {
    const char* code;      // two letters, as the store takes it
    const char* label;     // "United States (USD)"
    const char* currency;  // ISO code of its prices, "USD"
};
std::span<const PriceRegion> price_regions();
// A region code from price_regions(); "US" for anything else.
std::string_view valid_price_region(std::string_view code);
// The currency of a region from price_regions(); "USD" for anything else.
std::string_view price_region_currency(std::string_view code);

struct CachedPrice {
    steam_store::PriceKind kind = steam_store::PriceKind::NoPrice;
    std::int64_t initial = 0;  // hundredths
    std::int64_t final = 0;    // hundredths
    std::string currency;
    std::int64_t fetched_unix = 0;
};

// Prices kept per region and app. Not thread-safe: the UI thread owns it, workers get copies
// of what they need.
class PriceCache {
public:
    // How long a looked-up price counts as current.
    static constexpr std::int64_t kMaxAgeSeconds = 7 * 24 * 3600;

    void load(const std::filesystem::path& file);
    // Atomic write; failures are logged and ignored (the cache is rebuilt by the next lookup).
    void save(const std::filesystem::path& file) const;

    const CachedPrice* find(std::string_view region, std::uint32_t appid) const;
    void put(std::string_view region, const steam_store::AppPrice& price, std::int64_t now_unix);
    // Of `appids`, the ones without a price newer than kMaxAgeSeconds (all of them with `force`).
    std::vector<std::uint32_t> stale(std::string_view region, std::span<const std::uint32_t> appids,
                                     std::int64_t now_unix, bool force) const;
    // The newest lookup in `region`; 0 when there was none.
    std::int64_t newest(std::string_view region) const;

private:
    std::unordered_map<std::string, std::unordered_map<std::uint32_t, CachedPrice>> by_region_;
};

// One library valued at full store price (the price before any discount, so a sale does not
// change what an account is worth).
struct LibraryValue {
    std::int64_t total = 0;  // hundredths of `currency`
    std::string currency;    // empty until a price was found
    int paid = 0;            // sold in the store: counted in total
    int free = 0;            // free to play
    int no_price = 0;        // in the store but not sold on its own, or not in the store
    int unknown = 0;         // not looked up yet
    bool known() const { return paid + free + no_price > 0; }
};
LibraryValue library_value(const core::Library& library, const PriceCache& prices, std::string_view region);

// "$1,234.56", "€49.99", "£39.99", "¥6,490", "54,900 KRW": hundredths of `currency`.
std::string format_money(std::int64_t hundredths, std::string_view currency);

}  // namespace sam::app
