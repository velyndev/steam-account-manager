#pragma once

// The small part of IMAP4rev1 (RFC 3501) the mailbox reader needs: sign in, open a folder read
// only, search for Steam's emails by date, and fetch a message without marking it read. Implicit
// TLS only (the server's port speaks TLS from the first byte, usually 993).

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/mail/tls_connection.hpp"

namespace sam::mail {

struct ImapLogin {
    std::string host;
    int port = 993;
    std::string username;
    std::string password;
    std::string folder = "INBOX";
};

class ImapSession {
public:
    // Connects, signs in and opens the folder read only (EXAMINE). false with a sentence for
    // the user in `error`; `refused` is set when the server rejected the user name or password
    // (as opposed to a network or TLS problem), which waiting will not fix.
    bool open(const ImapLogin& login, std::string* error, bool* refused = nullptr);
    void close();
    bool is_open() const { return tls_.is_open(); }

    // Messages in the open folder.
    int message_count() const { return exists_; }

    // UIDs of the messages from steampowered.com that arrived on or after the day of
    // `since_unix` (IMAP searches by date only), oldest first. Re-reads the folder first, so new
    // mail shows.
    std::optional<std::vector<std::uint32_t>> steam_mail_since(std::int64_t since_unix, std::string* error);
    // When each of `uids` arrived (its INTERNALDATE), as Unix seconds.
    std::optional<std::vector<std::pair<std::uint32_t, std::int64_t>>> arrival_times(
        const std::vector<std::uint32_t>& uids, std::string* error);
    // The whole message `uid` (headers and body) without setting its \Seen flag.
    std::optional<std::string> fetch(std::uint32_t uid, std::string* error);

private:
    struct Untagged {
        std::string text;                   // the response line, with {n} where a literal stood
        std::vector<std::string> literals;  // the literals, in order
    };
    struct Reply {
        bool ok = false;
        std::string status_text;            // after the tag: "OK ...", "NO ...", "BAD ..."
        std::vector<Untagged> untagged;
    };

    // Sends a command (the tag is added) whose `literal_args` are sent as synchronizing
    // literals in place of each "\x01" in `command`, and reads up to its tagged reply.
    std::optional<Reply> run(const std::string& command, const std::vector<std::string>& literal_args,
                             std::string* error);
    std::optional<std::string> read_line(std::string* error);  // without the CRLF
    std::optional<std::string> read_bytes(std::size_t n, std::string* error);
    std::optional<Untagged> read_response(const std::string& first_line, std::string* error);
    bool examine(std::string* error);

    TlsConnection tls_;
    std::string buffer_;
    int next_tag_ = 1;
    int exists_ = 0;
    std::string folder_;
};

// An IMAP astring for `s`: an atom-safe value as a quoted string, else (control or non-ASCII
// characters) nullopt, and the caller sends a literal.
std::optional<std::string> imap_quote(const std::string& s);

// "08-Dec-2026" for a search, "17-Jul-1996 02:44:25 -0700" from INTERNALDATE to Unix seconds.
std::string imap_date(std::int64_t unix_seconds);
std::optional<std::int64_t> parse_internal_date(const std::string& text);

}  // namespace sam::mail
