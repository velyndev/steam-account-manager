#include "core/mail/imap.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "core/i18n/i18n.hpp"
#include "core/log.hpp"

namespace sam::mail {

namespace {

constexpr int kReadTimeoutSeconds = 20;
// A Steam email is about 50 KB; anything far larger is not one and is not read into memory.
constexpr std::size_t kMaxLiteral = 4 * 1024 * 1024;

constexpr const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool starts_with_ci(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::toupper(static_cast<unsigned char>(s[i])) != std::toupper(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

// The literal size at the end of a line ("... {123}"), or nullopt.
std::optional<std::size_t> trailing_literal(const std::string& line) {
    if (line.empty() || line.back() != '}') return std::nullopt;
    const auto open = line.rfind('{');
    if (open == std::string::npos) return std::nullopt;
    std::size_t n = 0;
    for (std::size_t i = open + 1; i + 1 < line.size(); ++i) {
        const char c = line[i];
        if (c == '+' && i + 2 == line.size()) break;  // LITERAL+ form "{12+}"
        if (c < '0' || c > '9') return std::nullopt;
        n = n * 10 + static_cast<std::size_t>(c - '0');
    }
    return n;
}

// Days since 1970-01-01 of a proleptic Gregorian date.
std::int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2 ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

}  // namespace

std::optional<std::string> imap_quote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c < 0x20 || c >= 0x7F) return std::nullopt;
        if (c == '"' || c == '\\') out += '\\';
        out += static_cast<char>(c);
    }
    out += '"';
    return out;
}

std::string imap_date(std::int64_t unix_seconds) {
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm tm{};
    gmtime_s(&tm, &t);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d-%s-%04d", tm.tm_mday, kMonths[tm.tm_mon], tm.tm_year + 1900);
    return buf;
}

std::optional<std::int64_t> parse_internal_date(const std::string& text) {
    // " 8-Dec-2026 14:22:01 +0100" (the day may be space padded)
    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    char mon[4] = {};
    char sign = '+';
    int zone = 0;
    if (std::sscanf(text.c_str(), " %d-%3s-%d %d:%d:%d %c%d", &day, mon, &year, &hh, &mm, &ss, &sign, &zone) != 8) {
        return std::nullopt;
    }
    int month = -1;
    for (int i = 0; i < 12; ++i) {
        if (_stricmp(mon, kMonths[i]) == 0) month = i + 1;
    }
    if (month < 0 || day < 1 || day > 31) return std::nullopt;
    const std::int64_t offset = static_cast<std::int64_t>((zone / 100) * 3600 + (zone % 100) * 60) * (sign == '-' ? -1 : 1);
    return days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400 + hh * 3600 +
           mm * 60 + ss - offset;
}

bool ImapSession::open(const ImapLogin& login, std::string* error, bool* refused) {
    std::string ignored;
    if (error == nullptr) error = &ignored;
    if (refused != nullptr) *refused = false;
    close();
    if (!tls_.connect(login.host, login.port, kReadTimeoutSeconds, error)) return false;

    const auto greeting = read_line(error);
    if (!greeting) return false;
    if (!starts_with_ci(*greeting, "* OK") && !starts_with_ci(*greeting, "* PREAUTH")) {
        *error = en("The server {host} did not answer like an IMAP server. Check the port (usually 993).", login.host);
        close();
        return false;
    }

    // Each argument as a quoted string where it can be, else as a literal ("\x01" marks one).
    std::string command = "LOGIN";
    std::vector<std::string> literals;
    for (const std::string* arg : {&login.username, &login.password}) {
        if (auto q = imap_quote(*arg)) {
            command += " " + *q;
        } else {
            command += " \x01";
            literals.push_back(*arg);
        }
    }
    const auto reply = run(command, literals, error);
    if (!reply) return false;
    if (!reply->ok) {
        // The server's own words help here ("[AUTHENTICATIONFAILED] Invalid credentials").
        *error = en("The mailbox refused the sign-in: {reason}", reply->status_text);
        if (refused != nullptr) *refused = true;
        close();
        return false;
    }
    folder_ = login.folder.empty() ? std::string("INBOX") : login.folder;
    return examine(error);
}

