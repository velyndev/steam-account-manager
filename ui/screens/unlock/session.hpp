#pragma once

// What the locked screen does to open or create a vault: key derivation in load_vault on the
// calling thread, the DPAPI cache of the master password, the registry entry of a new vault.
// Each function also says what went wrong, so the card can show it in the right place.
//
// Opening has a slow half (reading the file and deriving the key, which takes a moment) and a
// fast half (taking the vault into the app state). The card runs the slow half on a worker
// thread, so the window keeps drawing; the functions that take an AppState do both in one call.

#include <cstdint>
#include <filesystem>
#include <string>

#include "app/app_state.hpp"

namespace sam::ui::screens::unlock {

enum class UnlockOutcome {
    Opened,         // the vault is open and the session entered
    WrongPassword,  // the master password does not open this vault
    Corrupt,        // the vault file is damaged; message holds the store's reason
    Failed,         // any other failure (file access, a newer vault version); message holds it
};

struct UnlockResult {
    UnlockOutcome outcome = UnlockOutcome::Failed;
    std::string message;  // empty for Opened and WrongPassword
};

// What the slow half brings back.
struct VaultWork {
    UnlockOutcome outcome = UnlockOutcome::Failed;
    std::string message;            // Corrupt and Failed: the reason
    core::Vault vault;              // Opened: the vault as loaded, empty for a new one
    crypto::SecureString password;  // Opened: the master password that opens it
    bool from_cache = false;        // the password came from the remembered-password cache
    std::string cache_note;         // from_cache and not Opened: one English sentence for the user (tr_msg)
};

// The slow halves. They read and write files and derive the key, and touch no app state, so
// they may run on a worker thread: pass the paths resolved on the UI thread (app::vault_path,
// app::master_pw_cache_path, or the file of a vault that is not active yet). None throws.
VaultWork load_vault_work(const std::filesystem::path& vault_file, const std::string& password);
// A cache that cannot be used is removed, and cache_note says why.
VaultWork load_remembered_work(const std::filesystem::path& vault_file, const std::filesystem::path& cache_file);
VaultWork create_vault_work(const std::filesystem::path& vault_file, const std::string& password);

// The fast halves, on the UI thread, for work that came back Opened. Each takes the vault and
// its password into `state`, writes the remembered-password cache when the setting is on (not
// for a password that came from the cache) and enters the session; they throw what the app
// state throws.
// The active vault was opened.
void adopt_opened_vault(app::AppState& state, VaultWork&& work);
// The file of the active vault id was created: also registers it under `name` ("My vault" when
// empty) when the registry has no entry for it yet.
void adopt_first_vault(app::AppState& state, const std::string& name, VaultWork&& work);
// The file of the new vault `id` was created: makes it active and registers it under `name`
// ("New vault" when empty) and `color`.
void adopt_new_vault(app::AppState& state, const std::string& id, const std::string& name, std::uint32_t color,
                     VaultWork&& work);

// A new vault id with its folder created, and the vault file inside it, for create_vault_work
// and adopt_new_vault. Changes nothing else.
struct NewVaultPlace {
    std::string id;
    std::filesystem::path vault_file;
};
NewVaultPlace make_new_vault_place();

// Loads the active vault with `password` (the key derivation runs here and blocks for a
// moment), writes the remembered-password cache when settings.remember_master_password is on,
// and enters the session.
UnlockResult unlock_with_password(app::AppState& state, const std::string& password);

// Whether the active vault can be opened from its remembered password: the setting is on, the
// vault file exists and its DPAPI cache file exists. Reads the file system.
bool remembered_password_available(const app::AppState& state);

// Opens the active vault from its DPAPI cache, exactly as screens::try_cached_unlock always did
// (that function calls this one): false without touching anything when no cache applies, and
// on a failure the stale cache is removed and false returned. With `reason`, a failure writes
// one sentence for the user saying why the remembered password could not be used; it stays
// empty when there simply was no cache.
bool unlock_with_remembered_password(app::AppState& state, std::string* reason);

// Creates the vault file of the active vault id (first run, or a registry entry whose file is
// missing), registers it under `name` when the registry has no entry for it yet, writes the
// remembered-password cache when the setting is on, and enters the session. false and `err` on
// failure.
bool create_active_vault(app::AppState& state, const std::string& name, const std::string& password,
                         std::string& err);

// Creates a vault in a new folder with a new id, makes it active, registers it under `name`
// ("New vault" when empty) and `color`, writes the remembered-password cache when the setting
// is on, and enters the session. The body of screens::create_and_open_vault, unchanged.
bool create_separate_vault(app::AppState& state, const std::string& name, std::uint32_t color,
                           const std::string& password, std::string& err);

}  // namespace sam::ui::screens::unlock
