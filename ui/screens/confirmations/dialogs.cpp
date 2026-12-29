#include <windows.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "ui/kit/feedback.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/kit/table.hpp"
#include "ui/screens/confirmations/view.hpp"
#include "ui/util.hpp"

namespace sam::ui::screens::confirmations_view {

using namespace confirmations_detail;

namespace {

float dialog_width(float wanted) {
    const float room = ImGui::GetMainViewport()->Size.x / facet::Scale() - facet::T().spacing.xxl * 2.0F;
    return std::max(320.0F, std::min(wanted, room));
}

float dialog_table_height(float wanted) {
    const float room = ImGui::GetMainViewport()->Size.y / facet::Scale() - 300.0F;
    return std::max(160.0F, std::min(wanted, room));
}

// Lower case in every script, for searching names and translated texts.
std::string lower(const std::string& s) {
    std::wstring w = to_wide(s);
    CharLowerBuffW(w.data(), static_cast<DWORD>(w.size()));
    return to_utf8(w);
}

const char* source_text(sda::AuditSource source) {
    switch (source) {
        case sda::AuditSource::UserBulk: return tr("You, in bulk");
        case sda::AuditSource::Auto: return tr("Auto-approve");
        case sda::AuditSource::UserSingle:
        default: return trc("decided by", "You");
    }
}

// The texts are English; the table translates them.
struct OutcomeLook {
    const char* title;
    facet::Tone tone;
    const char* icon;
    const char* explanation;
};

OutcomeLook look_of(ScanOutcome outcome) {
    switch (outcome) {
        case ScanOutcome::Linked:
            return {N_("Linked"), facet::Tone::Success, "check",
                    N_("Its identity secret and device ID were added to the account.")};
        case ScanOutcome::Encrypted:
            return {N_("Encrypted"), facet::Tone::Warning, "lock",
                    N_("The file is encrypted. Decrypt it in the Steam Desktop Authenticator first.")};
        case ScanOutcome::Ambiguous:
            return {N_("Matches several accounts"), facet::Tone::Warning, "warning",
                    N_("The file name fits more than one account, so it was left alone.")};
        case ScanOutcome::NoMatch:
            return {N_("Other account"), facet::Tone::Warning, "warning",
                    N_("The file name fits this account, but its content belongs to another one.")};
        case ScanOutcome::MissingSecrets:
            return {N_("No secrets"), facet::Tone::Warning, "warning",
                    N_("The content matches, but it has no identity secret or device ID.")};
        case ScanOutcome::Unreadable:
            return {N_("Unreadable"), facet::Tone::Destructive, "error", N_("The file is not a valid maFile.")};
        case ScanOutcome::NotNeeded:
        default:
            return {N_("Not needed"), facet::Tone::Neutral, "info",
                    N_("No account that is missing maFile data matches this file name.")};
    }
}

int outcome_rank(ScanOutcome outcome) {
    switch (outcome) {
        case ScanOutcome::Linked: return 0;
        case ScanOutcome::NotNeeded: return 2;
        default: return 1;
    }
}

// What the dialog of a decision says. Made in every frame, so it follows the language and
// privacy mode.
struct DecisionText {
    std::string title;
    std::string message;
    std::string warning;  // approve only: why a risky kind needs care; empty for none
    std::string optin;    // bulk approve with risky picks: the opt-in checkbox label
    std::string confirm;
};

// Of the approvals, only the risky kinds ask about a single confirmation.
const char* single_title(sda::ConfirmationType type, bool allow) {
    if (allow) {
        return type == sda::ConfirmationType::AccountRecovery ? tr("Approve this account recovery?")
                                                              : tr("Approve this phone number change?");
    }
    switch (type) {
        case sda::ConfirmationType::Trade: return tr("Deny this trade?");
        case sda::ConfirmationType::MarketListing: return tr("Deny this market listing?");
        case sda::ConfirmationType::PhoneNumberChange: return tr("Deny this phone number change?");
        case sda::ConfirmationType::AccountRecovery: return tr("Deny this account recovery?");
        case sda::ConfirmationType::FeatureOptOut: return tr("Deny this feature opt-out?");
        case sda::ConfirmationType::Unknown:
        default: return tr("Deny this confirmation?");
    }
}

const char* single_action(sda::ConfirmationType type, bool allow) {
    if (allow) {
        return type == sda::ConfirmationType::AccountRecovery ? tr("Approve account recovery")
                                                              : tr("Approve phone number change");
    }
    switch (type) {
        case sda::ConfirmationType::Trade: return tr("Deny trade");
        case sda::ConfirmationType::MarketListing: return tr("Deny market listing");
        case sda::ConfirmationType::PhoneNumberChange: return tr("Deny phone number change");
        case sda::ConfirmationType::AccountRecovery: return tr("Deny account recovery");
        case sda::ConfirmationType::FeatureOptOut: return tr("Deny feature opt-out");
        case sda::ConfirmationType::Unknown:
        default: return tr("Deny confirmation");
    }
}

const char* warning_for(sda::ConfirmationType type) {
    if (type == sda::ConfirmationType::AccountRecovery) {
        return tr("Approving an account recovery lets the device that asked for it take over this account. "
                  "Approve it only if you asked for it yourself.");
    }
    return tr("Approving a phone number change moves this account's Steam Guard phone number. Approve it only if "
              "you are changing the number yourself.");
}

DecisionText text_of(const app::AppState& state, const Decision& d) {
    DecisionText text;
    if (d.picks.empty()) return text;
    const std::string denied = std::string(" ") + tr("Steam cancels what you deny.");
    if (d.picks.size() == 1) {
        const sda::Confirmation& c = d.picks.front().conf;
        const std::string account = account_name(state, d.picks.front().account_id);
        text.title = single_title(c.type, d.allow);
        text.confirm = single_action(c.type, d.allow);
        // A headline that only repeats the kind ("Account recovery") is not quoted again.
        if (lower(c.headline) != lower(type_name(c.type))) {
            text.message = trf("\"{confirmation}\" on {account}.", c.headline, account);
        } else if (!c.summary.empty()) {
            text.message = trf("On {account}: {details}.", account, c.summary);
        } else {
            text.message = trf("On {account}.", account);
        }
        if (d.allow) text.warning = warning_for(c.type);
        else text.message += denied;
        return text;
    }

    std::vector<sda::ConfirmationType> routine;
    std::vector<sda::ConfirmationType> careful;
    std::unordered_map<std::string, int> per_account;
    for (const Pick& p : d.picks) {
        (d.allow && risky(p.conf.type) ? careful : routine).push_back(p.conf.type);
        ++per_account[p.account_id];
    }
    const auto n = static_cast<std::int64_t>(d.picks.size());
    const std::string where = per_account.size() == 1
                                  ? account_name(state, d.picks.front().account_id)
                                  : trn("{n} account", "{n} accounts", static_cast<std::int64_t>(per_account.size()));
    text.title = d.allow ? trn("Approve {n} confirmation?", "Approve {n} confirmations?", n)
                         : trn("Deny {n} confirmation?", "Deny {n} confirmations?", n);
    text.message = routine.empty() ? trf("Nothing routine is selected on {accounts}.", where)
                                   : trf("{confirmations} on {accounts}.", breakdown(routine), where);
    text.message += d.allow ? std::string(" ") + tr("Steam carries approvals out right away.") : denied;
    if (!careful.empty()) {
        text.warning = trf("Left out: {confirmations}. Approving one can hand the account to whoever asked for it.",
                           breakdown(careful));
        text.optin = trf("Also approve {confirmations}", breakdown(careful)) + "###include-risky";
    }
    const int cap = state.settings.confirmations.bulk_size_cap;
    const bool batched =
        cap > 0 && std::any_of(per_account.begin(), per_account.end(), [&](const auto& e) { return e.second > cap; });
    if (batched) {
        text.message += " " + trn("Accounts with more than {n} confirmation are sent in batches.",
                                  "Accounts with more than {n} confirmations are sent in batches.", cap);
    }
    std::int64_t chosen = n;
    if (d.allow && !d.include_risky) chosen -= static_cast<std::int64_t>(careful.size());
    text.confirm = d.allow ? trf("Approve {count}", kit::format_count(chosen)) : trf("Deny {count}", kit::format_count(n));
    return text;
}

}  // namespace

void ask_decision(app::AppState& state, std::vector<Pick> picks, bool allow) {
    if (picks.empty()) return;
    if (allow && picks.size() == 1 && !risky(picks.front().conf.type)) {
        respond(state, picks, true);
        return;
    }
    Decision d;
    d.allow = allow;
    d.picks = std::move(picks);
    d.open = true;
    view().decision = std::move(d);
}

namespace {

void finish(app::AppState& state, ViewState& v, const std::vector<Pick>& picks, bool allow) {
    for (const Pick& p : picks) v.selection.SetItemSelected(row_key(p.account_id, p.conf.id), false);
    respond(state, picks, allow);
}

}  // namespace

// Why approvals get their own dialog: a risky kind shows its warning before the decision, and a
// bulk approve says what it leaves out and lets the user include it on purpose.
void draw_decision(app::AppState& state, ViewState& v) {
    const facet::Theme& t = facet::T();
    Decision& d = v.decision;
    const DecisionText text = text_of(state, d);
    const std::string title = text.title + "###conf-decision";
    const std::string confirm = text.confirm + "###confirm";
    if (!d.allow) {
        const facet::DialogResult result =
            kit::destructive_dialog(title.c_str(), &d.open, text.message.c_str(), confirm.c_str());
        if (result == facet::DialogResult::Confirmed) finish(state, v, d.picks, false);
        if (result != facet::DialogResult::None) d = Decision{};
        return;
    }
    if (!facet::BeginModal(title.c_str(), &d.open, {.width = dialog_width(460.0F)})) {
        if (!d.picks.empty() && !d.open) d = Decision{};
        return;
    }
    std::vector<Pick> chosen;
    for (const Pick& p : d.picks) {
        if (d.include_risky || !risky(p.conf.type) || d.picks.size() == 1) chosen.push_back(p);
    }
    facet::StyledText(text.message.c_str(), {.wrap = true});
    if (!text.warning.empty()) {
        ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.sm)));
        facet::InlineAlert("##risk", nullptr, text.warning.c_str(), {.tone = facet::Tone::Warning});
    }
    if (!text.optin.empty()) {
        ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.sm)));
        facet::Checkbox(text.optin.c_str(), &d.include_risky);
    }
    ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.lg)));
    bool done = false;
    facet::BeginStack("##decision-actions", {.orientation = facet::Orientation::Horizontal,
                                             .width = facet::AvailableWidthUnits()});
    facet::StackSpacer();
    if (facet::Button(trl("Cancel"))) done = true;
    ImGui::BeginDisabled(chosen.empty());
    if (facet::Button(confirm.c_str(),
                      {.variant = facet::ButtonVariant::Primary, .icon = facet::Icon("check")})) {
        finish(state, v, chosen, true);
        done = true;
    }
    ImGui::EndDisabled();
    facet::EndStack();
    facet::EndModal();
    if (done) d = Decision{};
}

