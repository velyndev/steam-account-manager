#include "ui/kit/account.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>

#include <facet/core/color.h>
#include <facet/core/image.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/lists.h>
#include <facet/widgets/media.h>

#include "core/i18n/i18n.hpp"
#include "ui/icons.hpp"
#include "ui/kit/row_line.hpp"
#include "ui/widgets/avatar_cache.hpp"

namespace sam::ui::kit {

bool login_hidden(const app::AppState& state, const core::Account& account) {
    return state.settings.privacy_mode && state.revealed_logins.find(account.id) == state.revealed_logins.end();
}

std::string login_text(const app::AppState& state, const core::Account& account) {
    return login_hidden(state, account) ? std::string(tr(kHiddenLogin)) : account.login;
}

std::string display_name(const app::AppState& state, const core::Account& account) {
    if (!account.web.persona_name.empty()) return account.web.persona_name;
    return login_text(state, account);
}

bool login(app::AppState& state, const core::Account& account, const LoginOptions& options) {
    ImGui::PushID(account.id.c_str());
    bool changed = false;
    const facet::ControlSize size =
        options.style == facet::TextStyle::Body ? facet::ControlSize::Regular : facet::ControlSize::Small;
    if (!state.settings.privacy_mode) {
        facet::StyledText(account.login.c_str(), {.style = options.style, .secondary = options.secondary});
    } else if (login_hidden(state, account)) {
        if (facet::Button(trl(kHiddenLogin), {.variant = facet::ButtonVariant::Plain,
                                              .icon = facet::Icon("eye"),
                                              .size = size})) {
            state.revealed_logins.insert(account.id);
            changed = true;
        }
        facet::ItemTooltip("%s", tr("Show this login until the vault locks"));
    } else {
        ImGui::BeginGroup();
        facet::StyledText(account.login.c_str(), {.style = options.style, .secondary = options.secondary});
        ImGui::SameLine(0.0F, facet::Px(facet::T().spacing.xs));
        if (facet::IconButton(trl("Hide this login again"), facet::Icon("eye-off"), {.size = size})) {
            state.revealed_logins.erase(account.id);
            changed = true;
        }
        ImGui::EndGroup();
    }
    ImGui::PopID();
    return changed;
}

// Why an Image with a half-size radius next to facet::Avatar: Avatar takes Facet image
// handles only and the avatar cache holds app textures, so a ready picture is drawn as a round
// image of the same diameter and the initials come from Avatar itself.
void avatar(const app::AppState& state, const core::Account& account, const AvatarOptions& options) {
    const float diameter_units =
        options.diameter > 0.0F ? options.diameter : facet::T().metrics.controlHeight;
    ID3D11ShaderResourceView* picture = nullptr;
    if (state.settings.show_avatars && !account.web.avatar_url_full.empty()) {
        picture = widgets::avatar_for(account.web.avatar_url_full);
    }
    if (picture != nullptr) {
        const float d = facet::Px(diameter_units);
        facet::Image(picture, ImVec2(d, d),
                     {.fit = facet::ImageFit::Cover, .radius = d * 0.5F, .showStates = false});
        return;
    }
    const std::string name = display_name(state, account);
    ImGui::PushID(account.id.c_str());
    facet::Avatar((name + "##avatar").c_str(), facet::ImageHandle{}, {.diameter = diameter_units});
    ImGui::PopID();
}

// Why a group with SameLine: the row has to sit inside list rows and table cells whose height
// the caller owns, so it is laid out as stock items without a container of its own.
void account_row(const app::AppState& state, const core::Account& account, const AccountRowOptions& options) {
    const facet::Theme& t = facet::T();
    const bool two_lines = options.layout == AccountRowOptions::Layout::TwoLines;
    const std::string name = display_name(state, account);
    const bool has_persona = !account.web.persona_name.empty();
    std::string second;
    // A hidden login is left out instead of printing "Hidden login" on every row; the reveal
    // lives where one account is shown (kit::login).
    if (options.show_login && has_persona && !login_hidden(state, account)) second = login_text(state, account);
    if (options.detail != nullptr && options.detail[0] != '\0') {
        if (!second.empty()) second += " \xC2\xB7 ";
        second += options.detail;
    }

    const float line_body = facet::MeasureText(facet::TextStyle::Body, "Ag").y;  // i18n: not shown
    const float line_foot = facet::MeasureText(facet::TextStyle::Footnote, "Ag").y;  // i18n: not shown
    const float text_h = two_lines && !second.empty() ? line_body + line_foot : line_body;
    const float diameter_px = two_lines ? line_body + line_foot : line_body;

    ImGui::PushID(options.key != nullptr ? options.key : account.id.c_str());
    {
        detail::RowLine line("##account-row", std::max(text_h, diameter_px), options.row_height, facet::Gap::Item);
        if (options.show_avatar) {
            avatar(state, account, {.diameter = diameter_px / facet::Scale()});
            line.next();
        }
        // Why the text gets the rest of the line as a set width: without one it is a field of the
        // row line, and a Facet row sizes its fields from the row's size in the last frame. A
        // row seen for the first time would cut its name short, and a caller that centers the
        // row would see it settle over several frames.
        if (two_lines) {
            facet::BeginStack("##names", {.gap = facet::Gap::None, .width = facet::AvailableWidthUnits()});
            facet::TruncatedText(name.c_str(), {.style = facet::TextStyle::Body});
            if (!second.empty()) {
                facet::TruncatedText(second.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true});
            }
            facet::EndStack();
        } else {
            facet::StyledText(name.c_str(), {.style = facet::TextStyle::Body});
            if (!second.empty()) {
                line.next();
                facet::TruncatedText(second.c_str(), {.style = facet::TextStyle::Body,
                                                      .secondary = true,
                                                      .width = facet::AvailableWidthUnits()});
            }
        }
    }
    ImGui::PopID();
    (void)t;
}

