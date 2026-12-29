#include "ui/screens/confirmations/view.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/media.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "ui/icons.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/actions.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/kit/page.hpp"
#include "ui/kit/row.hpp"
#include "ui/kit/table.hpp"
#include "ui/kit/transient.hpp"
#include "ui/util.hpp"
#include "ui/widgets/avatar_cache.hpp"

namespace sam::ui::screens::confirmations_view {

using namespace confirmations_detail;

ViewState& view() {
    static ViewState v;
    return v;
}

void reset_transient(bool account_keyed) {
    ViewState& v = view();
    v.decision = Decision{};
    v.history_open = false;
    v.history_query.clear();
    v.scan_open = false;
    v.selection.Clear();
    v.detail_key = 0;
    v.drawer_open = false;
    v.overview_open = false;
    v.last_selected = 0;
    if (account_keyed) v.account_filter.clear();
}

namespace {

void reset_on_lock(app::AppState&) {
    reset_transient(true);
}

void reset_on_leave(app::AppState&) {
    reset_transient(false);
}

}  // namespace

Kind kind_of(sda::ConfirmationType type) {
    switch (type) {
        case sda::ConfirmationType::Trade: return Kind::Trade;
        case sda::ConfirmationType::MarketListing: return Kind::Market;
        case sda::ConfirmationType::PhoneNumberChange:
        case sda::ConfirmationType::AccountRecovery:
        case sda::ConfirmationType::FeatureOptOut: return Kind::AccountChange;
        case sda::ConfirmationType::Unknown:
        default: return Kind::Other;
    }
}

bool risky(sda::ConfirmationType type) {
    return type == sda::ConfirmationType::AccountRecovery || type == sda::ConfirmationType::PhoneNumberChange;
}

const char* type_name(sda::ConfirmationType type, bool short_form) {
    switch (type) {
        case sda::ConfirmationType::Trade: return N_("Trade");
        case sda::ConfirmationType::MarketListing: return short_form ? N_("Listing") : N_("Market listing");
        case sda::ConfirmationType::PhoneNumberChange: return short_form ? N_("Phone") : N_("Phone number change");
        case sda::ConfirmationType::AccountRecovery: return short_form ? N_("Recovery") : N_("Account recovery");
        case sda::ConfirmationType::FeatureOptOut: return short_form ? N_("Opt-out") : N_("Feature opt-out");
        case sda::ConfirmationType::Unknown:
        default: return N_("Other");
    }
}

const char* type_title(sda::ConfirmationType type, bool short_form) {
    return tr(type_name(type, short_form));
}

std::string breakdown(std::span<const sda::ConfirmationType> types) {
    using Type = sda::ConfirmationType;
    const auto count = [&](Type type) { return static_cast<std::int64_t>(std::count(types.begin(), types.end(), type)); };
    std::vector<std::string> parts;
    if (const auto n = count(Type::Trade)) parts.push_back(trn("{n} trade", "{n} trades", n));
    if (const auto n = count(Type::MarketListing)) parts.push_back(trn("{n} market listing", "{n} market listings", n));
    if (const auto n = count(Type::PhoneNumberChange)) {
        parts.push_back(trn("{n} phone number change", "{n} phone number changes", n));
    }
    if (const auto n = count(Type::AccountRecovery)) {
        parts.push_back(trn("{n} account recovery", "{n} account recoveries", n));
    }
    if (const auto n = count(Type::FeatureOptOut)) parts.push_back(trn("{n} feature opt-out", "{n} feature opt-outs", n));
    if (const auto n = count(Type::Unknown)) parts.push_back(trn("{n} other confirmation", "{n} other confirmations", n));
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i == 0) out = parts[i];
        else if (i + 1 == parts.size()) out = trf("{list} and {last}", out, parts[i]);
        else out = trf("{list}, {next}", out, parts[i]);
    }
    return out;
}

// Icons name the kind at a glance in a column of mixed rows: the app's trade glyph for trades,
// "upload" for putting an item up for sale, "user" and "unlock" for changes to the account.
facet::Icon type_icon(sda::ConfirmationType type) {
    switch (type) {
        case sda::ConfirmationType::Trade: return icons::trade;
        case sda::ConfirmationType::MarketListing: return facet::Icon("upload");
        case sda::ConfirmationType::PhoneNumberChange: return facet::Icon("user");
        case sda::ConfirmationType::AccountRecovery: return facet::Icon("unlock");
        case sda::ConfirmationType::FeatureOptOut: return facet::Icon("settings");
        case sda::ConfirmationType::Unknown:
        default: return facet::Icon("help");
    }
}

ImGuiID row_key(const std::string& account_id, const std::string& conf_id) {
    const std::size_t h = std::hash<std::string>{}(account_id + '\n' + conf_id);
    const auto id = static_cast<ImGuiID>(h ^ (h >> 32));
    return id != 0 ? id : 1;
}

std::string age_text(std::int64_t unix_seconds, std::int64_t now) {
    if (unix_seconds <= 0) return {};
    const std::int64_t d = now - unix_seconds;
    if (d < 60) return tr("Just now");
    if (d < 3600) return trn("{n} min ago", "{n} min ago", d / 60);
    if (d < 86400) return trn("{n} h ago", "{n} h ago", d / 3600);
    if (d < 86400 * 30) return trn("{n} day ago", "{n} days ago", d / 86400);
    return format_date(unix_seconds);
}

std::string date_time_text(std::int64_t unix_seconds) {
    if (unix_seconds <= 0) return {};
    const auto t = static_cast<std::time_t>(unix_seconds);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
    return buf;
}

