// The Inventory screen's data: reading each account's inventory of every game from Steam
// Community into the item catalog (app/item_catalog.hpp), one account after another, and the
// market prices of the items into the price cache (app/item_prices.hpp), one item after another.

#include "app/app_state.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include <unordered_map>

#include "app/app_paths.hpp"
#include "app/job_pump.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/steam_market/price_overview.hpp"
#include "core/trade/inventory.hpp"

namespace sam::app {

namespace {

std::int64_t now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Why these pauses: Steam Community answers inventory requests of one IP with HTTP 429 when they
// come faster than a few per minute, and the trade offers screen and the refreshes use the same
// IP. A page holds up to kPageSize assets; kMaxPages ends a runaway cursor. The market's price
// endpoint allows about 20 requests a minute per IP, so kPriceGap stays under that.
constexpr auto kAccountGap = std::chrono::seconds(4);
constexpr auto kPageGap = std::chrono::seconds(3);
constexpr auto kLimitedWait = std::chrono::seconds(60);
constexpr auto kPriceGap = std::chrono::milliseconds(3500);
constexpr int kPageSize = 2000;
constexpr int kMaxPages = 20;
constexpr int kSaveEvery = 10;

// The inventories read when the inventory page gives no list of games: the games most items
// come from (CS2, TF2, Dota 2 in context 2, Steam's community items in context 6).
constexpr std::pair<std::uint32_t, std::uint32_t> kFallbackInventories[] = {
    {730, 2}, {440, 2}, {570, 2}, {kSteamApp, 6}};

// Sleeps up to `total`; false when the check was stopped or the app shuts down.
bool pause(std::chrono::milliseconds total, const std::atomic<bool>& cancel) {
    constexpr auto kStep = std::chrono::milliseconds(250);
    for (auto left = total; left.count() > 0; left -= kStep) {
        if (cancel.load()) return false;
        if (!job_pump::interruptible_sleep(std::min(kStep, left))) return false;
    }
    return !cancel.load();
}

struct Outcome {
    CheckResult result = CheckResult::Failed;
    bool stopped = false;  // the check was stopped (or the app closes) before the account was read
    std::string error;
    std::vector<core::trade::InventoryItem> assets;
    std::vector<core::trade::InventoryApp> apps;  // the games the inventory page listed
    std::vector<std::uint32_t> missed_apps;       // games whose inventory could not be read
};

// Waits out one HTTP 429 (kLimitedWait) per account; a second one ends the check. False when the
// check ends here: `out` then says why.
bool limited(bool& waited, const std::string& error, const std::atomic<bool>& cancel, Outcome& out) {
    if (waited) {
        out.result = CheckResult::Limited;
        out.error = error;
        return false;
    }
    waited = true;
    if (!pause(kLimitedWait, cancel)) {
        out.stopped = true;
        return false;
    }
    return true;
}

// The account's inventory of every game: the list of games from its inventory page, then every
// page of each game's inventories, kPageGap apart, with its own web session. A game whose
// inventory fails is noted in missed_apps and the others are still read; a refused sign-in or a
// second HTTP 429 ends the account.
Outcome read_inventory(core::Account& account, const std::atomic<bool>& cancel) {
    Outcome out;
    bool waited = false;

    core::trade::InventoryAppsResult listed;
    for (;;) {
        listed = core::trade::fetch_inventory_apps(account);
        if (listed.ok || listed.http_status != 429) break;
        if (!limited(waited, listed.error, cancel, out)) return out;
    }
    if (!listed.ok && listed.needs_relogin) {
        out.result = CheckResult::SignIn;
        out.error = listed.error;
        return out;
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> inventories;
    if (listed.ok) {
        out.apps = listed.apps;
        for (const auto& app : listed.apps) {
            for (const auto& ctx : app.contexts) inventories.emplace_back(app.app_id, ctx.id);
        }
    } else {
        SAM_LOG_WARN("item catalog: no list of games for {} ({}); reading the usual ones", account.id, listed.error);
        inventories.assign(std::begin(kFallbackInventories), std::end(kFallbackInventories));
    }

    for (const auto& [app_id, context_id] : inventories) {
        std::uint64_t cursor = 0;
        for (int page = 0; page < kMaxPages;) {
            if (!pause(kPageGap, cancel)) {
                out.stopped = true;
                return out;
            }
            auto res = core::trade::fetch_inventory(account, account.steam_id_64, app_id, context_id, kPageSize, cursor);
            if (!res.ok && res.http_status == 429) {
                if (!limited(waited, res.error, cancel, out)) return out;
                continue;
            }
            if (!res.ok && res.needs_relogin) {
                out.result = CheckResult::SignIn;
                out.error = res.error;
                return out;
            }
            if (!res.ok) {
                SAM_LOG_WARN("item catalog: inventory {}/{} of {} not read: {}", app_id, context_id, account.id,
                             res.error);
                // An empty fallback inventory of a game the account never played is no failure.
                if (listed.ok) out.missed_apps.push_back(app_id);
                break;
            }
            out.assets.insert(out.assets.end(), std::make_move_iterator(res.items.begin()),
                              std::make_move_iterator(res.items.end()));
            if (!res.more || res.last_assetid == 0) break;
            cursor = res.last_assetid;
            ++page;
        }
    }
    std::sort(out.missed_apps.begin(), out.missed_apps.end());
    out.missed_apps.erase(std::unique(out.missed_apps.begin(), out.missed_apps.end()), out.missed_apps.end());
    out.result = CheckResult::Ok;
    return out;
}

bool tokens_changed(const core::Account& before, const core::Account& after) {
    return before.access_token != after.access_token || before.refresh_token != after.refresh_token ||
           before.steam_login_secure != after.steam_login_secure || before.session_id != after.session_id;
}

}  // namespace

ItemCatalog& AppState::items_catalog() {
    if (!item_catalog_loaded && unlocked) {
        item_catalog.load(item_catalog_path());
        item_catalog_loaded = true;
        // Accounts removed since the last check leave nothing behind.
        const std::size_t before = item_catalog.accounts.size();
        std::vector<std::string> ids;
        for (const core::Account& a : vault.accounts) ids.push_back(a.id);
        item_catalog.keep_only(ids);
        if (item_catalog.accounts.size() != before) item_catalog.save(item_catalog_path());
    }
    return item_catalog;
}

void AppState::check_inventories(const std::vector<std::string>& account_ids) {
    if (!unlocked || item_check.running) return;
    ItemCatalog& catalog = items_catalog();
    const std::int64_t now = now_unix();
    std::vector<core::Account> todo;
    bool marked = false;
    for (const std::string& id : account_ids) {
        const core::Account* a = find_account(id);
        if (a == nullptr || a->steam_id_64 == 0) continue;
        if (a->refresh_token.empty() && a->steam_login_secure.empty()) {
            catalog.store_failure(id, CheckResult::SignIn, en("This account has no saved sign-in."), now);
            marked = true;
            continue;
        }
        todo.push_back(*a);
    }
    if (marked) catalog.save(item_catalog_path());
    if (todo.empty()) return;

    item_check.running = true;
    item_check.done = 0;
    item_check.total = static_cast<int>(todo.size());
    item_check.current.clear();
    item_check.stopped.clear();
    item_check.cancel = std::make_shared<std::atomic<bool>>(false);
    const std::uint64_t generation = ++item_check.generation;
    auto cancel = item_check.cancel;
    SAM_LOG_INFO("item catalog: checking {} inventories", todo.size());

    job_pump::submit([this, generation, cancel, todo = std::move(todo)]() mutable {
        std::string stopped;
        int read = 0;
        for (std::size_t i = 0; i < todo.size(); ++i) {
            if (i > 0 && !pause(kAccountGap, *cancel)) break;
            core::Account& account = todo[i];
            const core::Account before = account;
            post_ui_callback([this, generation, id = account.id] {
                if (generation == item_check.generation) item_check.current = id;
            });
            Outcome outcome = read_inventory(account, *cancel);
            if (tokens_changed(before, account)) {
                // The session was renewed on the way: keep it in the vault, also when the check
                // was stopped meanwhile (a locked vault has no such account).
                post_ui_callback([this, id = account.id, rt = account.refresh_token,
                                  at = account.access_token, exp = account.access_token_expires,
                                  ls = account.steam_login_secure, sid = account.session_id] {
                    core::Account* a = unlocked ? find_account(id) : nullptr;
                    if (a == nullptr) return;
                    a->refresh_token = rt;
                    a->access_token = at;
                    a->access_token_expires = exp;
                    a->steam_login_secure = ls;
                    a->session_id = sid;
                    vault_dirty = true;
                    save_vault_if_dirty();
                });
            }
            if (outcome.stopped) break;
            if (outcome.result == CheckResult::Ok) ++read;
            if (outcome.result != CheckResult::Ok) {
                SAM_LOG_WARN("item catalog: inventory of {} not read: {}", account.id, outcome.error);
            }
            std::vector<CatalogItem> items =
                outcome.result == CheckResult::Ok ? fold_items(outcome.assets) : std::vector<CatalogItem>{};
            post_ui_callback([this, generation, id = account.id, result = outcome.result, error = outcome.error,
                              items = std::move(items), apps = std::move(outcome.apps),
                              missed = std::move(outcome.missed_apps)]() mutable {
                if (generation != item_check.generation) return;
                const std::int64_t at = now_unix();
                for (const auto& app : apps) item_catalog.store_app(app.app_id, {app.name, app.icon});
                if (result == CheckResult::Ok) {
                    item_catalog.store_items(id, std::move(items), std::move(missed), at);
                } else {
                    item_catalog.store_failure(id, result, error, at);
                }
                item_catalog.save(item_catalog_path());
                ++item_check.done;
            });
            if (outcome.result == CheckResult::Limited) {
                stopped = en("Steam is limiting inventory requests for now. Try again in a few minutes.");
                break;
            }
        }
        SAM_LOG_INFO("item catalog: {} of {} inventories read{}", read, todo.size(),
                     stopped.empty() ? std::string() : " (stopped: rate limited)");
        post_ui_callback([this, generation, stopped, read] {
            if (generation != item_check.generation) return;
            item_check.running = false;
            item_check.current.clear();
            item_check.stopped = stopped;
            item_check.finished_unix = now_unix();
            if (read > 0 && settings.library.look_up_items) price_items(false);
        });
    });
}

ItemPriceCache& AppState::market_prices() {
    if (!item_prices_loaded) {
        item_prices.load(market_prices_path());
        item_prices_loaded = true;
    }
    return item_prices;
}

std::string AppState::market_currency() const {
    return std::string(price_region_currency(valid_price_region(settings.library.region)));
}

void AppState::price_items(bool force) {
    if (!unlocked) return;
    if (item_pricing.running) {
        item_pricing.again = true;
        return;
    }
    ItemCatalog& catalog = items_catalog();
    ItemPriceCache& cache = market_prices();
    const std::string currency = market_currency();
    const int currency_id = steam_market::currency_id(currency);
    if (currency_id == 0) return;
    const std::int64_t now = now_unix();

    // Every marketable kind once, the ones held most often first, so the value fills in where
    // it counts most.
    struct Todo {
        std::uint32_t app_id;
        std::string name;
        std::uint64_t held;
    };
    std::unordered_map<std::string, Todo> kinds;
    for (const auto& [id, entry] : catalog.accounts) {
        for (const CatalogItem& item : entry.items) {
            if (item.marketable == 0) continue;
            if (!force && cache.fresh(currency, item.app_id, item.market_hash_name, now)) continue;
            Todo& t = kinds[std::to_string(item.app_id) + "/" + item.market_hash_name];
            t.app_id = item.app_id;
            t.name = item.market_hash_name;
            t.held += item.count;
        }
    }
    if (kinds.empty()) return;
    std::vector<Todo> todo;
    todo.reserve(kinds.size());
    for (auto& [key, t] : kinds) todo.push_back(std::move(t));
    std::sort(todo.begin(), todo.end(), [](const Todo& l, const Todo& r) {
        return l.held != r.held ? l.held > r.held : l.name < r.name;
    });

    item_pricing.running = true;
    item_pricing.done = 0;
    item_pricing.failed = 0;
    item_pricing.total = static_cast<int>(todo.size());
    item_pricing.stopped.clear();
    item_pricing.again = false;
    item_pricing.cancel = std::make_shared<std::atomic<bool>>(false);
    const std::uint64_t generation = ++item_pricing.generation;
    auto cancel = item_pricing.cancel;
    SAM_LOG_INFO("market prices: looking up {} items in {}", todo.size(), currency);

    job_pump::submit([this, generation, cancel, currency, currency_id, todo = std::move(todo)]() {
        std::string stopped;
        bool waited = false;
        int failed = 0;
        for (std::size_t i = 0; i < todo.size();) {
            if (i > 0 && !pause(kPriceGap, *cancel)) break;
            const Todo& t = todo[i];
            const auto answer = steam_market::fetch_price(t.app_id, t.name, currency_id);
            if (answer.outcome == steam_market::PriceOutcome::Limited) {
                if (waited || !pause(kLimitedWait, *cancel)) {
                    if (waited) stopped = en("Steam is limiting market requests for now. Try again in a few minutes.");
                    break;
                }
                waited = true;
                continue;
            }
            const bool answered = answer.outcome == steam_market::PriceOutcome::Ok ||
                                  answer.outcome == steam_market::PriceOutcome::NotListed;
            if (!answered) {
                ++failed;
                SAM_LOG_WARN("market prices: {} of app {}: {}", t.name, t.app_id, answer.error);
            }
            ItemPrice price;
            price.lowest = answer.lowest;
            price.median = answer.median;
            price.listed = answer.outcome == steam_market::PriceOutcome::Ok;
            price.fetched_unix = now_unix();
            post_ui_callback([this, generation, currency, answered, app_id = t.app_id, name = t.name, price,
                              failed] {
                if (generation != item_pricing.generation) return;
                if (answered) item_prices.put(currency, app_id, name, price);
                ++item_pricing.done;
                item_pricing.failed = failed;
                if (item_pricing.done % kSaveEvery == 0) item_prices.save(market_prices_path());
            });
            ++i;
        }
        SAM_LOG_INFO("market prices: lookup ended{}", stopped.empty() ? std::string() : " (rate limited)");
        post_ui_callback([this, generation, stopped] {
            if (generation != item_pricing.generation) return;
            item_prices.save(market_prices_path());
            item_pricing.running = false;
            item_pricing.stopped = stopped;
            item_pricing.finished_unix = now_unix();
            if (item_pricing.again && stopped.empty()) {
                item_pricing.again = false;
                price_items(false);
            }
        });
    });
}

void AppState::stop_item_pricing() {
    if (item_pricing.cancel) item_pricing.cancel->store(true);
    item_pricing.again = false;
    if (!item_pricing.running) return;
    ++item_pricing.generation;
    item_pricing.running = false;
    item_pricing.stopped.clear();
    item_pricing.finished_unix = now_unix();
    if (item_prices_loaded) item_prices.save(market_prices_path());
}

void AppState::stop_inventory_check() {
    if (item_check.cancel) item_check.cancel->store(true);
    if (!item_check.running) return;
    ++item_check.generation;
    item_check.running = false;
    item_check.current.clear();
    item_check.stopped.clear();
    item_check.finished_unix = now_unix();
}

}  // namespace sam::app
