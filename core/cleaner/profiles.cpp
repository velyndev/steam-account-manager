#include "core/cleaner/profiles.hpp"

#include "core/i18n/i18n.hpp"

namespace sam::cleaner {
namespace {

std::vector<std::string> caches_and_logs() {
    return {"steam.dumps",
            "steam.logs",
            "steam.appcache",
            "steam.appcache_stats",
            "steam.depotcache",
            "steam.shadercache",
            "steam.workshop_temp",
            "steam.steamapps_downloading",
            "steam.avatarcache",
            "steam.tenfoot_httpcache",
            "steam.overlayhtmlcache",
            "crash.local_appdata"};
}

std::vector<std::string> account_residue() {
    auto ids = caches_and_logs();
    for (const char* id : {"steam.htmlcache", "steam.config_vdf", "steam.local_vdf",
                           "steam.loginusers", "steam.ssfn", "steam.reg.autologin",
                           "steam.reg.users", "steam.reg.activeprocess", "steam.reg.apps",
                           "steam.reg.url_handler", "steam.remoteclients",
                           "steam.userdata_inventory_cache", "steam.userdata_librarycache",
                           "steam.userdata_sharedconfig", "steam.userdata_ugcmsgcache"}) {
        ids.emplace_back(id);
    }
    return ids;
}

std::vector<std::string> full_wipe() {
    auto ids = account_residue();
    for (const char* id : {"steam.userdata", "steam.userdata_shortcuts",
                           "steam.userdata_screenshots", "steam.controller_configs",
                           "steam.userdata_gamerecordings"}) {
        ids.emplace_back(id);
    }
    return ids;
}

const std::vector<Profile>& builtins() {
    static const std::vector<Profile> profiles = [] {
        std::vector<Profile> p;
        p.push_back(Profile{N_("Quick clean"),
                            N_("Caches, logs and crash dumps only. No account is signed out and nothing that belongs "
                               "to an account is touched, so this is safe to run on every launch."),
                            caches_and_logs(), false});
        p.push_back(Profile{N_("Account reset"),
                            N_("Quick clean plus what accounts leave behind: loginusers.vdf, the ConnectCache login "
                               "tokens in config.vdf and local.vdf, ssfn sentry files, the HKCU autologin values, "
                               "htmlcache and the caches of each account. loginusers.vdf and the ConnectCache are "
                               "edited entry by entry, so accounts on the keep list stay signed in. Every other "
                               "account is signed out of this PC."),
                            account_residue(), false});
        p.push_back(Profile{N_("Full wipe"),
                            N_("Account reset plus the whole userdata folder of every account that is not on the keep "
                               "list: cloud saves, game settings, CS2 configs and launch options, controller bindings, "
                               "screenshots and non-Steam shortcuts. This cannot be undone."),
                            full_wipe(), true});
        return p;
    }();
    return profiles;
}

}  // namespace

std::span<const Profile> built_in_profiles() {
    const auto& p = builtins();
    return {p.data(), p.size()};
}

}  // namespace sam::cleaner
