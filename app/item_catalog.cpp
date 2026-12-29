#include "app/item_catalog.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <span>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/i18n/i18n.hpp"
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

// The names of the games most items come from, for a catalog that never saw their inventory
// page (a file written before 2.0.4).
const char* known_app_name(std::uint32_t app_id) {
    switch (app_id) {
        case 730: return "Counter-Strike 2";
        case 440: return "Team Fortress 2";
        case 570: return "Dota 2";
        case kSteamApp: return "Steam";
        case 252490: return "Rust";
        case 578080: return "PUBG: BATTLEGROUNDS";
        default: return nullptr;
    }
}

}  // namespace

void ItemCatalog::load(const std::filesystem::path& path) {
    accounts.clear();
    apps.clear();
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
            if (a.contains("missed") && a["missed"].is_array()) {
                for (const auto& app : a["missed"]) {
                    if (app.is_number_unsigned()) entry.missed_apps.push_back(app.get<std::uint32_t>());
                }
            }
            if (a.contains("items") && a["items"].is_array()) {
                // [market name, name, type, count, tradable, app, marketable, icon, color]; rows
                // written before 2.0.4 end after tradable and are CS2 items.
                for (const auto& row : a["items"]) {
                    if (!row.is_array() || row.size() < 5) continue;
                    CatalogItem item;
                    item.market_hash_name = row[0].get<std::string>();
                    item.name = row[1].get<std::string>();
                    item.type = row[2].get<std::string>();
                    item.count = row[3].get<std::uint32_t>();
                    item.tradable = row[4].get<std::uint32_t>();
                    if (row.size() >= 8) {
                        item.app_id = row[5].get<std::uint32_t>();
                        item.marketable = row[6].get<std::uint32_t>();
                        item.icon_url = row[7].get<std::string>();
                    }
                    if (row.size() >= 9) item.color = row[8].get<std::string>();
                    entry.items.push_back(std::move(item));
                }
            }
            accounts.emplace(id, std::move(entry));
        }
        if (j.contains("apps") && j["apps"].is_object()) {
            // "app id": [name, icon]
            for (const auto& [id, row] : j["apps"].items()) {
                if (!row.is_array() || row.size() < 2) continue;
                const auto app_id = static_cast<std::uint32_t>(std::strtoul(id.c_str(), nullptr, 10));
                if (app_id != 0) apps[app_id] = {row[0].get<std::string>(), row[1].get<std::string>()};
            }
        }
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("item catalog: {} could not be read: {}", path.filename().string(), ex.what());
        accounts.clear();
        apps.clear();
    }
}

bool ItemCatalog::save(const std::filesystem::path& path) const {
    json out_accounts = json::object();
    for (const auto& [id, a] : accounts) {
        json items = json::array();
        for (const CatalogItem& item : a.items) {
            items.push_back(json::array({item.market_hash_name, item.name, item.type, item.count, item.tradable,
                                         item.app_id, item.marketable, item.icon_url, item.color}));
        }
        out_accounts[id] = {{"checked", a.checked_unix},
                            {"tried", a.tried_unix},
                            {"last", result_key(a.last)},
                            {"error", a.error},
                            {"missed", a.missed_apps},
                            {"items", std::move(items)}};
    }
    json out_apps = json::object();
    for (const auto& [app_id, app] : apps) out_apps[std::to_string(app_id)] = json::array({app.name, app.icon});
    const std::string text =
        json{{"version", kFileVersion}, {"accounts", std::move(out_accounts)}, {"apps", std::move(out_apps)}}.dump();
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

void ItemCatalog::store_items(const std::string& account_id, std::vector<CatalogItem> items,
                              std::vector<std::uint32_t> missed_apps, std::int64_t now) {
    revision = next_revision();
    AccountItems& a = accounts[account_id];
    if (!missed_apps.empty()) {
        const std::unordered_set<std::uint32_t> missed(missed_apps.begin(), missed_apps.end());
        for (CatalogItem& old : a.items) {
            if (missed.count(old.app_id) != 0) items.push_back(std::move(old));
        }
        std::sort(items.begin(), items.end(), [](const CatalogItem& l, const CatalogItem& r) {
            return l.app_id != r.app_id ? l.app_id < r.app_id : l.market_hash_name < r.market_hash_name;
        });
    }
    a.items = std::move(items);
    a.missed_apps = std::move(missed_apps);
    a.checked_unix = now;
    a.tried_unix = now;
    a.last = CheckResult::Ok;
    a.error.clear();
}

void ItemCatalog::store_app(std::uint32_t app_id, CatalogApp app) {
    if (app_id == 0 || app.name.empty()) return;
    const auto it = apps.find(app_id);
    if (it != apps.end() && it->second.name == app.name && it->second.icon == app.icon) return;
    revision = next_revision();
    apps[app_id] = std::move(app);
}

std::string ItemCatalog::app_name(std::uint32_t app_id) const {
    if (const auto it = apps.find(app_id); it != apps.end() && !it->second.name.empty()) return it->second.name;
    if (const char* known = known_app_name(app_id)) return known;
    return en("App {id}", app_id);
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
        const std::string& name = !asset.market_hash_name.empty() ? asset.market_hash_name : asset.name;
        if (name.empty()) continue;
        CatalogItem& item = kinds[std::to_string(asset.app_id) + "/" + name];
        if (item.market_hash_name.empty()) {
            item.app_id = asset.app_id;
            item.market_hash_name = name;
            item.name = asset.name;
            item.type = asset.type;
            item.icon_url = asset.icon_url;
            item.color = asset.name_color;
        }
        item.count += asset.amount;
        if (asset.tradable) item.tradable += asset.amount;
        if (asset.marketable) item.marketable += asset.amount;
    }
    std::vector<CatalogItem> out;
    out.reserve(kinds.size());
    for (auto& [key, item] : kinds) out.push_back(std::move(item));
    std::sort(out.begin(), out.end(), [](const CatalogItem& a, const CatalogItem& b) {
        return a.app_id != b.app_id ? a.app_id < b.app_id : a.market_hash_name < b.market_hash_name;
    });
    return out;
}

}  // namespace sam::app