// Why a modal holding a filterable table: the log is looked up now and then, by account or by
// decision, and closes back onto the pending list it explains.
void draw_history(app::AppState& state, ViewState& v) {
    const facet::Theme& t = facet::T();
    if (!facet::BeginModal(trl("Confirmation history"), &v.history_open, {.width = dialog_width(800.0F)})) return;

    facet::SearchField("##history-search", &v.history_query, {.placeholder = tr("Search account or details"), .width = 240.0F});
    ImGui::SameLine(0.0F, facet::Px(t.spacing.sm));
    const char* const actions[] = {trl("All decisions"), trl("Approved"), trl("Denied")};
    facet::SegmentedControl("##history-action", &v.history_action, actions);
    ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.sm)));

    const auto& entries = state.conf_audit.entries();
    const std::string query = lower(v.history_query);
    struct Line {
        const sda::AuditEntry* entry;
        std::string account;
    };
    std::vector<Line> lines;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (v.history_action == 1 && !it->allow) continue;
        if (v.history_action == 2 && it->allow) continue;
        std::string name = account_name(state, it->account_id, it->account_login);
        if (!query.empty()) {
            const bool hit = lower(name).find(query) != std::string::npos ||
                             lower(it->headline).find(query) != std::string::npos ||
                             lower(type_title(it->conf_type)).find(query) != std::string::npos;
            if (!hit) continue;
        }
        lines.push_back({&*it, std::move(name)});
    }

    const float mark_w = t.spacing.sm * 2.0F + 20.0F;  // a badge around its text, with an icon
    const float type_w = column_units(84.0F, facet::TextStyle::Footnote, mark_w,
                                      {type_title(sda::ConfirmationType::Trade, true),
                                       type_title(sda::ConfirmationType::MarketListing, true),
                                       type_title(sda::ConfirmationType::PhoneNumberChange, true),
                                       type_title(sda::ConfirmationType::AccountRecovery, true),
                                       type_title(sda::ConfirmationType::FeatureOptOut, true),
                                       type_title(sda::ConfirmationType::Unknown, true)});
    const float decision_w =
        column_units(96.0F, facet::TextStyle::Footnote, mark_w, {tr("Approved"), tr("Denied"), tr("Decision")});
    const float source_w = column_units(84.0F, facet::TextStyle::Body, 0.0F,
                                        {source_text(sda::AuditSource::UserSingle), source_text(sda::AuditSource::UserBulk),
                                         source_text(sda::AuditSource::Auto), tr("Decided by")});
    const facet::DataTableColumn columns[] = {
        {.label = trl("Time"), .width = 104.0F},
        {.label = trl("Account"), .width = 112.0F},
        {.label = trl("Type"), .width = type_w},
        {.label = trl("Decision"), .width = decision_w},
        {.label = trl("Decided by"), .width = source_w},
        {.label = trl("Details")},
    };
    const char* empty = entries.empty() ? tr("No decision has been recorded yet") : tr("No entry matches the filters");
    kit::refit_columns("##history-table", columns);
    if (facet::BeginDataTable("##history-table", columns, static_cast<int>(lines.size()), nullptr,
                              {.emptyText = empty, .height = dialog_table_height(360.0F)})) {
        facet::RowRange rows;
        while (facet::NextVisibleRows(&rows)) {
            for (int i = rows.first; i < rows.last; ++i) {
                const Line& line = lines[static_cast<std::size_t>(i)];
                const sda::AuditEntry& e = *line.entry;
                ImGui::PushID(i);
                (void)facet::DataTableRow(i);
                ImGui::TableNextColumn();
                const std::string when = date_time_text(e.unix_time);
                facet::StyledText(when.c_str(), {.secondary = true});
                ImGui::TableNextColumn();
                facet::TruncatedText(line.account.c_str());
                ImGui::TableNextColumn();
                facet::Badge(type_title(e.conf_type, true), {.icon = type_icon(e.conf_type)});
                ImGui::TableNextColumn();
                facet::StatusPill(e.allow ? trl("Approved") : trl("Denied"),
                                  {.tone = e.allow ? facet::Tone::Success : facet::Tone::Neutral,
                                   .icon = facet::Icon(e.allow ? "check" : "close"),
                                   .size = facet::ControlSize::Small});
                ImGui::TableNextColumn();
                facet::StyledText(source_text(e.source), {.secondary = true});
                ImGui::TableNextColumn();
                facet::TruncatedText(e.headline.c_str());
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }

    ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.sm)));
    const std::string retention =
        trn("{shown} of {n} entry shown.", "{shown} of {n} entries shown.", static_cast<std::int64_t>(entries.size()),
            kit::format_count(static_cast<std::int64_t>(lines.size()))) +
        " " +
        trn("Entries older than {n} day are removed.", "Entries older than {n} days are removed.",
            state.settings.confirmations.audit_retention_days);
    facet::StyledText(retention.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
    ImGui::SameLine(0.0F, facet::Px(t.spacing.sm));
    if (facet::Link(trl("Change retention"), {.size = facet::ControlSize::Small})) {
        v.history_open = false;
        kit::open_settings(state, SettingsCategory::SteamGuard);
    }
    facet::EndModal();
}

