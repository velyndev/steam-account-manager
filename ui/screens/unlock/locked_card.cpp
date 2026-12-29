#include "ui/screens/unlock/locked_card.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cwctype>
#include <mutex>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <facet/core/image.h>
#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/media.h>
#include <facet/widgets/overlays.h>

#include "app/app_paths.hpp"
#include "app/job_pump.hpp"
#include "app/vault_registry.hpp"
#include "core/account_store/store.hpp"
#include "core/i18n/i18n.hpp"
#include "platform/file_dialog.hpp"
#include "platform/paths.hpp"
#include "ui/icons.hpp"
#include "ui/kit/row.hpp"
#include "ui/kit/secrets.hpp"
#include "ui/kit/standing.hpp"
#include "ui/kit/transient.hpp"
#include "ui/screens/unlock/session.hpp"
#include "ui/util.hpp"

namespace sam::ui::screens::unlock {

namespace {

constexpr float kCardUnits = 420.0F;
constexpr float kAppIconUnits = 64.0F;
constexpr float kVaultRowUnits = 48.0F;
constexpr float kVaultMarkUnits = 32.0F;
constexpr int kVaultListMaxRows = 4;  // more vaults scroll inside the list
constexpr int kScrollTopFrames = 6;   // frames the card holds its scroll at the top after arriving
constexpr float kFolderDialogUnits = 520.0F;
constexpr int kVaultNameMax = 64;
constexpr std::uint32_t kNewVaultColor = 0x4F8EF7FFu;  // the colour a new vault starts with
// Frames the card waits for the password field to become active before it gives up selecting.
constexpr int kSelectWaitFrames = 8;

enum class Mode {
    Unlock,       // the active vault exists: ask for its master password
    CreateFirst,  // the active vault has no file yet (first run, or a missing file): set it up
    CreateNew,    // "Create a new vault": a second vault next to the existing ones
};

enum class Work { None, Unlock, Remembered, CreateFirst, CreateNew };

struct CardState {
    bool initialized = false;
    std::string shown_for_vault;
    Mode mode = Mode::Unlock;

    std::string password;
    std::string confirm;
    std::string name;
    bool name_typed = false;  // until then the name field holds a suggestion

    // Every message kept in this struct is English; tr() and tr_msg() translate it where it is drawn.
    std::string field_error;  // the password did not open the vault
    std::string alert;        // the vault could not be opened or created for another reason
    std::string cache_note;   // why the remembered password was not used
    bool remembered = false;  // the active vault can open from its remembered password

    bool focus_pending = false;
    bool select_pending = false;
    int select_wait = 0;

    Work work = Work::None;
    bool hold_work = false;  // capture only: stay in the loading state

    int last_frame = -100;
    float block_height = 0.0F;   // card and links, measured last frame
    // The block height the card is centred on: measured only while no error or hint is showing,
    // so an error line grows the card downwards and the field the eye is on stays put.
    float anchor_height = 0.0F;
    bool transient = false;      // this frame shows an error or hint that is not always there
    int scroll_top_frames = 0;
    int error_in_frames = 0;  // capture only: shows the wrong-password error after this many frames
    bool layout_ready = false;  // the card was measured once in this context
    ImGuiSelectionBasicStorage vault_selection;

    bool folder_open = false;
    std::string folder_path;
    std::string folder_checked;   // the path folder_problem was computed for
    const char* folder_problem = nullptr;
    bool folder_valid = false;
    std::string folder_error;     // set_custom_data_dir failed
    float folder_actions_width = 0.0F;