std::string account_name(const app::AppState& state, const std::string& account_id, const std::string& fallback_login) {
    for (const core::Account& a : state.vault.accounts) {
        if (a.id == account_id) return kit::display_name(state, a);
    }
    if (state.settings.privacy_mode || fallback_login.empty()) return tr(kit::kHiddenLogin);
    return fallback_login;
}

float column_units(float at_least, facet::TextStyle style, float extra, std::initializer_list<const char*> texts) {
    float widest = 0.0F;
    for (const char* text : texts) widest = std::max(widest, facet::MeasureText(style, text).x / facet::Scale());
    return std::max(at_least, std::ceil(widest + extra));
}

namespace {

struct Row {
    const core::Account* account = nullptr;
    sda::Confirmation conf;
    ImGuiID key = 0;
    std::string name;  // display name, for sorting
};

enum class Fix { None, LinkMafile, SignIn, Retry };

struct Problem {
    const core::Account* account = nullptr;
    facet::Tone tone = facet::Tone::Destructive;
    const char* title = "";  // a widget label
    std::string detail;  // what happened and what to do, in plain words
    std::string raw;     // the worker's own English text, for the tooltip; empty for none
    Fix fix = Fix::None;
    bool refreshing = false;
};

// What the workers know right now, copied once per frame so nothing is drawn under the lock.
struct Snapshot {
    std::vector<Row> rows;
    std::vector<Problem> problems;
    std::vector<const core::Account*> refreshing;
    int guarded_accounts = 0;  // accounts with an authenticator
    int checked_accounts = 0;  // of those, accounts with a pending list
    int failed_accounts = 0;   // an error and nothing pending
    std::int64_t last_check = 0;
};

bool contains(const std::string& hay, const char* needle) {
    return hay.find(needle) != std::string::npos;
}

std::optional<Problem> problem_of(const app::AppState& state, const core::Account& a, const PendingList* pl, bool paused) {
    Problem p;
    p.account = &a;
    p.refreshing = pl != nullptr && pl->refreshing;
    const std::string error = pl != nullptr ? pl->last_error : std::string();
    p.raw = error;
    if (!error.empty() && needs_mafile_data(a)) {
        p.tone = facet::Tone::Warning;
        p.title = trl("Needs maFile data");
        p.detail = tr("The authenticator is missing the secrets confirmations need. Link this account's maFile.");
        p.fix = Fix::LinkMafile;
        return p;
    }
    if (paused) {
        p.tone = facet::Tone::Warning;
        p.title = trl("Paused");
        p.detail = trn("Its sign-in failed {n} time in a row, so Refresh all accounts skips it. Try it once by hand.",
                       "Its sign-in failed {n} times in a row, so Refresh all accounts skips it. Try it once by hand.",
                       state.settings.confirmations.permanent_failure_threshold);
        p.fix = Fix::Retry;
        return p;
    }
    if (error.empty()) return std::nullopt;
    if (contains(error, "no stored password")) {
        p.title = trl("Signed out");
        p.detail = tr("The session ended and no password is stored, so the app cannot sign in again on its own. "
                      "Sign in again.");
        p.fix = Fix::SignIn;
    } else if (error.rfind("auto-relogin failed", 0) == 0) {  // i18n: not shown
        p.title = trl("Sign-in failed");
        p.detail = tr("The app could not sign in again on its own. Sign in again with the password.");
        p.fix = Fix::SignIn;
    } else if (contains(error, "rate-limited") || contains(error, "429")) {
        p.tone = facet::Tone::Warning;
        p.title = trl("Steam asked to wait");
        p.detail = tr("Steam is limiting requests from this PC for a moment. Wait a minute, then try again.");
        p.fix = Fix::Retry;
    } else if (error.rfind("maFile", 0) == 0) {
        p.title = trl("maFile not linked");
        p.detail = tr("The chosen file could not be used for this account. Pick this account's own maFile.");
        p.fix = Fix::LinkMafile;
    } else {
        p.title = trl("Could not load");
        p.detail = tr("Steam did not send this account's confirmations. Try again in a moment.");
        p.fix = Fix::Retry;
    }
    return p;
}

Snapshot take_snapshot(const app::AppState& state) {
    Snapshot s;
    std::unordered_map<std::string, PendingList> lists;
    {
        std::lock_guard lk(g_mtx);
        lists = g_lists;
    }
    for (const core::Account& a : state.vault.accounts) {
        if (!a.sda.has_value()) continue;
        ++s.guarded_accounts;
        if (const auto it = state.conf_last_refresh_unix.find(a.id); it != state.conf_last_refresh_unix.end()) {
            s.last_check = std::max(s.last_check, it->second);
        }
        const bool paused = state.conf_permanent_failure.count(a.id) != 0;
        const auto it = lists.find(a.id);
        const PendingList* pl = it != lists.end() ? &it->second : nullptr;
        if (auto p = problem_of(state, a, pl, paused)) s.problems.push_back(std::move(*p));
        if (pl == nullptr) continue;
        ++s.checked_accounts;
        if (pl->refreshing) s.refreshing.push_back(&a);
        if (!pl->last_error.empty() && pl->items.empty() && !pl->refreshing) ++s.failed_accounts;
        if (pl->items.empty()) continue;
        const std::string name = kit::display_name(state, a);
        for (const auto& c : pl->items) s.rows.push_back({&a, c, row_key(a.id, c.id), name});
    }
    return s;
}

void gap(float units) {
    ImGui::Dummy(ImVec2(0.0F, facet::Px(units)));
}

bool sort_less(const Row& a, const Row& b, int column) {
    switch (column) {
        case 0:
            if (a.name != b.name) return a.name < b.name;
            break;
        case 1:
            if (a.conf.headline != b.conf.headline) return a.conf.headline < b.conf.headline;
            break;
        default: break;
    }
    return a.conf.creation_unix < b.conf.creation_unix;
}

void sort_rows(std::vector<Row>& rows, int column, bool ascending) {
    std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        return ascending ? sort_less(a, b, column) : sort_less(b, a, column);
    });
}

