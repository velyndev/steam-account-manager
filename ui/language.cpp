#include "ui/language.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/common.h>

#include "app/translations.hpp"
#include "core/i18n/i18n.hpp"
#include "ui/fonts.hpp"
#include "ui/screens/settings/page.hpp"
#include "ui/theme.hpp"

namespace sam::ui::language {

namespace {

bool g_reload = false;

// The labels in front of the fields of forms and dialogs. The longest one sets the column.
constexpr const char* kFieldLabels[] = {
    N_("Activation code"), N_("App password"),  N_("Confirm password"), N_("Current code"),
    N_("Device ID"),       N_("Email address"), N_("Extra key"),        N_("File password"),
    N_("Folder"),          N_("IMAP server"),   N_("Identity secret"),  N_("Login"),
    N_("Master password"), N_("Name"),          N_("Passphrase"),       N_("Password"),
    N_("Port"),            N_("Revocation code"), N_("Serial number"),  N_("Setup link"),
    N_("Shared secret"),   N_("Storage unit"),
};
// Units. Above it a label is cut rather than the field getting too short in a dialog.
constexpr float kMaxLabelColumn = 184.0F;

// The texts Facet brings along that a screen of this app can show.
void set_facet_strings() {
    facet::Strings s;
    s.mixed = tr("Mixed");
    s.loading = tr("Loading");
    s.empty = tr("Nothing to show");
    s.noResults = tr("No results");
    s.loadFailed = tr("Could not load");
    s.select = tr("Select");
    s.confirm = tr("OK");
    s.cancel = tr("Cancel");
    s.close = tr("Close");
    s.more = tr("More");
    s.unbound = tr("Not set");
    s.listening = tr("Press a key");
    s.clear = tr("Clear");
    s.search = tr("Search");
    s.copy = tr("Copy");
    s.copied = tr("Copied");
    s.show = tr("Show");
    s.hide = tr("Hide");
    s.remove = tr("Remove");
    s.selectAll = tr("Select all");
    s.reset = tr("Reset");
    s.back = tr("Back");
    s.next = tr("Next");
    s.previous = tr("Previous");
    s.browse = tr("Browse");
    s.capsLock = tr("Caps Lock is on");
    s.minimize = tr("Minimize");
    s.maximize = tr("Maximize");
    s.restore = trc("window", "Restore");
    s.apply = tr("Apply");
    s.revert = tr("Discard");
    s.unsavedChange = tr("{count} unsaved change");
    s.unsavedChanges = tr("{count} unsaved changes");
    s.themeLight = trc("theme", "Light");
    s.themeDark = trc("theme", "Dark");
    s.themeSystem = trc("theme", "System");
    s.invalidValue = tr("Not a valid value");
    s.increase = tr("Increase");
    s.decrease = tr("Decrease");
    s.jumpToLatest = tr("Jump to latest");
    s.selectedCount = tr("{count} selected");
    s.add = tr("Add");
    s.collapse = tr("Collapse");
    s.expand = tr("Expand");
    s.recent = tr("Recent");
    s.sortAscending = tr("Sort ascending");
    s.sortDescending = tr("Sort descending");
    s.columns = tr("Columns");
    s.resultCount = tr("{count} results");
    s.resultCountOne = tr("{count} result");
    s.locked = tr("Locked");
    s.emptySlot = tr("Empty slot");
    s.themeDefaultAccent = tr("Theme default");
    s.customColor = tr("Custom color");
    s.zoomIn = tr("Zoom in");
    s.zoomOut = tr("Zoom out");
    s.original = tr("Original");
    s.colorRed = tr("Red");
    s.colorGreen = tr("Green");
    s.colorBlue = tr("Blue");
    s.colorAlpha = tr("Alpha");
    s.colorHue = tr("Hue");
    s.colorSaturation = tr("Saturation");
    s.colorValue = tr("Brightness");
    facet::SetStrings(s);
}

void show(const std::string& code) {
    app::translations::show(code);
    fonts::set_language(code);
    set_facet_strings();
}

}  // namespace

void apply(const app::Settings& settings) { show(app::translations::resolve(settings.language)); }

void before_frame(const app::AppState& state) {
    const std::string wanted = app::translations::resolve(state.settings.language);
    const bool changed = wanted != i18n::current_language();
    // Not short-circuited away: a file that arrived belongs to the reload below either way.
    const bool arrived = app::translations::take_downloaded();
    if (!changed && !arrived && !g_reload) return;
    g_reload = false;
    show(wanted);
    if (changed) app::translations::fetch(state, wanted);
}

void fit_label_column(const app::AppState& state) {
    static std::uint32_t fitted_texts = ~std::uint32_t{0};
    static float fitted_scale = 0.0F;
    static const float standard = facet::T().layout.labelColumn;
    // A theme change that is fading would be stored half way.
    if ((fitted_texts == i18n::generation() && fitted_scale == facet::Scale()) || facet::ThemeTransitionActive()) return;
    fitted_texts = i18n::generation();
    fitted_scale = facet::Scale();

    float widest = 0.0F;
    for (const char* label : kFieldLabels) {
        widest = std::max(widest, facet::MeasureText(facet::TextStyle::Body, tr(label)).x);
    }
    const float wanted = std::ceil(widest / facet::Scale()) + facet::T().spacing.sm + 2.0F;
    facet::Theme theme = facet::T();
    theme.layout.labelColumn = std::clamp(wanted, standard, kMaxLabelColumn);
    if (theme.layout.labelColumn == facet::T().layout.labelColumn) return;
    facet::SetTheme(theme, false);
    // The colors come from the settings again: the ones read above can be adjusted for contrast.
    theme::apply_appearance(state.settings, false);
}

void choose(app::AppState& state, const std::string& code) {
    screens::settings::set_now(state, [&](app::Settings& s) { s.language = code; });
}

void reload() { g_reload = true; }

}  // namespace sam::ui::language
