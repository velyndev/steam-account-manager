#pragma once

// Steam Community Market prices of items, from the public priceoverview endpoint
// (steamcommunity.com/market/priceoverview), which needs no key and no sign-in. It answers one
// item per request and Steam limits it per IP (about 20 requests a minute is the commonly
// reported figure, HTTP 429 past it), so callers pace and cache. Amounts come back as display
// text in the asked currency ("$2.10", "1,96€", "₩ 2,795.42") and are read into hundredths.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sam::steam_market {

// Steam's number for a currency (its ECurrencyCode), for the currencies the app prices in;
// 0 when the code is not one of them.
int currency_id(std::string_view iso);

enum class PriceOutcome {
    Ok,         // priced: lowest or median is set
    NotListed,  // Steam knows no listing or sale of it (not sold on the market)
    Limited,    // HTTP 429: Steam is limiting this IP for a while
    Failed,     // another error; `error` says what
};

struct PriceAnswer {
    PriceOutcome outcome = PriceOutcome::Failed;
    std::int64_t lowest = -1;  // hundredths, the cheapest listing now; -1 when none
    std::int64_t median = -1;  // hundredths, the median sale of the last day; -1 when none
    int http_status = 0;
    std::string error;
};

// The market price of `market_hash_name` of app `appid` in currency `currency` (a value of
// currency_id). Blocks; run it on a worker thread.
PriceAnswer fetch_price(std::uint32_t appid, std::string_view market_hash_name, int currency);

// Reads a price as the market writes it into hundredths: the last '.' or ',' followed by one or
// two digits is the decimal mark, every other separator groups thousands. nullopt without digits.
std::optional<std::int64_t> parse_amount(std::string_view text);

}  // namespace sam::steam_market
