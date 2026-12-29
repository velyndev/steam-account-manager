#include "app/library_prices.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>

#include <nlohmann/json.hpp>

#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "platform/fs.hpp"

namespace sam::app {

namespace {

constexpr PriceRegion kRegions[] = {
    {"US", N_("United States (USD)"), "USD"}, {"GB", N_("United Kingdom (GBP)"), "GBP"},
    {"DE", N_("Euro area (EUR)"), "EUR"},     {"PL", N_("Poland (PLN)"), "PLN"},
    {"CA", N_("Canada (CAD)"), "CAD"},        {"AU", N_("Australia (AUD)"), "AUD"},
    {"BR", N_("Brazil (BRL)"), "BRL"},        {"JP", N_("Japan (JPY)"), "JPY"},
    {"KR", N_("South Korea (KRW)"), "KRW"},   {"CN", N_("China (CNY)"), "CNY"},
    {"IN", N_("India (INR)"), "INR"},
};

// Thousands separators for a non-negative whole number.
std::string grouped(std::int64_t value) {
    std::string digits = std::to_string(value < 0 ? -value : value);
    std::string out;
    const int n = static_cast<int>(digits.size());
    for (int i = 0; i < n; ++i) {
        out += digits[static_cast<std::size_t>(i)];
        const int left = n - i - 1;
        if (left > 0 && left % 3 == 0) out += ',';
    }
    return out;
}

}  // namespace

std::span<const PriceRegion> price_regions() {
    return kRegions;
}

std::string_view valid_price_region(std::string_view code) {
    for (const PriceRegion& r : kRegions) {
        if (code == r.code) return r.code;
    }
    return "US";
}

std::string_view price_region_currency(std::string_view code) {
    for (const PriceRegion& r : kRegions) {
        if (code == r.code) return r.currency;
    }
    return "USD";
}

void PriceCache::load(const std::filesystem::path& file) {
    by_region_.clear();
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    try {
        const auto j = nlohmann::json::parse(in);
        if (!j.is_object() || !j.contains("regions") || !j["regions"].is_object()) return;
        for (const auto& [region, apps] : j["regions"].items()) {
            if (!apps.is_object()) continue;
            auto& dst = by_region_[region];
            for (const auto& [appid, row] : apps.items()) {
                // [kind, initial, final, currency, fetched_unix]
                if (!row.is_array() || row.size() < 5) continue;
                CachedPrice p;
                p.kind = static_cast<steam_store::PriceKind>(row[0].get<int>());
                p.initial = row[1].get<std::int64_t>();
                p.final = row[2].get<std::int64_t>();
                p.currency = row[3].get<std::string>();
                p.fetched_unix = row[4].get<std::int64_t>();
                dst[static_cast<std::uint32_t>(std::stoul(appid))] = std::move(p);
            }
        }
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("store prices: cache unreadable, starting over: {}", ex.what());
        by_region_.clear();
    }
}

void PriceCache::save(const std::filesystem::path& file) const {
    nlohmann::json regions = nlohmann::json::object();
    for (const auto& [region, apps] : by_region_) {
        nlohmann::json rows = nlohmann::json::object();
        for (const auto& [appid, p] : apps) {
            rows[std::to_string(appid)] =
                nlohmann::json::array({static_cast<int>(p.kind), p.initial, p.final, p.currency, p.fetched_unix});
        }
        regions[region] = std::move(rows);
    }
    const std::string text = nlohmann::json{{"version", 1}, {"regions", std::move(regions)}}.dump();
    try {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());
        platform::atomic_write_file(file, std::span<const std::uint8_t>(bytes, text.size()), false);
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("store prices: cache not saved: {}", ex.what());
    }
}

const CachedPrice* PriceCache::find(std::string_view region, std::uint32_t appid) const {
    const auto r = by_region_.find(std::string(region));
    if (r == by_region_.end()) return nullptr;
    const auto it = r->second.find(appid);
    return it == r->second.end() ? nullptr : &it->second;
}

void PriceCache::put(std::string_view region, const steam_store::AppPrice& price, std::int64_t now_unix) {
    CachedPrice& p = by_region_[std::string(region)][price.appid];
    p.kind = price.kind;
    p.initial = price.initial;
    p.final = price.final;
    p.currency = price.currency;
    p.fetched_unix = now_unix;
}

std::vector<std::uint32_t> PriceCache::stale(std::string_view region, std::span<const std::uint32_t> appids,
                                             std::int64_t now_unix, bool force) const {
    std::vector<std::uint32_t> out;
    for (std::uint32_t id : appids) {
        const CachedPrice* p = find(region, id);
        if (force || p == nullptr || now_unix - p->fetched_unix > kMaxAgeSeconds) out.push_back(id);
    }
    return out;
}

std::int64_t PriceCache::newest(std::string_view region) const {
    const auto r = by_region_.find(std::string(region));
    if (r == by_region_.end()) return 0;
    std::int64_t newest = 0;
    for (const auto& [appid, p] : r->second) newest = std::max(newest, p.fetched_unix);
    return newest;
}

LibraryValue library_value(const core::Library& library, const PriceCache& prices, std::string_view region) {
    LibraryValue v;
    for (const core::OwnedGame& g : library.games) {
        const CachedPrice* p = prices.find(region, g.appid);
        if (p == nullptr) {
            ++v.unknown;
            continue;
        }
        switch (p->kind) {
            case steam_store::PriceKind::Priced:
                ++v.paid;
                v.total += p->initial;
                if (v.currency.empty()) v.currency = p->currency;
                break;
            case steam_store::PriceKind::Free: ++v.free; break;
            case steam_store::PriceKind::NoPrice:
            case steam_store::PriceKind::NotInStore: ++v.no_price; break;
        }
    }
    return v;
}

std::string format_money(std::int64_t hundredths, std::string_view currency) {
    const bool negative = hundredths < 0;
    const std::int64_t abs = negative ? -hundredths : hundredths;
    const std::string sign = negative ? "-" : "";
    // Yen and won have no minor unit; Steam still counts them in hundredths.
    if (currency == "JPY") return sign + "\xC2\xA5" + grouped(abs / 100);
    if (currency == "KRW") return sign + grouped(abs / 100) + " KRW";
    char cents[4];
    std::snprintf(cents, sizeof(cents), "%02d", static_cast<int>(abs % 100));
    const std::string amount = grouped(abs / 100) + "." + cents;
    if (currency == "USD") return sign + "$" + amount;
    if (currency == "EUR") return sign + "\xE2\x82\xAC" + amount;
    if (currency == "GBP") return sign + "\xC2\xA3" + amount;
    return sign + amount + (currency.empty() ? "" : " " + std::string(currency));
}

}  // namespace sam::app
