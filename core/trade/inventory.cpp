#include "core/trade/inventory.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "core/http/client.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/steam_login/web_session.hpp"

namespace sam::core::trade {

namespace {

using json = nlohmann::json;

const json& field(const json& j, const char* key) {
    static const json kNull;
    const auto it = j.find(key);
    return it != j.end() ? *it : kNull;
}

std::uint64_t to_u64(const json& j) {
    if (j.is_string()) {
        try { return std::stoull(j.get<std::string>()); } catch (...) { return 0; }
    }
    if (j.is_number_unsigned()) return j.get<std::uint64_t>();
    if (j.is_number_integer())  return static_cast<std::uint64_t>(j.get<std::int64_t>());
    return 0;
}

bool truthy(const json& j) {
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number())  return j.get<int>() != 0;
    if (j.is_string())  return j.get<std::string>() == "1";
    return false;
}

std::string key3(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    return std::to_string(a) + "_" + std::to_string(b) + "_" + std::to_string(c);
}

// The JSON value that starts at `pos` ('{' or '['), up to its matching bracket; strings may hold
// brackets. Empty when it does not close.
std::string_view json_value_at(std::string_view s, std::size_t pos) {
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (std::size_t i = pos; i < s.size(); ++i) {
        const char c = s[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (--depth == 0) return s.substr(pos, i - pos + 1);
        }
    }
    return {};
}

}  // namespace

InventoryAppsResult parse_inventory_apps(const std::string& html) {
    InventoryAppsResult out;
    const std::string_view page(html);
    const std::size_t name = page.find("g_rgAppContextData");
    if (name == std::string_view::npos) {
        out.error = en("Steam's inventory page has no list of games.");
        return out;
    }
    std::size_t pos = page.find('=', name);
    while (pos != std::string_view::npos && pos + 1 < page.size() && page[pos + 1] == ' ') ++pos;
    if (pos == std::string_view::npos || pos + 1 >= page.size()) {
        out.error = en("The list of games on Steam's inventory page is cut off.");
        return out;
    }
    const std::string_view value = json_value_at(page, pos + 1);
    if (value.empty()) {
        out.error = en("The list of games on Steam's inventory page is cut off.");
        return out;
    }
    try {
        const json j = json::parse(value);
        // An account without items gets an empty array.
        if (j.is_object()) {
            for (const auto& [key, app] : j.items()) {
                if (!app.is_object()) continue;
                InventoryApp entry;
                entry.app_id = static_cast<std::uint32_t>(to_u64(field(app, "appid")));
                if (entry.app_id == 0) entry.app_id = static_cast<std::uint32_t>(to_u64(json(key)));
                entry.name = app.value("name", "");
                entry.icon = app.value("icon", "");
                const json& contexts = field(app, "rgContexts");
                if (contexts.is_object()) {
                    for (const auto& [ckey, ctx] : contexts.items()) {
                        if (!ctx.is_object()) continue;
                        InventoryContext c;
                        c.id = static_cast<std::uint32_t>(to_u64(field(ctx, "id")));
                        if (c.id == 0) c.id = static_cast<std::uint32_t>(to_u64(json(ckey)));
                        c.name = ctx.value("name", "");
                        c.asset_count = static_cast<std::uint32_t>(to_u64(field(ctx, "asset_count")));
                        if (c.id != 0 && c.asset_count > 0) entry.contexts.push_back(std::move(c));
                    }
                }
                if (entry.app_id != 0 && !entry.contexts.empty()) out.apps.push_back(std::move(entry));
            }
        }
        out.ok = true;
    } catch (const std::exception& ex) {
        out.error = en("Steam sent an unexpected response: {error}", ex.what());
    }
    return out;
}

InventoryAppsResult fetch_inventory_apps(core::Account& a) {
    http::ScopedProxy proxy_guard(std::string(a.proxy.data(), a.proxy.size()));
    InventoryAppsResult out;
    if (!steam_login::ensure_web_session(a)) {
        out.error = en("The session expired. Refresh or sign in to this account again.");
        out.needs_relogin = true;
        return out;
    }

    http::Request req;
    req.method = http::Method::Get;
    req.url = "https://steamcommunity.com/profiles/" + std::to_string(a.steam_id_64) + "/inventory/";
    req.max_retries = 1;
    req.timeout_seconds = 25;
    req.cookies.push_back({"steamLoginSecure", steam_login::web_login_secure_cookie(a), "steamcommunity.com", "/",
                           true, true});
    req.cookies.push_back({"sessionid", a.session_id, "steamcommunity.com", "/", true, true});

    const auto resp = http::request(req);
    out.http_status = static_cast<int>(resp.status);
    if (resp.status == 401 || resp.status == 403) {
        out.error = en("Steam answered with HTTP {status}.", resp.status);
        out.needs_relogin = true;
        return out;
    }
    if (resp.status == 429) {
        out.error = en("Steam is limiting requests from this PC (HTTP 429).");
        return out;
    }
    if (resp.status != 200) {
        out.error = resp.status == 0 ? en("Steam did not answer.") : en("Steam answered with HTTP {status}.", resp.status);
        return out;
    }
    InventoryAppsResult parsed = parse_inventory_apps(resp.body);
    parsed.http_status = out.http_status;
    // A page for a visitor who is not signed in says so with g_steamID = false.
    if (!parsed.ok && resp.body.find("g_steamID = false") != std::string::npos) {
        parsed.error = en("Steam Community did not accept the saved sign-in.");
        parsed.needs_relogin = true;
    }
    if (!parsed.ok) SAM_LOG_WARN("fetch_inventory_apps: {}", parsed.error);
    return parsed;
}