bool ImapSession::examine(std::string* error) {
    std::string command;
    std::vector<std::string> literals;
    if (auto q = imap_quote(folder_)) {
        command = "EXAMINE " + *q;
    } else {
        command = "EXAMINE \x01";
        literals.push_back(folder_);
    }
    const auto reply = run(command, literals, error);
    if (!reply) return false;
    if (!reply->ok) {
        *error = en("The folder \"{folder}\" could not be opened: {reason}", folder_, reply->status_text);
        close();
        return false;
    }
    for (const Untagged& u : reply->untagged) {
        // "* 12 EXISTS"; the "* 0 RECENT" next to it has the same shape.
        int n = 0;
        char word[16] = {};
        if (std::sscanf(u.text.c_str(), "* %d %15s", &n, word) == 2 && _stricmp(word, "EXISTS") == 0) exists_ = n;
    }
    return true;
}

void ImapSession::close() {
    if (tls_.is_open()) {
        std::string ignored;
        (void)tls_.write_all("z LOGOUT\r\n", &ignored);
    }
    tls_.close();
    buffer_.clear();
    exists_ = 0;
}

std::optional<std::vector<std::uint32_t>> ImapSession::steam_mail_since(std::int64_t since_unix, std::string* error) {
    // A fresh EXAMINE makes every server report the mail that arrived since the last one.
    if (!examine(error)) return std::nullopt;
    const auto reply = run("UID SEARCH SINCE " + imap_date(since_unix) + " FROM \"steampowered.com\"", {}, error);
    if (!reply) return std::nullopt;
    if (!reply->ok) {
        *error = en("The mailbox refused the search: {reason}", reply->status_text);
        return std::nullopt;
    }
    std::vector<std::uint32_t> uids;
    for (const Untagged& u : reply->untagged) {
        if (!starts_with_ci(u.text, "* SEARCH")) continue;
        std::size_t pos = 8;
        while (pos < u.text.size()) {
            while (pos < u.text.size() && u.text[pos] == ' ') ++pos;
            std::size_t end = pos;
            while (end < u.text.size() && std::isdigit(static_cast<unsigned char>(u.text[end]))) ++end;
            if (end == pos) break;
            uids.push_back(static_cast<std::uint32_t>(std::stoul(u.text.substr(pos, end - pos))));
            pos = end;
        }
    }
    std::sort(uids.begin(), uids.end());
    return uids;
}

std::optional<std::vector<std::pair<std::uint32_t, std::int64_t>>> ImapSession::arrival_times(
    const std::vector<std::uint32_t>& uids, std::string* error) {
    std::vector<std::pair<std::uint32_t, std::int64_t>> out;
    if (uids.empty()) return out;
    std::string set;
    for (std::uint32_t uid : uids) {
        if (!set.empty()) set += ',';
        set += std::to_string(uid);
    }
    const auto reply = run("UID FETCH " + set + " (UID INTERNALDATE)", {}, error);
    if (!reply) return std::nullopt;
    if (!reply->ok) {
        *error = en("The mailbox refused to list messages: {reason}", reply->status_text);
        return std::nullopt;
    }
    for (const Untagged& u : reply->untagged) {
        const auto uid_pos = u.text.find("UID ");
        const auto date_pos = u.text.find("INTERNALDATE \"");
        if (uid_pos == std::string::npos || date_pos == std::string::npos) continue;
        const auto uid = static_cast<std::uint32_t>(std::strtoul(u.text.c_str() + uid_pos + 4, nullptr, 10));
        const auto date_end = u.text.find('"', date_pos + 14);
        if (date_end == std::string::npos) continue;
        if (auto when = parse_internal_date(u.text.substr(date_pos + 14, date_end - date_pos - 14))) {
            out.emplace_back(uid, *when);
        }
    }
    return out;
}

