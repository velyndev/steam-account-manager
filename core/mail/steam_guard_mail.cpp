#include "core/mail/steam_guard_mail.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <set>
#include <vector>

namespace sam::mail {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

struct Part {
    std::string headers;  // unfolded, line breaks as \n
    std::string_view body;
};

// Splits a message or a MIME part into its headers and its body.
Part split(std::string_view message) {
    Part p;
    std::size_t end = message.find("\r\n\r\n");
    std::size_t skip = 4;
    if (end == std::string_view::npos) {
        end = message.find("\n\n");
        skip = 2;
    }
    if (end == std::string_view::npos) {
        p.body = message;
        return p;
    }
    std::string headers;
    for (char c : message.substr(0, end)) {
        if (c == '\r') continue;
        headers += c;
    }
    // Unfold: a line that starts with blank space continues the previous one.
    std::string unfolded;
    for (std::size_t i = 0; i < headers.size(); ++i) {
        if (headers[i] == '\n' && i + 1 < headers.size() && (headers[i + 1] == ' ' || headers[i + 1] == '\t')) {
            unfolded += ' ';
            continue;
        }
        unfolded += headers[i];
    }
    p.headers = unfolded;
    p.body = message.substr(end + skip);
    return p;
}

// The value of header `name` (lower case, without the colon), or "".
std::string header(const std::string& headers_raw, std::string_view name) {
    std::size_t pos = 0;
    while (pos < headers_raw.size()) {
        const std::size_t eol = std::min(headers_raw.find('\n', pos), headers_raw.size());
        const std::string_view line(headers_raw.data() + pos, eol - pos);
        if (line.size() > name.size() && line[name.size()] == ':' && lower(line.substr(0, name.size())) == name) {
            return std::string(trim(line.substr(name.size() + 1)));
        }
        pos = eol + 1;
    }
    return {};
}

// A parameter of a header value: boundary="abc" or boundary=abc.
std::string param(const std::string& value, std::string_view name) {
    const std::string low = lower(value);
    const std::string key = std::string(name) + "=";
    std::size_t pos = 0;
    while ((pos = low.find(key, pos)) != std::string::npos) {
        if (pos == 0 || low[pos - 1] == ';' || low[pos - 1] == ' ' || low[pos - 1] == '\t') break;
        pos += key.size();
    }
    if (pos == std::string::npos) return {};
    std::size_t start = pos + key.size();
    if (start < value.size() && value[start] == '"') {
        const std::size_t close = value.find('"', start + 1);
        return value.substr(start + 1, close == std::string::npos ? std::string::npos : close - start - 1);
    }
    std::size_t end = value.find_first_of("; \t", start);
    return value.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::string decode_quoted_printable(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c != '=') {
            out += c;
            continue;
        }
        // "=" at a line end is a soft break; "=XX" a byte.
        if (i + 1 < in.size() && (in[i + 1] == '\r' || in[i + 1] == '\n')) {
            i += (in[i + 1] == '\r' && i + 2 < in.size() && in[i + 2] == '\n') ? 2 : 1;
            continue;
        }
        if (i + 2 < in.size()) {
            const int hi = hex_value(in[i + 1]);
            const int lo = hex_value(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += static_cast<char>(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        out += c;
    }
    return out;
}

std::string decode_base64(std::string_view in) {
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    std::uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        const int v = value(c);
        if (v < 0) continue;  // line breaks, padding
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 0xFF);
        }
    }
    return out;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x110000) {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string html_to_text(std::string_view html) {
    std::string out;
    out.reserve(html.size() / 2);
    std::size_t i = 0;
    const std::string low = lower(html);
    while (i < html.size()) {
        const char c = html[i];
        if (c == '<') {
            // Whole elements whose content is never shown.
            for (const char* skip : {"style", "script", "head", "title"}) {
                const std::string open = std::string("<") + skip;
                if (low.compare(i, open.size(), open) == 0) {
                    const std::size_t close = low.find(std::string("</") + skip, i);
                    if (close != std::string::npos) {
                        i = close;
                        break;
                    }
                }
            }
            const std::size_t end = html.find('>', i);
            if (end == std::string_view::npos) break;
            std::string tag = low.substr(i + 1, end - i - 1);
            if (!tag.empty() && tag[0] == '/') tag.erase(0, 1);
            const std::size_t name_end = tag.find_first_of(" \t\r\n/");
            const std::string name = tag.substr(0, name_end);
            static const std::set<std::string> kBlocks = {"br", "p", "div", "td", "th", "tr", "table", "li",
                                                          "h1", "h2", "h3", "h4", "h5", "h6", "center", "hr"};
            if (kBlocks.count(name) != 0) out += '\n';
            i = end + 1;
            continue;
        }
        if (c == '&') {
            const std::size_t semi = html.find(';', i);
            if (semi != std::string_view::npos && semi - i <= 10) {
                const std::string_view entity = html.substr(i + 1, semi - i - 1);
                std::uint32_t cp = 0;
                if (entity == "nbsp") cp = ' ';
                else if (entity == "amp") cp = '&';
                else if (entity == "lt") cp = '<';
                else if (entity == "gt") cp = '>';
                else if (entity == "quot") cp = '"';
                else if (entity == "apos") cp = '\'';
                else if (entity.size() > 1 && entity[0] == '#') {
                    const bool hex = entity[1] == 'x' || entity[1] == 'X';
                    cp = static_cast<std::uint32_t>(
                        std::strtoul(std::string(entity.substr(hex ? 2 : 1)).c_str(), nullptr, hex ? 16 : 10));
                }
                if (cp != 0) {
                    append_utf8(out, cp == 0xA0 ? ' ' : cp);
                    i = semi + 1;
                    continue;
                }
            }
        }
        out += c;
        ++i;
    }
    return out;
}

// Collects the text of a part and of the parts inside it.
void collect(std::string_view raw, std::string& plain, std::string& html, int depth) {
    if (depth > 8) return;
    const Part part = split(raw);
    const std::string type_value = header(part.headers, "content-type");
    const std::string type = lower(type_value.substr(0, type_value.find(';')));
    const std::string encoding = lower(header(part.headers, "content-transfer-encoding"));

    if (type.rfind("multipart/", 0) == 0) {
        const std::string boundary = param(type_value, "boundary");
        if (boundary.empty()) return;
        const std::string delim = "--" + boundary;
        std::size_t pos = part.body.find(delim);
        while (pos != std::string_view::npos) {
            pos += delim.size();
            if (part.body.substr(pos, 2) == "--") break;  // the closing delimiter
            const std::size_t next = part.body.find(delim, pos);
            const std::string_view child =
                part.body.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
            collect(child, plain, html, depth + 1);
            pos = next;
        }
        return;
    }
    if (!type.empty() && type != "text/plain" && type != "text/html") return;

    std::string body;
    if (encoding == "quoted-printable") {
        body = decode_quoted_printable(part.body);
    } else if (encoding == "base64") {
        body = decode_base64(part.body);
    } else {
        body = std::string(part.body);
    }
    if (type == "text/html") {
        html += html_to_text(body);
        html += '\n';
    } else {
        plain += body;
        plain += '\n';
    }
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// Whether `text` names `login` as a whole word, case ignored.
bool names_account(const std::string& text_lower, const std::string& login_lower) {
    if (login_lower.empty()) return false;
    std::size_t pos = 0;
    while ((pos = text_lower.find(login_lower, pos)) != std::string::npos) {
        const bool start_ok = pos == 0 || !word_char(text_lower[pos - 1]);
        const std::size_t end = pos + login_lower.size();
        const bool end_ok = end >= text_lower.size() || !word_char(text_lower[end]);
        if (start_ok && end_ok) return true;
        pos = end;
    }
    return false;
}

bool code_shape(std::string_view s) {
    if (s.size() != 5) return false;
    for (char c : s) {
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
    }
    // Words an email may show in capitals on their own line.
    for (const char* word : {"STEAM", "VALVE", "LOGIN", "EMAIL", "GUARD", "HELLO", "CODES"}) {
        if (s == word) return false;
    }
    return true;
}

}  // namespace

std::string message_text(std::string_view message) {
    const Part top = split(message);
    std::string plain;
    std::string html;
    collect(message, plain, html, 0);
    std::string out = header(top.headers, "subject");
    out += '\n';
    out += plain;
    out += html;
    return out;
}

std::optional<std::string> find_steam_guard_code(std::string_view text, std::string_view login) {
    const std::string text_lower = lower(text);
    const std::string login_lower = lower(trim(login));
    if (!names_account(text_lower, login_lower)) return std::nullopt;

    std::set<std::string> candidates;
    // A code alone on its line.
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t eol = std::min(text.find('\n', pos), text.size());
        const std::string_view line = trim(text.substr(pos, eol - pos));
        if (code_shape(line)) candidates.insert(std::string(line));
        pos = eol + 1;
    }
    // "... account <login>: CODE" written in one line.
    pos = 0;
    while ((pos = text_lower.find(login_lower, pos)) != std::string::npos) {
        std::size_t i = pos + login_lower.size();
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i < text.size() && text[i] == ':') {
            ++i;
            while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
            std::size_t end = i;
            while (end < text.size() && word_char(text[end])) ++end;
            const std::string_view word = text.substr(i, end - i);
            if (code_shape(word)) candidates.insert(std::string(word));
        }
        pos += login_lower.size();
    }
    if (candidates.size() != 1) return std::nullopt;
    return *candidates.begin();
}

}  // namespace sam::mail