    // "Import a vault or an export" on the first-run card: a vault.bin becomes this vault, an
    // export (.samvault) is imported once the vault is created. Both share one file format, so
    // the extension tells them apart.
    bool import_open = false;
    std::string import_path;
    std::string import_checked;   // the path import_problem was computed for
    const char* import_problem = nullptr;
    int import_kind = 0;          // 0 not usable, 1 a vault file, 2 an export
    std::filesystem::path import_file;  // the file that kind refers to (inside a dropped folder)
    std::string import_error;
    float import_actions_width = 0.0F;
    std::filesystem::path pending_export;  // imported after the vault is created
};

CardState g;

// The slow half of the work in flight (session.hpp), on a worker thread. The worker writes
// `result` and `new_vault` and then sets `done`; the card reads them only after that. A task
// the card no longer waits for (the active vault changed) is dropped, and its result with it.
struct Task {
    std::atomic<bool> done{false};
    VaultWork result;
    std::string new_vault;  // Work::CreateNew: the id the vault file was created for
};
std::shared_ptr<Task> g_task;

void clear_secrets() {
    g.password.clear();
    g.confirm.clear();
}

const app::VaultInfo* active_info(const app::AppState& state) {
    return state.vault_registry.find(platform::active_vault_id());
}

void reset_for_vault(const app::AppState& state) {
    const std::string active = platform::active_vault_id();
    g.initialized = true;
    g.shown_for_vault = active;
    g.mode = core::store::vault_exists(app::vault_path()) ? Mode::Unlock : Mode::CreateFirst;
    clear_secrets();
    g.name_typed = false;
    g.field_error.clear();
    g.alert.clear();
    g.cache_note.clear();
    g.remembered = g.mode == Mode::Unlock && remembered_password_available(state);
    g.focus_pending = true;
    g.select_pending = false;
    g.work = Work::None;
    g_task.reset();
}

bool enter_pressed() {
    return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
}

// Enter on the field drawn last: the field ends its edit on Enter, or held keyboard focus.
bool submitted_from_last_field() {
    return (ImGui::IsItemDeactivated() || ImGui::IsItemFocused()) && enter_pressed();
}

std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t");
    return s.substr(first, last - first + 1);
}

bool busy() {
    return g.work != Work::None;
}

// Whether the pending focus goes to the field drawn next. It waits until the card was measured
// once: on the very first frame the card sits at a guessed position, and focusing there would
// scroll a tall card away from its top.
bool focus_now() {
    if (!g.focus_pending || busy() || !g.layout_ready) return false;
    ImGui::SetKeyboardFocusHere();
    g.focus_pending = false;
    return true;
}

void start(Work work) {
    g.work = work;
    g.field_error.clear();
    g.alert.clear();
}

// The field error of a wrong password; the field takes the focus back with its text selected,
// so typing replaces it.
void set_wrong_password() {
    g.field_error = en("Wrong master password.");
    g.focus_pending = true;
    g.select_pending = true;
    g.select_wait = kSelectWaitFrames;
}

void finish_open() {
    clear_secrets();
    g.cache_note.clear();
}

// The export picked on the first-run card goes to Add account once the vault exists, the way a
// dropped bundle does: the import asks for the export's passphrase and shows what it holds.
void queue_pending_export(app::AppState& state) {
    if (g.pending_export.empty()) return;
    {
        std::lock_guard lk(state.drop_mutex);
        state.pending_bundle_drop = to_utf8(g.pending_export.wstring());
    }
    g.pending_export.clear();
    state.selected_account_id.clear();
    state.current_screen = app::Screen::AddAccount;
}

// Starts the slow half of g.work on a thread of its own (the pool's workers can be busy with a
// long refresh). The thread gets the paths and its own copy of the typed password, which it
// wipes when it is done.
void start_task(const app::AppState& state) {
    auto task = std::make_shared<Task>();
    g_task = task;
    const Work work = g.work;
    if (work == Work::Remembered && !remembered_password_available(state)) {
        // Nothing to read: the result stays "not opened" with no note.
        task->result.from_cache = true;
        task->done.store(true);
        return;
    }
    std::filesystem::path vault_file = app::vault_path();
    const std::filesystem::path cache_file = work == Work::Remembered ? app::master_pw_cache_path() : std::filesystem::path();
    if (work == Work::CreateNew) {
        NewVaultPlace place = make_new_vault_place();
        task->new_vault = std::move(place.id);
        vault_file = std::move(place.vault_file);
    }
    app::job_pump::submit_urgent([task, work, vault_file, cache_file, password = g.password]() mutable {
        switch (work) {
            case Work::Unlock: task->result = load_vault_work(vault_file, password); break;
            case Work::Remembered: task->result = load_remembered_work(vault_file, cache_file); break;
            case Work::CreateFirst:
            case Work::CreateNew: task->result = create_vault_work(vault_file, password); break;
            case Work::None: break;
        }
        if (!password.empty()) crypto::zero_buffer(password.data(), password.size());
        task->done.store(true);
    });
}

// The fast half, once the worker is done: takes an opened vault into the app state, or says
// what went wrong where the card shows it.
void finish_task(app::AppState& state) {
    const std::shared_ptr<Task> task = std::move(g_task);
    g_task.reset();
    const Work work = g.work;
    g.work = Work::None;
    VaultWork& r = task->result;
    if (r.outcome == UnlockOutcome::Opened) {
        try {
            switch (work) {
                case Work::Unlock:
                case Work::Remembered: adopt_opened_vault(state, std::move(r)); break;
                case Work::CreateFirst:
                    adopt_first_vault(state, trimmed(g.name), std::move(r));
                    queue_pending_export(state);
                    break;
                case Work::CreateNew:
                    adopt_new_vault(state, task->new_vault, trimmed(g.name), kNewVaultColor, std::move(r));
                    break;
                case Work::None: break;
            }
            finish_open();
        } catch (const std::exception& ex) {
            g.alert = ex.what();
        }
        return;
    }
    switch (work) {
        case Work::Unlock:
            switch (r.outcome) {
                case UnlockOutcome::WrongPassword: set_wrong_password(); break;
                case UnlockOutcome::Corrupt:
                    g.alert = en("The vault file is damaged and cannot be opened ({reason}).", r.message);
                    break;
                default: g.alert = r.message; break;
            }
            break;
        case Work::Remembered:
            g.remembered = false;
            g.cache_note = r.cache_note.empty()
                               ? en("The remembered master password is no longer on this PC. Enter it to unlock.")
                               : r.cache_note;
            g.focus_pending = true;
            break;
        case Work::CreateFirst:
        case Work::CreateNew: g.alert = r.message; break;
        case Work::None: break;
    }
}

// Why a worker thread: reading the vault derives its key, which takes a moment. On the UI
// thread the window would stand still for that long, the button's spinner included.
void run_work(app::AppState& state) {
    if (g.work == Work::None || g.hold_work) return;
    if (g_task == nullptr) {
        start_task(state);
        return;
    }
    if (g_task->done.load()) finish_task(state);
}

// The vaults in display order: registry order, then name.
std::vector<const app::VaultInfo*> sorted_vaults(const app::AppState& state) {
    std::vector<const app::VaultInfo*> items;
    items.reserve(state.vault_registry.vaults.size());
    for (const auto& v : state.vault_registry.vaults) items.push_back(&v);
    std::sort(items.begin(), items.end(), [](const app::VaultInfo* a, const app::VaultInfo* b) {
        if (a->order != b->order) return a->order < b->order;
        return a->name < b->name;
    });
    return items;
}

void field_label(const char* text) {
    facet::StyledText(text, {.style = facet::TextStyle::Callout});
}

// A vault's custom picture, decoded off the frame thread by Facet once per file version (the
// key carries the write time, so a picture changed in Settings shows here after a lock).
facet::ImageHandle vault_picture(const app::VaultInfo& v) {
    static std::unordered_map<std::string, facet::ImageHandle> cache;
    if (v.icon_file.empty()) return {};
    const std::filesystem::path file = app::vault_dir_for(v.id) / std::filesystem::path(v.icon_file);
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(file, ec);
    if (ec) return {};
    const std::string path = to_utf8(file.wstring());
    const std::string key = path + "|" + std::to_string(stamp.time_since_epoch().count());
    auto it = cache.find(key);
    if (it == cache.end()) it = cache.emplace(key, facet::LoadImageFileAsync(path.c_str())).first;
    return it->second;
}

// The vault's own mark, as the sidebar's vault switcher draws it: its picture when it has one,
// else its initials, ringed in the vault's color (user data, pushed as the accent).
void vault_mark(const app::VaultInfo& v, float diameter_units) {
    // Facet takes the initials from the words of the label: keep letters and digits only, so
    // "Work (demo)" gives "WD" and not "W(".
    std::string words;
    for (const char c : v.name) {
        const auto u = static_cast<unsigned char>(c);
        words += (std::isalnum(u) != 0 || u >= 0x80) ? c : ' ';
    }
    facet::PushAccent(kit::data_color(v.color_rgba));
    facet::Avatar((words + "###vault-mark").c_str(), vault_picture(v),
                  {.selected = true, .diameter = diameter_units});
    facet::PopAccent();
}

// Why a list and not a dropdown: with several vaults the user should see them all at a glance,
// each with its own mark, and pick one with the same selection pill as everywhere else; the
// password field sits right under it, so picking and unlocking stay one step.
void draw_vault_list(app::AppState& state) {
    const auto vaults = sorted_vaults(state);
    const int count = static_cast<int>(vaults.size());
    const std::string active = platform::active_vault_id();
    int active_index = -1;
    for (int i = 0; i < count; ++i) {
        if (vaults[static_cast<std::size_t>(i)]->id == active) active_index = i;
    }
    // One vault is selected: the active one. A click, an arrow key or Ctrl+click writes the
    // storage, and the newly selected row becomes the active vault below.
    g.vault_selection.Clear();
    if (active_index >= 0) g.vault_selection.SetItemSelected(static_cast<ImGuiID>(active_index), true);

    int picked = -1;
    bool activated = false;
    const float height = kVaultRowUnits * static_cast<float>(std::min(count, kVaultListMaxRows));
    if (facet::BeginVirtualList("##vaults", count, &g.vault_selection, {.rowHeight = kVaultRowUnits, .height = height})) {
        facet::RowRange rows;
        while (facet::NextVisibleRows(&rows)) {
            for (int i = rows.first; i < rows.last; ++i) {
                const app::VaultInfo& v = *vaults[static_cast<std::size_t>(i)];
                if (facet::VirtualListRow(i)) {
                    picked = i;
                    activated = true;
                }
                ImGui::PushID(i);
                {
                    kit::RowCell cell({.gap = facet::Gap::Loose});
                    vault_mark(v, kVaultMarkUnits);
                    cell.next();
                    if (v.last_opened_unix > 0) {
                        const std::string when = trf("Opened {when}", format_relative(v.last_opened_unix));
                        facet::BeginStack("##vault-text", {.gap = facet::Gap::None});
                        facet::StyledText(v.name.c_str(), {.style = facet::TextStyle::Body});
                        facet::StyledText(when.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
                        facet::EndStack();
                    } else {
                        facet::StyledText(v.name.c_str(), {.style = facet::TextStyle::Body});
                    }
                }
                ImGui::PopID();
            }
        }
        facet::EndVirtualList();
    }
    for (int i = 0; i < count && picked < 0; ++i) {
        if (i != active_index && g.vault_selection.Contains(static_cast<ImGuiID>(i))) picked = i;
    }
    if (picked >= 0 && picked != active_index) {
        platform::set_active_vault_id(vaults[static_cast<std::size_t>(picked)]->id);
        reset_for_vault(state);
        g.focus_pending = activated;  // Enter or a double click goes on to the password
    } else if (activated) {
        g.focus_pending = true;
    }
}

void draw_header(const char* title, const char* subtitle) {
    const facet::Theme& t = facet::T();
    const float inner = ImGui::GetContentRegionAvail().x;
    const float size = facet::Px(kAppIconUnits);
    if (auto* icon = reinterpret_cast<ID3D11ShaderResourceView*>(icons::app_icon_for(size))) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::floor((inner - size) * 0.5F));
        facet::Image(icon, ImVec2(size, size), {.showStates = false});
        ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.xs)));
    }
    const float inner_units = inner / facet::Scale();
    facet::StyledText(title, {.style = facet::TextStyle::Title1,
                              .wrap = true,
                              .align = facet::Align::Center,
                              .width = inner_units});
    if (subtitle != nullptr) {
        facet::StyledText(subtitle, {.style = facet::TextStyle::Callout,
                                     .secondary = true,
                                     .wrap = true,
                                     .align = facet::Align::Center,
                                     .width = inner_units});
    }
    ImGui::Dummy(ImVec2(0.0F, facet::Px(t.spacing.md)));
}