std::optional<std::string> ImapSession::fetch(std::uint32_t uid, std::string* error) {
    const auto reply = run("UID FETCH " + std::to_string(uid) + " (UID BODY.PEEK[])", {}, error);
    if (!reply) return std::nullopt;
    if (!reply->ok) {
        *error = en("The mailbox refused to send a message: {reason}", reply->status_text);
        return std::nullopt;
    }
    for (const Untagged& u : reply->untagged) {
        if (u.text.find("FETCH") != std::string::npos && !u.literals.empty()) return u.literals.front();
    }
    *error = en("The mailbox sent an empty message.");
    return std::nullopt;
}

std::optional<ImapSession::Reply> ImapSession::run(const std::string& command,
                                                    const std::vector<std::string>& literal_args,
                                                    std::string* error) {
    std::string ignored;
    if (error == nullptr) error = &ignored;
    const std::string tag = "a" + std::to_string(next_tag_++);
    std::string pending = tag + " ";
    std::size_t next_literal = 0;
    for (char c : command) {
        if (c != '\x01') {
            pending += c;
            continue;
        }
        // A synchronizing literal: announce its size, wait for the server's "+", then send it.
        const std::string& arg = literal_args.at(next_literal++);
        pending += "{" + std::to_string(arg.size()) + "}\r\n";
        if (!tls_.write_all(pending, error)) return std::nullopt;
        pending.clear();
        const auto cont = read_line(error);
        if (!cont) return std::nullopt;
        if (cont->empty() || (*cont)[0] != '+') {
            *error = en("The server did not accept the command: {reason}", *cont);
            return std::nullopt;
        }
        if (!tls_.write_all(arg, error)) return std::nullopt;
    }
    pending += "\r\n";
    if (!tls_.write_all(pending, error)) return std::nullopt;

    Reply reply;
    for (;;) {
        const auto line = read_line(error);
        if (!line) return std::nullopt;
        if (line->rfind(tag + " ", 0) == 0) {
            reply.status_text = line->substr(tag.size() + 1);
            reply.ok = starts_with_ci(reply.status_text, "OK");
            return reply;
        }
        if (!line->empty() && (*line)[0] == '*') {
            auto untagged = read_response(*line, error);
            if (!untagged) return std::nullopt;
            reply.untagged.push_back(std::move(*untagged));
        }
        // Continuation requests ("+ ...") at this point belong to nothing we sent; skip them.
    }
}

std::optional<ImapSession::Untagged> ImapSession::read_response(const std::string& first_line, std::string* error) {
    Untagged u;
    u.text = first_line;
    std::string line = first_line;
    while (auto n = trailing_literal(line)) {
        if (*n > kMaxLiteral) {
            *error = en("The mailbox sent a message too large to be a Steam email.");
            return std::nullopt;
        }
        auto literal = read_bytes(*n, error);
        if (!literal) return std::nullopt;
        u.literals.push_back(std::move(*literal));
        auto rest = read_line(error);
        if (!rest) return std::nullopt;
        u.text += *rest;
        line = *rest;
    }
    return u;
}

std::optional<std::string> ImapSession::read_line(std::string* error) {
    for (;;) {
        const auto end = buffer_.find("\r\n");
        if (end != std::string::npos) {
            std::string line = buffer_.substr(0, end);
            buffer_.erase(0, end + 2);
            return line;
        }
        if (buffer_.size() > kMaxLiteral) {
            *error = en("The server did not answer like an IMAP server.");
            return std::nullopt;
        }
        char chunk[4096];
        const int n = tls_.read_some(chunk, sizeof(chunk), error);
        if (n <= 0) {
            if (n == 0) *error = en("The server closed the connection.");
            return std::nullopt;
        }
        buffer_.append(chunk, static_cast<std::size_t>(n));
    }
}

std::optional<std::string> ImapSession::read_bytes(std::size_t n, std::string* error) {
    while (buffer_.size() < n) {
        char chunk[16384];
        const int got = tls_.read_some(chunk, sizeof(chunk), error);
        if (got <= 0) {
            if (got == 0) *error = en("The server closed the connection.");
            return std::nullopt;
        }
        buffer_.append(chunk, static_cast<std::size_t>(got));
    }
    std::string out = buffer_.substr(0, n);
    buffer_.erase(0, n);
    return out;
}

}  // namespace sam::mail
