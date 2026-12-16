#include "app/item_catalog.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <fstream>
#include <iterator>
#include <span>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/log.hpp"
#include "platform/fs.hpp"

namespace sam::app {

namespace {

using json = nlohmann::json;

constexpr int kFileVersion = 1;

// Unique in the process, so a view never mistakes one catalog for another (a vault opened
// again, a capture scene's new state) that happens to have changed as often.
std::uint64_t next_revision() {
    static std::atomic<std::uint64_t> counter{0};
    return ++counter;
}

const char* result_key(CheckResult r) {
    switch (r) {
        case CheckResult::Ok: return "ok";
        case CheckResult::Failed: return "failed";
        case CheckResult::SignIn: return "sign-in";
        case CheckResult::Limited: return "limited";
        case CheckResult::None: break;
    }
    return "none";
}

CheckResult result_of(const std::string& key) {
    if (key == "ok") return CheckResult::Ok;
    if (key == "failed") return CheckResult::Failed;
    if (key == "sign-in") return CheckResult::SignIn;
    if (key == "limited") return CheckResult::Limited;
    return CheckResult::None;
}

}  // namespace

void ItemCatalog::load(const std::filesystem::path& path) {
    accounts.clear();
    revision = next_revision();
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    try {
        const json j = json::parse(in);
        if (j.value("version", 0) != kFileVersion || !j.contains("accounts") || !j["accounts"].is_object()) return;
        for (const auto& [id, a] : j["accounts"].items()) {
            AccountItems entry;
            entry.checked_unix = a.value("checked", std::int64_t{0});
            entry.tried_unix = a.value("tried", std::int64_t{0});
            entry.last = result_of(a.value("last", std::string()));
            entry.error = a.value("error", std::string());
            if (a.contains("items") && a["items"].is_array()) {
                // [market name, name, type, count, tradable]
                for (const auto& row : a["items"]) {
                    if (!row.is_array() || row.size() < 5) continue;
                    CatalogItem item;
                    item.market_hash_name = row[0].get<std::string>();
                    item.name = row[1].get<std::string>();
                    item.type = row[2].get<std::string>();
                    item.count = row[3].get<std::uint32_t>();
                    item.tradable = row[4].get<std::uint32_t>();
                    entry.items.push_back(std::move(item));
                }
            }
            accounts.emplace(id, std::move(entry));
        }
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("item catalog: {} could not be read: {}", path.filename().string(), ex.what());
        accounts.clear();
    }
}

bool ItemCatalog::save(const std::filesystem::path& path) const {
    json out_accounts = json::object();
    for (const auto& [id, a] : accounts) {
        json items = json::array();
        for (const CatalogItem& item : a.items) {
            items.push_back(json::array({item.market_hash_name, item.name, item.type, item.count, item.tradable}));
        }
        out_accounts[id] = {{"checked", a.checked_unix},
                            {"tried", a.tried_unix},
                            {"last", result_key(a.last)},
                            {"error", a.error},
                            {"items", std::move(items)}};
    }
    const std::string text = json{{"version", kFileVersion}, {"accounts", std::move(out_accounts)}}.dump();
    try {
        platform::atomic_write_file(
            path, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
        return true;
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("item catalog: {} could not be written: {}", path.filename().string(), ex.what());
        return false;
    }
}

const AccountItems* ItemCatalog::find(const std::string& account_id) const {
    const auto it = accounts.find(account_id);
    return it == accounts.end() ? nullptr : &it->second;
}

void ItemCatalog::store_items(const std::string& account_id, std::vector<CatalogItem> items, std::int64_t now) {
    revision = next_revision();
    AccountItems& a = accounts[account_id];
    a.items = std::move(items);
    a.checked_unix = now;
    a.tried_unix = now;
    a.last = CheckResult::Ok;
    a.error.clear();
}

void ItemCatalog::store_failure(const std::string& account_id, CheckResult result, std::string error,
                                std::int64_t now) {
    revision = next_revision();
    AccountItems& a = accounts[account_id];
    a.tried_unix = now;
    a.last = result;
    a.error = std::move(error);
}

void ItemCatalog::keep_only(const std::vector<std::string>& ids) {
    revision = next_revision();
    const std::unordered_set<std::string> keep(ids.begin(), ids.end());
    std::erase_if(accounts, [&keep](const auto& entry) { return keep.count(entry.first) == 0; });
}

std::vector<CatalogItem> fold_items(const std::vector<core::trade::InventoryItem>& assets) {
    std::unordered_map<std::string, CatalogItem> kinds;
    for (const core::trade::InventoryItem& asset : assets) {
        const std::string& key = !asset.market_hash_name.empty() ? asset.market_hash_name : asset.name;
        if (key.empty()) continue;
        CatalogItem& item = kinds[key];
        if (item.market_hash_name.empty()) {
            item.market_hash_name = key;
            item.name = asset.name;
            item.type = asset.type;
        }
        item.count += asset.amount;
        if (asset.tradable) item.tradable += asset.amount;
    }
    std::vector<CatalogItem> out;
    out.reserve(kinds.size());
    for (auto& [key, item] : kinds) out.push_back(std::move(item));
    std::sort(out.begin(), out.end(),
              [](const CatalogItem& a, const CatalogItem& b) { return a.market_hash_name < b.market_hash_name; });
    return out;
}

}  // namespace sam::app
