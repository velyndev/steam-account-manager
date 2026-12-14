#include "app/app_state.hpp"

#include <algorithm>
#include <chrono>
#include <span>
#include <unordered_set>

#include "app/app_paths.hpp"
#include "app/job_pump.hpp"
#include "core/log.hpp"
#include "core/steam_store/prices.hpp"

namespace sam::app {

namespace {

std::int64_t now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Between two store requests of one lookup: Steam limits the store per IP, about 200 requests
// in 5 minutes, and the account refreshes run at the same time.
constexpr auto kRequestGap = std::chrono::milliseconds(1500);

void ensure_loaded(AppState& state) {
    if (state.prices_loaded) return;
    state.prices.load(store_prices_path());
    state.prices_loaded = true;
}

}  // namespace

const LibraryValue* AppState::library_value_of(const std::string& account_id) {
    const std::string_view region = valid_price_region(settings.library.region);
    if (library_values_region != region) {
        // The region changed (in Settings, or a Discard put it back): new values, and the
        // prices of the new region if it has none yet.
        recompute_library_values();
        look_up_library_prices(false);
    }
    const auto it = library_values.find(account_id);
    return it == library_values.end() ? nullptr : &it->second;
}

void AppState::recompute_library_values() {
    ensure_loaded(*this);
    const std::string region(valid_price_region(settings.library.region));
    library_values.clear();
    library_values_region = region;
    for (const core::Account& a : vault.accounts) {
        if (a.library.fetched_unix == 0 || a.library.games.empty()) continue;
        library_values[a.id] = library_value(a.library, prices, region);
    }
}

void AppState::look_up_library_prices(bool force) {
    if (!unlocked || (!settings.library.look_up && !force)) return;
    ensure_loaded(*this);
    if (price_lookup.running) {
        price_lookup.again = true;
        price_lookup.again_force = price_lookup.again_force || force;
        return;
    }

    const std::string region(valid_price_region(settings.library.region));
    std::vector<std::uint32_t> appids;
    std::unordered_set<std::uint32_t> seen;
    for (const core::Account& a : vault.accounts) {
        for (const core::OwnedGame& g : a.library.games) {
            if (seen.insert(g.appid).second) appids.push_back(g.appid);
        }
    }
    std::vector<std::uint32_t> todo = prices.stale(region, appids, now_unix(), force);
    if (todo.empty()) return;

    price_lookup.running = true;
    price_lookup.done = 0;
    price_lookup.total = static_cast<int>(todo.size());
    price_lookup.error.clear();
    SAM_LOG_INFO("store prices: looking up {} apps in {}", todo.size(), region);

    job_pump::submit([this, region, todo = std::move(todo)] {
        std::vector<steam_store::AppPrice> found;
        std::string error;
        for (std::size_t off = 0; off < todo.size(); off += steam_store::kMaxAppsPerRequest) {
            if (off > 0 && !job_pump::interruptible_sleep(kRequestGap)) break;
            const std::size_t n = std::min(steam_store::kMaxAppsPerRequest, todo.size() - off);
            const std::span<const std::uint32_t> chunk(todo.data() + off, n);
            auto batch = steam_store::fetch_prices(chunk, region, &error);
            if (!batch) break;

            // "No price" covers free games too; one more request tells them apart. When it
            // fails, these apps stay out of the cache so the next lookup asks again.
            std::vector<std::uint32_t> no_price;
            for (const auto& p : *batch) {
                if (p.kind == steam_store::PriceKind::NoPrice) no_price.push_back(p.appid);
            }
            bool flags_known = true;
            if (!no_price.empty()) {
                if (!job_pump::interruptible_sleep(kRequestGap)) break;
                if (auto free = steam_store::free_apps(no_price, region, &error)) {
                    const std::unordered_set<std::uint32_t> free_set(free->begin(), free->end());
                    for (auto& p : *batch) {
                        if (p.kind == steam_store::PriceKind::NoPrice && free_set.count(p.appid) != 0) {
                            p.kind = steam_store::PriceKind::Free;
                        }
                    }
                } else {
                    flags_known = false;
                }
            }
            for (auto& p : *batch) {
                if (!flags_known && p.kind == steam_store::PriceKind::NoPrice) continue;
                found.push_back(std::move(p));
            }
            post_ui_callback([this, done = static_cast<int>(off + n)] { price_lookup.done = done; });
            if (!flags_known) break;
        }
        post_ui_callback([this, region, found = std::move(found), error] {
            const std::int64_t now = now_unix();
            for (const auto& p : found) prices.put(region, p, now);
            prices.save(store_prices_path());
            price_lookup.running = false;
            price_lookup.error = error;
            price_lookup.finished_unix = now;
            SAM_LOG_INFO("store prices: {} apps stored in {}{}", found.size(), region,
                         error.empty() ? std::string() : " (stopped: " + error + ")");
            recompute_library_values();
            if (price_lookup.again) {
                const bool f = price_lookup.again_force;
                price_lookup.again = false;
                price_lookup.again_force = false;
                look_up_library_prices(f);
            }
        });
    });
}

}  // namespace sam::app
