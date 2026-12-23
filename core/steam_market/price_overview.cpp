#include "core/steam_market/price_overview.hpp"

#include <string>

#include <nlohmann/json.hpp>

#include "core/http/client.hpp"
#include "core/http/url.hpp"

namespace sam::steam_market {

namespace {

struct Currency {
    const char* iso;
    int id;
};

// The currencies of app::price_regions(), with Steam's numbers for them.
constexpr Currency kCurrencies[] = {
    {"USD", 1}, {"GBP", 2}, {"EUR", 3}, {"PLN", 6},  {"BRL", 7},  {"JPY", 8},
    {"KRW", 16}, {"CAD", 20}, {"AUD", 21}, {"CNY", 23}, {"INR", 24},
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

}  // namespace

int currency_id(std::string_view iso) {
    for (const Currency& c : kCurrencies) {
        if (iso == c.iso) return c.id;
    }
    return 0;
}

std::optional<std::int64_t> parse_amount(std::string_view text) {
    // The number is the run from the first digit to the last one; separators inside it are
    // '.', ',', spaces and the no-break spaces some locales use (UTF-8 bytes 0xC2 0xA0 and
    // 0xE2 0x80 0xAF), which never count as the decimal mark.
    std::size_t first = text.size();
    std::size_t last = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (is_digit(text[i])) {
            if (first == text.size()) first = i;
            last = i;
        }
    }
    if (first == text.size()) return std::nullopt;
    const std::string_view number = text.substr(first, last - first + 1);

    std::size_t mark = std::string_view::npos;
    for (std::size_t i = number.size(); i-- > 0;) {
        if (number[i] == '.' || number[i] == ',') {
            const std::size_t digits = number.size() - i - 1;
            bool all_digits = digits > 0;
            for (std::size_t k = i + 1; k < number.size(); ++k) all_digits = all_digits && is_digit(number[k]);
            if (all_digits && digits <= 2) mark = i;
            break;
        }
    }

    std::int64_t whole = 0;
    std::int64_t fraction = 0;
    int fraction_digits = 0;
    for (std::size_t i = 0; i < number.size(); ++i) {
        const char c = number[i];
        if (!is_digit(c)) continue;
        if (mark != std::string_view::npos && i > mark) {
            fraction = fraction * 10 + (c - '0');
            ++fraction_digits;
        } else {
            whole = whole * 10 + (c - '0');
            if (whole > 1'000'000'000'000LL) return std::nullopt;
        }
    }
    if (fraction_digits == 1) fraction *= 10;
    return whole * 100 + fraction;
}

PriceAnswer fetch_price(std::uint32_t appid, std::string_view market_hash_name, int currency) {
    PriceAnswer out;
    http::Request req;
    req.method = http::Method::Get;
    req.url = "https://steamcommunity.com/market/priceoverview/?appid=" + std::to_string(appid) +
              "&currency=" + std::to_string(currency) + "&market_hash_name=" + http::url_encode(market_hash_name);
    req.max_retries = 0;
    req.timeout_seconds = 20;
    const auto resp = http::request(req);
    out.http_status = static_cast<int>(resp.status);
    if (resp.status == 429) {
        out.outcome = PriceOutcome::Limited;
        out.error = "Steam is limiting market requests from this IP (HTTP 429)";
        return out;
    }
    // The endpoint answers an item without listings with {"success":false}, often with HTTP 500.
    try {
        const auto j = nlohmann::json::parse(resp.body);
        if (j.is_object()) {
            const bool success = j.value("success", false);
            if (j.contains("lowest_price") && j["lowest_price"].is_string()) {
                out.lowest = parse_amount(j["lowest_price"].get<std::string>()).value_or(-1);
            }
            if (j.contains("median_price") && j["median_price"].is_string()) {
                out.median = parse_amount(j["median_price"].get<std::string>()).value_or(-1);
            }
            if (out.lowest >= 0 || out.median >= 0) {
                out.outcome = PriceOutcome::Ok;
                return out;
            }
            if (!success || resp.status == 200) {
                out.outcome = PriceOutcome::NotListed;
                return out;
            }
        }
    } catch (const std::exception&) {
    }
    out.outcome = PriceOutcome::Failed;
    out.error = resp.status == 0 ? std::string("no answer from Steam") : "http " + std::to_string(resp.status);
    return out;
}

}  // namespace sam::steam_market