InventoryFetchResult fetch_inventory(core::Account& a, std::uint64_t owner_steam_id_64,
                                     std::uint32_t app_id, std::uint32_t context_id,
                                     int count, std::uint64_t start_assetid) {
    http::ScopedProxy proxy_guard(std::string(a.proxy.data(), a.proxy.size()));
    InventoryFetchResult out;

    if (!steam_login::ensure_web_session(a)) {
        out.error = en("The session expired. Refresh or sign in to this account again.");
        out.needs_relogin = true;
        return out;
    }

    std::string url = "https://steamcommunity.com/inventory/" +
                      std::to_string(owner_steam_id_64) + "/" +
                      std::to_string(app_id) + "/" + std::to_string(context_id) +
                      "?l=english&count=" + std::to_string(count);
    if (start_assetid != 0) url += "&start_assetid=" + std::to_string(start_assetid);

    http::Request req;
    req.method = http::Method::Get;
    req.url = url;
    req.max_retries = 1;
    req.headers["Referer"] = "https://steamcommunity.com/profiles/" +
                             std::to_string(owner_steam_id_64) + "/inventory";
    req.cookies.push_back({"steamLoginSecure", steam_login::web_login_secure_cookie(a),
                           "steamcommunity.com", "/", true, true});
    req.cookies.push_back({"sessionid", a.session_id,
                           "steamcommunity.com", "/", true, true});

    const auto resp = http::request(req);
    out.http_status = static_cast<int>(resp.status);
    if (resp.status == 401 || resp.status == 403) {
        out.error = en("Steam answered with HTTP {status}.", resp.status);
        out.needs_relogin = true;
        return out;
    }
    if (resp.status == 429) {
        out.error = en("Steam is limiting requests from this PC (HTTP 429).");
        return out;
    }
    if (resp.status != 200) {
        out.error = en("Steam answered with HTTP {status}.", resp.status);
        return out;
    }

    try {
        const auto j = json::parse(resp.body);
        const json& assets = field(j, "assets");
        const json& descriptions = field(j, "descriptions");
        if (!assets.is_array() || assets.empty() || !descriptions.is_array()) {

            out.ok = truthy(field(j, "success")) ||
                     field(j, "total_inventory_count").is_number();
            if (!out.ok) out.error = en("Steam did not return the inventory. It may be private.");
            return out;
        }

        std::unordered_map<std::string, const json*> descs;
        for (const auto& d : descriptions) {
            descs.emplace(key3(to_u64(field(d, "appid")),
                               to_u64(field(d, "classid")),
                               to_u64(field(d, "instanceid"))),
                          &d);
        }

        for (const auto& as : assets) {
            InventoryItem it;
            it.app_id      = static_cast<std::uint32_t>(to_u64(field(as, "appid")));
            it.context_id  = static_cast<std::uint32_t>(to_u64(field(as, "contextid")));
            it.asset_id    = to_u64(field(as, "assetid"));
            it.class_id    = to_u64(field(as, "classid"));
            it.instance_id = to_u64(field(as, "instanceid"));
            it.amount      = static_cast<std::uint32_t>(to_u64(field(as, "amount")));
            if (it.amount == 0) it.amount = 1;
            if (const auto d = descs.find(key3(it.app_id, it.class_id, it.instance_id));
                d != descs.end()) {
                const json& dj = *d->second;
                it.market_hash_name = dj.value("market_hash_name", "");
                it.name             = dj.value("name", "");
                it.type             = dj.value("type", "");
                it.icon_url         = dj.value("icon_url", "");
                it.name_color       = dj.value("name_color", "");
                it.tradable         = truthy(field(dj, "tradable"));
                it.marketable       = truthy(field(dj, "marketable"));
            }
            out.items.push_back(std::move(it));
        }
        out.more = truthy(field(j, "more_items"));
        out.last_assetid = to_u64(field(j, "last_assetid"));
        out.ok = true;
    } catch (const std::exception& ex) {
        out.error = en("Steam sent an unexpected response: {error}", ex.what());
        SAM_LOG_WARN("fetch_inventory: parse failed: {}", ex.what());
    }
    return out;
}

}  // namespace sam::core::trade
