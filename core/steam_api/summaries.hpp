#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/account_store/account.hpp"
#include "core/steam_api/web_api.hpp"

namespace sam::steam_api {

struct OwnedGamesInfo {
    int games_count = 0;
    std::int64_t total_playtime_minutes = 0;
    std::vector<core::OwnedGame> games;
    // Steam answered without a list: the profile's game details are private to this caller.
    // games_count and the playtime are 0 then and say nothing.
    bool hidden = false;
};

std::unordered_map<std::uint64_t, core::WebProfile> fetch_summaries(
    const WebApiConfig& cfg,
    const std::vector<std::uint64_t>& steam_ids);

std::optional<int> fetch_steam_level(const WebApiConfig& cfg, std::uint64_t steam_id);

// The library with names and playtime, free games included once played. With the Web API key
// Steam lists it only while the profile's game details are public.
std::optional<OwnedGamesInfo> fetch_owned_games(const WebApiConfig& cfg, std::uint64_t steam_id);

// The same with the account's own access token instead of the key, which sees the library
// whatever the privacy settings. nullopt on any failure.
std::optional<OwnedGamesInfo> fetch_owned_games_with_token(std::uint64_t steam_id, std::string_view access_token);

}  // namespace sam::steam_api
