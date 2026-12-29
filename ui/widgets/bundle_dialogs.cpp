#include "ui/widgets/bundle_dialogs.hpp"

#include <algorithm>
#include <exception>
#include <memory>
#include <string_view>
#include <utility>

#include <imgui.h>

#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/job_pump.hpp"
#include "core/crypto/secure_string.hpp"
#include "core/i18n/i18n.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/format.hpp"
#include "ui/kit/secrets.hpp"
#include "ui/theme.hpp"
#include "ui/util.hpp"

namespace sam::ui::widgets {

namespace {

namespace detail = screens::add_account_detail;
using detail::BulkRow;
using detail::RowStatus;

void wipe(std::array<char, kBundlePassphraseBufLen>& buf) { crypto::zero_buffer(buf.data(), buf.size()); }

}  // namespace

void reset_import_bundle(ImportBundleState& s) {
    wipe(s.passphrase_buf);
    s.error.clear();
    s.error_raw.clear();
    s.status.clear();
    s.have_preview = false;
    s.preview_vault = {};
    s.preview_report = {};
    s.picked_path.clear();
    s.done = false;
    s.wrong_passphrase = false;
    s.unlocking = false;
    ++s.generation;
    s.rows.clear();
    s.take_settings = true;
    s.take_mailbox = true;
    s.taken.clear();
}

// Why a worker: the key derivation takes a second or more, and the window keeps drawing while it
// runs. The state lives as long as the app; a reset meanwhile drops the result.
void bundle_unlock(app::AppState& app, ImportBundleState& s) {
    if (s.unlocking) return;
    s.error.clear();
    s.error_raw.clear();
    s.wrong_passphrase = false;
    s.unlocking = true;
    const std::uint64_t generation = ++s.generation;
    auto passphrase = std::make_shared<crypto::SecureString>(crypto::make_secure(std::string_view(s.passphrase_buf.data())));
    app::AppState* state = &app;
    ImportBundleState* target = &s;
    const std::filesystem::path path = s.picked_path;
    app::job_pump::submit_urgent([state, target, generation, path, passphrase] {
        auto imported = std::make_shared<core::Vault>();
        std::string error;
        std::string raw;
        bool wrong = false;
        try {
            *imported = core::store::load_bundle(path, *passphrase);
        } catch (const core::store::WrongPassword&) {
            wrong = true;
        } catch (const core::store::CorruptVault& ex) {
            error = N_("The bundle is damaged and cannot be opened. Export it again on the other PC.");
            raw = ex.what();
        } catch (const core::store::UnsupportedVersion& ex) {
            error = N_("A newer version of the app wrote this file. Update the app, then open it again.");
            raw = ex.what();
        } catch (const std::exception& ex) {
            error = N_("The file could not be read. Check that it is a .samvault bundle and that it is not open elsewhere.");
            raw = ex.what();
        }
        state->post_ui_callback([state, target, generation, imported, error, raw, wrong] {
            ImportBundleState& s = *target;
            if (generation != s.generation) return;
            s.unlocking = false;
            if (wrong) {
                s.wrong_passphrase = true;
            } else if (!error.empty()) {
                s.error = error;
                s.error_raw = raw;
            } else {
                s.preview_report = core::store::preview_merge(state->vault, *imported);
                s.preview_vault = std::move(*imported);
                s.have_preview = true;
                wipe(s.passphrase_buf);
                build_import_rows(*state, s);
            }
        });
    });
}

void bundle_import(app::AppState& app, ImportBundleState& s) {
    std::vector<std::string> ids;
    for (const auto& r : s.rows) {
        if (r.checked) ids.push_back(s.preview_vault.accounts[r.payload].id);
    }
    // Read before the merge, which takes the bundle apart.
    const std::string settings = s.take_settings ? s.preview_vault.settings : std::string();
    const bool mailbox = s.take_mailbox && s.preview_vault.mailbox.configured();
    core::MailboxConfig incoming_mailbox = mailbox ? s.preview_vault.mailbox : core::MailboxConfig{};
    s.taken.clear();
    try {
        if (ids.size() == s.preview_vault.accounts.size()) {
            core::store::merge_into(app.vault, std::move(s.preview_vault));
        } else {
            core::store::merge_into(app.vault, core::store::subset_vault(s.preview_vault, ids));
        }
        if (mailbox) {
            app.vault.mailbox = std::move(incoming_mailbox);
            app.sync_mailbox();
            s.taken.push_back("mailbox");
        }
        app.vault_dirty = true;
        app.flush_pending_save();
        if (!settings.empty() && app.apply_backup_settings(settings)) {
            theme::apply_appearance(app.settings, false);
            s.taken.insert(s.taken.begin(), "settings");
        }
        for (auto& r : s.rows) {
            if (!r.checked) continue;
            r.note = r.status == RowStatus::Update ? N_("Replaced the account in the vault.") : r.note;
            r.status = r.status == RowStatus::Update ? RowStatus::Updated : RowStatus::Imported;
        }
        detail::finish_rows(s.rows);
        s.preview_vault = {};
        s.done = true;
    } catch (const std::exception& ex) {
        s.error = N_("The import failed and nothing was changed. Try again; if it keeps failing, export the bundle again.");
        s.error_raw = ex.what();
    }
}

void request_import_bundle(ImportBundleState& state, std::filesystem::path path) {
    reset_import_bundle(state);
    state.picked_path = std::move(path);
    state.open = true;
}

void build_import_rows(app::AppState& app, ImportBundleState& state) {
    state.rows.clear();
    for (std::size_t i = 0; i < state.preview_vault.accounts.size(); ++i) {
        const core::Account& a = state.preview_vault.accounts[i];
        BulkRow row;
        row.name = !a.web.persona_name.empty() ? a.web.persona_name : a.login;
        row.source = a.login;
        const bool exists = core::store::find_existing_account(app.vault, a.steam_id_64, a.login) != nullptr;
        row.status = exists ? RowStatus::Update : RowStatus::New;
        row.note = exists ? N_("Replaces the account in the vault.") : a.is_nfa ? N_("NFA token") : "";
        row.checked = true;
        row.payload = i;
        state.rows.push_back(std::move(row));
    }
}

}  // namespace sam::ui::widgets
