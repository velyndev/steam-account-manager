// The "Import a bundle" method of Add account: choose the .samvault file, unlock it with its
// passphrase, review the accounts in it, and see what was imported. All on the page, in the same
// flow shell as the other methods.

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#include <imgui.h>

#include <facet/core/icons.h>
#include <facet/widgets/selection.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/media.h>

#include "app/app_state.hpp"
#include "core/crypto/secure_string.hpp"
#include "core/i18n/i18n.hpp"
#include "platform/file_dialog.hpp"
#include "ui/kit/feedback.hpp"
#include "ui/screens/add_account/bulk.hpp"
#include "ui/screens/add_account_detail.hpp"
#include "ui/util.hpp"
#include "ui/widgets/bundle_dialogs.hpp"

#ifdef SAM_UI_CAPTURE
#include "app/ui_capture.hpp"
#endif

namespace sam::ui::screens::add_account_detail {

namespace {

constexpr const char* kSteps[] = {N_("Choose a bundle"), N_("Unlock"), N_("Review"), N_("Done")};

struct BundleFlow {
    std::string path;
    std::string path_error;  // in English; empty for none
    widgets::ImportBundleState dialog;
};

BundleFlow& flow() {
    static BundleFlow f;
    return f;
}

void open_bundle(BundleFlow& f) {
    f.path_error.clear();
    // The folder Export everything wrote counts as its bundle.
    const std::filesystem::path given(to_wide(trim_path(f.path)));
    const std::filesystem::path p = core::store::bundle_in(given);
    std::error_code ec;
    if (p.empty()) {
        f.path_error = N_("No .samvault file in this folder.");
        return;
    }
    if (!std::filesystem::is_regular_file(p, ec)) {
        f.path_error = N_("Nothing exists at this path.");
        return;
    }
    widgets::request_import_bundle(f.dialog, p);
}

void pick(app::AppState& state, BundleFlow& f) {
    platform::file_dialog::Options opts;
    opts.parent = state.main_hwnd;
    opts.title = to_wide(tr("Choose a bundle"));
    opts.filters = {{to_wide(tr("Steam Account Manager bundle (*.samvault)")), L"*.samvault"},
                    {to_wide(tr("All files (*.*)")), L"*.*"}};
    const auto picked = platform::file_dialog::open_file(opts);
    if (picked.ok) {
        f.path = to_utf8(picked.path.wstring());
        open_bundle(f);
    }
}

void back_to_choose(BundleFlow& f) {
    widgets::reset_import_bundle(f.dialog);
    f.dialog.open = false;
}

void draw_choose(app::AppState& state, BundleFlow& f) {
    const facet::Theme& t = facet::T();
    begin_flow("##bundle", kSteps, 0, kFormWidth);
    begin_step_card("##bundle-card", tr("Choose a bundle"),
                    tr("A bundle is an encrypted .samvault file exported from this app. You see every account in it "
                       "before anything is written."));
    static const char* const kAccept[] = {"SAM_FILES"};  // i18n: not shown
    if (facet::DropZone(trl("Choose a bundle##bundle-zone"), kAccept,
                        {.hint = tr("Click to choose a .samvault file"), .icon = facet::Icon("upload")}) ==
        facet::DropZoneAction::Activated) {
        pick(state, f);
    }
    gap(t.spacing.lg);
    const std::string path_error = tr_msg(f.path_error);
    facet::PathField(trl("Or a path"), &f.path,
                     {.placeholder = "steam-accounts-2026-01-01.samvault",
                      .error = path_error.empty() ? nullptr : path_error.c_str()});
    if (facet::PathFieldBrowsePressed()) pick(state, f);
    end_step_card();
    begin_commit_bar();
    ImGui::BeginDisabled(trim_path(f.path).empty());
    if (facet::Button(trl("Open bundle"), {.variant = facet::ButtonVariant::Primary})) open_bundle(f);
    ImGui::EndDisabled();
    end_flow();
}

void draw_unlock(app::AppState& state, BundleFlow& f) {
    const facet::Theme& t = facet::T();
    auto& d = f.dialog;
    begin_flow("##bundle", kSteps, 1, kFormWidth);
    begin_step_card("##bundle-unlock", tr("Unlock the bundle"),
                    tr("Its passphrase was chosen when it was exported. It is not your master password."));
    facet::BeginKeyValueList("##file");
    facet::KeyValue(trl("File"), to_utf8(d.picked_path.filename().wstring()).c_str());
    facet::KeyValue(trl("Folder"), to_utf8(d.picked_path.parent_path().wstring()).c_str());
    facet::EndKeyValueList();
    gap(t.spacing.md);
    ImGui::BeginDisabled(d.unlocking);
    if (facet::SecureField(trl("Passphrase"), d.passphrase_buf.data(), d.passphrase_buf.size(),
                           {.error = d.wrong_passphrase ? tr("This passphrase does not open the bundle.") : nullptr})) {
        d.wrong_passphrase = false;
    }
    ImGui::EndDisabled();
    const bool enter = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false) && d.passphrase_buf[0] != 0;
    bool choose_other = false;
    if (!d.error.empty()) {
        gap(t.spacing.md);
        choose_other = flow_error("open-error", tr("The bundle could not be opened"), tr_msg(d.error).c_str(),
                                  d.error_raw, trl("Choose another file"));
    }
    end_step_card();
    begin_commit_bar();
    ImGui::BeginDisabled(d.unlocking);
    if (facet::Button(trl("Choose another file"))) choose_other = true;
    ImGui::EndDisabled();
    ImGui::BeginDisabled(d.passphrase_buf[0] == 0 && !d.unlocking);
    const bool unlock = facet::Button(trl("Unlock bundle"), {.variant = facet::ButtonVariant::Primary,
                                                         .icon = facet::Icon("unlock"),
                                                         .loading = d.unlocking});
    ImGui::EndDisabled();
    end_flow();
    if (unlock || enter) widgets::bundle_unlock(state, d);
    if (choose_other) back_to_choose(f);
}

void draw_review(app::AppState& state, BundleFlow& f) {
    const facet::Theme& t = facet::T();
    auto& d = f.dialog;
    begin_flow("##bundle", kSteps, 2, kWideWidth);
    begin_step_card("##bundle-review", nullptr, nullptr, true);
    const auto n = static_cast<std::int64_t>(d.preview_vault.accounts.size());
    bulk_header(trn("{n} account in this bundle", "{n} accounts in this bundle", n).c_str(), d.rows, false);
    if (d.preview_report.overwritten > 0) {
        hint(tr("An account that updates one in the vault takes the bundle's login, password, secrets and notes, and "
                "keeps its place in the vault."));
        gap(t.spacing.sm);
    }
    // A bundle from Export everything carries the settings and the mailbox of the PC it came from.
    const bool has_settings = !d.preview_vault.settings.empty();
    const bool has_mailbox = d.preview_vault.mailbox.configured();
    if (has_settings || has_mailbox) {
        facet::StyledText(tr("Also in this bundle"), {.style = facet::TextStyle::Headline});
        gap(t.spacing.xs);
        if (has_settings) {
            facet::Checkbox(trl("Take over its settings (they replace the settings of this vault)"), &d.take_settings);
        }
        if (has_mailbox) {
            facet::Checkbox(trl("Take over its mailbox for email codes (it replaces the one set up here)"),
                            &d.take_mailbox);
        }
        gap(t.spacing.md);
    }
    select_all_box("##select", d.rows);
    gap(t.spacing.sm);
    bulk_table("##bundle-rows", d.rows, {.hide_names = state.settings.privacy_mode, .source_header = trl("Login")});
    if (!d.error.empty()) {
        gap(t.spacing.sm);
        (void)flow_error("import-error", tr("Nothing was imported"), tr_msg(d.error).c_str(), d.error_raw);
    }
    end_step_card();
    const std::string status = selection_status(d.rows) + " " + tr("Nothing is written until you import.");
    begin_commit_bar(status.c_str());
    const bool other = facet::Button(trl("Choose another file"));
    const int picked = selected_count(d.rows);
    const std::string label = trn("Import {n} account", "Import {n} accounts", picked) + "###import";
    ImGui::BeginDisabled(picked == 0);
    const bool import = facet::Button(label.c_str(), {.variant = facet::ButtonVariant::Primary});
    ImGui::EndDisabled();
    end_flow();
    if (import) widgets::bundle_import(state, d);
    if (other) back_to_choose(f);
}

void draw_done(app::AppState& state, BundleFlow& f) {
    const facet::Theme& t = facet::T();
    auto& d = f.dialog;
    begin_flow("##bundle", kSteps, 4, kWideWidth);
    kit::web_api_key_notice(state, {.compact = true});
    if (state.settings.web_api_key.empty()) gap(t.spacing.sm);
    begin_step_card("##bundle-done", nullptr, nullptr, true);
    bulk_header(tr("Bundle imported"), d.rows, true);
    bulk_table("##bundle-results", d.rows,
               {.selectable = false, .hide_names = state.settings.privacy_mode, .source_header = trl("Login")});
    if (!d.taken.empty()) {
        gap(t.spacing.sm);
        const auto took = [&d](const char* what) { return std::find(d.taken.begin(), d.taken.end(), what) != d.taken.end(); };
        const bool settings = took("settings");
        const bool mailbox = took("mailbox");
        hint(settings && mailbox ? tr("Also took over the settings and the mailbox of the bundle.")
             : settings          ? tr("Also took over the settings of the bundle.")
                                 : tr("Also took over the mailbox of the bundle."));
    }
    end_step_card();
    begin_commit_bar();
    if (facet::Button(trl("Import another bundle"))) {
        back_to_choose(f);
        f.path.clear();
    } else {
        open_accounts_button(state, {});
    }
    end_flow();
}

}  // namespace