std::vector<Pick> picks_of(const std::vector<const Row*>& rows) {
    std::vector<Pick> picks;
    picks.reserve(rows.size());
    for (const Row* r : rows) picks.push_back({r->account->id, r->conf});
    return picks;
}

bool auto_approve_on(const app::AppState& state) {
    const auto& c = state.settings.confirmations;
    return c.auto_approve_enabled && (c.auto_approve_market || c.auto_approve_phone_change);
}

float rest_height_units() {
    return std::max(0.0F, ImGui::GetContentRegionAvail().y / facet::Scale());
}

// --- Header -----------------------------------------------------------------------------------

void refresh_button(app::AppState& state, const ViewState& v, const Snapshot& snap) {
    std::string label;
    bool disabled = false;
    bool loading = false;
    std::string tip;
    const core::Account* only = v.account_filter.empty() ? nullptr : state.find_account(v.account_filter);
    if (only != nullptr) {
        loading = std::find(snap.refreshing.begin(), snap.refreshing.end(), only) != snap.refreshing.end();
        const auto cd = refresh_cooldown_remaining(state, only->id);
        if (cd > 0) {
            label = trn("Refresh in {n} s", "Refresh in {n} s", cd) + "###refresh";
            disabled = true;
            tip = tr("Each account can be checked again a few seconds after its last check.");
        } else {
            label = trl("Refresh this account###refresh");
        }
        ImGui::BeginDisabled(disabled);
        if (facet::Button(label.c_str(), {.icon = facet::Icon("refresh"), .loading = loading})) {
            submit_account_refresh(state, *only);
        }
        ImGui::EndDisabled();
    } else {
        const int total = state.conf_refresh_all_total.load(std::memory_order_relaxed);
        const int done = state.conf_refresh_all_done.load(std::memory_order_relaxed);
        loading = total > 0 && done < total;
        int eligible = 0;
        int ready = 0;
        std::int64_t soonest = 0;
        for (const core::Account& a : state.vault.accounts) {
            if (!a.sda.has_value() || state.conf_permanent_failure.count(a.id) != 0) continue;
            ++eligible;
            const auto cd = refresh_cooldown_remaining(state, a.id);
            if (cd == 0) {
                ++ready;
            } else if (soonest == 0 || cd < soonest) {
                soonest = cd;
            }
        }
        if (eligible > 0 && ready == 0) {
            label = trn("Refresh in {n} s", "Refresh in {n} s", soonest) + "###refresh";
            disabled = true;
            tip = tr("Every account was checked moments ago. Each one can be checked again after its cooldown.");
        } else {
            label = trl("Refresh all accounts###refresh");
            if (eligible == 0) {
                disabled = true;
                tip = tr("Every account is paused after repeated sign-in failures. Try them one by one under Needs "
                         "attention.");
            } else if (ready < eligible) {
                tip = trn("{n} account was checked moments ago and will be skipped.",
                          "{n} accounts were checked moments ago and will be skipped.", eligible - ready);
            }
        }
        ImGui::BeginDisabled(disabled);
        if (facet::Button(label.c_str(), {.icon = facet::Icon("refresh"), .loading = loading})) refresh_all(state);
        ImGui::EndDisabled();
    }
    if (!tip.empty()) facet::ItemTooltip("%s", tip.c_str());
}

void draw_header(app::AppState& state, ViewState& v, const Snapshot& snap) {
    // The context line says each fact once: the count while something waits, otherwise when the
    // last check finished, and which accounts are being checked right now.
    std::string context;
    if (!snap.rows.empty()) {
        std::unordered_set<const core::Account*> accounts;
        for (const Row& r : snap.rows) accounts.insert(r.account);
        context = trn("{n} waiting on {accounts}", "{n} waiting on {accounts}",
                      static_cast<std::int64_t>(snap.rows.size()),
                      trn("{n} account", "{n} accounts", static_cast<std::int64_t>(accounts.size())));
    } else if (snap.last_check > 0 && snap.refreshing.empty()) {
        const std::int64_t now = now_seconds();
        context = now - snap.last_check < 60 ? std::string(tr("Last checked just now"))
                                             : trf("Last checked {age}", age_text(snap.last_check, now));
    }
    if (!snap.refreshing.empty()) {
        if (!context.empty()) context += " \xC2\xB7 ";
        context += snap.refreshing.size() == 1
                       ? trf("Checking {account}", kit::display_name(state, *snap.refreshing.front()))
                       : trn("Checking {n} account", "Checking {n} accounts",
                             static_cast<std::int64_t>(snap.refreshing.size()));
    }

    kit::PageHeaderScope header(tr("Confirmations"), {.context = context.empty() ? nullptr : context.c_str()});
    refresh_button(state, v, snap);
    if (facet::Button(trl("History"), {.icon = facet::Icon("clock")})) v.history_open = true;
    const bool scanning = g_scan_in_progress.load();
    if (facet::Button(trl("Scan folder for maFiles"), {.icon = facet::Icon("folder"), .loading = scanning})) {
        scan_folder_for_mafiles(state);
    }
    facet::ItemTooltip("%s", tr("Links maFiles to the accounts that are missing their authenticator secrets"));
}

