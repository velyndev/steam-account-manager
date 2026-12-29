#include "core/steam_store/prices.hpp"

#include <nlohmann/json.hpp>

#include "core/http/client.hpp"
#include "core/http/url.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"

namespace sam::steam_store {

namespace {

std::string join_appids(std::span<const std::uint32_t> appids) {
    std::string out;
    for (std::uint32_t id : appids) {
        if (!out.empty()) out += ',';
        out += std::to_string(id);
    }
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return out;
}

void set_error(std::string* error, std::string text) {
    if (error != nullptr) *error = std::move(text);
}

std::optional<std::string> get(const std::string& url, const char* what, std::string* error) {
    http::Request req;
    req.url = url;
    req.timeout_seconds = 20;
    req.max_retries = 1;
    const auto resp = http::request(req);
    if (resp.transport_error) {
        SAM_LOG_WARN("store {}: {}", what, resp.error_message);
        set_error(error, en("Steam could not be reached. Check the network connection."));
        return std::nullopt;
    }
    if (resp.status != 200) {
        SAM_LOG_WARN("store {}: HTTP {}", what, resp.status);
        set_error(error, resp.status == 429 || resp.status == 403
                             ? en("Steam is limiting store requests from this PC (HTTP {status}).", resp.status)
                             : en("Steam answered with HTTP {status}.", resp.status));
        return std::nullopt;
    }
    return resp.body;
}

std::int64_t json_int(const nlohmann::json& j) {
    if (j.is_number_integer()) return j.get<std::int64_t>();
    if (j.is_string()) {
        try {
            return std::stoll(j.get<std::string>());
        } catch (...) {
        }
    }
    return 0;
}

}  // namespace

std::optional<std::vector<AppPrice>> fetch_prices(std::span<const std::uint32_t> appids, std::string_view country,
                                                  std::string* error) {
    std::vector<AppPrice> out;
    if (appids.empty()) return out;
    if (appids.size() > kMaxAppsPerRequest) appids = appids.first(kMaxAppsPerRequest);

    const std::string url = http::build_url("https://store.steampowered.com/api/appdetails",
                                            {{"appids", join_appids(appids)},
                                             {"cc", lower(country)},
                                             {"filters", "price_overview"}});
    const auto body = get(url, "prices", error);
    if (!body) return std::nullopt;

    try {
        const auto j = nlohmann::json::parse(*body);
        if (!j.is_object()) {
            set_error(error, en("Steam sent an unexpected response."));
            return std::nullopt;
        }
        out.reserve(appids.size());
        for (std::uint32_t id : appids) {
            AppPrice p;
            p.appid = id;
            const auto it = j.find(std::to_string(id));
            if (it == j.end() || !it->is_object() || !it->value("success", false)) {
                p.kind = PriceKind::NotInStore;
            } else {
                // A game without a price answers with an empty array as its data.
                const nlohmann::json data = it->value("data", nlohmann::json());
                if (data.is_object() && data.contains("price_overview") && data["price_overview"].is_object()) {
                    const auto& po = data["price_overview"];
                    p.kind = PriceKind::Priced;
                    p.final = json_int(po.value("final", nlohmann::json(0)));
                    p.initial = json_int(po.value("initial", nlohmann::json(0)));
                    if (p.initial <= 0) p.initial = p.final;
                    p.currency = po.value("currency", std::string{});
                } else {
                    p.kind = PriceKind::NoPrice;
                }
            }
            out.push_back(std::move(p));
        }
        return out;
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("store prices: parse failed: {}", ex.what());
        set_error(error, en("Steam sent an unexpected response."));
        return std::nullopt;
    }
}

std::optional<std::vector<std::uint32_t>> free_apps(std::span<const std::uint32_t> appids, std::string_view country,
                                                    std::string* error) {
    std::vector<std::uint32_t> out;
    if (appids.empty()) return out;
    if (appids.size() > kMaxAppsPerRequest) appids = appids.first(kMaxAppsPerRequest);

    nlohmann::json input;
    input["ids"] = nlohmann::json::array();
    for (std::uint32_t id : appids) input["ids"].push_back({{"appid", id}});
    input["context"] = {{"language", "english"}, {"country_code", upper(country)}, {"steam_realm", 1}};
    input["data_request"] = nlohmann::json::object();
    const std::string url = http::build_url("https://api.steampowered.com/IStoreBrowseService/GetItems/v1/",
                                            {{"input_json", input.dump()}});
    const auto body = get(url, "free flags", error);
    if (!body) return std::nullopt;

    try {
        const auto j = nlohmann::json::parse(*body);
        if (!j.is_object() || !j.contains("response") || !j["response"].contains("store_items")) return out;
        const auto& items = j["response"]["store_items"];
        if (!items.is_array()) return out;
        for (const auto& item : items) {
            if (item.value("is_free", false)) out.push_back(item.value("appid", 0U));
        }
        return out;
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("store free flags: parse failed: {}", ex.what());
        set_error(error, en("Steam sent an unexpected response."));
        return std::nullopt;
    }
}

}  // namespace sam::steam_store