// Why on the page: the bundle has the same choose, review and done steps as the other imports,
// so it runs in the same flow shell instead of a stack of modals.
void draw_bundle_import(app::AppState& state) {
    BundleFlow& f = flow();
    if (f.dialog.done) {
        draw_done(state, f);
    } else if (f.dialog.have_preview) {
        draw_review(state, f);
    } else if (!f.dialog.picked_path.empty()) {
        draw_unlock(state, f);
    } else {
        draw_choose(state, f);
    }
}

void reset_bundle_import() {
    BundleFlow& f = flow();
    widgets::reset_import_bundle(f.dialog);
    f = BundleFlow{};
}

void bundle_open_file(const std::string& path) {
    BundleFlow& f = flow();
    f.path = path;
    open_bundle(f);
}

#ifdef SAM_UI_CAPTURE
namespace {

void setup_bundle(app::AppState& state) {
    app::ui_capture::open_demo_vault(state);
    state.current_screen = app::Screen::AddAccount;
    reset_screen();
    open_method(Method::Bundle);
    mark_seeded(state);
}

constexpr const char* kDemoBundle = "C:\\Users\\Demo\\Desktop\\steam-accounts-2026-11-01.samvault";  // i18n: not shown

// A bundle from another PC: three accounts this vault already has and five new ones, seeded in
// memory without a file.
void seed_preview(app::AppState& state, bool done) {
    setup_bundle(state);
    BundleFlow& f = flow();
    f.path = kDemoBundle;
    widgets::request_import_bundle(f.dialog, f.path);
    core::Vault v;
    for (std::size_t i = 0; i < 3 && i < state.vault.accounts.size(); ++i) v.accounts.push_back(state.vault.accounts[i]);
    for (int i = 0; i < 5; ++i) {
        core::Account a;
        a.id = "demo-bundle-" + std::to_string(i);
        a.login = "demo-bundle-acc-" + std::to_string(i);
        a.is_nfa = i == 4;
        v.accounts.push_back(std::move(a));
    }
    f.dialog.preview_report = core::store::preview_merge(state.vault, v);
    f.dialog.preview_vault = std::move(v);
    f.dialog.have_preview = true;
    widgets::build_import_rows(state, f.dialog);
    f.dialog.rows[5].checked = false;
    if (done) {
        for (auto& r : f.dialog.rows) {
            if (!r.checked) continue;
            r.note = r.status == RowStatus::Update ? N_("Replaced the account in the vault.") : r.note;
            r.status = r.status == RowStatus::Update ? RowStatus::Updated : RowStatus::Imported;
        }
        finish_rows(f.dialog.rows);
        f.dialog.done = true;
    }
}

void setup_bundle_unlock(app::AppState& state) {
    setup_bundle(state);
    BundleFlow& f = flow();
    f.path = kDemoBundle;
    widgets::request_import_bundle(f.dialog, f.path);
    std::snprintf(f.dialog.passphrase_buf.data(), f.dialog.passphrase_buf.size(), "%s", "placeholder");
    f.dialog.wrong_passphrase = true;
}

void setup_bundle_preview(app::AppState& state) { seed_preview(state, false); }

// A bundle from Export everything: the settings and a mailbox come along.
void setup_bundle_everything(app::AppState& state) {
    seed_preview(state, false);
    BundleFlow& f = flow();
    f.dialog.preview_vault.settings = state.backup_settings_text();
    f.dialog.preview_vault.mailbox.enabled = true;
    f.dialog.preview_vault.mailbox.host = "imap.example.test";
    f.dialog.preview_vault.mailbox.username = "codes@example.test";
    f.dialog.preview_vault.mailbox.password = crypto::make_secure("placeholder");
}
void setup_bundle_result(app::AppState& state) { seed_preview(state, true); }

}  // namespace
SAM_UI_CAPTURE_SCENE(add_bundle, "add-bundle", &setup_bundle, 30)
SAM_UI_CAPTURE_SCENE(add_bundle_unlock, "add-bundle-unlock", &setup_bundle_unlock, 30)
SAM_UI_CAPTURE_SCENE(add_bundle_preview, "add-bundle-preview", &setup_bundle_preview, 30)
SAM_UI_CAPTURE_SCENE(add_bundle_everything, "add-bundle-everything", &setup_bundle_everything, 30)
SAM_UI_CAPTURE_SCENE(add_bundle_result, "add-bundle-result", &setup_bundle_result, 30)
#endif

}  // namespace sam::ui::screens::add_account_detail
