#include "ui/shell/tour.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include <facet/core/anim.h>
#include <facet/core/color.h>
#include <facet/core/draw.h>
#include <facet/core/effects.h>
#include <facet/core/icons.h>
#include <facet/core/input.h>
#include <facet/core/layout.h>
#include <facet/core/scale.h>
#include <facet/core/text.h>
#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>

#include "core/i18n/i18n.hpp"
#include "ui/kit/layout.hpp"
#include "ui/kit/navigation.hpp"
#include "ui/kit/transient.hpp"
#include "ui/main_window.hpp"
#include "ui/screens/settings/page.hpp"
#include "ui/shell/shell.hpp"
#include "ui/widgets/translations.hpp"

namespace sam::ui::shell::tour {

namespace {

constexpr int kWelcome = -1;
constexpr float kBubbleUnits = 340.0F;
constexpr float kWelcomeUnits = 440.0F;
constexpr float kArrowUnits = 10.0F;  // how far the arrow reaches from the bubble; its base is twice that
// The window is seen on its own for a moment before the tour opens over it.
constexpr float kOpenAfterSeconds = 0.6F;

// Windows of the tour: no look of their own and never the keyboard focus.
constexpr ImGuiWindowFlags kLayerFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;

struct Tour {
    bool open = false;
    int step = kWelcome;
    app::Screen from = app::Screen::Accounts;  // the screen it was started on
    float waited = 0.0F;
    // The bubble's height as last drawn, and what it was drawn for (step, language, scale).
    float height = 0.0F;
    ImGuiID height_key = 0;
};
Tour g;

struct MarkRect {
    ImRect rect;
    int frame = -1;
};
std::array<MarkRect, static_cast<std::size_t>(Mark::Count)> g_marks;

void reset(app::AppState&) { g = Tour{}; }

const MarkRect& rect_of(Mark m) { return g_marks[static_cast<std::size_t>(m)]; }
bool shown(Mark m) { return rect_of(m).frame == ImGui::GetFrameCount(); }

// Why this order: down the sidebar, from what everybody uses to what some do, then the title bar.
// Adding an account comes last, so the tour ends on the screen where a new vault goes on.
std::vector<Mark> steps(const app::AppState& app) {
    std::vector<Mark> s{Mark::Accounts, Mark::SteamGuard, Mark::Trading};
    if (kit::screen_available(app, app::Screen::Cs2)) s.push_back(Mark::Cs2);
    s.insert(s.end(), {Mark::Search, Mark::Privacy, Mark::Settings, Mark::AddAccount});
    return s;
}

const char* title(const app::AppState& app, Mark m) {
    switch (m) {
        case Mark::Accounts:   return tr("Accounts");
        case Mark::SteamGuard: return tr("Codes and confirmations");
        case Mark::Trading:    return tr("Trades and inventories");
        case Mark::Cs2:        return tr("CS2");
        case Mark::Search:     return tr("Search");
        case Mark::Privacy:    return tr("Privacy and lock");
        case Mark::Settings:   return tr("Settings");
        case Mark::AddAccount: return app.vault.accounts.empty() ? tr("Add your first account") : tr("Add account");
        default:               return "";
    }
}

std::string text(Mark m) {
    switch (m) {
        case Mark::Accounts:
            return tr("All your Steam accounts in one list, with their bans, cooldowns and CS2 ranks. Choose one to "
                      "see its details and to sign in to Steam with it.");
        case Mark::SteamGuard:
            return tr("Authenticator shows the Steam Guard codes of your accounts. In Confirmations you approve "
                      "trades and market listings without your phone.");
        case Mark::Trading:
            return tr("Answer the trade offers of all accounts in one place, send items between accounts and see what "
                      "every inventory is worth.");
        case Mark::Cs2:
            return tr("Connect an account to claim its weekly drop, look through its CS2 items and move them in and "
                      "out of storage units.");
        case Mark::Search: {
            facet::ShortcutInfo info;
            char keys[64] = "";
            if (facet::GetShortcut(shortcuts().palette, &info)) facet::ChordToText(info.primary, keys, sizeof(keys));
            return trf("Finds every account, screen and action. {shortcut} opens it from anywhere.", keys);
        }
        case Mark::Privacy:
            return tr("The eye hides the login names, for example while you stream. The lock closes the vault until "
                      "you enter the master password again.");
        case Mark::Settings:
            return tr("Start with a Steam Web API key: without it, levels, games and bans stay empty. "
                      "Backups, notifications and sign-in options are here too.");
        case Mark::AddAccount:
            return tr("Sign in with login and password, import maFiles or a bundle, paste a token, or take over the "
                      "accounts Steam knows on this PC.");
        default: return {};
    }
}

void show_screen(app::AppState& app, Mark m) {
    switch (m) {
        case Mark::SteamGuard: kit::go_to(app, app::Screen::Authenticator); break;
        case Mark::Trading:    kit::go_to(app, app::Screen::TradeOffers); break;
        case Mark::Cs2:        kit::go_to(app, app::Screen::Cs2); break;
        case Mark::Settings:   kit::open_settings(app, screens::SettingsCategory::AccountsRefresh); break;
        case Mark::AddAccount: kit::go_to(app, app::Screen::AddAccount); break;
        default:               kit::go_to(app, app::Screen::Accounts); break;
    }
}

void go(app::AppState& app, int step) {
    const std::vector<Mark> all = steps(app);
    g.step = std::clamp(step, 0, static_cast<int>(all.size()) - 1);
    show_screen(app, all[static_cast<std::size_t>(g.step)]);
}

// A new vault stays on Add account after the last step; every other end goes back to where the
// tour was started.
void finish(app::AppState& app, bool completed) {
    if (g.step != kWelcome && !(completed && app.vault.accounts.empty())) kit::go_to(app, g.from);
    g = Tour{};
    screens::settings::set_now(app, [](app::Settings& s) { s.tour_seen = true; });
}

// Dear ImGui leaves Enter alone until the keyboard moved the focus once; here it stands for the main
// button from the start.
bool enter_pressed() {
    return !ImGui::GetIO().NavVisible &&
           (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
}

// Read from the key itself: Facet keeps Escape to itself while one of its dialogs is open, also
// when the dialog does not close with it.
bool escape_pressed() { return ImGui::GetKeyData(ImGuiKey_Escape)->DownDuration == 0.0F; }

// Called on every frame, also while the dialog is closed: Facet takes a dialog that is just no
// longer drawn for a dismissed one the next time it opens.
void welcome(app::AppState& app) {
    const bool show = g.open && g.step == kWelcome;
    bool open = show;
    bool begin = false;
    const facet::Theme& t = facet::T();
    const float buttons = kit::fit_width(trl("Skip tour")) + kit::fit_width(trl("Start the tour")) +
                          2.0F * t.spacing.xl + t.spacing.lg;
    // A click beside it does not close it: the tour comes by itself only once.
    if (facet::BeginModal(trl("Welcome to Steam Account Manager"), &open,
                          {.dismissible = false, .width = std::max(kWelcomeUnits, buttons)})) {
        facet::StyledText(tr("A short tour shows you the main screens and what they are for. You can leave it at any "
                             "time and start it again in Settings, under General."),
                          {.wrap = true});
        ImGui::Spacing();
        facet::BeginStack("##welcome-actions", {.orientation = facet::Orientation::Horizontal,
                                                .width = facet::AvailableWidthUnits()});
        if (facet::Button(trl("Skip tour"), {.variant = facet::ButtonVariant::Plain})) open = false;
        facet::StackSpacer();
        if (facet::Button(trl("Start the tour"), {.variant = facet::ButtonVariant::Primary})) begin = true;
        ImGui::SetItemDefaultFocus();
        facet::EndStack();
        if (enter_pressed()) begin = true;
        if (escape_pressed()) open = false;
        facet::EndModal();
    }
    if (!show) return;
    if (begin) go(app, 0);
    else if (!open) finish(app, false);
}

// Dims the window but for `hole`, which gets an accent ring. Drawn in a window that takes no
// input, so the title bar keeps its drag area and its window buttons.
void dim(const ImRect& hole) {
    const facet::Theme& t = facet::T();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    if (ImGui::Begin("##tour-dim", nullptr, kLayerFlags | ImGuiWindowFlags_NoInputs)) {
        // The cut-out glides from one control to the next, so the eye can follow it.
        const ImGuiID id = ImGui::GetID("##hole");
        const auto glide = [&](int sub, float to) {
            return std::round(facet::Tween(id, sub, to, t.motion.durationSlow, facet::Ease::InOutCubic));
        };
        const ImRect cut(glide(0, hole.Min.x), glide(1, hole.Min.y), glide(2, hole.Max.x), glide(3, hole.Max.y));
        const ImVec2 lo = viewport->Pos;
        const ImVec2 hi(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y);
        const float r = std::min(facet::Px(t.radii.control), std::min(cut.GetWidth(), cut.GetHeight()) * 0.5F);
        const ImU32 color = facet::ToU32(t.colors.scrim);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // Without anti-aliasing: the edges of the pieces would add up to visible seams. The ring
        // covers the stepped corners.
        dl->PushDrawFlag(ImDrawFlags_AAFill, false);
        dl->AddRectFilled(lo, ImVec2(hi.x, cut.Min.y), color);
        dl->AddRectFilled(ImVec2(lo.x, cut.Max.y), hi, color);
        dl->AddRectFilled(ImVec2(lo.x, cut.Min.y), ImVec2(cut.Min.x, cut.Max.y), color);
        dl->AddRectFilled(ImVec2(cut.Max.x, cut.Min.y), ImVec2(hi.x, cut.Max.y), color);
        constexpr int kArc = 8;
        const ImVec2 corners[4] = {cut.Min, ImVec2(cut.Max.x, cut.Min.y), cut.Max, ImVec2(cut.Min.x, cut.Max.y)};
        for (int c = 0; c < 4; ++c) {
            const ImVec2 center(c == 0 || c == 3 ? cut.Min.x + r : cut.Max.x - r, c < 2 ? cut.Min.y + r : cut.Max.y - r);
            const float from = IM_PI + static_cast<float>(c) * IM_PI * 0.5F;
            ImVec2 last(center.x + std::cos(from) * r, center.y + std::sin(from) * r);
            for (int i = 1; i <= kArc; ++i) {
                const float a = from + IM_PI * 0.5F * static_cast<float>(i) / static_cast<float>(kArc);
                const ImVec2 next(center.x + std::cos(a) * r, center.y + std::sin(a) * r);
                dl->AddTriangleFilled(corners[c], last, next, color);
                last = next;
            }
        }
        dl->PopDrawFlag();
        const float line = std::max(1.0F, std::round(facet::Px(2.0F)));
        facet::StrokeRoundRect(dl, ImVec2(cut.Min.x - line * 0.5F, cut.Min.y - line * 0.5F),
                               ImVec2(cut.Max.x + line * 0.5F, cut.Max.y + line * 0.5F), facet::ToU32(t.colors.accent), r,
                               line);
    }
    ImGui::End();
}

// An empty window that keeps the pointer from what is under it.
void cover(const char* id, const ImRect& area) {
    ImGui::SetNextWindowPos(area.Min);
    ImGui::SetNextWindowSize(ImVec2(std::max(1.0F, area.GetWidth()), std::max(1.0F, area.GetHeight())));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0F, 1.0F));
    ImGui::Begin(id, nullptr, kLayerFlags);
    ImGui::PopStyleVar(2);
    ImGui::End();
}

// The card of a bubble with its shadow and the arrow, whose tip touches the ring around the
// control. `below`: the card is under the control, else beside it.
void draw_card(ImDrawList* dl, const ImRect& card, const ImRect& target, bool below) {
    const facet::Theme& t = facet::T();
    const float radius = facet::Px(t.radii.popover);
    const float size = facet::Px(kArrowUnits);
    const float hairline = facet::HairlineThickness();
    const ImU32 fill = facet::ToU32(t.colors.ElevatedSurface(3));
    const ImU32 line = facet::ToU32(t.colors.separator);
    facet::DrawElevation(dl, card.Min, card.Max, radius, 3);
    facet::FillRect(dl, card.Min, card.Max, fill, radius);
    facet::StrokeRect(dl, card.Min, card.Max, line, radius, hairline);

    const float lo = (below ? card.Min.x : card.Min.y) + radius + size;
    const float hi = (below ? card.Max.x : card.Max.y) - radius - size;
    const float at = std::round(std::clamp(below ? target.GetCenter().x : target.GetCenter().y, lo, std::max(lo, hi)));
    // The base lies inside the card's edge, so the hairline under it is gone.
    const ImVec2 tip = below ? ImVec2(at, card.Min.y - size) : ImVec2(card.Min.x - size, at);
    const ImVec2 a = below ? ImVec2(at - size, card.Min.y + hairline) : ImVec2(card.Min.x + hairline, at + size);
    const ImVec2 b = below ? ImVec2(at + size, card.Min.y + hairline) : ImVec2(card.Min.x + hairline, at - size);
    dl->AddTriangleFilled(a, tip, b, fill);
    dl->AddLine(a, tip, line, hairline);
    dl->AddLine(tip, b, line, hairline);
}

// Why not a Facet popover: its glass takes the color of what is behind it, and over the dimmed
// window in the dark theme that is black on black, arrow included.
void bubble(app::AppState& app, Mark m, int count, const ImRect& target, const ImRect& window) {
    const facet::Theme& t = facet::T();
    const bool last = g.step == count - 1;
    const char* const skip = trl("Skip tour");
    const char* const back = trl("Back");
    const char* const next = last ? trl("Done") : trl("Next");
    const float forward = kit::fit_width(next) + (g.step > 0 ? kit::fit_width(back) + t.spacing.sm : 0.0F);
    const float padding = facet::Px(t.spacing.lg);
    const float units = std::max(kBubbleUnits, forward + 2.0F * t.spacing.lg +
                                                   (last ? 0.0F : kit::fit_width(skip) + t.spacing.lg));
    const float margin = facet::Px(t.overlay.viewportMargin);
    const float width = std::min(std::round(facet::Px(units)), window.GetWidth() - 2.0F * margin);

    // The height comes from the frame before; the first frame of a step is laid out unseen.
    const struct {
        int step;
        std::uint32_t texts;
        float scale;
        float width;
    } drawn_for{g.step, i18n::generation(), facet::Scale(), width};
    const ImGuiID key = ImHashData(&drawn_for, sizeof(drawn_for));
    const bool measured = g.height_key == key;
    const float height = measured ? g.height : facet::Px(160.0F);

    const bool below = m == Mark::Search || m == Mark::Privacy;
    const float reach = facet::Px(kArrowUnits + 2.0F);  // the ring lies between the arrow and the control
    ImVec2 pos = below ? ImVec2(target.GetCenter().x - width * 0.5F, target.Max.y + reach)
                       : ImVec2(target.Max.x + reach, target.GetCenter().y - height * 0.5F);
    pos.x = std::round(std::max(window.Min.x + margin, std::min(pos.x, window.Max.x - margin - width)));
    pos.y = std::round(std::max(window.Min.y + margin, std::min(pos.y, window.Max.y - margin - height)));
    const ImRect card(pos, ImVec2(pos.x + width, pos.y + height));

    int to = g.step;
    bool leave = false;
    // Every step has a window of its own: it opens with the keyboard on its main button.
    char id[32];
    std::snprintf(id, sizeof(id), "##tour-bubble-%d", g.step);
    ImGui::SetNextWindowPos(card.Min);
    ImGui::SetNextWindowSize(card.GetSize());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
    ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                  ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float seen = facet::Tween(ImGui::GetID("##seen"), 0, measured ? 1.0F : 0.0F, t.motion.durationStandard);
        const float slide = (1.0F - seen) * facet::Px(t.spacing.sm);
        const facet::DrawGroup group(dl, measured ? seen : 0.0F, 1.0F, card.Min,
                                     below ? ImVec2(0.0F, slide) : ImVec2(slide, 0.0F));
        dl->PushClipRect(window.Min, window.Max, false);
        draw_card(dl, card, target, below);
        dl->PopClipRect();

        facet::BeginStack("##head", {.orientation = facet::Orientation::Horizontal,
                                     .align = facet::LayoutAlign::Center,
                                     .width = facet::AvailableWidthUnits()});
        facet::StyledText(trf("{step} of {total}", g.step + 1, count).c_str(),
                          {.style = facet::TextStyle::Footnote, .secondary = true});
        facet::StackSpacer();
        if (facet::IconButton(trl("Close"), facet::Icon("close"), {.size = facet::ControlSize::Small})) leave = true;
        facet::EndStack();
        facet::StyledText(title(app, m), {.style = facet::TextStyle::Headline, .wrap = true});
        facet::StyledText(text(m).c_str(), {.wrap = true});
        ImGui::Spacing();
        // Without "Skip tour" the cursor moves right: a row that begins with a spacer comes out too wide.
        if (last) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - facet::Px(forward));
        }
        facet::BeginStack("##actions", {.orientation = facet::Orientation::Horizontal,
                                        .width = last ? 0.0F : facet::AvailableWidthUnits()});
        if (!last) {
            if (facet::Button(skip, {.variant = facet::ButtonVariant::Plain})) leave = true;
            facet::StackSpacer();
        }
        if (g.step > 0 && facet::Button(back)) --to;
        if (facet::Button(next, {.variant = facet::ButtonVariant::Primary})) ++to;
        ImGui::SetItemDefaultFocus();
        facet::EndStack();
        g.height = std::round(ImGui::GetItemRectMax().y - card.Min.y + padding);
        g.height_key = key;
    }
    // A click beside the bubble takes the keyboard from it: it comes back at once, so Tab, Enter
    // and Escape keep working.
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) ImGui::SetWindowFocus();
    ImGui::End();

    if (escape_pressed()) leave = true;
    if (to == g.step && enter_pressed()) ++to;
    if (leave) finish(app, false);
    else if (to >= count) finish(app, true);
    else if (to != g.step) go(app, to);
}

