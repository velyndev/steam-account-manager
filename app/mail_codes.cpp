#include "app/mail_codes.hpp"

#include <algorithm>
#include <condition_variable>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "core/crypto/secure_string.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/mail/imap.hpp"
#include "core/mail/steam_guard_mail.hpp"

namespace sam::app::mail_codes {

namespace {

// Between two looks at the mailbox while somebody waits.
constexpr auto kPollInterval = std::chrono::seconds(4);
// After the last waiter left, the connection stays open this long for the next one.
constexpr auto kIdleClose = std::chrono::seconds(30);
// Mail older than its waiter by this much is not for it; the margin covers clocks that differ.
constexpr std::int64_t kClockMargin = 60;
// Messages looked at per poll, newest first.
constexpr std::size_t kMaxNewPerPoll = 10;

std::int64_t now_unix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

struct Waiter {
    std::string login;
    std::int64_t since = 0;
    bool done = false;
    WaitResult result;
};

// A Steam email already read: when it arrived and its text, kept while it can still matter.
struct SeenMail {
    std::int64_t arrived = 0;
    std::string text;
};

struct Service {
    std::mutex mutex;
    std::condition_variable wake;    // the poller: new waiter, shutdown
    std::condition_variable settled; // waiters: a result, shutdown
    std::list<Waiter> waiters;
    core::MailboxConfig config;      // of the newest waiter
    int config_generation = 0;
    bool running = false;
    bool stopping = false;
    bool kicked = false;             // a waiter arrived: the poller looks at once
    std::string last_error;          // of the last poll, for a waiter that times out
    std::thread thread;

    // An exit path that skipped shutdown() must not leave a joinable thread to std::terminate.
    ~Service() {
        {
            std::lock_guard lk(mutex);
            stopping = true;
        }
        wake.notify_all();
        settled.notify_all();
        if (thread.joinable()) thread.join();
    }
};

Service& service() {
    static Service s;
    return s;
}

bool same_mailbox(const core::MailboxConfig& a, const core::MailboxConfig& b) {
    return a.host == b.host && a.port == b.port && a.username == b.username && a.password == b.password &&
           a.folder == b.folder;
}

mail::ImapLogin to_login(const core::MailboxConfig& c) {
    mail::ImapLogin l;
    l.host = c.host;
    l.port = c.port;
    l.username = c.username;
    l.password.assign(c.password.begin(), c.password.end());
    l.folder = c.folder.empty() ? std::string("INBOX") : c.folder;
    return l;
}

void wipe(mail::ImapLogin& l) {
    if (!l.password.empty()) crypto::zero_buffer(l.password.data(), l.password.size());
}

// Gives every open waiter the code of the newest mail that fits it. Under the lock.
void match(Service& s, const std::map<std::uint32_t, SeenMail>& seen) {
    for (Waiter& w : s.waiters) {
        if (w.done) continue;
        std::optional<std::string> best;
        std::int64_t best_time = 0;
        for (const auto& [uid, mail] : seen) {
            if (mail.arrived < w.since - kClockMargin || mail.arrived < best_time) continue;
            if (auto code = mail::find_steam_guard_code(mail.text, w.login)) {
                best = std::move(code);
                best_time = mail.arrived;
            }
        }
        if (best) {
            w.result.code = *best;
            w.done = true;
            SAM_LOG_INFO("mail: Steam Guard code found for '{}'", w.login);
        }
    }
}

void run_poller() {
    Service& s = service();
    mail::ImapSession session;
    int session_generation = -1;
    std::map<std::uint32_t, SeenMail> seen;
    auto idle_since = std::chrono::steady_clock::now();

    std::unique_lock lk(s.mutex);
    for (;;) {
        if (s.stopping) break;
        const bool anyone = std::any_of(s.waiters.begin(), s.waiters.end(), [](const Waiter& w) { return !w.done; });
        if (!anyone) {
            if (std::chrono::steady_clock::now() - idle_since > kIdleClose) break;
            s.wake.wait_for(lk, kPollInterval);
            continue;
        }
        idle_since = std::chrono::steady_clock::now();

        const core::MailboxConfig config = s.config;
        const int generation = s.config_generation;
        std::int64_t oldest = INT64_MAX;
        for (const Waiter& w : s.waiters) {
            if (!w.done) oldest = std::min(oldest, w.since);
        }
        lk.unlock();

        // The network part runs without the lock, so waiters can come and go meanwhile.
        std::string error;
        bool refused = false;
        if (session_generation != generation || !session.is_open()) {
            mail::ImapLogin login = to_login(config);
            seen.clear();
            if (session.open(login, &error, &refused)) {
                session_generation = generation;
                SAM_LOG_INFO("mail: connected to {} ({} messages in {})", config.host, session.message_count(),
                             login.folder);
            }
            wipe(login);
        }
        if (session.is_open()) {
            if (auto uids = session.steam_mail_since(oldest - 86400, &error)) {
                std::vector<std::uint32_t> fresh;
                for (auto it = uids->rbegin(); it != uids->rend() && fresh.size() < kMaxNewPerPoll; ++it) {
                    if (seen.count(*it) == 0) fresh.push_back(*it);
                }
                if (auto times = session.arrival_times(fresh, &error)) {
                    for (const auto& [uid, arrived] : *times) {
                        SeenMail mail{arrived, {}};
                        if (arrived >= oldest - kClockMargin) {
                            if (auto raw = session.fetch(uid, &error)) mail.text = mail::message_text(*raw);
                            else continue;  // retried next poll
                        }
                        seen[uid] = std::move(mail);
                    }
                }
            }
        }

        lk.lock();
        s.last_error = error;
        if (refused) {
            // Waiting will not fix a refused password: every waiter learns it now.
            for (Waiter& w : s.waiters) {
                if (w.done) continue;
                w.done = true;
                w.result.error = error;
            }
        }
        match(s, seen);
        // Drop what can no longer match a waiter.
        for (auto it = seen.begin(); it != seen.end();) {
            if (it->second.arrived < oldest - 3600) it = seen.erase(it);
            else ++it;
        }
        s.settled.notify_all();
        // A waiter that arrived during this poll set `kicked`: its first look follows at once.
        s.wake.wait_for(lk, kPollInterval, [&] { return s.stopping || s.kicked; });
        s.kicked = false;
    }
    s.running = false;
    lk.unlock();
    session.close();
}

}  // namespace

WaitResult wait_for_code(const core::MailboxConfig& config, const std::string& login, std::int64_t since_unix,
                         std::chrono::seconds timeout, const std::atomic<bool>* cancel) {
    Service& s = service();
    std::unique_lock lk(s.mutex);
    if (s.stopping) return {{}, en("The app is closing.")};
    // A changed mailbox (edited in Settings while nobody waited, or another vault) reconnects.
    if (!same_mailbox(s.config, config)) ++s.config_generation;
    s.config = config;
    auto it = s.waiters.insert(s.waiters.end(), Waiter{login, since_unix, false, {}});
    if (!s.running) {
        if (s.thread.joinable()) s.thread.join();  // a poller that idled out
        s.running = true;
        s.thread = std::thread(run_poller);
    }
    s.kicked = true;
    s.wake.notify_all();
    SAM_LOG_INFO("mail: waiting up to {}s for a Steam Guard email for '{}'", timeout.count(), login);

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!it->done && !s.stopping && (cancel == nullptr || !cancel->load())) {
        if (s.settled.wait_until(lk, std::min(deadline, std::chrono::steady_clock::now() + std::chrono::seconds(1))) ==
                std::cv_status::timeout &&
            std::chrono::steady_clock::now() >= deadline) {
            break;
        }
    }
    WaitResult result = it->result;
    if (!it->done) {
        if (s.stopping) {
            result.error = en("The app is closing.");
        } else if (cancel != nullptr && cancel->load()) {
            result.error = en("Stopped.");
        } else {
            result.error = s.last_error.empty()
                               ? en_n("No email with a Steam Guard code for {account} arrived within {n} second.",
                                      "No email with a Steam Guard code for {account} arrived within {n} seconds.",
                                      timeout.count(), login)
                               : en("No code arrived. The mailbox could not be read: {error}", s.last_error);
        }
    }
    s.waiters.erase(it);
    if (!result.code.empty()) result.error.clear();
    else SAM_LOG_WARN("mail: no code for '{}': {}", login, result.error);
    return result;
}

