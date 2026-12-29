#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/account_store/account.hpp"
#include "core/crypto/secure_string.hpp"

namespace sam::steam_login {

// steamLoginSecure cookie value in the form Steam expects: "<steamid>%7C%7C<jwt>".
std::string make_steam_login_secure(std::uint64_t steam_id_64,
                                     const crypto::SecureString& access_token);

// `exp` claim from a JWT, 0 if unparseable.
std::int64_t jwt_expiry(const crypto::SecureString& jwt);

// `aud` claim joined with commas, e.g. "mobile,web". Only tokens with "mobile"
// in the audience are accepted by /mobileconf/ajaxop.
std::string jwt_audience(const crypto::SecureString& jwt);

// `iss` claim, empty if unparseable. Genuine Steam tokens carry iss == "steam".
std::string jwt_issuer(const crypto::SecureString& jwt);

// SteamID64 from the `sub` claim (decimal string), 0 if unparseable.
std::uint64_t jwt_steam_id(const crypto::SecureString& jwt);

// True if the access token is missing or `exp` is within `safety_seconds` of now.
bool needs_refresh(const core::Account& account, int safety_seconds = 300);

// Refreshes the access token from the stored refresh token. Caller saves the vault.
bool refresh_access_token(core::Account& account);

// Exchanges a refresh_token for a community-valid steamLoginSecure cookie via
// `jwt/finalizelogin` + `settoken`. The finalizelogin `nonce` is the
// refresh_token; the access_token returns "Access is denied (15)".
bool transfer_login(std::uint64_t steam_id_64,
                    const crypto::SecureString& refresh_token,
                    const std::string& session_id,
                    std::string& out_cookie);

// steamLoginSecure of one Steam site, such as "store.steampowered.com".
struct SiteLogin {
    std::string host;
    std::string cookie;
    std::int64_t expires = 0;  // 0 if unknown
};

// The same exchange for every site Steam signs a browser in to: community, store, help, checkout.
// Sites that refuse are left out.
std::vector<SiteLogin> site_logins(std::uint64_t steam_id_64,
                                   const crypto::SecureString& refresh_token,
                                   const std::string& session_id);

}  // namespace sam::steam_login
