#pragma once

#include <filesystem>
#include <optional>

namespace sam::platform {

// The place of a file's icon on the desktop, as Explorer counts it.
struct DesktopSpot {
    long x = 0;
    long y = 0;
    friend bool operator==(const DesktopSpot&, const DesktopSpot&) = default;
};

// Whether `file` lies on the user's or the shared desktop and Explorer lets icons be moved there
// (it does not while "Auto arrange icons" is on).
bool has_desktop_spot(const std::filesystem::path& file);

// Both ask the running Explorer. It follows changes of the folder with a delay, so a file that was
// just created or renamed can have no icon yet (nullopt, false).
std::optional<DesktopSpot> desktop_spot(const std::filesystem::path& file);
bool move_desktop_icon(const std::filesystem::path& file, DesktopSpot spot);

// Tells Explorer that `deleted` is gone and that `replaced` is another file with the same name. On its
// own it can go on showing both as they were: the deleted one then keeps its place on the desktop.
void tell_explorer(const std::filesystem::path& deleted, const std::filesystem::path& replaced);

}  // namespace sam::platform