// The strength meter shows once typing starts; until then its height stays reserved, so the
// fields under it do not move on the first key.
// Returns true when Enter was pressed in the field.
bool master_password_with_meter(const char* label, std::string* password) {
    const bool typed = !password->empty();
    if (kit::master_password_field(label, password, {.show_strength = typed})) g.alert.clear();
    const bool submitted = submitted_from_last_field();
    if (!typed) {
        const facet::Theme& t = facet::T();
        const float meter = std::round(facet::Px(t.spacing.xs)) + facet::PxSnapped(t.metrics.progressHeightSmall);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
        ImGui::Dummy(ImVec2(1.0F, meter));
    }
    return submitted;
}

bool caps_lock_on() {
    return (GetKeyState(VK_CAPITAL) & 1) != 0;
}

void draw_alert() {
    if (g.alert.empty()) return;
    facet::InlineAlert("##vault-alert", nullptr, tr_msg(g.alert).c_str(), {.tone = facet::Tone::Destructive});
}

// Why this order: what is being unlocked, then the one field that matters, then the action
// under it where the hand goes; notes about the remembered password sit with the field they
// explain.
void draw_unlock_form(app::AppState& state) {
    const bool several = state.vault_registry.vaults.size() > 1;
    const app::VaultInfo* info = active_info(state);
    const char* name = info != nullptr && !info->name.empty() ? info->name.c_str() : tr("Your vault");
    draw_header(several ? tr("Unlock a vault") : name,
                several ? nullptr : tr("Enter the master password to open your accounts."));
    g.transient = !g.field_error.empty() || !g.alert.empty() || caps_lock_on();

    ImGui::BeginDisabled(busy());
    if (several) {
        draw_vault_list(state);
        ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    }

    field_label(tr("Master password"));
    focus_now();
    const std::string field_error = tr_msg(g.field_error);
    const char* error = field_error.empty() ? nullptr : field_error.c_str();
    if (kit::master_password_field("##master-password", &g.password,
                                   {.placeholder = g.remembered ? tr("Remembered on this PC") : nullptr,
                                    .error = error})) {
        g.field_error.clear();
        g.alert.clear();
    }
    bool submit = submitted_from_last_field();
    if (g.select_pending) {
        if (ImGui::IsItemActive()) {
            if (ImGuiInputTextState* s = ImGui::GetInputTextState(ImGui::GetItemID())) s->ReloadUserBufAndSelectAll();
            g.select_pending = false;
        } else if (--g.select_wait <= 0) {
            g.select_pending = false;
        }
    }
    ImGui::EndDisabled();

    if (!g.cache_note.empty()) {
        facet::InlineAlert("##remembered-note", nullptr, tr_msg(g.cache_note).c_str(), {.tone = facet::Tone::Warning});
    } else if (g.remembered) {
        facet::StyledText(tr("Leave the field empty to use the remembered password."),
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    } else if (state.settings.remember_master_password) {
        facet::StyledText(tr("No remembered password for this vault on this PC. Unlocking remembers it."),
                          {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    }
    draw_alert();

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    const bool can_submit = !g.password.empty() || g.remembered;
    const bool loading = g.work == Work::Unlock || g.work == Work::Remembered;
    ImGui::BeginDisabled(!can_submit && !loading);
    if (facet::Button(trl("Unlock vault"), {.variant = facet::ButtonVariant::Primary, .width = facet::kFill, .loading = loading})) {
        submit = true;
    }
    ImGui::EndDisabled();
    if (submit && can_submit && !busy()) start(g.password.empty() ? Work::Remembered : Work::Unlock);
}

// Why one card for creation: a name, the password twice and the one warning that matters fit
// in a single honest step; a tour would only add clicks before the user has any accounts.
void draw_create_form(app::AppState& state) {
    const bool first = g.mode == Mode::CreateFirst;
    const app::VaultInfo* info = active_info(state);
    const bool ask_name = !first || info == nullptr;
    const bool several = first && state.vault_registry.vaults.size() > 1;
    const char* title = !first            ? tr("Create a new vault")
                        : info != nullptr ? info->name.c_str()
                                          : tr("Create your vault");
    const char* subtitle = first && info != nullptr
                               ? tr("This vault has no data file yet. Choose its master password.")
                               : tr("Your Steam accounts and authenticators, encrypted on this PC.");
    draw_header(title, subtitle);
    if (ask_name && !g.name_typed) g.name = first ? tr("My vault") : tr("New vault");
    const bool name_missing = ask_name && trimmed(g.name).empty();
    const bool mismatch = !g.confirm.empty() && g.confirm != g.password;
    g.transient = name_missing || mismatch || !g.alert.empty() || caps_lock_on();

    ImGui::BeginDisabled(busy());
    if (several) {
        draw_vault_list(state);
        ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    }
    bool submit = false;
    if (ask_name) {
        field_label(tr("Vault name"));
        focus_now();
        if (facet::TextField("##vault-name", &g.name,
                             {.maxLength = kVaultNameMax,
                              .error = name_missing ? tr("Give the vault a name.") : nullptr})) {
            g.name_typed = true;
        }
        submit |= submitted_from_last_field();
    }

    field_label(tr("Master password"));
    focus_now();
    submit |= master_password_with_meter("##new-password", &g.password);

    field_label(tr("Confirm master password"));
    kit::master_password_field("##confirm-password", &g.confirm,
                               {.error = mismatch ? tr("The passwords do not match.") : nullptr});
    submit |= submitted_from_last_field();
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    facet::InlineAlert("##no-recovery", nullptr, tr("A forgotten master password cannot be recovered."),
                       {.tone = facet::Tone::Warning});
    if (first && !g.pending_export.empty()) {
        ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
        const std::string text = trf("{file} is imported once the vault is created. Have its passphrase ready.",
                                     to_utf8(g.pending_export.filename().wstring()));
        if (facet::InlineAlert("##pending-export", nullptr, text.c_str(),
                               {.tone = facet::Tone::Accent, .actionLabel = trl("Don't import")}) ==
            facet::InlineAlertAction::Action) {
            g.pending_export.clear();
        }
    }
    draw_alert();

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    const bool can_submit =
        !g.password.empty() && g.password == g.confirm && (!ask_name || !trimmed(g.name).empty());
    const bool loading = g.work == Work::CreateFirst || g.work == Work::CreateNew;
    ImGui::BeginDisabled(!can_submit && !loading);
    if (facet::Button(trl("Create vault"), {.variant = facet::ButtonVariant::Primary, .width = facet::kFill, .loading = loading})) {
        submit = true;
    }
    ImGui::EndDisabled();
    if (submit && can_submit && !busy()) start(first ? Work::CreateFirst : Work::CreateNew);
}

void open_folder_dialog() {
    g.folder_open = true;
    g.folder_path.clear();
    g.folder_checked = "\x01";  // never a real path: forces a check
    g.folder_error.clear();
}

void open_import_dialog() {
    g.import_open = true;
    g.import_path.clear();
    g.import_checked = "\x01";  // never a real path: forces a check
    g.import_error.clear();
}

enum class CardLink { NewVault, Back, Import, DataFolder };

const char* link_label(CardLink link) {
    switch (link) {
        case CardLink::NewVault: return trl("Create a new vault");
        case CardLink::Back: return trl("Back to unlock");
        case CardLink::Import: return trl("Import a vault or an export");
        case CardLink::DataFolder: break;
    }
    return trl("Use an existing data folder");
}

void follow_link(app::AppState& state, CardLink link) {
    switch (link) {
        case CardLink::NewVault:
            g.mode = Mode::CreateNew;
            clear_secrets();
            g.name_typed = false;
            g.field_error.clear();
            g.alert.clear();
            g.focus_pending = true;
            break;
        case CardLink::Back: reset_for_vault(state); break;
        case CardLink::Import: open_import_dialog(); break;
        case CardLink::DataFolder: open_folder_dialog(); break;
    }
}

// The quiet paths under the card: links, so they never compete with the primary button. A
// first run also offers a vault file or an export from another PC.
void draw_links(app::AppState& state, float width_units) {
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.sm)));
    ImGui::BeginDisabled(busy());
    std::vector<CardLink> links;
    if (g.mode == Mode::Unlock) links.push_back(CardLink::NewVault);
    if (g.mode == Mode::CreateNew) links.push_back(CardLink::Back);
    if (g.mode == Mode::CreateFirst) links.push_back(CardLink::Import);
    if (g.mode != Mode::CreateNew) links.push_back(CardLink::DataFolder);
    // Centred by measuring: a horizontal Facet stack put each Link on its own line here. Links
    // too long to share the card's width go under each other.
    const auto width_of = [](CardLink link) {
        const char* label = link_label(link);
        return facet::MeasureText(facet::TextStyle::Footnote, label, ImGui::FindRenderedTextEnd(label)).x;
    };
    const float gap = facet::Px(facet::T().spacing.lg);
    const float card = facet::Px(width_units);
    const float left = ImGui::GetCursorPosX();
    float total = gap * static_cast<float>(links.size() - 1);
    for (const CardLink link : links) total += width_of(link);
    const bool one_line = total <= card;
    for (std::size_t i = 0; i < links.size(); ++i) {
        if (i > 0 && one_line) {
            ImGui::SameLine(0.0F, gap);
        } else {
            ImGui::SetCursorPosX(left + std::max(0.0F, (card - (one_line ? total : width_of(links[i]))) * 0.5F));
        }
        if (facet::Link(link_label(links[i]), {.size = facet::ControlSize::Small})) follow_link(state, links[i]);
    }
    ImGui::EndDisabled();
}

