// Settings > HWID spoofer: whether every launch spoofs, which components, and the real
// hardware next to what the last spoofed account was given.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <imgui.h>

#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/widgets/containers.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/selection.h>

#include "core/i18n/i18n.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/actions.hpp"
#include "ui/kit/table.hpp"
#include "ui/screens/settings/categories.hpp"

namespace sam::ui::screens::settings {

namespace {

struct Component {
    const char* label;
    std::uint32_t bit;
};

constexpr std::array<Component, 10> kComponents = {{{N_("Machine GUID"), 0x001u},
                                                     {N_("MAC address"), 0x002u},
                                                     {N_("Disk serial"), 0x004u},
                                                     {N_("PC name"), 0x008u},
                                                     {N_("GPU"), 0x010u},
                                                     {N_("Motherboard"), 0x020u},
                                                     {N_("RAM"), 0x040u},
                                                     {N_("Monitor"), 0x080u},
                                                     {N_("Drives"), 0x100u},
                                                     {N_("Sound card"), 0x200u}}};

void draw_components(Page& p) {
    auto& mask = p.s.hwid.component_mask;
    if (!begin_row(p, N_("Components"),
                   {.description = N_("The identifiers a spoofed launch replaces, also for accounts you spoof one by one from "
                                      "their menu, so they stay editable while \"Spoof every launch\" is off."),
                    .keywords = "components guid mac disk serial gpu motherboard ram monitor storage sound",
                    .modified = mask != p.d.hwid.component_mask,
                    .reset = true})) {
        return;
    }
    std::array<facet::ChoiceItem, kComponents.size()> items{};
    std::array<bool, kComponents.size()> checked{};
    for (std::size_t i = 0; i < kComponents.size(); ++i) {
        items[i].label = trl(kComponents[i].label);
        checked[i] = (mask & kComponents[i].bit) != 0;
    }
    if (facet::CheckboxGroup("##value", checked, items, {.selectAll = true})) {
        for (std::size_t i = 0; i < kComponents.size(); ++i) {
            if (checked[i]) {
                mask |= kComponents[i].bit;
            } else {
                mask &= ~kComponents[i].bit;
            }
        }
    }
    if (end_row()) mask = p.d.hwid.component_mask;
}

std::string monitor_text(int w, int h, int hz) {
    if (w <= 0 || h <= 0) return {};
    return trf("{width} x {height} at {rate} Hz", w, h, hz);
}

std::string memory_text(std::int64_t megabytes) {
    if (megabytes <= 0) return {};
    return trf("{size} MB", megabytes);
}

// Why a table: each component is a row with two values to compare side by side.
void draw_comparison(Page& p) {
    section(p, N_("Hardware comparison"), N_("This PC next to the values the last spoofed account got."));
    if (!block(p, N_("Hardware comparison"), N_("The real hardware next to what the last spoofed account got."),
               "comparison real spoofed hardware values")) {  // i18n: not shown
        return;
    }
    facet::CardScope card("##hwid-compare-card");
    const core::Account* acc =
        p.state.last_hwid_account_id.empty() ? nullptr : p.state.find_account(p.state.last_hwid_account_id);
    if (acc == nullptr || !acc->hwid.has_value()) {
        kit::empty_state(trl("Nothing spoofed yet"),
                         {.message = tr("Launch an account with the spoofer on to compare its values with this PC."),
                          .icon = facet::Icon("monitor")});
        return;
    }
    const std::string caption =
        trf("Spoofed values of {account}, the last account launched.", kit::display_name(p.state, *acc));
    facet::StyledText(caption.c_str(), {.style = facet::TextStyle::Footnote, .secondary = true, .wrap = true});

    const auto& real = p.state.real_hardware;
    const auto& fake = *acc->hwid;
    struct Row {
        const char* label;
        std::string real;
        std::string fake;
    };
    const std::vector<Row> rows = {
        {tr("Machine GUID"), real.machine_guid, fake.machine_guid},
        {tr("MAC address"), real.mac_address, fake.mac_address},
        {tr("Disk serial"), real.disk_serial, fake.disk_serial},
        {tr("PC name"), real.pc_name, fake.pc_name},
        {tr("GPU"), real.gpu_name, fake.gpu_name},
        {tr("Motherboard"), real.board_model, fake.board_model},
        {tr("Board maker"), real.board_manufacturer, fake.board_manufacturer},
        {tr("RAM"), memory_text(real.ram_mb), memory_text(fake.ram_mb)},
        {tr("Monitor"), monitor_text(real.monitor_width, real.monitor_height, real.monitor_refresh),
         monitor_text(fake.monitor_width, fake.monitor_height, fake.monitor_refresh)},
        {tr("Sound card"), real.sound_card, fake.sound_card},
        {tr("Display"), real.display_model, fake.display_model},
    };
    float name_width = 130.0F;
    for (const Row& r : rows) {
        name_width = std::max(name_width, facet::MeasureText(facet::TextStyle::Body, r.label).x / facet::Px(1.0F) + 28.0F);
    }
    const facet::DataTableColumn columns[] = {{.label = trl("Component"), .width = name_width},
                                              {.label = trl("This PC")},
                                              {.label = trl("Spoofed")}};
    kit::refit_columns("##hwid-compare", columns);
    if (facet::BeginDataTable("##hwid-compare", columns, static_cast<int>(rows.size()), nullptr,
                              {.resizable = true, .height = 40.0F + 36.0F * static_cast<float>(rows.size())})) {
        facet::RowRange range;
        while (facet::NextVisibleRows(&range)) {
            for (int i = range.first; i < range.last; ++i) {
                const Row& r = rows[static_cast<std::size_t>(i)];
                ImGui::PushID(i);
                facet::DataTableRow(i);
                ImGui::TableNextColumn();
                facet::StyledText(r.label, {.secondary = true});
                ImGui::TableNextColumn();
                facet::TruncatedText(r.real.empty() ? tr("Unknown") : r.real.c_str());
                ImGui::TableNextColumn();
                facet::TruncatedText(r.fake.empty() ? tr("Unknown") : r.fake.c_str());
                ImGui::PopID();
            }
        }
        facet::EndDataTable();
    }
}

}  // namespace

void draw_hwid_spoofer(Page& p) {
    ban_risk_banner(p, tr("The spoofer changes the hardware identifiers Steam and games read when an account "
                          "launches. That can put the launched accounts at risk, which is why safe mode hides it."));
    section(p, N_("Spoofing"));
    toggle_row(p, N_("Spoof every launch"), &p.s.hwid.always_spoof, p.d.hwid.always_spoof,
               N_("Spoofs the hardware identifiers for every account you launch. Leave single accounts out from "
                  "their menu on Accounts."),
               "always spoof hwid hardware launch");  // i18n: not shown
    toggle_row(p, N_("New profile every launch"), &p.s.hwid.new_profile_every_launch,
               p.d.hwid.new_profile_every_launch,
               N_("Generates fresh hardware identifiers each time a spoofed account launches, so no two sign-ins of "
                  "an account share them. When off, an account keeps the profile it got on its first spoofed launch."),
               "new fresh regenerate profile every launch hwid");  // i18n: not shown
    draw_components(p);
    draw_comparison(p);
}

}  // namespace sam::ui::screens::settings
