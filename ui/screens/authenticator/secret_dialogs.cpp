// Backup link and the secrets of an authenticator. Secrets sit in copy fields,
// masked until revealed.

#include <string>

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

#include "core/crypto/secure_string.hpp"
#include "core/i18n/i18n.hpp"
#include "core/sda/mafile_export.hpp"
#include "platform/clipboard.hpp"
#include "ui/kit/account.hpp"
#include "ui/kit/secrets.hpp"
#include "ui/screens/authenticator/dialogs.hpp"

namespace sam::ui::screens::authenticator {

namespace {

constexpr float kDialogWidth = 480.0F;
constexpr float kSecretsWidth = 520.0F;

void gap(float units) {
    ImGui::Dummy(ImVec2(0.0F, facet::Px(units)));
}

void wrapped(const char* text, bool secondary = false) {
    facet::StyledText(text, {.secondary = secondary, .wrap = true});
}

// A copy field that also puts the value on the clipboard through the app's clipboard helper.
void secret_field(const char* label, const std::string& value, bool masked) {
    if (value.empty()) return;
    if (facet::CopyField(label, value.c_str(), {.masked = masked})) platform::clipboard::set_text(value);
}

void close_footer(bool* open) {
    gap(facet::T().spacing.lg);
    facet::BeginStack("##close-footer", {.orientation = facet::Orientation::Horizontal,
                                         .width = facet::AvailableWidthUnits()});
    facet::StackSpacer();
    if (facet::Button(trl("Close"))) *open = false;
    facet::EndStack();
}

}  // namespace

// ---- Requests ---------------------------------------------------------------------------------

void request_backup(const std::string& account_id) {
    BackupState& s = dialogs().backup;
    s.account_id = account_id;
    s.synthesized_uri.clear();
    s.open = true;
}

void request_secrets(const std::string& account_id) {
    SecretsState& s = dialogs().secrets;
    s.account_id = account_id;
    s.open = true;
}

// ---- Dialogs ----------------------------------------------------------------------------------

// Why a single copy field: the link is one secret value the user moves to another app, so it is
// masked like a password and copied whole; a missing link gets an alert with the one fix.
void draw_backup_dialog(app::AppState& app) {
    BackupState& s = dialogs().backup;
    const bool was_open = s.open;
    if (facet::BeginModal(trl("Back up authenticator###authenticator-backup"), &s.open, {.width = kDialogWidth})) {
        auto* a = app.find_account(s.account_id);
        if (a == nullptr || !a->sda.has_value()) {
            (void)facet::InlineAlert("##gone", nullptr, tr("This account no longer has an authenticator."),
                                     {.tone = facet::Tone::Destructive});
        } else {
            kit::account_row(app, *a, {.layout = kit::AccountRowOptions::Layout::OneLine});
            gap(facet::T().spacing.md);
            wrapped(tr("Add this setup link to another authenticator app (Aegis, 1Password, Google Authenticator) "
                       "to keep a second copy of the codes. Anyone with the link can generate them."));
            gap(facet::T().spacing.md);
            const std::string& stored = a->sda->uri;
            const std::string& effective = !stored.empty() ? stored : s.synthesized_uri;
            if (effective.empty()) {
                if (facet::InlineAlert(trl("No setup link saved"), nullptr,
                                       tr("Older imports often leave it out. It can be rebuilt from this "
                                          "authenticator's secret."),
                                       {.tone = facet::Tone::Warning, .actionLabel = trl("Rebuild link")}) ==
                    facet::InlineAlertAction::Action) {
                    s.synthesized_uri = sda::synthesize_otpauth_uri(a->login, a->sda->shared_secret);
                }
            } else {
                secret_field(trl("Setup link"), effective, true);
                if (stored.empty()) {
                    gap(facet::T().spacing.sm);
                    wrapped(tr("Rebuilt from this authenticator's secret. It is not saved in the vault yet."), true);
                    gap(facet::T().spacing.sm);
                    if (facet::Button(trl("Save link to vault"))) {
                        a->sda->uri = effective;
                        app.vault_dirty = true;
                        app.save_vault_if_dirty();
                    }
                }
            }
        }
        close_footer(&s.open);
        facet::EndModal();
    }
    if (was_open && !s.open) {
        s.account_id.clear();
        s.synthesized_uri.clear();
    }
}

// Why one account, the selected one: the values are passwords in all but name, so the dialog
// shows the few of the account it was opened for, masked, and nothing else.
void draw_secrets_dialog(app::AppState& app) {
    SecretsState& s = dialogs().secrets;
    if (facet::BeginModal(trl("Authenticator secrets###authenticator-secrets"), &s.open, {.width = kSecretsWidth})) {
        const facet::Theme& t = facet::T();
        auto* a = app.find_account(s.account_id);
        if (a == nullptr || !a->sda.has_value()) {
            (void)facet::InlineAlert("##gone", nullptr, tr("This account no longer has an authenticator."),
                                     {.tone = facet::Tone::Destructive});
        } else {
            kit::account_row(app, *a, {.layout = kit::AccountRowOptions::Layout::OneLine});
            gap(t.spacing.md);
            (void)facet::InlineAlert("##secrets-warning", nullptr,
                                     tr("Anyone who sees these can generate codes and approve trades for the account. "
                                        "Treat them like a password."),
                                     {.tone = facet::Tone::Warning});
            gap(t.spacing.md);
            secret_field(trl("Shared secret"), a->sda->shared_secret, true);
            secret_field(trl("Identity secret"), a->sda->identity_secret, true);
            secret_field(trl("Revocation code"), a->sda->revocation_code, true);
            secret_field(trl("Device ID"), a->sda->device_id, false);
            secret_field(trl("Serial number"), a->sda->serial_number, false);
        }
        close_footer(&s.open);
        facet::EndModal();
    }
}

}  // namespace sam::ui::screens::authenticator