std::filesystem::path folder_from_text(const std::string& text) {
    return std::filesystem::path(to_wide(trimmed(text)));
}

void check_folder() {
    if (g.folder_checked == g.folder_path) return;
    g.folder_checked = g.folder_path;
    g.folder_problem = nullptr;
    g.folder_valid = false;
    if (trimmed(g.folder_path).empty()) return;
    const std::filesystem::path dir = folder_from_text(g.folder_path);
    std::error_code ec;
    if (!dir.is_absolute()) {
        g.folder_problem = N_("Enter the full path of the folder, starting with its drive.");
    } else if (!std::filesystem::is_directory(dir, ec)) {
        g.folder_problem = N_("That folder does not exist.");
    } else if (std::filesystem::equivalent(dir, platform::data_dir(), ec)) {
        g.folder_problem = N_("The app already uses this folder.");
    } else if (!std::filesystem::exists(dir / L"vaults.json", ec) && !core::store::vault_exists(dir / L"vault.bin")) {
        g.folder_problem = N_("This folder holds no vault. Choose the folder that contains vaults.json or vault.bin.");
    } else {
        g.folder_valid = true;
    }
}

// Why a dialog: switching the data folder closes the app, so it gets its own step with the
// folder, the check and the consequences stated before the one button that does it.
void draw_folder_dialog(app::AppState& state) {
    if (!facet::BeginModal(trl("Use an existing data folder"), &g.folder_open, {.width = kFolderDialogUnits})) return;
    facet::StyledText(tr("Open the vaults kept in another folder, for example on a USB drive or in a backup. "
                         "The folder must contain vaults.json or vault.bin."),
                      {.wrap = true});
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));

    field_label(tr("Data folder"));
    check_folder();
    if (facet::PathField("##data-folder", &g.folder_path,
                         {.placeholder = tr("Choose the folder that holds your vaults"),
                          .error = g.folder_problem != nullptr ? tr(g.folder_problem) : nullptr})) {
        g.folder_error.clear();
    }
    if (facet::PathFieldBrowsePressed()) {
        platform::file_dialog::Options opts;
        opts.parent = state.main_hwnd;
        opts.title = to_wide(tr("Choose the folder that holds your vaults"));
        const auto res = platform::file_dialog::pick_folder(opts);
        if (res.ok) {
            g.folder_path = to_utf8(res.path.wstring());
            g.folder_error.clear();
        }
    }

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    facet::StyledText(tr("In use now"), {.style = facet::TextStyle::Footnote, .secondary = true});
    const std::string current = to_utf8(platform::data_dir().wstring());
    facet::TruncatedText(current.c_str(), {.mode = facet::TruncateMode::Middle, .focusable = true});
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    facet::StyledText(tr("The app remembers the new folder for your Windows user and closes. Start it again to open "
                         "the vaults in that folder. Nothing in the current folder is moved or deleted."),
                      {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    if (!g.folder_error.empty()) {
        facet::InlineAlert("##folder-error", nullptr, tr_msg(g.folder_error).c_str(), {.tone = facet::Tone::Destructive});
    }

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.md)));
    // Trailing buttons, right-aligned with last frame's measured width (a horizontal Facet
    // stack broke this row onto two lines here).
    const float avail_w = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, avail_w - g.folder_actions_width));
    ImGui::BeginGroup();
    if (facet::Button(trl("Cancel"))) g.folder_open = false;
    ImGui::SameLine(0.0F, facet::Px(facet::T().spacing.sm));
    ImGui::BeginDisabled(!g.folder_valid);
    if (facet::Button(trl("Use folder and close"), {.variant = facet::ButtonVariant::Primary})) {
        std::string err;
        if (platform::set_custom_data_dir(folder_from_text(g.folder_path), &err)) {
            g.folder_open = false;
            if (state.main_hwnd != nullptr) PostMessageW(state.main_hwnd, WM_CLOSE, 0, 0);
        } else {
            g.folder_error = err.empty() ? en("The folder could not be saved.") : err;
        }
    }
    ImGui::EndDisabled();
    ImGui::EndGroup();
    g.folder_actions_width = ImGui::GetItemRectSize().x;
    facet::EndModal();
}

