#include "ui/screens/unlock/session.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/app_paths.hpp"
#include "app/vault_registry.hpp"
#include "core/account_store/store.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "platform/dpapi.hpp"
#include "platform/fs.hpp"
#include "platform/paths.hpp"

namespace sam::ui::screens::unlock {

namespace {

constexpr std::uint32_t kDefaultVaultColor = 0x4F8EF7FFu;

void write_active_cache(std::string_view pw) {
    try {
        std::span<const std::uint8_t> pw_bytes{reinterpret_cast<const std::uint8_t*>(pw.data()), pw.size()};
        auto wrapped = sam::platform::dpapi::protect(pw_bytes);
        sam::platform::atomic_write_file(app::master_pw_cache_path(), wrapped);
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("auto-unlock cache write failed: {}", ex.what());
    }
}

void enter_session(app::AppState& state) {
    state.unlocked = true;
    state.needs_vault_pick = false;
    state.last_interaction = std::chrono::steady_clock::now();
    state.current_screen = app::Screen::Accounts;
    app::bind_vault_session(state);
    if (state.settings.refresh_on_launch) state.refresh_account_data();

    if (state.settings.info.show_external_funds) {
        state.refresh_all_spend(true);
    }
}

}  // namespace

VaultWork load_vault_work(const std::filesystem::path& vault_file, const std::string& password) {
    VaultWork work;
    try {
        work.password = sam::crypto::make_secure(password);
        work.vault = sam::core::store::load_vault(vault_file, work.password);
        work.outcome = UnlockOutcome::Opened;
    } catch (const sam::core::store::WrongPassword&) {
        work.outcome = UnlockOutcome::WrongPassword;
    } catch (const sam::core::store::CorruptVault& ex) {
        work.outcome = UnlockOutcome::Corrupt;
        work.message = ex.what();
    } catch (const std::exception& ex) {
        work.outcome = UnlockOutcome::Failed;
        work.message = ex.what();
    }
    return work;
}

VaultWork load_remembered_work(const std::filesystem::path& vault_file, const std::filesystem::path& cache_file) {
    VaultWork work;
    work.from_cache = true;
    try {
        auto wrapped = sam::platform::read_binary_file(cache_file);
        auto plain = sam::platform::dpapi::unprotect(wrapped);
        work.password = sam::crypto::make_secure(std::string(plain.begin(), plain.end()));
        if (!plain.empty()) sam::crypto::zero_buffer(plain.data(), plain.size());
        work.vault = sam::core::store::load_vault(vault_file, work.password);
        work.outcome = UnlockOutcome::Opened;
    } catch (const std::exception& ex) {
        SAM_LOG_WARN("cached unlock failed ({}); removing stale cache", ex.what());
        std::error_code ec;
        std::filesystem::remove(cache_file, ec);
        work.message = ex.what();
        if (dynamic_cast<const sam::core::store::WrongPassword*>(&ex) != nullptr) {
            work.outcome = UnlockOutcome::WrongPassword;
            work.cache_note = en("The remembered master password no longer opens this vault. Enter the current one.");
        } else if (dynamic_cast<const sam::platform::dpapi::DpapiError*>(&ex) != nullptr) {
            work.cache_note = en("Windows could not decrypt the remembered master password for this user. Enter it "
                                 "once to remember it again.");
        } else {
            work.cache_note = en("The remembered master password could not be used: {error}", ex.what());
        }
    }
    return work;
}

VaultWork create_vault_work(const std::filesystem::path& vault_file, const std::string& password) {
    VaultWork work;
    try {
        work.password = sam::crypto::make_secure(password);
        sam::core::store::create_new_vault(vault_file, work.password);
        work.outcome = UnlockOutcome::Opened;
    } catch (const std::exception& ex) {
        work.outcome = UnlockOutcome::Failed;
        work.message = ex.what();
    }
    return work;
}

void adopt_opened_vault(app::AppState& state, VaultWork&& work) {
    state.vault = std::move(work.vault);
    state.master_password = work.password;
    if (!work.from_cache && state.settings.remember_master_password) {
        write_active_cache(sam::crypto::view(work.password));
    }
    enter_session(state);
}

void adopt_first_vault(app::AppState& state, const std::string& name, VaultWork&& work) {
    const auto id = sam::platform::active_vault_id();
    if (!state.vault_registry.find(id)) {
        app::add_vault_entry(state.vault_registry, id, name.empty() ? tr("My vault") : name, kDefaultVaultColor);
    }
    adopt_opened_vault(state, std::move(work));
}

void adopt_new_vault(app::AppState& state, const std::string& id, const std::string& name, std::uint32_t color,
                     VaultWork&& work) {
    sam::platform::set_active_vault_id(id);
    app::add_vault_entry(state.vault_registry, id, name.empty() ? tr("New vault") : name, color);
    adopt_opened_vault(state, std::move(work));
}

NewVaultPlace make_new_vault_place() {
    NewVaultPlace place;
    place.id = app::new_vault_id();
    const auto dir = app::vault_dir_for(place.id);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    place.vault_file = dir / L"vault.bin";
    return place;
}

UnlockResult unlock_with_password(app::AppState& state, const std::string& password) {
    VaultWork work = load_vault_work(app::vault_path(), password);
    UnlockResult result{work.outcome, work.message};
    if (work.outcome != UnlockOutcome::Opened) return result;
    try {
        adopt_opened_vault(state, std::move(work));
    } catch (const std::exception& ex) {
        result.outcome = UnlockOutcome::Failed;
        result.message = ex.what();
    }
    return result;
}

bool remembered_password_available(const app::AppState& state) {
    if (!state.settings.remember_master_password) return false;
    if (!sam::core::store::vault_exists(app::vault_path())) return false;
    std::error_code ec;
    return std::filesystem::exists(app::master_pw_cache_path(), ec);
}

bool unlock_with_remembered_password(app::AppState& state, std::string* reason) {
    if (reason != nullptr) reason->clear();
    if (!remembered_password_available(state)) return false;
    VaultWork work = load_remembered_work(app::vault_path(), app::master_pw_cache_path());
    if (work.outcome != UnlockOutcome::Opened) {
        if (reason != nullptr) *reason = work.cache_note;
        return false;
    }
    adopt_opened_vault(state, std::move(work));
    return true;
}

bool create_active_vault(app::AppState& state, const std::string& name, const std::string& password,
                         std::string& err) {
    VaultWork work = create_vault_work(app::vault_path(), password);
    if (work.outcome != UnlockOutcome::Opened) {
        err = work.message;
        return false;
    }
    try {
        adopt_first_vault(state, name, std::move(work));
        err.clear();
        return true;
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
}

bool create_separate_vault(app::AppState& state, const std::string& name, std::uint32_t color,
                           const std::string& password, std::string& err) {
    try {
        const auto id = app::new_vault_id();
        std::error_code ec;
        std::filesystem::create_directories(app::vault_dir_for(id), ec);
        sam::platform::set_active_vault_id(id);
        sam::core::store::create_new_vault(app::vault_path(), sam::crypto::make_secure(password));
        state.vault = {};
        state.master_password = sam::crypto::make_secure(password);
        app::add_vault_entry(state.vault_registry, id, name.empty() ? tr("New vault") : name, color);
        if (state.settings.remember_master_password) write_active_cache(password);
        enter_session(state);
        err.clear();
        return true;
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
}

}  // namespace sam::ui::screens::unlock
