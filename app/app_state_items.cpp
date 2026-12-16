// Find items on the CS2 screen: reading each account's CS2 inventory from Steam Community into
// the item catalog (app/item_catalog.hpp), one account after another.

#include "app/app_state.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include "app/app_paths.hpp"
#include "app/job_pump.hpp"
#include "core/log.hpp"
#include "core/trade/inventory.hpp"

namespace sam::app {

namespace {

std::int64_t now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Why these pauses: Steam Community answers inventory requests of one IP with HTTP 429 when they
// come faster than a few per minute, and the trade offers screen and the refreshes use the same
// IP. A page holds up to kPageSize assets; kMaxPages ends a runaway cursor.
constexpr auto kAccountGap = std::chrono::seconds(4);
constexpr auto kPageGap = std::chrono::seconds(3);
constexpr auto kLimitedWait = std::chrono::seconds(60);
constexpr int kPageSize = 2000;
constexpr int kMaxPages = 20;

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
};

// Every page of the account's CS2 inventory (app 730, context 2) with its own web session.
// One HTTP 429 waits kLimitedWait and asks again; a second one ends the check.
Outcome read_inventory(core::Account& account, const std::atomic<bool>& cancel) {
    Outcome out;
    std::uint64_t cursor = 0;
    bool waited = false;
    for (int page = 0; page < kMaxPages;) {
        if (page > 0 && !pause(kPageGap, cancel)) {
            out.stopped = true;
            return out;
        }
        auto res = core::trade::fetch_inventory(account, account.steam_id_64, 730, 2, kPageSize, cursor);
        if (!res.ok && res.http_status == 429) {
            if (waited) {
                out.result = CheckResult::Limited;
                out.error = res.error;
                return out;
            }
            waited = true;
            if (!pause(kLimitedWait, cancel)) {
                out.stopped = true;
                return out;
            }
            continue;
        }
        if (!res.ok) {
            out.result = res.needs_relogin ? CheckResult::SignIn : CheckResult::Failed;
            out.error = res.error;
            return out;
        }
        out.assets.insert(out.assets.end(), std::make_move_iterator(res.items.begin()),
                          std::make_move_iterator(res.items.end()));
        if (!res.more || res.last_assetid == 0) break;
        cursor = res.last_assetid;
        ++page;
    }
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
            catalog.store_failure(id, CheckResult::SignIn, "no saved sign-in", now);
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
                              items = std::move(items)]() mutable {
                if (generation != item_check.generation) return;
                const std::int64_t at = now_unix();
                if (result == CheckResult::Ok) {
                    item_catalog.store_items(id, std::move(items), at);
                } else {
                    item_catalog.store_failure(id, result, error, at);
                }
                item_catalog.save(item_catalog_path());
                ++item_check.done;
            });
            if (outcome.result == CheckResult::Limited) {
                stopped = "Steam is limiting inventory requests for now. Check again in a few minutes.";
                break;
            }
        }
        SAM_LOG_INFO("item catalog: {} of {} inventories read{}", read, todo.size(),
                     stopped.empty() ? std::string() : " (stopped: rate limited)");
        post_ui_callback([this, generation, stopped] {
            if (generation != item_check.generation) return;
            item_check.running = false;
            item_check.current.clear();
            item_check.stopped = stopped;
            item_check.finished_unix = now_unix();
        });
    });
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