void check_import() {
    if (g.import_checked == g.import_path) return;
    g.import_checked = g.import_path;
    g.import_problem = nullptr;
    g.import_kind = 0;
    g.import_file.clear();
    if (trimmed(g.import_path).empty()) return;
    std::filesystem::path file = folder_from_text(g.import_path);
    std::error_code ec;
    // A folder: the one Export everything wrote (its bundle), or a vault's folder (its vault.bin).
    if (file.is_absolute() && std::filesystem::is_directory(file, ec)) {
        const std::filesystem::path bundle = core::store::bundle_in(file);
        if (!bundle.empty()) {
            file = bundle;
        } else if (core::store::vault_exists(file / L"vault.bin")) {
            file /= L"vault.bin";
        } else {
            g.import_problem = N_("This folder holds no vault.bin and no .samvault file.");
            return;
        }
    }
    if (!file.is_absolute()) {
        g.import_problem = N_("Enter the full path of the file, starting with its drive.");
    } else if (!std::filesystem::is_regular_file(file, ec)) {
        g.import_problem = N_("That file does not exist.");
    } else if (!core::store::vault_exists(file)) {
        g.import_problem = N_("This is not a vault or an export of Steam Account Manager.");
    } else {
        std::wstring ext = file.extension().wstring();
        for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
        g.import_kind = ext == L".samvault" ? 2 : 1;
        g.import_file = file;
    }
}