// --- Filter row and bulk row ------------------------------------------------------------------

void select_all_checkbox(ViewState& v, const std::vector<Row>& shown, int n_selected) {
    facet::CheckState all = n_selected == 0                                  ? facet::CheckState::Off
                            : n_selected == static_cast<int>(shown.size()) ? facet::CheckState::On
                                                                             : facet::CheckState::Mixed;
    ImGui::BeginDisabled(shown.empty());
    if (facet::Checkbox(trl("Select all"), &all)) {
        if (all == facet::CheckState::On) {
            for (const Row& r : shown) v.selection.SetItemSelected(r.key, true);
        } else {
            v.selection.Clear();
        }
    }
    ImGui::EndDisabled();
    facet::ItemTooltip("%s", tr("Ctrl, Shift and Ctrl+A select rows in the table too"));
}

// The narrow layout's way to the overview: a button that says what needs a look.
std::string overview_label(const Snapshot& snap) {
    return (snap.problems.empty()
                ? std::string(tr("Auto-approve is on"))
                : trn("{n} needs attention", "{n} need attention", static_cast<std::int64_t>(snap.problems.size()))) +
           "###overview";
}
void overview_button(app::AppState& state, ViewState& v, const Snapshot& snap, float width_units);

// Why one row: the filters narrow the table right under them, and selecting acts on what they
// leave. In the narrow layout the overview hangs off its end.
void draw_filter_bar(app::AppState& state, ViewState& v, const Snapshot& snap, const std::vector<Row>& account_rows,
                     const std::vector<Row>& shown, int n_selected, bool wide, float row_w) {
    const facet::Theme& t = facet::T();
    const float start_x = ImGui::GetCursorPosX();
    select_all_checkbox(v, shown, n_selected);
    ImGui::SameLine(0.0F, facet::Px(t.spacing.lg));
    if (state.settings.confirmations.show_account_search) {
        kit::account_picker("##account", state, &v.account_filter,
                            {.filter = &kit::has_authenticator,
                             .placeholder = tr("All accounts"),
                             .empty_text = tr("No account has an authenticator"),
                             .width = 200.0F});
        if (!v.account_filter.empty()) {
            ImGui::SameLine(0.0F, facet::Px(t.spacing.xs));
            if (facet::IconButton(trl("Show all accounts"), facet::Icon("close"))) v.account_filter.clear();
        }
        ImGui::SameLine(0.0F, facet::Px(t.spacing.md));
    }

    // Chips with nothing behind them are left out; a chip still selected stays so it can be undone.
    int counts[kKindCount] = {};
    for (const Row& r : account_rows) ++counts[static_cast<int>(kind_of(r.conf.type))];
    const char* const names[kKindCount] = {trl("Trades"), trl("Market listings"), trl("Account changes"), trl("Other")};
    std::string details[kKindCount];
    facet::ChoiceItem items[kKindCount];
    bool* flags[kKindCount] = {};
    bool shown_flags[kKindCount] = {};
    int n_items = 0;
    for (int i = 0; i < kKindCount; ++i) {
        if (counts[i] == 0 && !v.kinds[i]) continue;
        details[i] = kit::format_count(counts[i]);
        items[n_items] = {.label = names[i], .detail = details[i].c_str()};
        flags[n_items] = &v.kinds[i];
        shown_flags[n_items] = v.kinds[i];
        ++n_items;
    }

    const bool problems = !snap.problems.empty() || auto_approve_on(state);
    const float button_w =
        (!wide && problems)
            ? std::max(176.0F, kit::fit_width(overview_label(snap).c_str(), facet::ControlSize::Inherit, true))
            : 0.0F;
    const float used_w = (ImGui::GetCursorPosX() - start_x) / facet::Scale();
    const float chips_w = row_w - used_w - button_w - (button_w > 0.0F ? t.spacing.sm : 0.0F);
    if (n_items > 0 && chips_w > 0.0F) {
        if (facet::ChipGroup("##kinds", std::span<bool>(shown_flags, static_cast<std::size_t>(n_items)),
                             std::span<const facet::ChoiceItem>(items, static_cast<std::size_t>(n_items)),
                             {.singleLine = true, .width = chips_w})) {
            for (int i = 0; i < n_items; ++i) *flags[i] = shown_flags[i];
        }
    }
    if (button_w > 0.0F) {
        ImGui::SameLine(0.0F, facet::Px(t.spacing.sm));
        overview_button(state, v, snap, button_w);
    }
}

// Why the bulk row takes the filter row's place in the narrow layout: there is no side column
// to hold the decision, and the row keeps the filter row's height so the table does not move.
void draw_bulk_row(app::AppState& state, ViewState& v, const std::vector<const Row*>& selected) {
    const int n = static_cast<int>(selected.size());
    facet::BeginStack("##bulk", {.orientation = facet::Orientation::Horizontal,
                                 .align = facet::LayoutAlign::Center,
                                 .width = facet::AvailableWidthUnits()});
    const std::string clear = trf("Clear selection ({count})", kit::format_count(n)) + "###clear-selection";
    if (facet::Button(clear.c_str(), {.variant = facet::ButtonVariant::Plain, .icon = facet::Icon("close")})) {
        v.selection.Clear();
    }
    facet::StackSpacer();
    const std::string deny = trf("Deny selected ({count})", kit::format_count(n)) + "###deny-selected";
    const std::string approve = trf("Approve selected ({count})", kit::format_count(n)) + "###approve-selected";
    if (kit::quiet_destructive_button(deny.c_str(), facet::Icon("close"))) ask_decision(state, picks_of(selected), false);
    if (facet::Button(approve.c_str(), {.variant = facet::ButtonVariant::Primary, .icon = facet::Icon("check")})) {
        ask_decision(state, picks_of(selected), true);
    }
    facet::EndStack();
}