bool has_authenticator(const core::Account& account) {
    return account.sda.has_value();
}

bool has_steam_id(const core::Account& account) {
    return account.steam_id_64 != 0;
}

namespace {

#ifdef SAM_UI_CAPTURE
const char* g_click_picker = nullptr;
int g_click_frame = 0;
std::string g_click_query;  // typed into the search once the list has opened

// Presses on the frame after the picker was drawn twice and releases on the next, at the
// center of the field just drawn.
void capture_click(const char* label) {
    if (g_click_picker == nullptr || std::strcmp(label, g_click_picker) != 0) return;
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    const int frame = g_click_frame++;
    if (frame == 2) {
        io.AddMousePosEvent((min.x + max.x) * 0.5F, (min.y + max.y) * 0.5F);
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    } else if (frame == 3) {
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        g_click_picker = nullptr;
    }
}
#endif

struct PickerData {
    std::vector<const core::Account*> accounts;
    std::vector<std::string> labels;
    std::vector<std::string> details;  // the login, or empty while privacy mode hides it
    std::vector<const char*> groups;   // the header text of each entry; null without groups
    std::vector<std::string> haystack; // lowercase name, login (when shown) and group, for the search
};

std::string lowercase(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The account's avatar drawn into the icon slot of the combo row in [min, max]: Facet puts the
// slot after the check mark slot, both one glyph (the control text's font size) wide with
// spacing.sm after each, behind spacing.sm of row padding. The picture overhangs the slot a
// little on both sides so a face is recognizable; initials stand in while it loads.
void row_avatar(const app::AppState& state, const core::Account& account, ImVec2 min, ImVec2 max) {
    const facet::Theme& t = facet::T();
    facet::PushTextStyle(facet::ControlTextStyle(facet::ControlSize::Inherit));
    const float glyph = std::round(ImGui::GetFontSize());
    facet::PopTextStyle();
    const float pad = facet::Px(t.spacing.sm);
    const float d = std::min(glyph + facet::Px(4.0F), max.y - min.y - facet::Px(4.0F));
    const ImVec2 c(min.x + pad + glyph + pad + glyph * 0.5F, std::round((min.y + max.y) * 0.5F));
    const ImVec2 p0(c.x - d * 0.5F, c.y - d * 0.5F);
    const ImVec2 p1(c.x + d * 0.5F, c.y + d * 0.5F);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ID3D11ShaderResourceView* picture =
        account.web.avatar_url_full.empty() ? nullptr : widgets::avatar_for(account.web.avatar_url_full);
    if (picture != nullptr) {
        facet::DrawImage(dl, picture, p0, p1, {.fit = facet::ImageFit::Cover, .radius = d * 0.5F, .showStates = false});
        return;
    }
    // Initials on a neutral disc, as facet::Avatar draws them without a picture.
    dl->AddCircleFilled(c, d * 0.5F, facet::ToU32(t.colors.fill[1]));
    const std::string name = display_name(state, account);
    std::string initials;
    for (std::size_t i = 0; i < name.size() && initials.size() < 2; ++i) {
        const unsigned char ch = static_cast<unsigned char>(name[i]);
        if ((i == 0 || name[i - 1] == ' ') && std::isalnum(ch)) initials += static_cast<char>(std::toupper(ch));
    }
    if (initials.empty()) return;
    facet::PushTextStyle(facet::TextStyle::Caption);
    const ImVec2 ts = ImGui::CalcTextSize(initials.c_str());
    dl->AddText(ImVec2(c.x - ts.x * 0.5F, c.y - ts.y * 0.5F), facet::ToU32(t.colors.labelSecondary), initials.c_str());
    facet::PopTextStyle();
}

// The search text of each picker, under its id; cleared when the list opens.
std::string& picker_query(ImGuiID id) {
    static std::unordered_map<ImGuiID, std::string> queries;
    return queries[id];
}

}  // namespace

bool account_picker(const char* label, app::AppState& state, std::string* account_id,
                    const AccountPickerOptions& options) {
    if (account_id == nullptr) return false;
    PickerData data;
    int current = -1;
    auto add = [&](const core::Account& a, const char* group) {
        if (options.filter != nullptr && !options.filter(a)) return;
        if (a.id == *account_id) current = static_cast<int>(data.accounts.size());
        data.accounts.push_back(&a);
        data.labels.push_back(display_name(state, a));
        data.details.push_back(a.web.persona_name.empty() || login_hidden(state, a) ? std::string() : a.login);
        data.groups.push_back(group);
        std::string hay = data.labels.back();
        if (!login_hidden(state, a)) hay += "\n" + a.login;
        if (group != nullptr) hay += "\n" + std::string(group);
        data.haystack.push_back(lowercase(std::move(hay)));
    };
    const auto& groups = state.vault.groups;
    if (!options.grouped || groups.empty()) {
        for (const core::Account& a : state.vault.accounts) add(a, nullptr);
    } else {
        // The groups in their order, each with its accounts in vault order, then the accounts of
        // no group (or of one that no longer exists), as the Accounts list shows them.
        auto known = [&groups](const std::string& id) {
            return std::any_of(groups.begin(), groups.end(), [&id](const core::Group& g) { return g.id == id; });
        };
        for (const core::Group& g : groups) {
            for (const core::Account& a : state.vault.accounts) {
                if (a.group_id == g.id) add(a, g.name.c_str());
            }
        }
        for (const core::Account& a : state.vault.accounts) {
            if (a.group_id.empty() || !known(a.group_id)) add(a, tr("Ungrouped"));
        }
    }

    // Why a combo with its own rows and not Facet's searchable Dropdown: that filter matches the
    // shown name only, and people look an account up by its login or its group as well.
    const facet::Theme& t = facet::T();
    const char* preview = current >= 0                     ? data.labels[static_cast<std::size_t>(current)].c_str()
                          : options.placeholder != nullptr ? options.placeholder
                                                           : tr("Choose an account");
    int chosen = -1;
    if (facet::BeginCombo(label, preview, {.maxVisibleRows = 10, .width = options.width})) {
        // Facet sizes the list from its ComboItem rows, so the search field and the group headers
        // sit on disabled, empty rows of their own: every line counts and the list fits exactly.
        auto reserved_row = [](const char* id) {
            ImGui::BeginDisabled();
            (void)facet::ComboItem(id, false);
            ImGui::EndDisabled();
            return std::pair<ImVec2, ImVec2>(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        };
        const float pad = facet::Px(t.spacing.sm);

        std::string& query = picker_query(ImGui::GetID("##picker-query"));
        const auto [search_min, search_max] = reserved_row("##picker-search-row");
        const ImVec2 after_search = ImGui::GetCursorScreenPos();
        if (ImGui::IsWindowAppearing()) {
            query.clear();
#ifdef SAM_UI_CAPTURE
            query = std::exchange(g_click_query, std::string());
#endif
            ImGui::SetKeyboardFocusHere();
        }
        const float field_h = facet::Px(t.metrics.controlHeightSmall);
        ImGui::SetCursorScreenPos(ImVec2(search_min.x, search_min.y + (search_max.y - search_min.y - field_h) * 0.5F));
        (void)facet::SearchField("##picker-search", &query,
                                 {.placeholder = tr("Name, login or group"),
                                  .size = facet::ControlSize::Small,
                                  .width = (search_max.x - search_min.x) / facet::Px(1.0F)});
        const bool enter = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
        ImGui::SetCursorScreenPos(after_search);

        // Avatars sit in the rows' icon slot (kept free by the blank glyph), when the vault shows
        // them at all.
        const bool avatars = state.settings.show_avatars;
        const std::string q = lowercase(query);
        std::vector<int> shown;
        for (int i = 0; i < static_cast<int>(data.accounts.size()); ++i) {
            if (q.empty() || data.haystack[static_cast<std::size_t>(i)].find(q) != std::string::npos) shown.push_back(i);
        }
        const char* last = nullptr;
        for (int i : shown) {
            const auto idx = static_cast<std::size_t>(i);
            const char* g = data.groups[idx];
            if (g != nullptr && (last == nullptr || std::strcmp(g, last) != 0)) {
                ImGui::PushID(g);
                const auto [min, max] = reserved_row("##group-header");
                const ImVec2 after = ImGui::GetCursorScreenPos();
                const float text_h = facet::MeasureText(facet::TextStyle::Footnote, g).y;
                ImGui::SetCursorScreenPos(ImVec2(min.x + pad, min.y + (max.y - min.y - text_h) * 0.5F));
                facet::StyledText(g, {.style = facet::TextStyle::Footnote, .secondary = true});
                ImGui::SetCursorScreenPos(after);
                ImGui::PopID();
            }
            last = g;
            ImGui::PushID(data.accounts[idx]->id.c_str());
            if (facet::ComboItem(data.labels[idx].c_str(), i == current,
                                 {.icon = avatars ? icons::blank : facet::Icon{},
                                  .detail = data.details[idx].empty() ? nullptr : data.details[idx].c_str()})) {
                chosen = i;
            }
            if (avatars) row_avatar(state, *data.accounts[idx], ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
            ImGui::PopID();
        }
        if (shown.empty()) {
            const char* empty = data.accounts.empty()
                                    ? (options.empty_text != nullptr ? options.empty_text : tr("No accounts"))
                                    : tr("No account matches the filter");
            ImGui::BeginDisabled();
            (void)facet::ComboItem(empty, false);
            ImGui::EndDisabled();
        }
        // Enter in the search takes the first match, so a typed login is one key away.
        if (enter && chosen < 0 && !shown.empty()) {
            chosen = shown.front();
            ImGui::CloseCurrentPopup();
        }
        facet::EndCombo();
    }
#ifdef SAM_UI_CAPTURE
    capture_click(label);
#endif
    if (chosen >= 0 && chosen < static_cast<int>(data.accounts.size())) {
        *account_id = data.accounts[static_cast<std::size_t>(chosen)]->id;
        return true;
    }
    return false;
}

#ifdef SAM_UI_CAPTURE
void capture_open_account_picker(const char* label, const char* query) {
    g_click_picker = label;
    g_click_frame = 0;
    g_click_query = query != nullptr ? query : "";
}
#endif

}  // namespace sam::ui::kit