// Takes a vault file over as this vault: the file and, when it lies beside it, the vault's
// settings.json. The card then asks for that vault's master password.
bool use_vault_file(app::AppState& state, const std::filesystem::path& file) {
    std::error_code ec;
    const std::filesystem::path target = app::vault_path();
    std::filesystem::create_directories(target.parent_path(), ec);
    std::filesystem::copy_file(file, target, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        g.import_error =
            en("The vault could not be copied: {error}", to_utf8(std::filesystem::path(ec.message()).wstring()));
        return false;
    }
    const std::filesystem::path settings = file.parent_path() / L"settings.json";
    if (std::filesystem::is_regular_file(settings, ec)) {
        std::filesystem::copy_file(settings, app::vault_settings_path(), std::filesystem::copy_options::overwrite_existing,
                                   ec);
    }
    reset_for_vault(state);
    return true;
}

// Why a dialog: the file needs a check and the two kinds lead to different next steps, which it
// states before the one button.
void draw_import_dialog(app::AppState& state) {
    if (!facet::BeginModal(trl("Import a vault or an export"), &g.import_open, {.width = kFolderDialogUnits})) return;
    facet::StyledText(tr("Use the vault.bin of a vault from another PC, or an export: its folder or its .samvault "
                         "file. You can also drop it on the window."),
                      {.wrap = true});
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));

    field_label(tr("File"));
    check_import();
    if (facet::PathField("##import-file", &g.import_path,
                         {.placeholder = tr("Choose a vault.bin or a .samvault file"),
                          .error = g.import_problem != nullptr ? tr(g.import_problem) : nullptr})) {
        g.import_error.clear();
    }
    if (facet::PathFieldBrowsePressed()) {
        platform::file_dialog::Options opts;
        opts.parent = state.main_hwnd;
        opts.title = to_wide(tr("Choose a vault or an export"));
        opts.filters = {{to_wide(tr("Vaults and exports (*.bin, *.samvault)")), L"*.bin;*.samvault"},
                        {to_wide(tr("All files (*.*)")), L"*.*"}};
        const auto res = platform::file_dialog::open_file(opts);
        if (res.ok) {
            g.import_path = to_utf8(res.path.wstring());
            g.import_error.clear();
        }
    }
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.xs)));
    const char* next = g.import_kind == 1
                           ? tr("This file becomes the vault. Unlock it with the master password it had on the other PC. "
                                "Its settings come along when settings.json lies next to it.")
                       : g.import_kind == 2
                           ? tr("Create the vault with a master password next. The export is imported right after, with "
                                "the passphrase it was exported with.")
                           : tr("A vault keeps its master password. An export is imported into the vault you create.");
    facet::StyledText(next, {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});
    if (!g.import_error.empty()) {
        facet::InlineAlert("##import-error", nullptr, tr_msg(g.import_error).c_str(), {.tone = facet::Tone::Destructive});
    }

    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.md)));
    // Trailing buttons, right-aligned with last frame's measured width, as in the folder dialog.
    const float avail_w = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0F, avail_w - g.import_actions_width));
    ImGui::BeginGroup();
    if (facet::Button(trl("Cancel"))) g.import_open = false;
    ImGui::SameLine(0.0F, facet::Px(facet::T().spacing.sm));
    ImGui::BeginDisabled(g.import_kind == 0);
    const char* action = g.import_kind == 2 ? trl("Continue") : trl("Use this vault");
    if (facet::Button(action, {.variant = facet::ButtonVariant::Primary})) {
        const std::filesystem::path file = g.import_file;
        if (g.import_kind == 2) {
            g.pending_export = file;
            g.import_open = false;
            g.focus_pending = true;
        } else if (use_vault_file(state, file)) {
            g.import_open = false;
        }
    }
    ImGui::EndDisabled();
    ImGui::EndGroup();
    g.import_actions_width = ImGui::GetItemRectSize().x;
    facet::EndModal();
}