// Why a table: a scan touches many files, and the user needs to see per file what was linked
// to which account and why the rest was left alone.
void draw_scan_result(app::AppState& state, ViewState& v) {
    const facet::Theme& t = facet::T();
    if (!facet::BeginModal(trl("maFile scan"), &v.scan_open, {.width = dialog_width(640.0F)})) return;
    ScanResult r;
    {
        std::lock_guard lk(g_mtx);
        r = g_last_scan;
    }
    int still_missing = 0;
    for (const core::Account& a : state.vault.accounts) {
        if (needs_mafile_data(a)) ++still_missing;
    }

    if (r.targeted == 0) {
        (void)facet::EmptyState(trl("No account is missing maFile data"),
                                {.message = tr("Every account with an authenticator already has its identity secret "
                                               "and device ID, so there was nothing to link."),
                                 .icon = facet::Icon("success")});
    } else {
        const std::string line = trn("Linked {linked} of {n} account that was missing maFile data.",
                                     "Linked {linked} of {n} accounts that were missing maFile data.", r.targeted,
                                     kit::format_count(r.linked));
        facet::StyledText(line.c_str(), {.wrap = true});
        ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.sm)));

        std::stable_sort(r.entries.begin(), r.entries.end(), [](const ScanEntry& a, const ScanEntry& b) {
            return outcome_rank(a.outcome) < outcome_rank(b.outcome);
        });
        const facet::DataTableColumn columns[] = {
            {.label = trl("File")},
            {.label = trl("Account"), .width = 160.0F},
            {.label = trl("Result"),
             .width = column_units(200.0F, facet::TextStyle::Footnote, t.spacing.sm * 2.0F + 20.0F,
                                   {tr(look_of(ScanOutcome::Ambiguous).title)})},
        };
        const float rows_h =
            t.table.headerHeight + t.list.rowHeight * static_cast<float>(std::max<std::size_t>(r.entries.size(), 3)) +
            t.spacing.xs * 2.0F + 1.0F;
        kit::refit_columns("##scan-table", columns);
        if (facet::BeginDataTable("##scan-table", columns, static_cast<int>(r.entries.size()), nullptr,
                                  {.emptyText = tr("The folder holds no .maFile files"),
                                   .height = dialog_table_height(std::min(rows_h, 320.0F))})) {
            facet::RowRange rows;
            while (facet::NextVisibleRows(&rows)) {
                for (int i = rows.first; i < rows.last; ++i) {
                    const ScanEntry& e = r.entries[static_cast<std::size_t>(i)];
                    ImGui::PushID(i);
                    (void)facet::DataTableRow(i);
                    ImGui::TableNextColumn();
                    facet::TruncatedText(e.file.c_str(), {.mode = facet::TruncateMode::Middle});
                    ImGui::TableNextColumn();
                    if (e.account_id.empty()) {
                        facet::StyledText(tr("No match"), {.secondary = true});
                    } else {
                        const std::string name = account_name(state, e.account_id);
                        facet::TruncatedText(name.c_str());
                    }
                    ImGui::TableNextColumn();
                    const OutcomeLook look = look_of(e.outcome);
                    facet::StatusPill(trl(look.title),
                                      {.tone = look.tone, .icon = facet::Icon(look.icon), .size = facet::ControlSize::Small});
                    facet::ItemTooltip("%s", tr(look.explanation));
                    ImGui::PopID();
                }
            }
            facet::EndDataTable();
        }
    }

    if (still_missing > 0) {
        ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.md)));
        const std::string missing = trn("{n} account is still missing maFile data.",
                                        "{n} accounts are still missing maFile data.", still_missing);
        facet::StyledText(missing.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
        ImGui::SameLine(0.0F, facet::Px(t.spacing.sm));
        if (facet::Link(trl("Scan another folder"), {.size = facet::ControlSize::Small})) {
            v.scan_open = false;
            scan_folder_for_mafiles(state);
        }
    }
    facet::EndModal();
}

}  // namespace sam::ui::screens::confirmations_view
