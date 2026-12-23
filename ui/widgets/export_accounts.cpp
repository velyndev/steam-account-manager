#include "ui/widgets/export_accounts.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <cwchar>
#include <exception>
#include <memory>
#include <iterator>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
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
#include <facet/widgets/lists.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/job_pump.hpp"
#include "core/account_store/store.hpp"
#include "core/crypto/secure_string.hpp"
#include "core/log.hpp"
#include "core/sda/mafile_export.hpp"
#include "platform/file_dialog.hpp"
#include "platform/paths.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/secrets.hpp"
#include "ui/kit/transient.hpp"
#include "ui/screens/add_account/bulk.hpp"
#include "ui/util.hpp"

#ifdef SAM_UI_CAPTURE
#include "app/ui_capture.hpp"
#endif

namespace sam::ui::widgets {

namespace {

constexpr float kDialogWidth = 600.0F;  // units: the checklist, the include boxes and two passphrase fields

enum class Phase { Edit, Working, Done };

struct State {
    bool open = false;
    ExportFormat format = ExportFormat::Bundle;
    std::unordered_set<std::string> ticked;
    core::store::ExportParts parts;
    // What a bundle carries besides the accounts: the vault's settings and its mailbox, for
    // moving to another PC (Export everything ticks both).
    bool settings = false;
    bool mailbox = false;
    bool everything = false;  // opened as Export everything: the title says so
    std::string passphrase;
    std::string confirm;
    Phase phase = Phase::Edit;
    // Bumped by every start and every reset: a worker's result counts only for the export it
    // was started for, not for a dialog opened again (or closed by a lock) meanwhile.
    std::uint64_t generation = 0;
    std::filesystem::path saved;  // the bundle file, or the folder of the maFiles
    int written = 0;              // accounts in the bundle, or maFiles written
    int mafiles_written = 0;      // Everything: the maFiles written beside the bundle
    int failed = 0;               // maFiles that could not be written
    std::vector<std::string> problems;
    std::string error;            // why nothing was saved; empty when the last start succeeded
    bool tick_all = false;        // tick every account of the vault on the next frame
    // Where the export goes: the bundle file, or the folder for the maFiles. Suggested in the
    // Documents folder until the user picks a place with Change.
    std::filesystem::path target;
    ExportFormat target_format = ExportFormat::Bundle;  // the format `target` was suggested for
    bool target_chosen = false;
    // The Windows dialog of Change, open on a thread of its own; a result counts only for the
    // generation it was opened in.
    bool choosing = false;
    std::uint64_t choose_generation = 0;
};

State& st() {
    static State s;
    return s;
}

void gap(float units) { ImGui::Dummy(ImVec2(0.0F, facet::Px(units))); }

void wipe(std::string& s) {
    if (!s.empty()) crypto::zero_buffer(s.data(), s.size());
    s.clear();
}

void reset(State& s) {
    wipe(s.passphrase);
    wipe(s.confirm);
    s.ticked.clear();
    s.parts = {};
    s.settings = false;
    s.mailbox = false;
    s.everything = false;
    s.phase = Phase::Edit;
    ++s.generation;
    s.saved.clear();
    s.written = 0;
    s.mafiles_written = 0;
    s.failed = 0;
    s.problems.clear();
    s.error.clear();
    s.tick_all = false;
    s.target.clear();
    s.target_chosen = false;
    s.choosing = false;
    ++s.choose_generation;
}

void close_export(app::AppState&) {
    State& s = st();
    s.open = false;
    reset(s);
}

// "steam-accounts-2026-12-16.samvault", "steam-maFiles-2026-12-16" or, for Everything, the
// folder "steam-account-manager-2026-12-16", from today's date.
std::wstring dated_name(ExportFormat format) {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
    localtime_s(&tm, &now);
    wchar_t buf[64];
    const wchar_t* pattern = format == ExportFormat::Bundle     ? L"steam-accounts-%Y-%m-%d.samvault"
                             : format == ExportFormat::MaFiles  ? L"steam-maFiles-%Y-%m-%d"
                                                                : L"steam-account-manager-%Y-%m-%d";
    std::wcsftime(buf, std::size(buf), pattern, &tm);
    return buf;
}

#ifdef SAM_UI_CAPTURE
std::filesystem::path g_capture_documents;  // export_capture::set_documents_dir
#endif

// The suggested place: a dated name in the Documents folder (the app's data folder when that
// cannot be found), with " (2)", " (3)" added while the name is taken, so nothing is replaced.
std::filesystem::path suggested_target(ExportFormat format) {
    std::filesystem::path base = platform::documents_dir();
#ifdef SAM_UI_CAPTURE
    if (!g_capture_documents.empty()) base = g_capture_documents;
#endif
    if (base.empty()) base = platform::data_dir() / L"exports";
    const std::filesystem::path first = base / dated_name(format);
    std::error_code ec;
    if (!std::filesystem::exists(first, ec)) return first;
    const std::wstring stem = first.stem().wstring();
    const std::wstring ext = first.extension().wstring();
    for (int n = 2; n < 100; ++n) {
        const std::filesystem::path candidate = base / (stem + L" (" + std::to_wstring(n) + L")" + ext);
        if (!std::filesystem::exists(candidate, ec)) return candidate;
    }
    return first;
}

std::string sanitize_filename(std::string s) {
    for (char& c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == '/' || u == '\\' || u == ':' || u == '*' || u == '?' || u == '"' || u == '<' ||
            u == '>' || u == '|') {
            c = '_';
        }
    }
    if (s.empty()) s = "account";
    return s;
}

const char* kind_text(const core::Account& a) {
    if (core::store::is_cached_account(a)) return "From this PC";
    if (a.is_nfa) return "NFA token";
    return a.sda.has_value() ? "Password, authenticator" : "Password";
}

// The accounts the format can export, in vault order: every account for a bundle, the ones
// with an authenticator for maFiles.
struct Rows {
    std::vector<const core::Account*> accounts;
    std::vector<std::string> labels;
    std::vector<std::string> details;
};

Rows rows_for(const app::AppState& app, ExportFormat format) {
    Rows rows;
    for (const core::Account& a : app.vault.accounts) {
        if (format == ExportFormat::MaFiles && !a.sda.has_value()) continue;
        rows.accounts.push_back(&a);
        rows.labels.push_back(kit::display_name(app, a));
        if (format != ExportFormat::MaFiles) {
            rows.details.emplace_back(kind_text(a));
        } else {
            rows.details.push_back(a.web.persona_name.empty() || kit::login_hidden(app, a) ? std::string() : a.login);
        }
    }
    return rows;
}

bool row_getter(void* user, int index, facet::ChoiceItem* out) {
    const auto* rows = static_cast<const Rows*>(user);
    if (index < 0 || index >= static_cast<int>(rows->accounts.size())) return false;
    const auto i = static_cast<std::size_t>(index);
    out->label = rows->labels[i].c_str();
    out->detail = rows->details[i].empty() ? nullptr : rows->details[i].c_str();
    return true;
}

// Only listed accounts count, so the checklist's count, the button and the export agree (a
// ticked account without an authenticator is not a maFile).
std::vector<std::string> ticked_ids(const Rows& rows, const State& s) {
    std::vector<std::string> ids;
    for (const core::Account* a : rows.accounts) {
        if (s.ticked.count(a->id) != 0) ids.push_back(a->id);
    }
    return ids;
}

// The checklist shows six rows where the window allows it and gives up rows (down to three)
// before the fields under it and the buttons leave a short window or a large scale.
int visible_rows(ExportFormat format) {
    const facet::Theme& t = facet::T();
    const float display = ImGui::GetMainViewport()->Size.y / facet::Px(1.0F);
    const float rest = format != ExportFormat::MaFiles ? 560.0F : 450.0F;
    return std::clamp(static_cast<int>((display - rest) / t.list.rowHeight), 3, 6);
}

// Runs on the UI thread once the worker is done; drops the result of an export the dialog no
// longer shows.
void finish(std::uint64_t generation, std::filesystem::path saved, int written, int failed,
            std::vector<std::string> problems, std::string error, int mafiles = 0) {
    State& s = st();
    if (!s.open || generation != s.generation) return;
    if (written == 0 && !error.empty()) {
        s.phase = Phase::Edit;
        s.error = std::move(error);
        return;
    }
    s.phase = Phase::Done;
    s.saved = std::move(saved);
    s.written = written;
    s.mafiles_written = mafiles;
    s.failed = failed;
    s.problems = std::move(problems);
    s.error.clear();
    wipe(s.passphrase);
    wipe(s.confirm);
}

// The maFiles of `accounts` into `folder`, each encrypted with `passphrase`; counts what was
// written and keeps the first problems. Runs on a worker.
struct MaFileResult {
    int written = 0;
    int failed = 0;
    std::vector<std::string> problems;
    std::string last_error;
};

MaFileResult write_mafiles(const std::vector<core::Account>& accounts, const std::filesystem::path& folder,
                           const crypto::SecureString& passphrase) {
    MaFileResult r;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    for (const core::Account& a : accounts) {
        const auto path = folder / (sanitize_filename(a.login) + ".maFile");
        std::string err;
        if (sda::encrypt_and_write_mafile(path, a, passphrase, &err)) {
            ++r.written;
        } else {
            ++r.failed;
            r.last_error = err;
            if (r.problems.size() < 3) r.problems.push_back(a.login + ": " + err);
        }
    }
    return r;
}

// Everything: the bundle and the maFiles in one folder, one worker, one passphrase. The maFiles
// follow the Authenticator choice, since they are the authenticators.
void start_everything(app::AppState& app, State& s, const std::vector<std::string>& ids,
                      const std::filesystem::path& folder, std::uint64_t generation,
                      std::shared_ptr<crypto::SecureString> passphrase) {
    const core::store::ExportParts& p = s.parts;
    const bool with_mailbox = s.mailbox && app.vault.mailbox.configured();
    auto bundle = std::make_shared<core::Vault>(core::store::export_vault(app.vault, ids, p));
    if (s.settings) bundle->settings = app.backup_settings_text();
    if (with_mailbox) bundle->mailbox = app.vault.mailbox;
    auto mafiles = std::make_shared<std::vector<core::Account>>();
    if (p.authenticator) {
        for (const std::string& id : ids) {
            if (const core::Account* a = app.find_account(id); a != nullptr && a->sda.has_value()) mafiles->push_back(*a);
        }
    }
    SAM_LOG_INFO("export: everything, {} account(s) and {} maFile(s) (settings {}, mailbox {})", ids.size(),
                 mafiles->size(), s.settings, with_mailbox);
    const std::filesystem::path file = folder / dated_name(ExportFormat::Bundle);
    app::AppState* state = &app;
    app::job_pump::submit_urgent([state, generation, folder, file, bundle, mafiles, passphrase] {
        const auto t0 = std::chrono::steady_clock::now();
        std::string error;
        try {
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            core::store::save_bundle(file, *bundle, *passphrase);
        } catch (const std::exception& ex) {
            error = ex.what();
        }
        MaFileResult r;
        if (error.empty() && !mafiles->empty()) r = write_mafiles(*mafiles, folder / L"maFiles", *passphrase);
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        const int count = error.empty() ? static_cast<int>(bundle->accounts.size()) : 0;
        if (error.empty()) {
            SAM_LOG_INFO("export: everything written in {} ms ({} maFile(s), {} failed)", ms, r.written, r.failed);
        } else {
            SAM_LOG_WARN("export: bundle not written after {} ms: {}", ms, error);
        }
        state->post_ui_callback([generation, folder, count, r, error] {
            finish(generation, folder, count, r.failed, r.problems, error, r.written);
        });
    });
}

void start(app::AppState& app, State& s, const std::filesystem::path& target) {

    const Rows rows = rows_for(app, s.format);
    const std::vector<std::string> ids = ticked_ids(rows, s);
    if (ids.empty()) return;
    s.error.clear();
    // A Change still open (or one that never showed its window) no longer sets the place.
    s.choosing = false;
    ++s.choose_generation;
    s.phase = Phase::Working;
    const std::uint64_t generation = ++s.generation;
    auto passphrase = std::make_shared<crypto::SecureString>(crypto::make_secure(s.passphrase));
    app::AppState* state = &app;

    if (s.format == ExportFormat::Everything) {
        start_everything(app, s, ids, target, generation, passphrase);
        return;
    }
    if (s.format == ExportFormat::Bundle) {
        const core::store::ExportParts& p = s.parts;
        const bool with_mailbox = s.mailbox && app.vault.mailbox.configured();
        SAM_LOG_INFO("export: bundle of {} account(s) (password {}, authenticator {}, recovery code {}, tokens {}, "
                     "proxy {}, settings {}, mailbox {})",
                     ids.size(), p.password, p.authenticator, p.recovery_code, p.tokens, p.proxy, s.settings,
                     with_mailbox);
        auto bundle = std::make_shared<core::Vault>(core::store::export_vault(app.vault, ids, s.parts));
        if (s.settings) bundle->settings = app.backup_settings_text();
        if (with_mailbox) bundle->mailbox = app.vault.mailbox;
        app::job_pump::submit_urgent([state, generation, target, bundle, passphrase] {
            const auto t0 = std::chrono::steady_clock::now();
            std::string error;
            try {
                std::error_code ec;
                std::filesystem::create_directories(target.parent_path(), ec);
                core::store::save_bundle(target, *bundle, *passphrase);
            } catch (const std::exception& ex) {
                error = ex.what();
            }
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            const int count = error.empty() ? static_cast<int>(bundle->accounts.size()) : 0;
            if (error.empty()) {
                SAM_LOG_INFO("export: bundle written in {} ms", ms);
            } else {
                SAM_LOG_WARN("export: bundle not written after {} ms: {}", ms, error);
            }
            state->post_ui_callback([generation, target, count, error] {
                finish(generation, target, count, 0, {}, error);
            });
        });
        return;
    }

    SAM_LOG_INFO("export: {} maFile(s)", ids.size());
    auto accounts = std::make_shared<std::vector<core::Account>>();
    for (const std::string& id : ids) {
        if (const core::Account* a = app.find_account(id); a != nullptr && a->sda.has_value()) accounts->push_back(*a);
    }
    app::job_pump::submit_urgent([state, generation, target, accounts, passphrase] {
        const auto t0 = std::chrono::steady_clock::now();
        const MaFileResult r = write_mafiles(*accounts, target, *passphrase);
        const int written = r.written;
        const int failed = r.failed;
        const std::vector<std::string> problems = r.problems;
        const std::string last_error = r.last_error;
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        SAM_LOG_INFO("export: {} maFile(s) written, {} failed, in {} ms", written, failed, ms);
        state->post_ui_callback([generation, target, written, failed, problems, last_error] {
            finish(generation, target, written, failed, problems, written == 0 ? last_error : std::string());
        });
    });
}

// The place the export goes: the one chosen with Change, else the suggestion, made once per
// format and again with `fresh` (at save, so a name taken since it was shown gets a number).
std::filesystem::path current_target(State& s, bool fresh = false) {
    if (s.target_format != s.format) {
        s.target.clear();
        s.target_chosen = false;
    }
    if (s.target.empty() || (!s.target_chosen && fresh)) {
        s.target = suggested_target(s.format);
        s.target_format = s.format;
        s.target_chosen = false;
    }
    return s.target;
}

// Why the Windows dialog runs on a thread of its own: on some PCs it hangs before its window
// shows (a shell extension, a last folder on a drive that is gone), and on the window's thread
// that froze the whole app. Here the app keeps drawing, and the suggested place still works.
void choose_target(app::AppState& app, State& s) {
    s.choosing = true;
    const std::uint64_t generation = ++s.choose_generation;
    platform::file_dialog::Options opts;
    opts.parent = app.main_hwnd;
    const bool bundle = s.format == ExportFormat::Bundle;
    const ExportFormat format = s.format;
    if (bundle) {
        opts.title = L"Save the bundle";
        opts.default_filename = current_target(s).filename().wstring();
        opts.filters = {{L"Steam Account Manager bundle (*.samvault)", L"*.samvault"}, {L"All files (*.*)", L"*.*"}};
        opts.default_extension = L"samvault";
    } else if (format == ExportFormat::Everything) {
        opts.title = L"Choose a folder for the export";
    } else {
        opts.title = L"Choose a folder for the maFiles";
    }
    SAM_LOG_INFO("export: opening the Windows dialog to choose the {}", bundle ? "file" : "folder");
    app::AppState* state = &app;
    std::thread([state, generation, opts, bundle, format] {
        const platform::file_dialog::Result picked =
            bundle ? platform::file_dialog::save_file(opts) : platform::file_dialog::pick_folder(opts);
        SAM_LOG_INFO("export: the Windows dialog closed, {}", picked.ok ? "a place was chosen" : "nothing chosen");
        state->post_ui_callback([generation, picked, format] {
            State& s = st();
            if (!s.open || generation != s.choose_generation) return;
            s.choosing = false;
            if (!picked.ok) return;
            // A folder picked for Everything gets its dated folder inside, so the export never
            // spills its files into a folder that holds other things.
            s.target = format == ExportFormat::Everything ? picked.path / dated_name(format) : picked.path;
            s.target_format = format;
            s.target_chosen = true;
            s.error.clear();
        });
    }).detach();
}

// Where the export goes, in a read-only field with Change beside it. Why shown up front: the
// file lands somewhere the user can see before saving, and saving needs no second window.
void save_to_row(app::AppState& app, State& s) {
    const std::string where = to_utf8(current_target(s).wstring());
    const float button_units = 110.0F;
    std::string shown = where;
    (void)facet::TextField(s.format == ExportFormat::Bundle ? "Save to" : "Save in", &shown,
                           {.width = std::max(160.0F, facet::AvailableWidthUnits() - button_units - facet::T().spacing.sm),
                            .readOnly = true});
    facet::ItemTooltip("%s", where.c_str());
    ImGui::SameLine(0.0F, facet::Px(facet::T().spacing.sm));
    if (facet::Button("Change", {.icon = facet::Icon("folder"), .width = button_units, .loading = s.choosing})) {
        choose_target(app, s);
    }
    if (s.choosing) {
        facet::StyledText("Choose the place in the Windows window. If it does not open, keep the place above and save.",
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    }
}

// What a bundle carries besides the accounts' names and Steam data; the recovery code only
// with the authenticator. Settings and Mailbox belong to the vault, for moving to another PC.
void include_boxes(app::AppState& app, State& s, const std::vector<std::string>& ids) {
    core::store::ExportParts& p = s.parts;
    const bool has_mailbox = app.vault.mailbox.configured();
    bool flags[] = {p.password, p.authenticator, p.authenticator && p.recovery_code, p.tokens, p.proxy,
                    s.settings,  s.mailbox && has_mailbox};
    const facet::ChoiceItem items[] = {
        {.label = "Password"},
        {.label = "Authenticator"},
        {.label = "Recovery code", .disabled = !p.authenticator},
        {.label = "Sign-in tokens"},
        {.label = "Proxy"},
        {.label = "Settings"},
        {.label = "Mailbox", .detail = has_mailbox ? nullptr : "none set up", .disabled = !has_mailbox},
    };
    bool nfa_without_tokens = false;
    if (!p.tokens) {
        for (const std::string& id : ids) {
            const core::Account* a = app.find_account(id);
            if (a != nullptr && (a->is_nfa || core::store::is_cached_account(*a))) nfa_without_tokens = true;
        }
    }
    const char* help = nfa_without_tokens
                           ? "Token-only accounts cannot sign in without their sign-in tokens."
                       : s.settings || (s.mailbox && has_mailbox)
                           ? "Settings and the mailbox are for your own other PC: the mailbox holds its app password."
                           : "Sharing accounts? Leave out the recovery code, which can remove the authenticator, and "
                             "your proxy login.";
    if (facet::CheckboxGroup("Include", std::span<bool>(flags), std::span<const facet::ChoiceItem>(items),
                             {.helpText = help})) {
        p.password = flags[0];
        p.authenticator = flags[1];
        if (p.authenticator) p.recovery_code = flags[2];
        p.tokens = flags[3];
        p.proxy = flags[4];
        s.settings = flags[5];
        if (has_mailbox) s.mailbox = flags[6];
    }
}

void footer(app::AppState& app, State& s, int picked) {
    const bool working = s.phase == Phase::Working;
    char label[64];
    if (s.format == ExportFormat::Everything) {
        std::snprintf(label, sizeof(label), picked == 1 ? "Save everything (1 account)" : "Save everything (%s accounts)",
                      kit::format_count(picked).c_str());
    } else if (s.format == ExportFormat::Bundle) {
        std::snprintf(label, sizeof(label), picked == 1 ? "Save 1 account to a file" : "Save %s accounts to a file",
                      kit::format_count(picked).c_str());
    } else {
        std::snprintf(label, sizeof(label), picked == 1 ? "Save 1 maFile to a folder" : "Save %s maFiles to a folder",
                      kit::format_count(picked).c_str());
    }
    const bool ready = !s.passphrase.empty() && s.passphrase == s.confirm && picked > 0;
    facet::BeginStack("##footer", {.orientation = facet::Orientation::Horizontal, .width = facet::AvailableWidthUnits()});
    facet::StackSpacer();
    facet::BeginStack("##footer-actions", {.orientation = facet::Orientation::Horizontal});
    ImGui::BeginDisabled(working);
    if (facet::Button("Cancel")) s.open = false;
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!ready && !working);
    // The icon gives the spinner its place while the worker runs, so the label stays readable.
    if (facet::Button(label, {.variant = facet::ButtonVariant::Primary, .icon = facet::Icon("upload"), .loading = working})) {
        start(app, s, current_target(s, true));
    }
    ImGui::EndDisabled();
    facet::EndStack();
    facet::EndStack();
}

// Why one page: what leaves the vault (the accounts and their parts), in which form and under
// which passphrase is one decision, so it is made in one place; the result replaces it.
void draw_edit(app::AppState& app, State& s) {
    const facet::Theme& t = facet::T();
    const bool working = s.phase == Phase::Working;
    ImGui::BeginDisabled(working);
    // Export everything has one form, so it shows no choice of form.
    if (s.format != ExportFormat::Everything) {
        static const char* const kFormats[] = {"Bundle for this app", "maFiles for SDA"};
        int format = static_cast<int>(s.format);
        if (facet::SegmentedControl("##format", &format, kFormats, {.width = facet::kFill})) {
            s.format = static_cast<ExportFormat>(format);
            s.error.clear();
        }
        gap(t.spacing.sm);
    }
    facet::StyledText(s.format == ExportFormat::Everything
                          ? "One folder for moving to another PC: the bundle with the accounts, the settings and the "
                            "mailbox, and the maFiles for SDA, all under one passphrase. On the other PC, Import "
                            "everything reads it."
                      : s.format == ExportFormat::Bundle
                          ? "One encrypted file for Steam Account Manager on another PC, where Add account, Import "
                            "a bundle reads it. Anyone with the file and its passphrase gets what you include."
                          : "One encrypted .maFile per account, for Steam Desktop Authenticator and the tools that "
                            "read its files. Only accounts with an authenticator are listed.",
                      {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    gap(t.spacing.sm);

    Rows rows = rows_for(app, s.format);
    const auto n = rows.accounts.size();
    auto checked = std::make_unique<bool[]>(n > 0 ? n : 1);
    for (std::size_t i = 0; i < n; ++i) checked[i] = s.ticked.count(rows.accounts[i]->id) != 0;
    if (facet::SearchableChecklist("Accounts", std::span<bool>(checked.get(), n), static_cast<int>(n), &row_getter,
                                   &rows,
                                   {.placeholder = "Filter accounts",
                                    .checkedFirst = true,
                                    .visibleRows = visible_rows(s.format),
                                    .emptyText = s.format != ExportFormat::MaFiles
                                                     ? "The vault has no accounts to export."
                                                     : "No account in this vault has an authenticator."})) {
        for (std::size_t i = 0; i < n; ++i) {
            if (checked[i]) {
                s.ticked.insert(rows.accounts[i]->id);
            } else {
                s.ticked.erase(rows.accounts[i]->id);
            }
        }
    }
    const std::vector<std::string> ids = ticked_ids(rows, s);
    if (s.format != ExportFormat::MaFiles) {
        gap(t.spacing.md);
        include_boxes(app, s, ids);
    }
    gap(t.spacing.md);
    // The two fields side by side: the account list needs the height.
    const bool mismatch = !s.confirm.empty() && s.passphrase != s.confirm;
    facet::BeginGrid("##passphrases", {.minCellWidth = 240.0F, .maxColumns = 2, .gap = facet::Gap::Loose});
    facet::GridNext();
    (void)kit::master_password_field("Passphrase", &s.passphrase, {.show_strength = true});
    facet::GridNext();
    (void)kit::master_password_field("Confirm", &s.confirm,
                                     {.error = mismatch ? "The two passphrases do not match." : nullptr});
    facet::EndGrid();
    gap(t.spacing.sm);
    save_to_row(app, s);
    ImGui::EndDisabled();

    if (!s.error.empty() && !working) {
        gap(t.spacing.md);
        const bool bundle = s.format == ExportFormat::Bundle;
        if (screens::add_account_detail::flow_error(
                "export-error",
                bundle ? "The bundle was not saved"
                : s.format == ExportFormat::Everything ? "Nothing was saved"
                                                       : "No maFile was saved",
                bundle ? "The file could not be written there. Choose another place."
                       : "The folder could not be written to. Choose another one.",
                s.error, "Choose another place")) {
            s.error.clear();
            choose_target(app, s);
        }
    }
    gap(t.spacing.lg);
    footer(app, s, static_cast<int>(ids.size()));
}

void draw_done(State& s, bool* close) {
    const facet::Theme& t = facet::T();
    const std::string where = to_utf8(s.saved.wstring());
    if (s.format == ExportFormat::Everything) {
        std::string title = "Exported " + kit::format_count(s.written) + (s.written == 1 ? " account" : " accounts");
        if (s.mafiles_written > 0) {
            title += " and " + kit::format_count(s.mafiles_written) + (s.mafiles_written == 1 ? " maFile" : " maFiles");
        }
        std::string message = where;
        if (s.failed > 0) {
            message += "\n" + kit::format_count(s.failed) + (s.failed == 1 ? " maFile failed:" : " maFiles failed:");
            for (const std::string& p : s.problems) message += "\n" + p;
        }
        (void)facet::InlineAlert(title.c_str(), nullptr, message.c_str(),
                                 {.tone = s.failed > 0 ? facet::Tone::Warning : facet::Tone::Success});
        gap(t.spacing.sm);
        facet::StyledText("On the other PC: Settings, Vaults and storage, Import everything, then choose this folder "
                          "(or drop it on the window), with the passphrase. Keep the folder and the passphrase apart.",
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    } else if (s.format == ExportFormat::Bundle) {

        char title[96];
        std::snprintf(title, sizeof(title), s.written == 1 ? "Exported 1 account" : "Exported %s accounts",
                      kit::format_count(s.written).c_str());
        (void)facet::InlineAlert(title, nullptr, where.c_str(), {.tone = facet::Tone::Success});
        gap(t.spacing.sm);
        facet::StyledText("On the other PC: Add account, Import a bundle, with the passphrase. Keep the file and the "
                          "passphrase apart.",
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    } else {
        char title[96];
        std::snprintf(title, sizeof(title), s.written == 1 ? "Saved 1 maFile" : "Saved %s maFiles",
                      kit::format_count(s.written).c_str());
        std::string message = where;
        if (s.failed > 0) {
            message += "\n" + kit::format_count(s.failed) + (s.failed == 1 ? " file failed:" : " files failed:");
            for (const std::string& p : s.problems) message += "\n" + p;
        }
        (void)facet::InlineAlert(title, nullptr, message.c_str(),
                           {.tone = s.failed > 0 ? facet::Tone::Warning : facet::Tone::Success});
        gap(t.spacing.sm);
        facet::StyledText("SDA asks for the passphrase when it opens them.",
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    }
    gap(t.spacing.lg);
    facet::BeginStack("##done", {.orientation = facet::Orientation::Horizontal, .width = facet::AvailableWidthUnits()});
    facet::StackSpacer();
    facet::BeginStack("##done-actions", {.orientation = facet::Orientation::Horizontal});
    if (facet::Button("Show in folder", {.icon = facet::Icon("folder")})) {
        open_folder(s.format == ExportFormat::Bundle ? s.saved.parent_path() : s.saved);
    }
    if (facet::Button("Close", {.variant = facet::ButtonVariant::Primary})) *close = true;
    facet::EndStack();
    facet::EndStack();
}

}  // namespace

void request_export_accounts(std::vector<std::string> ids, ExportFormat format) {
    State& s = st();
    reset(s);
    s.format = format;
    s.passphrase.reserve(128);
    s.confirm.reserve(128);
    s.ticked.insert(ids.begin(), ids.end());
    s.tick_all = ids.empty();
    s.open = true;
}

void request_export_everything() {
    request_export_accounts({}, ExportFormat::Everything);
    State& s = st();
    s.settings = true;
    s.mailbox = true;
    s.everything = true;
}

namespace {

void apply_tick_all(const app::AppState& state, State& s) {
    if (!s.tick_all) return;
    for (const core::Account& a : state.vault.accounts) s.ticked.insert(a.id);
    s.tick_all = false;
}

}  // namespace

void draw_export_accounts(app::AppState& state) {
    State& s = st();
    if (!s.open) return;
    apply_tick_all(state, s);
    const bool working = s.phase == Phase::Working;
    if (!facet::BeginModal(s.everything ? "Export everything###export-accounts" : "Export accounts###export-accounts", &s.open,
                           {.dismissible = !working, .closeButton = !working, .width = kDialogWidth})) {
        if (!s.open) reset(s);
        return;
    }
    bool close = false;
    if (s.phase == Phase::Done) {
        draw_done(s, &close);
    } else {
        draw_edit(state, s);
    }
    facet::EndModal();
    if (close || !s.open) {
        s.open = false;
        reset(s);
    }
}

#ifdef SAM_UI_CAPTURE
namespace export_capture {

void set_documents_dir(const std::filesystem::path& dir) { g_capture_documents = dir; }

void set_passphrase(const char* passphrase, const char* confirm) {
    st().passphrase = passphrase;
    st().confirm = confirm;
}

void set_parts(bool password, bool authenticator, bool recovery_code, bool tokens, bool proxy) {
    st().parts = {.password = password,
                  .authenticator = authenticator,
                  .recovery_code = recovery_code,
                  .tokens = tokens,
                  .proxy = proxy};
}

void start(app::AppState& state, const std::filesystem::path& target) {
    State& s = st();
    apply_tick_all(state, s);
    widgets::start(state, s, target);
}

bool working() { return st().phase == Phase::Working; }
bool finished() { return st().phase == Phase::Done || !st().error.empty(); }

void show_working() { st().phase = Phase::Working; }

void show_done(const std::filesystem::path& saved, int written, int failed, std::vector<std::string> problems) {
    State& s = st();
    s.phase = Phase::Done;
    s.saved = saved;
    s.written = written;
    s.failed = failed;
    s.problems = std::move(problems);
}

}  // namespace export_capture
#endif

// Rule 1: the dialog holds a passphrase and a list of accounts; locking and a vault change close
// it. It belongs to no screen, so leaving one does not.
SAM_KIT_TRANSIENT_RESET(export_accounts, &close_export)

#ifdef SAM_UI_CAPTURE
namespace {

// Demo accounts 0 to 4; demo account 4 signs in with a token only.
void open_with_five(app::AppState& state, ExportFormat format) {
    app::ui_capture::open_demo_vault(state);
    state.current_screen = app::Screen::Accounts;
    std::vector<std::string> ids;
    for (int i = 0; i < 5; ++i) ids.push_back(app::ui_capture::demo_account_id(i));
    request_export_accounts(std::move(ids), format);
    export_capture::set_passphrase("demo passphrase", "demo passphrase");
}

void setup_sharing(app::AppState& state) {
    open_with_five(state, ExportFormat::Bundle);
    export_capture::set_parts(true, true, false, false, false);
}

void setup_working(app::AppState& state) {
    open_with_five(state, ExportFormat::Bundle);
    export_capture::show_working();
}

void setup_done(app::AppState& state) {
    open_with_five(state, ExportFormat::Bundle);
    export_capture::show_done(L"D:\\Backups\\steam-accounts-2026-12-15.samvault", 5, 0, {});
}

void setup_done_mafiles(app::AppState& state) {
    open_with_five(state, ExportFormat::MaFiles);
    export_capture::show_done(L"D:\\Backups\\maFiles", 2, 1, {"demo_otter: the folder is read-only"});
}

}  // namespace
SAM_UI_CAPTURE_SCENE(export_sharing, "export-sharing", &setup_sharing, 30)
SAM_UI_CAPTURE_SCENE(export_working, "export-working", &setup_working, 30)
SAM_UI_CAPTURE_SCENE(export_done, "export-done", &setup_done, 30)
SAM_UI_CAPTURE_SCENE(export_done_mafiles, "export-done-mafiles", &setup_done_mafiles, 30)
#endif

}  // namespace sam::ui::widgets
