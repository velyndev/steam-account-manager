#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sam::platform {

struct LoginCookie {
    std::string host;  // "steamcommunity.com"
    std::string name;
    std::string value;
    std::int64_t expires_unix = 0;  // 0 = until the browser closes
};

enum class SignedInWindow {
    Opened,
    NoBrowser,  // no Chromium browser on this PC, or it did not start
    Refused,    // the browser started but did not take the cookies
};

// Opens `url` in a browser window of its own: a fresh profile in browser_cache_dir(), apart from
// the user's browser and from the windows of other accounts, which holds `cookies` before the
// page loads. Uses the default browser if it is a Chromium one, otherwise one that is installed.
//
// Blocks until the page is loading, for up to 20 seconds, so call it on a worker. `pause` waits a
// moment and returns false to give up.
SignedInWindow open_signed_in_window(const std::string& url, const std::vector<LoginCookie>& cookies,
                                     const std::function<bool()>& pause);

}  // namespace sam::platform