void open_when_ready(app::AppState& app) {
    if (app.settings.tour_seen) return;
    // Not over a dialog, and not over an import that goes on right after the vault was created.
    const bool ready = app.unlocked && app.current_screen == app::Screen::Accounts &&
                       !widgets::translations_intro_pending(app) &&
                       !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    g.waited = ready ? g.waited + ImGui::GetIO().DeltaTime : 0.0F;
    if (g.waited >= kOpenAfterSeconds) start(app);
}

}  // namespace

SAM_KIT_TRANSIENT_RESET(tour, &reset)

void mark(Mark what) {
    MarkRect& m = g_marks[static_cast<std::size_t>(what)];
    const ImRect item(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    if (m.frame == ImGui::GetFrameCount()) {
        m.rect.Add(item);
    } else {
        m = {item, ImGui::GetFrameCount()};
    }
}

void start(app::AppState& app) {
    g = Tour{};
    g.open = true;
    g.from = app.current_screen;
}

bool active() { return g.open; }

bool pending(const app::AppState& app) { return g.open || !app.settings.tour_seen; }

void draw(app::AppState& app) {
    if (!app.unlocked) g = Tour{};
    else if (!g.open) open_when_ready(app);
    const bool bubbles = g.open && g.step != kWelcome;
    welcome(app);
    if (!bubbles) return;

    const std::vector<Mark> all = steps(app);
    g.step = std::min(g.step, static_cast<int>(all.size()) - 1);
    const Mark m = all[static_cast<std::size_t>(g.step)];
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImRect window(viewport->Pos, ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y));
    ImRect target = shown(m) ? rect_of(m).rect : ImRect(window.GetCenter(), window.GetCenter());
    target.Expand(facet::Px(facet::T().spacing.xs));
    target.ClipWith(window);
    dim(target);

    // The items of the title bar on their own, so the bar can still move the window, and all under
    // the bar but for the band that resizes the window.
    int covers = 0;
    for (const Mark bar : {Mark::Search, Mark::TitleItems}) {
        if (!shown(bar)) continue;
        cover(covers++ == 0 ? "##tour-cover-1" : "##tour-cover-2", rect_of(bar).rect);
    }
    const float band = facet::Px(facet::T().containers.resizeBorder);
    cover("##tour-cover", ImRect(window.Min.x + band, viewport->WorkPos.y, window.Max.x - band, window.Max.y - band));
    bubble(app, m, static_cast<int>(all.size()), target, window);
}

}  // namespace sam::ui::shell::tour

namespace sam::ui {

void start_tour(app::AppState& state) { shell::tour::start(state); }

#ifdef SAM_UI_CAPTURE
void capture_open_tour(app::AppState& state, int step) {
    shell::tour::start(state);
    if (step >= 0) shell::tour::go(state, step);
}

int capture_tour_step() { return shell::tour::g.open ? shell::tour::g.step : -2; }
#endif

}  // namespace sam::ui