// --- The table --------------------------------------------------------------------------------

float table_row_units() {
    const facet::Theme& t = facet::T();
    return t.list.rowHeightLarge + t.spacing.sm;
}

// Why a sortable multi-select table: decisions are made across accounts, in bulk when they are
// routine, so every pending confirmation is one row with its account, what it is and its age.
// The kind leads the second line of the description, so the description keeps the width.
void draw_table(app::AppState& state, ViewState& v, std::vector<Row>& shown, facet::DataState data_state,
                float width_units, float height_units) {
    v.selection.UserData = &shown;
    v.selection.AdapterIndexToStorageId = [](ImGuiSelectionBasicStorage* self, int index) -> ImGuiID {
        const auto* rows = static_cast<const std::vector<Row>*>(self->UserData);
        if (rows == nullptr || index < 0 || index >= static_cast<int>(rows->size())) return 0;
        return (*rows)[static_cast<std::size_t>(index)].key;
    };
    const std::int64_t now = now_seconds();
    const facet::Theme& t = facet::T();
    const float sort_arrow = t.spacing.lg;
    const float age_w = column_units(80.0F, facet::TextStyle::Body, 0.0F,
                                     {trn("{n} min ago", "{n} min ago", 59).c_str(),
                                      trn("{n} day ago", "{n} days ago", 29).c_str(), tr("Just now")});
    const float actions_w = kit::fit_width(trl("Approve"), facet::ControlSize::Small, true) + t.spacing.lg +
                            t.metrics.controlHeightSmall;
    const facet::DataTableColumn columns[] = {
        {.label = trl("Account"), .width = 176.0F},
        {.label = trl("Details")},
        {.label = trl("Created"),
         .width = column_units(age_w, facet::TextStyle::Body, sort_arrow, {tr("Created")}),
         .flags = ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending},
        {.label = "##actions", .width = std::max(124.0F, actions_w), .flags = ImGuiTableColumnFlags_NoSort},
    };
    kit::refit_columns("##pending", columns);
    if (facet::BeginDataTable("##pending", columns, static_cast<int>(shown.size()), &v.selection,
                              {.sortable = true, .rowHeight = table_row_units(), .state = data_state,
                               .width = width_units, .height = height_units})) {
        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsDirty) {
            if (specs->SpecsCount > 0) {
                v.sort_column = specs->Specs[0].ColumnIndex;
                v.sort_ascending = specs->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            }
            specs->SpecsDirty = false;
            sort_rows(shown, v.sort_column, v.sort_ascending);
        }
        facet::RowRange rows;
        while (facet::NextVisibleRows(&rows)) {
            for (int i = rows.first; i < rows.last; ++i) {
                const Row& r = shown[static_cast<std::size_t>(i)];
                ImGui::PushID(static_cast<int>(r.key));
                if (facet::DataTableRow(i)) v.detail_key = r.key;

                ImGui::TableNextColumn();
                {
                    kit::RowCell cell;
                    bool picked = v.selection.Contains(r.key);
                    if (facet::Checkbox("##pick", &picked)) v.selection.SetItemSelected(r.key, picked);
                    cell.next();
                    kit::account_row(state, *r.account);
                }

                ImGui::TableNextColumn();
                {
                    kit::RowCell cell;
                    std::string second = type_title(r.conf.type);
                    if (!r.conf.summary.empty()) second += " \xC2\xB7 " + r.conf.summary;
                    facet::BeginStack("##what", {.gap = facet::Gap::None});
                    facet::TruncatedText(r.conf.headline.c_str());
                    facet::TruncatedText(second.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
                    facet::EndStack();
                }

                ImGui::TableNextColumn();
                {
                    kit::RowCell cell;
                    const std::string age = age_text(r.conf.creation_unix, now);
                    facet::StyledText(age.c_str(), {.secondary = true});
                    facet::ItemTooltip("%s", date_time_text(r.conf.creation_unix).c_str());
                }

                ImGui::TableNextColumn();
                {
                    kit::RowCell cell({.gap = facet::Gap::Loose});
                    if (facet::Button(trl("Approve"), {.icon = facet::Icon("check"), .size = facet::ControlSize::Small})) {
                        if (risky(r.conf.type)) {
                            ask_decision(state, {{r.account->id, r.conf}}, true);
                        } else {
                            respond(state, {{r.account->id, r.conf}}, true);
                        }
                    }
                    cell.next();
                    if (facet::IconButton(trl("Deny"), facet::Icon("close"),
                                          {.variant = facet::ButtonVariant::Secondary,
                                           .size = facet::ControlSize::Small})) {
                        ask_decision(state, {{r.account->id, r.conf}}, false);
                    }
                }
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }
    v.selection.UserData = nullptr;
}

// --- Context: overview, one confirmation, a selection -----------------------------------------

void fix_button(app::AppState& state, const Problem& p) {
    const core::Account& a = *p.account;
    switch (p.fix) {
        case Fix::LinkMafile:
            if (facet::Button(trl("Link maFile"), {.size = facet::ControlSize::Small, .loading = p.refreshing})) {
                link_mafile_for_account(state, a);
            }
            break;
        case Fix::SignIn:
            if (facet::Button(trl("Sign in again"), {.size = facet::ControlSize::Small})) {
                kit::go_to(state, app::Screen::AddAccount);
            }
            facet::ItemTooltip("%s", tr("Opens Add account, where signing in with the password stores a new session"));
            break;
        case Fix::Retry: {
            const auto cd = refresh_cooldown_remaining(state, a.id);
            const std::string label = cd > 0 ? trn("Try again in {n} s", "Try again in {n} s", cd) + "###retry"
                                             : std::string(trl("Try again###retry"));
            ImGui::BeginDisabled(cd > 0);
            if (facet::Button(label.c_str(), {.size = facet::ControlSize::Small, .loading = p.refreshing})) {
                submit_account_refresh(state, a);
            }
            ImGui::EndDisabled();
            break;
        }
        case Fix::None: break;
    }
}

// Why a hint first and then the problems: the column tells a first-time user how to use the
// table, and each problem is an account with its own fix, grouped under one header.
void draw_overview(app::AppState& state, ViewState& v, const Snapshot& snap, bool with_hint) {
    const facet::Theme& t = facet::T();
    if (with_hint) {
        facet::StyledText(tr("Select a confirmation to see what it is, or tick several to approve or deny them "
                             "together."),
                          {.secondary = true, .wrap = true});
    }
    if (!snap.problems.empty()) {
        if (with_hint) gap(t.spacing.lg);
        const std::string count = trn("{n} account needs attention", "{n} accounts need attention",
                                      static_cast<std::int64_t>(snap.problems.size()));
        (void)facet::SectionHeader(trl("Needs attention"), {.description = count.c_str(), .divider = true});
        for (std::size_t i = 0; i < snap.problems.size(); ++i) {
            const Problem& p = snap.problems[i];
            ImGui::PushID(p.account->id.c_str());
            if (i > 0) {
                gap(t.spacing.xs);
                facet::Separator();
                gap(t.spacing.xs);
            }
            kit::account_row(state, *p.account,
                             {.layout = kit::AccountRowOptions::Layout::OneLine, .show_login = false});
            facet::StatusPill(p.title, {.tone = p.tone, .size = facet::ControlSize::Small});
            facet::StyledText(p.detail.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
            if (!p.raw.empty()) facet::ItemTooltip("%s", trf("Details: {error}", tr_msg(p.raw)).c_str());
            fix_button(state, p);
            ImGui::PopID();
        }
    }
    if (auto_approve_on(state)) {
        const auto& c = state.settings.confirmations;
        gap(t.spacing.lg);
        (void)facet::SectionHeader(trl("Auto-approve is on"), {.divider = true});
        const char* message = c.auto_approve_market && c.auto_approve_phone_change
                                  ? tr("Market listings and phone number changes are approved automatically as soon as "
                                       "they are found. Each one is recorded in history.")
                              : c.auto_approve_market
                                  ? tr("Market listings are approved automatically as soon as they are found. Each one "
                                       "is recorded in history.")
                                  : tr("Phone number changes are approved automatically as soon as they are found. Each "
                                       "one is recorded in history.");
        facet::StyledText(message, {.wrap = true});
        gap(t.spacing.sm);
        if (facet::Link(trl("Change in settings"))) kit::open_settings(state, SettingsCategory::SteamGuard);
        ImGui::SameLine(0.0F, facet::Px(t.spacing.lg));
        if (facet::Link(trl("Show history"))) v.history_open = true;
    }
}

void overview_button(app::AppState& state, ViewState& v, const Snapshot& snap, float width_units) {
    if (facet::Button(overview_label(snap).c_str(), {.icon = facet::Icon("warning"), .width = width_units})) {
        v.overview_open = !v.overview_open;
    }
    if (facet::BeginPopover("##overview-popover", &v.overview_open,
                            {.placement = facet::PopoverPlacement::Below, .width = 320.0F})) {
        draw_overview(state, v, snap, false);
        facet::EndPopover();
    }
}

// Why the decision for a selection reads as one block: the count, what is included and the two
// outcomes, with Approve as the view's one filled button and Deny quiet beside it.
void draw_selection(app::AppState& state, ViewState& v, const std::vector<const Row*>& selected) {
    const facet::Theme& t = facet::T();
    const int n = static_cast<int>(selected.size());
    std::unordered_set<const core::Account*> accounts;
    std::vector<sda::ConfirmationType> types;
    for (const Row* r : selected) {
        accounts.insert(r->account);
        types.push_back(r->conf.type);
    }
    facet::Text(facet::TextStyle::Title3, "%s", trf("{count} selected", kit::format_count(n)).c_str());
    const std::string what = trf("{confirmations} on {accounts}.", breakdown(types),
                                 trn("{n} account", "{n} accounts", static_cast<std::int64_t>(accounts.size())));
    facet::StyledText(what.c_str(), {.secondary = true, .wrap = true});
    if (std::any_of(types.begin(), types.end(), &risky)) {
        gap(t.spacing.sm);
        facet::StyledText(tr("Account recoveries and phone number changes are left out of a bulk approve unless you "
                             "include them in the next step."),
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    }
    gap(t.spacing.lg);
    const std::string approve = trf("Approve selected ({count})", kit::format_count(n)) + "###approve-selected";
    const std::string deny = trf("Deny selected ({count})", kit::format_count(n)) + "###deny-selected";
    if (facet::Button(approve.c_str(), {.variant = facet::ButtonVariant::Primary, .icon = facet::Icon("check")})) {
        ask_decision(state, picks_of(selected), true);
    }
    gap(t.spacing.sm);
    if (kit::quiet_destructive_button(deny.c_str(), facet::Icon("close"))) ask_decision(state, picks_of(selected), false);
    gap(t.spacing.sm);
    if (facet::Button(trl("Clear selection"), {.variant = facet::ButtonVariant::Plain})) v.selection.Clear();
}

// Why the decision sits right under the description: the column answers "what am I approving"
// and lets the user act before the facts of where it came from.
void draw_detail(app::AppState& state, const Row& r) {
    const facet::Theme& t = facet::T();
    const sda::Confirmation& c = r.conf;
    if (!c.icon_url.empty()) {
        if (ID3D11ShaderResourceView* tex = widgets::texture_for(c.icon_url)) {
            facet::ImageView("##item-picture", tex,
                             {.fit = facet::ImageFit::Contain, .corners = facet::Radius::Element, .showStates = false,
                              .width = 64.0F, .height = 64.0F});
        }
    }
    facet::Badge(type_title(c.type), {.icon = type_icon(c.type)});
    facet::StyledText(c.headline.c_str(), {.style = facet::TextStyle::Title3, .wrap = true});
    if (!c.summary.empty()) facet::StyledText(c.summary.c_str(), {.secondary = true, .wrap = true});
    gap(t.spacing.md);
    if (facet::Button(trl("Approve"), {.variant = facet::ButtonVariant::Primary, .icon = facet::Icon("check")})) {
        if (risky(c.type)) {
            ask_decision(state, {{r.account->id, c}}, true);
        } else {
            respond(state, {{r.account->id, c}}, true);
        }
    }
    ImGui::SameLine(0.0F, facet::Px(t.spacing.sm));
    if (kit::quiet_destructive_button(trl("Deny"), facet::Icon("close"))) ask_decision(state, {{r.account->id, c}}, false);
    gap(t.spacing.lg);

    const std::string name = kit::display_name(state, *r.account);
    const std::string login = kit::login_text(state, *r.account);
    const std::string created = date_time_text(c.creation_unix) + " (" + age_text(c.creation_unix, now_seconds()) + ")";
    (void)facet::SectionHeader(trl("Where it came from"), {.divider = true});
    {
        const char* source = c.type == sda::ConfirmationType::Trade           ? N_("Trade offer")
                             : c.type == sda::ConfirmationType::MarketListing ? N_("Listing")
                                                                              : N_("Source");
        const float label_w = column_units(88.0F, facet::TextStyle::Body, t.spacing.md,
                                           {tr("Account"), tr("Login"), tr("Created"), tr("Confirmation"), tr(source)});
        facet::KeyValueListScope list("##facts-list", {.labelWidth = label_w, .copyable = true});
        facet::KeyValue(trl("Account"), name.c_str());
        if (login != name) facet::KeyValue(trl("Login"), login.c_str());
        if (c.creation_unix > 0) facet::KeyValue(trl("Created"), created.c_str());
        facet::KeyValue(trl("Confirmation"), c.id.c_str());
        if (!c.creator_id.empty()) facet::KeyValue(trl(source), c.creator_id.c_str());
    }
    if (c.type == sda::ConfirmationType::Trade) {
        gap(t.spacing.sm);
        if (facet::Link(trl("See both sides in Trade offers"))) kit::go_to(state, app::Screen::TradeOffers);
    }
}

// The main area: the table, or the state that replaces it. `width_units` 0 fills.
void draw_main(app::AppState& state, ViewState& v, const Snapshot& snap, std::vector<Row>& shown, float width_units) {
    const bool loaded = state.pending_confirmations_loaded.load(std::memory_order_relaxed);
    const float h = rest_height_units();
    if (!snap.rows.empty() && shown.empty()) {
        if (kit::empty_state(trl("No confirmations match the filters"),
                             {.message = trn("{n} confirmation is hidden by the account or type filter.",
                                             "{n} confirmations are hidden by the account or type filter.",
                                             static_cast<std::int64_t>(snap.rows.size()))
                                             .c_str(),
                              .icon = facet::Icon("filter"),
                              .action_label = trl("Clear filters"),
                              .width = width_units,
                              .height = h})) {
            v.account_filter.clear();
            std::fill(std::begin(v.kinds), std::end(v.kinds), false);
        }
    } else if (snap.rows.empty() && (!snap.refreshing.empty() || (!loaded && snap.checked_accounts > 0))) {
        draw_table(state, v, shown, facet::DataState::Loading, width_units, h);
    } else if (snap.rows.empty() && snap.checked_accounts > 0 && snap.failed_accounts == snap.checked_accounts) {
        if (kit::empty_state(trl("No account could be checked"),
                             {.message = tr("Each account's problem and its fix are listed under Needs attention."),
                              .icon = facet::Icon("error"),
                              .action_label = trl("Try again"),
                              .action_icon = facet::Icon("refresh"),
                              .tone = facet::Tone::Destructive,
                              .width = width_units,
                              .height = h})) {
            refresh_all(state);
        }
    } else if (snap.rows.empty()) {
        (void)kit::empty_state(trl("Nothing is waiting for confirmation"),
                               {.message = tr("New trades, listings and account changes show up here when an account "
                                              "is checked."),
                                .icon = icons::confirmations,
                                .width = width_units,
                                .height = h});
    } else {
        draw_table(state, v, shown, facet::DataState::Ready, width_units, h);
    }
}

}  // namespace

// Why a table with a context column beside it: everything pending across accounts is one list
// to decide on, so the table is the hero and gets the page; what belongs to the current
// selection (an overview, one confirmation, or a bulk decision) sits beside it on its own card,
// top-aligned with the table. Below about 960 units the column would squeeze the descriptions,
// so the detail becomes a drawer, the bulk decision takes the filter row's place and the
// overview hangs off a button.
void draw(app::AppState& state) {
    ViewState& v = view();
    {
        std::lock_guard lk(g_mtx);
        if (g_show_scan_modal) {
            g_show_scan_modal = false;
            v.scan_open = true;
        }
    }
    Snapshot snap = take_snapshot(state);

    if (!v.account_filter.empty()) {
        const core::Account* a = state.find_account(v.account_filter);
        if (a == nullptr || !a->sda.has_value() || !state.settings.confirmations.show_account_search) {
            v.account_filter.clear();
        }
    }
    std::vector<Row> account_rows;
    for (const Row& r : snap.rows) {
        if (v.account_filter.empty() || r.account->id == v.account_filter) account_rows.push_back(r);
    }
    const bool any_kind = std::any_of(std::begin(v.kinds), std::end(v.kinds), [](bool b) { return b; });
    std::vector<Row> shown;
    for (const Row& r : account_rows) {
        if (!any_kind || v.kinds[static_cast<int>(kind_of(r.conf.type))]) shown.push_back(r);
    }
    sort_rows(shown, v.sort_column, v.sort_ascending);

    // The selection holds shown rows only, so a bulk action never reaches a hidden one.
    std::vector<const Row*> selected;
    for (const Row& r : shown) {
        if (v.selection.Contains(r.key)) selected.push_back(&r);
    }
    if (static_cast<int>(selected.size()) != v.selection.Size) {
        v.selection.Clear();
        for (const Row* r : selected) v.selection.SetItemSelected(r->key, true);
    }
    const int n_selected = static_cast<int>(selected.size());
    if (n_selected == 1) {
        v.detail_key = selected.front()->key;
    } else if (n_selected == 0 && v.last_selected > 0) {
        v.detail_key = 0;
    }
    v.last_selected = n_selected;
    const Row* detail_row = nullptr;
    for (const Row& r : snap.rows) {
        if (r.key == v.detail_key) detail_row = &r;
    }
    if (detail_row == nullptr) v.detail_key = 0;

    {
        kit::PageScope page("confirmations", {.scroll = false});
        draw_header(state, v, snap);

        if (snap.guarded_accounts == 0) {
            if (kit::empty_state(trl("No account has an authenticator"),
                                 {.message = tr("Confirmations need a linked Steam Guard authenticator. Link one on the "
                                                "Authenticator screen."),
                                  .icon = icons::authenticator,
                                  .action_label = trl("Open Authenticator"),
                                  .height = rest_height_units()})) {
                kit::go_to(state, app::Screen::Authenticator);
            }
        } else {
            const facet::Theme& t = facet::T();
            const float page_w = facet::AvailableWidthUnits();
            const bool wide = page_w >= 960.0F;
            const float column_w = 300.0F;
            const float main_w = wide ? page_w - column_w - t.spacing.lg : page_w;

            // The filter row spans the table's width only, so the context card beside the table
            // starts on the table's top edge.
            if (!wide && n_selected >= 2) {
                draw_bulk_row(state, v, selected);
                gap(t.spacing.md);
            } else if (!snap.rows.empty()) {
                draw_filter_bar(state, v, snap, account_rows, shown, n_selected, wide, main_w);
                gap(t.spacing.md);
            }

            if (wide) {
                const float h = rest_height_units();
                ImGui::BeginGroup();
                draw_main(state, v, snap, shown, main_w);
                ImGui::EndGroup();
                ImGui::SameLine(0.0F, facet::Px(t.spacing.lg));
                const char* title = n_selected >= 2         ? trl("Selection###context")
                                    : detail_row != nullptr ? trl("Details###context")
                                                            : trl("Overview###context");
                facet::BeginCard(title, {.width = column_w, .height = h});
                // The card adds its header and padding around the scroll area, so the scroll area
                // leaves the overhang measured last frame free and the card ends on the table's
                // bottom edge.
                if (facet::BeginScrollArea("##context-scroll", {.height = -std::max(1.0F, v.card_trim)})) {
                    if (n_selected >= 2) {
                        draw_selection(state, v, selected);
                    } else if (detail_row != nullptr) {
                        draw_detail(state, *detail_row);
                    } else {
                        draw_overview(state, v, snap, !snap.rows.empty());
                    }
                    facet::EndScrollArea();
                }
                facet::EndCard();
                const float over = ImGui::GetItemRectSize().y / facet::Scale() - h;
                if (over > 0.5F || over < -0.5F) v.card_trim = std::max(1.0F, v.card_trim + over);
            } else {
                draw_main(state, v, snap, shown, 0.0F);
                const bool want = detail_row != nullptr && n_selected < 2;
                v.drawer_open = want;
                if (facet::BeginDrawer(trl("Details###conf-drawer"), &v.drawer_open,
                                       {.side = facet::DrawerSide::End, .extent = 340.0F, .modal = false})) {
                    if (detail_row != nullptr) draw_detail(state, *detail_row);
                    facet::EndDrawer();
                }
                if (want && !v.drawer_open) {
                    v.detail_key = 0;
                    v.selection.Clear();
                }
            }
        }

        draw_decision(state, v);
        draw_history(state, v);
        draw_scan_result(state, v);
    }
}

}  // namespace sam::ui::screens::confirmations_view

SAM_KIT_TRANSIENT_RESET(confirmations_reset, &sam::ui::screens::confirmations_view::reset_on_lock)
SAM_KIT_SCREEN_LEAVE(confirmations_leave, sam::app::Screen::Confirmations,
                     &sam::ui::screens::confirmations_view::reset_on_leave)
