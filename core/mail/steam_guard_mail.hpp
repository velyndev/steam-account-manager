#pragma once

// Reading a Steam Guard code out of an email: the readable text of a MIME message, and the code
// in it for one account.

#include <optional>
#include <string>
#include <string_view>

namespace sam::mail {

// The text a reader sees in `message` (RFC 5322 headers and a MIME body): the text/plain parts
// and the text/html parts with the markup taken out (block elements end a line, entities are
// decoded), quoted-printable and base64 undone. Assumes UTF-8 or ASCII. The Subject header comes
// first on its own line.
std::string message_text(std::string_view message);

// The Steam Guard code in `text` for the account `login`, when the text names that account (case
// ignored, as a whole word) and holds exactly one code. A code is five letters and digits that
// stand on a line of their own, as Steam's sign-in emails show them, or follow the account name
// and a colon. More than one candidate, or none, gives nullopt: a wrong guess would cost a
// sign-in attempt.
std::optional<std::string> find_steam_guard_code(std::string_view text, std::string_view login);

}  // namespace sam::mail
