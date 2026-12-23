#pragma once

// Importing an account bundle, the encrypted .samvault file that Export accounts writes
// (ui/widgets/export_accounts.hpp): the steps the Add account screen runs on its page.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "app/app_state.hpp"
#include "core/account_store/account.hpp"
#include "core/account_store/store.hpp"
#include "ui/screens/add_account/bulk.hpp"

namespace sam::ui::widgets {

constexpr std::size_t kBundlePassphraseBufLen = 128;

struct ImportBundleState {
    bool open = false;
    std::filesystem::path picked_path;
    std::array<char, kBundlePassphraseBufLen> passphrase_buf{};
    std::string error;      // a plain sentence about why the bundle could not be opened
    std::string error_raw;  // the technical text behind "Details"
    bool have_preview = false;
    core::Vault preview_vault;
    core::store::MergeReport preview_report;
    bool done = false;
    std::string status;
    bool wrong_passphrase = false; // the last unlock failed on the passphrase; cleared on typing
    bool unlocking = false;        // a worker derives the key and reads the bundle
    std::uint64_t generation = 0;  // bumped by every unlock and reset; an older unlock's result is dropped
    // One row per account of the bundle (payload: index in preview_vault.accounts).
    std::vector<screens::add_account_detail::BulkRow> rows;
    // A bundle from Export everything also carries settings and a mailbox: take them over with
    // the accounts (both on by default; the review shows them only when the bundle has them).
    bool take_settings = true;
    bool take_mailbox = true;
    // What the import took over besides the accounts, for the done step ("settings, mailbox").
    std::vector<std::string> taken;
};

void request_import_bundle(ImportBundleState& state,
                            std::filesystem::path path);

// The import steps for a page: reads the bundle with the passphrase in state.passphrase_buf on a
// worker (unlocking while it runs; then have_preview and the rows, or wrong_passphrase, or
// error); merges the ticked rows into the vault and saves it (sets done and each row's result).
void bundle_unlock(app::AppState& app, ImportBundleState& state);
void bundle_import(app::AppState& app, ImportBundleState& state);
// Clears the import state and wipes the passphrase.
void reset_import_bundle(ImportBundleState& state);

// Fills state.rows from state.preview_vault (new or replacing, every row ticked). Called after a
// bundle was unlocked; capture scenes call it after seeding a preview.
void build_import_rows(app::AppState& app, ImportBundleState& state);

}  // namespace sam::ui::widgets
