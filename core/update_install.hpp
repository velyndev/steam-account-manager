#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

// Replaces the app's exe with a newer one.
//
// Why no helper process or script: Windows refuses to overwrite or delete the exe of a running
// process, but it lets it be renamed. So the running app renames its own exe and gives its name to
// the new one; the old file is deleted by the new version as soon as this process is gone.
//
// Both extra files lie next to the exe, <exe>.update and <exe>.previous. There they are on the same
// drive (each step is one rename) and have the exe's own access rights: the app often runs
// as administrator, so it must not start a file from a folder that is open to more programs. For
// the same reason the caller keeps the checksum in memory and passes it to every step.
//
// Every function takes the exe's path, so all of it can be tested on files that are not the app.
namespace sam::core::update_install {

// The path this process was started from. It stays the same after install() renamed the file.
std::filesystem::path running_exe();

// "2.0.6" from the version resource of `exe`; "" when it has none. For the path this process was
// started from, Windows answers from the loaded file, also after install() put another one there.
std::string file_version(const std::filesystem::path& exe);

// Whether this process may rename `exe` and create files next to it.
bool can_replace(const std::filesystem::path& exe);

// Keeps `bytes` as the download of release `tag`. False, with nothing kept, when they do not match
// `sha256`, when their version resource names another version, or when they cannot be written.
bool stage(const std::filesystem::path& exe, std::string_view tag, std::string_view sha256,
           std::span<const std::uint8_t> bytes);
bool is_staged(const std::filesystem::path& exe, std::string_view sha256);
// The version of the kept download; "" without one.
std::string staged_version(const std::filesystem::path& exe);
void discard_staged(const std::filesystem::path& exe);

// Whether the file at `exe` already is the one with this checksum.
bool is_installed(const std::filesystem::path& exe, std::string_view sha256);
// Puts the kept download in place of `exe`. True when the exe is the new one afterwards; otherwise
// the old one is still there. Does nothing when it is_installed already.
bool install(const std::filesystem::path& exe, std::string_view sha256);
// Takes install() back, for a new exe that does not start. False when there is nothing to go back to.
bool undo(const std::filesystem::path& exe);

// Where install() puts the exe it replaces, and that file's version; "" when there is none.
std::filesystem::path previous_file(const std::filesystem::path& exe);
std::string previous_version(const std::filesystem::path& exe);
// Deletes that file; true when it is gone. It stays while a process still runs from it, so call this
// again later.
bool remove_previous(const std::filesystem::path& exe);

}  // namespace sam::core::update_install