TestResult test_connection(const core::MailboxConfig& config) {
    mail::ImapLogin login = to_login(config);
    mail::ImapSession session;
    std::string error;
    TestResult r;
    if (!session.open(login, &error)) {
        wipe(login);
        r.text = error;
        return r;
    }
    wipe(login);
    const auto week = session.steam_mail_since(now_unix() - 7 * 86400, &error);
    const int total = session.message_count();
    session.close();
    if (!week) {
        r.text = error;
        return r;
    }
    r.ok = true;
    r.text = en("Works. {messages} in {folder}, {recent} from Steam in the last week.",
                en_n("{n} message", "{n} messages", total), config.folder.empty() ? "INBOX" : config.folder,
                week->size());
    return r;
}

std::function<std::string(const std::vector<steam_login::GuardKind>&)> email_code_prompt(
    std::function<core::MailboxConfig()> mailbox, std::string login) {
    return [mailbox = std::move(mailbox), login = std::move(login)](
               const std::vector<steam_login::GuardKind>& allowed) -> std::string {
        if (std::find(allowed.begin(), allowed.end(), steam_login::GuardKind::EmailCode) == allowed.end()) return {};
        const core::MailboxConfig config = mailbox ? mailbox() : core::MailboxConfig{};
        if (!config.enabled || !config.configured()) return {};
        return wait_for_code(config, login, now_unix()).code;
    };
}

void shutdown() {
    Service& s = service();
    std::thread t;
    {
        std::lock_guard lk(s.mutex);
        s.stopping = true;
        t = std::move(s.thread);
    }
    s.wake.notify_all();
    s.settled.notify_all();
    if (t.joinable()) t.join();
}

}  // namespace sam::app::mail_codes
