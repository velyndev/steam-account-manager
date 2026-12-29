// Settings > Steam Guard > Codes from email: the vault's mailbox (core::MailboxConfig), the switch
// that lets sign-ins read Steam's email codes from it, and the dialog that sets it up and tests it.

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>

#include <imgui.h>

#include <facet/core/theme.h>
#include <facet/widgets/buttons.h>
#include <facet/widgets/display.h>
#include <facet/widgets/inputs.h>
#include <facet/widgets/layout.h>
#include <facet/widgets/overlays.h>
#include <facet/widgets/selection.h>

#include "app/job_pump.hpp"
#include "app/mail_codes.hpp"
#include "core/i18n/i18n.hpp"
#include "ui/kit/actions.hpp"
#include "ui/kit/feedback.hpp"
#include "ui/screens/settings/categories.hpp"
#include "ui/screens/settings/capture_hooks.hpp"

namespace sam::ui::screens::settings {

namespace {

// The folder every mailbox has.
constexpr const char* kInbox = "INBOX";  // i18n: not shown

// The dialog's form, filled from the vault when it opens. The password stays here only while
// the dialog is open.
struct MailboxDialog {
    bool open = false;
    std::string address;
    std::string password;
    std::string host;
    int port = 993;
    std::string folder = kInbox;
    bool host_from_address = false;  // the server was filled in from the address and may follow it
    bool testing = false;
    bool tested = false;
    bool test_ok = false;
    std::string test_text;  // in English, as app::mail_codes reports it
    std::shared_ptr<int> test_generation = std::make_shared<int>(0);
};

MailboxDialog& dialog() {
    static MailboxDialog d;
    return d;
}

void wipe(std::string& s) {
    if (!s.empty()) crypto::zero_buffer(s.data(), s.size());
    s.clear();
}

// The IMAP server of the big providers, from the domain of the address; empty when unknown.
std::string known_server(const std::string& address) {
    const auto at = address.rfind('@');
    if (at == std::string::npos) return {};
    std::string domain = address.substr(at + 1);
    for (char& c : domain) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    struct Known {
        const char* domain;
        const char* server;
    };
    static constexpr Known kKnown[] = {
        {"gmail.com", "imap.gmail.com"},           {"googlemail.com", "imap.gmail.com"},
        {"outlook.com", "outlook.office365.com"},  {"hotmail.com", "outlook.office365.com"},
        {"live.com", "outlook.office365.com"},     {"msn.com", "outlook.office365.com"},
        {"yahoo.com", "imap.mail.yahoo.com"},      {"icloud.com", "imap.mail.me.com"},
        {"me.com", "imap.mail.me.com"},            {"gmx.net", "imap.gmx.net"},
        {"gmx.de", "imap.gmx.net"},                {"web.de", "imap.web.de"},
        {"aol.com", "imap.aol.com"},               {"mail.ru", "imap.mail.ru"},
        {"yandex.ru", "imap.yandex.ru"},           {"yandex.com", "imap.yandex.com"},
        {"proton.me", ""},                         {"protonmail.com", ""},
    };
    for (const Known& k : kKnown) {
        if (domain == k.domain) return k.server;
    }
    return {};
}

core::MailboxConfig form_config(const MailboxDialog& d, const core::MailboxConfig& saved) {
    core::MailboxConfig c;
    c.enabled = saved.configured() ? saved.enabled : true;
    c.host = d.host;
    c.port = d.port;
    c.username = d.address;
    c.password = crypto::make_secure(d.password);
    c.folder = d.folder.empty() ? std::string(kInbox) : d.folder;
    return c;
}

void open_dialog(const core::MailboxConfig& saved) {
    MailboxDialog& d = dialog();
    wipe(d.password);
    d = MailboxDialog{};
    d.open = true;
    d.address = saved.username;
    d.password.assign(saved.password.begin(), saved.password.end());
    d.host = saved.host;
    d.port = saved.port > 0 ? saved.port : 993;
    d.folder = saved.folder.empty() ? std::string(kInbox) : saved.folder;
    d.host_from_address = saved.host.empty();
}

void close_dialog() {
    MailboxDialog& d = dialog();
    wipe(d.password);
    ++*d.test_generation;  // a test still running reports to nobody
    d = MailboxDialog{};
}

void run_test(app::AppState& state, const core::MailboxConfig& config) {
    MailboxDialog& d = dialog();
    d.testing = true;
    d.tested = false;
    const int gen = ++*d.test_generation;
    std::shared_ptr<int> generation = d.test_generation;
    app::AppState* st = &state;
    app::job_pump::submit([st, config, gen, generation] {
        const app::mail_codes::TestResult r = app::mail_codes::test_connection(config);
        st->post_ui_callback([r, gen, generation] {
            if (*generation != gen) return;
            MailboxDialog& d = dialog();
            d.testing = false;
            d.tested = true;
            d.test_ok = r.ok;
            d.test_text = r.text;
        });
    });
}

void save_config(app::AppState& state, core::MailboxConfig config) {
    state.vault.mailbox = std::move(config);
    state.sync_mailbox();
    state.vault_dirty = true;
    state.save_vault_if_dirty();
}

// Why a dialog and not rows: the five fields are one connection, tested together and saved
// together, and the password must not be written into the vault while it is half typed.
void draw_dialog(app::AppState& state) {
    MailboxDialog& d = dialog();
    if (!d.open) return;
    bool open = true;
    const facet::Theme& t = facet::T();
    const core::MailboxConfig& saved = state.vault.mailbox;
    // One line for the buttons in every language.
    const float buttons = fit_width(trl("Cancel")) + fit_width(trl("Test the connection")) + fit_width(trl("Save")) +
                          2.0F * t.spacing.sm;
    const float remove_button = fit_width(trl("Remove the mailbox"), facet::ControlSize::Inherit, true) + t.spacing.sm;
    const float width = std::max(480.0F, buttons + (saved.configured() ? remove_button : 0.0F) + 2.0F * t.spacing.xxl);
    if (!facet::BeginModal(trl("Mailbox for Steam Guard codes"), &open, {.width = width})) {
        if (!open) close_dialog();
        return;
    }
    facet::StyledText(tr("The mailbox that receives the Steam emails of the accounts in this vault. The app signs in "
                         "over IMAP, only reads, and never marks a message read."),
                      {.secondary = true, .wrap = true});
    ImGui::Spacing();

    if (facet::TextField(trl("Email address"), &d.address, {.placeholder = "name@example.com", .maxLength = 254})) {
        const std::string server = known_server(d.address);
        if (d.host_from_address || d.host.empty()) {
            d.host = server;
            d.host_from_address = true;
        }
        d.tested = false;
    }
    if (facet::SecureField(trl("App password"), &d.password,
                           {.maxLength = 256,
                            .helpText = tr("Gmail, Outlook, Yahoo and iCloud refuse the normal password over IMAP once "
                                           "two-step sign-in is on: create an app password in the account's security "
                                           "settings and use that.")})) {
        d.tested = false;
    }
    if (facet::TextField(trl("IMAP server"), &d.host,
                         {.placeholder = "imap.example.com",
                          .maxLength = 253,
                          .helpText = tr("Filled in for the big providers. Only IMAP over TLS works, usually port 993.")})) {
        d.host_from_address = false;
        d.tested = false;
    }
    // The width that still gives the label its column (narrower, the label sits inline): the
    // field lines up with the others and stays as short as a port number needs.
    const float port_units = t.layout.labelColumn + t.layout.minRowControl;
    if (facet::NumberInput(trl("Port"), &d.port, {.min = 1, .max = 65535, .step = 0, .width = port_units})) {
        d.tested = false;
    }
    if (facet::TextField(trl("Folder"), &d.folder,
                         {.placeholder = kInbox,
                          .maxLength = 200,
                          .helpText = tr("Where Steam's emails land. A filter that moves them elsewhere needs that "
                                         "folder here.")})) {
        d.tested = false;
    }

    if (d.testing) {
        facet::StatusPill(trl("Signing in to the mailbox###mail-test"), {.liveDot = true, .size = facet::ControlSize::Small});
    } else if (d.tested) {
        facet::InlineAlert("##mail-test", nullptr, tr_msg(d.test_text).c_str(),
                           {.tone = d.test_ok ? facet::Tone::Success : facet::Tone::Destructive});
    }
    ImGui::Spacing();

    const bool complete = !d.address.empty() && !d.password.empty() && !d.host.empty() && d.port > 0;
    if (saved.configured()) {
        if (kit::quiet_destructive_button(trl("Remove the mailbox"))) {
            save_config(state, core::MailboxConfig{});
            kit::show_toast(state, tr("Mailbox removed from this vault"), {.tone = widgets::ToastTone::Success});
            open = false;
        }
        ImGui::SameLine();
    }
    align_trailing(buttons);
    if (fit_button(trl("Cancel"))) open = false;
    ImGui::SameLine();
    ImGui::BeginDisabled(!complete || d.testing);
    if (fit_button(trl("Test the connection"), {.loading = d.testing})) run_test(state, form_config(d, saved));
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!complete);
    if (fit_button(trl("Save"), {.variant = facet::ButtonVariant::Primary})) {
        save_config(state, form_config(d, saved));
        kit::show_toast(state, tr("Mailbox saved. Sign-ins read Steam's email codes from it."),
                        {.tone = widgets::ToastTone::Success});
        open = false;
    }
    ImGui::EndDisabled();
    facet::EndModal();
    if (!open) close_dialog();
}

}  // namespace

