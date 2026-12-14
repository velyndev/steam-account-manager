#pragma once

// Steam Guard codes from the vault's mailbox (core::MailboxConfig). Sign-ins that Steam answers
// with an email code wait here for that email: one background thread keeps one IMAP connection
// to the mailbox while anybody waits, looks for new mail from Steam every few seconds, and hands
// each waiting sign-in the code of the newest email that names its account and arrived after it
// started waiting. The mailbox is opened read only; no message is changed or marked read.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/account_store/account.hpp"
#include "core/steam_login/mobile_auth.hpp"

namespace sam::app::mail_codes {

// How long a sign-in waits for the email before it gives up.
inline constexpr std::chrono::seconds kWaitTime{120};

struct WaitResult {
    std::string code;   // empty when none came
    std::string error;  // with an empty code: why, as a sentence for the user
};

// Blocks the calling thread (never the UI thread) until the code for `login` arrives in an email
// that came in after `since_unix` (less a minute for clock differences), `timeout` passes, or
// `cancel` turns true. `config` must be enabled and configured.
WaitResult wait_for_code(const core::MailboxConfig& config, const std::string& login, std::int64_t since_unix,
                         std::chrono::seconds timeout = kWaitTime, const std::atomic<bool>* cancel = nullptr);

struct TestResult {
    bool ok = false;
    std::string text;  // what worked, or what failed
};
// Signs in to the mailbox once, opens the folder and counts the Steam emails of the last week.
// Blocks; run it on a worker.
TestResult test_connection(const core::MailboxConfig& config);

// The guard prompt for sign-ins that run without a person in front of them (re-logins of the
// refresh, token minting): when Steam offers an email code and the vault's mailbox is set up,
// waits for it; otherwise returns "" and the sign-in fails as before. `mailbox` is called when
// Steam asks, on the sign-in's thread (AppState::mailbox_snapshot is safe there).
std::function<std::string(const std::vector<steam_login::GuardKind>&)> email_code_prompt(
    std::function<core::MailboxConfig()> mailbox, std::string login);

// Wakes every waiting sign-in with an error and stops the mailbox thread. Call before the job
// pump stops, so its workers do not sit out their wait.
void shutdown();

}  // namespace sam::app::mail_codes
