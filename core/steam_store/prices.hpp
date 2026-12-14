#pragma once

// Store prices of games, from two public Steam endpoints that need no key and no sign-in:
// store.steampowered.com/api/appdetails with the price_overview filter (up to 100 apps per
// request) and IStoreBrowseService/GetItems (up to 100 apps per request), which tells a free
// game from one that is not sold on its own. Steam limits these requests per IP (about 200 in
// 5 minutes is the commonly reported figure), so callers batch, pace and cache.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sam::steam_store {

// The most apps one request of either endpoint takes.
inline constexpr std::size_t kMaxAppsPerRequest = 100;

enum class PriceKind : std::uint8_t {
    Priced = 1,      // the store sells it: initial and final are set
    Free = 2,        // free to play
    NoPrice = 3,     // in the store, but not sold on its own (only in a package, or no longer sold)
    NotInStore = 4,  // the store does not know it in this region (removed, or never listed there)
};

struct AppPrice {
    std::uint32_t appid = 0;
    PriceKind kind = PriceKind::NoPrice;
    std::int64_t initial = 0;  // hundredths of the currency (also for yen and won), before a discount
    std::int64_t final = 0;    // hundredths, the price today
    std::string currency;      // ISO code, "USD"
};

// Prices of `appids` (at most kMaxAppsPerRequest) in the store of `country` (two letters,
// "US"). Apps without a price come back NoPrice, unknown ones NotInStore; Free is never set
// here (see free_apps). nullopt when the request failed, with the reason in `error`; an HTTP
// 429 or 403 means Steam is limiting this IP.
std::optional<std::vector<AppPrice>> fetch_prices(std::span<const std::uint32_t> appids, std::string_view country,
                                                  std::string* error = nullptr);

// Which of `appids` (at most kMaxAppsPerRequest) are free to play in the store of `country`.
// nullopt when the request failed.
std::optional<std::vector<std::uint32_t>> free_apps(std::span<const std::uint32_t> appids, std::string_view country,
                                                    std::string* error = nullptr);

}  // namespace sam::steam_store