// A custom data folder that went missing (an unplugged drive) makes the app fall back to the
// default folder, which can look like a first run: say so on the card.
void draw_data_folder_warning(float width_units) {
    const auto missing = platform::custom_data_dir_unavailable();
    if (!missing) return;
    const std::string text = trf("The data folder {folder} is not available, so the default folder is open. Connect "
                                 "its drive and start the app again to use it.", to_utf8(missing->wstring()));
    facet::InlineAlert(trl("Data folder not found"), nullptr, text.c_str(),
                       {.tone = facet::Tone::Warning, .width = width_units});
    ImGui::Dummy(ImVec2(0.0F, facet::Px(facet::T().spacing.sm)));
}

}  // namespace

// Why a scroll area holding a centred group: the card sits in the middle of whatever region
// the shell gives, and a short window (720 x 500 at a large UI scale) can still scroll to it.
void draw_locked_card(app::AppState& state) {
    const int frame = ImGui::GetFrameCount();
    if (frame < g.last_frame) {  // a new ImGui context (the capture harness)
        g = CardState{};
        g_task.reset();
    }
    const bool arrived = frame - g.last_frame > 1;
    g.last_frame = frame;
    if (!g.initialized || g.shown_for_vault != platform::active_vault_id()) reset_for_vault(state);
    // A file or folder dropped on the window while locked (win_main): a first run imports it.
    std::string dropped;
    {
        std::lock_guard lk(state.drop_mutex);
        dropped.swap(state.pending_unlock_drop);
    }
    if (!dropped.empty() && !busy()) {
        if (g.mode == Mode::CreateFirst) {
            open_import_dialog();
            g.import_path = dropped;
        } else {
            g.alert = en("Unlock the vault first, then drop the file again to import it.");
        }
    }
    if (arrived) {
        g.focus_pending = true;
        g.scroll_top_frames = kScrollTopFrames;
    }
    if (g.error_in_frames > 0 && --g.error_in_frames == 0) set_wrong_password();

    run_work(state);
    if (state.unlocked) return;

    const facet::Theme& t = facet::T();
    if (facet::BeginScrollArea("##locked")) {
        // The keyboard focus on the first field would scroll a card taller than the window down
        // to that field; open at the top instead, with the mark and title in view.
        if (g.scroll_top_frames > 0) {
            ImGui::SetScrollY(0.0F);
            --g.scroll_top_frames;
        }
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float pad = facet::Px(t.spacing.lg);
        const float card_w = std::max(1.0F, std::min(facet::Px(kCardUnits), avail.x - pad * 2.0F));
        const float anchor = g.anchor_height > 0.0F ? g.anchor_height : g.block_height;
        const float top = std::max(pad, std::floor((avail.y - anchor) * 0.5F));
        ImGui::SetCursorPos(ImVec2((avail.x - card_w) * 0.5F, ImGui::GetCursorPosY() + top));
        ImGui::BeginGroup();
        draw_data_folder_warning(card_w / facet::Scale());
        facet::BeginCard("##vault-card", {.width = card_w / facet::Scale()});
        if (g.mode == Mode::Unlock) {
            draw_unlock_form(state);
        } else {
            draw_create_form(state);
        }
        facet::EndCard();
        draw_links(state, card_w / facet::Scale());
        ImGui::EndGroup();
        g.block_height = ImGui::GetItemRectSize().y;
        if (!g.transient || g.anchor_height <= 0.0F) g.anchor_height = g.block_height;
        g.layout_ready = true;
        ImGui::Dummy(ImVec2(0.0F, pad));
        facet::EndScrollArea();
    }
    draw_folder_dialog(state);
    draw_import_dialog(state);
}