void reset_mailbox_transient() {
    close_dialog();
}

#ifdef SAM_UI_CAPTURE
namespace capture {
void open_mailbox_dialog(const core::MailboxConfig& config) {
    open_dialog(config);
}
}  // namespace capture
#endif

// Why the switch and the mailbox are two rows: the mailbox stays set up while the reading is
// off, for a while when codes should go to a person.
void draw_mailbox(Page& p) {
    app::AppState& state = p.state;
    const core::MailboxConfig& mailbox = state.vault.mailbox;
    section(p, N_("Codes from email"),
            N_("Accounts without an authenticator get their sign-in codes by email. The app can read them from a "
               "mailbox and enter them itself."));

    if (begin_row(p, N_("Mailbox"),
                  {.description = N_("The IMAP mailbox that receives these accounts' Steam emails, stored encrypted in "
                                     "the vault."),
                   .keywords = "mailbox email imap mail code steam guard gmail outlook app password inbox",
                   .immediate = true})) {
        if (mailbox.configured()) {
            const std::string summary = trf("{address} on {server}", mailbox.username, mailbox.host);
            facet::StyledText(summary.c_str(), {.wrap = true});
        } else {
            facet::StyledText(tr("Not set up"), {.secondary = true});
        }
        if (fit_button(mailbox.configured() ? trl("Change the mailbox") : trl("Set up a mailbox"),
                       {.icon = facet::Icon(mailbox.configured() ? "edit" : "plus"),
                        .size = facet::ControlSize::Small})) {
            open_dialog(mailbox);
        }
        end_row();
    }
    if (begin_row(p, N_("Read codes from the mailbox"),
                  {.description = N_("When Steam sends a sign-in code by email, waits up to 2 minutes for it and enters "
                                     "it."),
                   .keywords = "read email code automatic sign in mailbox",
                   .immediate = true})) {
        bool on = mailbox.enabled && mailbox.configured();
        ImGui::BeginDisabled(!mailbox.configured());
        if (facet::Toggle("##value", &on)) {
            core::MailboxConfig c = mailbox;
            c.enabled = on;
            save_config(state, std::move(c));
        }
        ImGui::EndDisabled();
        if (!mailbox.configured()) facet::ItemTooltip("%s", tr("Set up a mailbox first."));
        end_row();
    }
    draw_dialog(state);
}

}  // namespace sam::ui::screens::settings
