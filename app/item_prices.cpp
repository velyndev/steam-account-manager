#include "app/item_prices.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <fstream>
#include <span>

#include <nlohmann/json.hpp>

#include "core/log.hpp"
#include "platform/fs.hpp"

namespace sam::app {

namespace {

constexpr int kFileVersion = 1;

std::uint64_t next_revision() {
    static std::atomic<std::uint64_t> counter{0};
    return ++counter;
}

std::string key_of(std::uint32_t app_id, std::string_view market_hash_name) {
    std::string key = std::to_string(app_id);
    key += '/';
    key += market_hash_name;
    return key;
}

std::int64_t now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace

void ItemPriceCache::load(const std::filesystem::path& file) {
    by_currency_.clear();
    revision = next_revision();
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    try {
        const auto j = nlohmann::json::parse(in);
        if (!j.is_object() || j.value("version", 0) != kFileVersion || !j.contains("currencies") ||
            !j["currencies"].is_object()) {
            return;
        }
        for (const auto& [currency, items] : j["currencies"].items()) {
            if (!items.is_object()) continue;
            auto& dst = by_currency_[currency];
            for (const auto& [key, row] : items.items()) {
                // [lowest, median, listed, fetched_unix]
                if (!row.is_array() || row.size() < 4) continue;
                ItemPrice p;
                p.lowest = row[0].get<std::int64_t>();
                p.median = row[1].get<std::int64_t>();
                p.listed = row[2].get<bool>();
                p.fetched_unix = row[3].get<std::int64_t>();
                dst[key] = p;
            }
        }
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("market prices: {} could not be read: {}", file.filename().string(), ex.what());
        by_currency_.clear();
    }
}

void ItemPriceCache::save(const std::filesystem::path& file) const {
    const std::int64_t cutoff = now_unix() - kKeepSeconds;
    nlohmann::json currencies = nlohmann::json::object();
    for (const auto& [currency, items] : by_currency_) {
        nlohmann::json rows = nlohmann::json::object();
        for (const auto& [key, p] : items) {
            if (p.fetched_unix < cutoff) continue;
            rows[key] = nlohmann::json::array({p.lowest, p.median, p.listed, p.fetched_unix});
        }
        currencies[currency] = std::move(rows);
    }
    const std::string text = nlohmann::json{{"version", kFileVersion}, {"currencies", std::move(currencies)}}.dump();
    try {
        platform::atomic_write_file(
            file, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("market prices: {} could not be written: {}", file.filename().string(), ex.what());
    }
}

const ItemPrice* ItemPriceCache::find(std::string_view currency, std::uint32_t app_id,
                                      std::string_view market_hash_name) const {
    const auto c = by_currency_.find(std::string(currency));
    if (c == by_currency_.end()) return nullptr;
    const auto it = c->second.find(key_of(app_id, market_hash_name));
    return it == c->second.end() ? nullptr : &it->second;
}

void ItemPriceCache::put(std::string_view currency, std::uint32_t app_id, std::string_view market_hash_name,
                         const ItemPrice& price) {
    revision = next_revision();
    by_currency_[std::string(currency)][key_of(app_id, market_hash_name)] = price;
}

bool ItemPriceCache::fresh(std::string_view currency, std::uint32_t app_id, std::string_view market_hash_name,
                           std::int64_t now) const {
    const ItemPrice* p = find(currency, app_id, market_hash_name);
    return p != nullptr && now - p->fetched_unix < kMaxAgeSeconds;
}

}  // namespace sam::app