void preselect_vault(app::AppState& state) {
    state.needs_vault_pick = false;
    if (active_info(state) != nullptr) return;
    const app::VaultInfo* pick = nullptr;
    for (const app::VaultInfo* v : sorted_vaults(state)) {
        if (pick == nullptr || v->last_opened_unix > pick->last_opened_unix) pick = v;
    }
    if (pick != nullptr) platform::set_active_vault_id(pick->id);
}

namespace {

// Lock, a vault change and every capture scene close the data folder dialog, leave the create
// mode and forget typed text and errors. Only the measured layout survives, so a vault picked
// in the list does not make the card jump for a frame.
void reset_transient(app::AppState&) {
    const float block = g.block_height;
    const float anchor = g.anchor_height;
    const int last_frame = g.last_frame;
    g = CardState{};
    g.block_height = block;
    g.anchor_height = anchor;
    g.last_frame = last_frame;
    g.layout_ready = block > 0.0F;
}

}  // namespace

SAM_KIT_TRANSIENT_RESET(unlock_card, &reset_transient)

#ifdef SAM_UI_CAPTURE
namespace capture {

namespace {
// A clean card for the active vault that the first frame of the scene keeps (last_frame 0 is
// below any frame number of the new context).
void fresh(const app::AppState& state) {
    g = CardState{};
    g.last_frame = 0;
    g.scroll_top_frames = kScrollTopFrames;
    reset_for_vault(state);
}
}  // namespace

void reset(const app::AppState& state) {
    fresh(state);
}

// The error arrives after the card settled, as it does after a real attempt, so the scene
// shows that the card does not move.
void wrong_password(const app::AppState& state, const char* typed) {
    fresh(state);
    g.password = typed;
    g.error_in_frames = 10;
}

void unlocking(const app::AppState& state, const char* typed) {
    fresh(state);
    g.password = typed;
    g.work = Work::Unlock;
    g.hold_work = true;
    g.focus_pending = false;
}

void release() {
    g.hold_work = false;
}

bool working() {
    return busy();
}

void new_vault(const app::AppState& state) {
    fresh(state);
    g.mode = Mode::CreateNew;
}

void data_folder(const app::AppState& state, const char* typed_path) {
    fresh(state);
    g.focus_pending = false;
    open_folder_dialog();
    g.folder_path = typed_path;
}

void remembered_fallback(const app::AppState& state, const char* reason) {
    fresh(state);
    g.remembered = false;
    g.cache_note = reason;
}

void import_file(const app::AppState& state, const char* typed_path) {
    fresh(state);
    open_import_dialog();
    g.import_path = typed_path;
}

void pending_export(const app::AppState& state, const char* path) {
    fresh(state);
    g.pending_export = to_wide(path);
}

}  // namespace capture
#endif

}  // namespace sam::ui::screens::unlock
