#include "core/mail/tls_connection.hpp"

#include <mutex>
#include <vector>

#include <windows.h>
#include <wincrypt.h>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <psa/crypto.h>

#include "core/i18n/i18n.hpp"
#include "core/log.hpp"

namespace sam::mail {

namespace {

std::mutex& tls_lock() {
    static std::mutex m;
    return m;
}

bool psa_ready() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] { ok = psa_crypto_init() == PSA_SUCCESS; });
    return ok;
}

std::string mbedtls_text(int code) {
    char buf[160];
    mbedtls_strerror(code, buf, sizeof(buf));
    return buf;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// The chain the server sent, checked by Windows for a trusted root, validity and the host name.
bool windows_trusts(const mbedtls_x509_crt* chain, const std::string& host, std::string* error) {
    if (chain == nullptr) {
        *error = en("The server sent no certificate.");
        return false;
    }
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (store == nullptr) {
        *error = en("Windows could not check the server's certificate.");
        return false;
    }
    PCCERT_CONTEXT leaf = nullptr;
    for (const mbedtls_x509_crt* c = chain; c != nullptr; c = c->next) {
        PCCERT_CONTEXT added = nullptr;
        CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, c->raw.p,
                                         static_cast<DWORD>(c->raw.len), CERT_STORE_ADD_ALWAYS,
                                         c == chain ? &added : nullptr);
        if (c == chain) leaf = added;
    }
    bool trusted = false;
    if (leaf != nullptr) {
        LPSTR usage[] = {const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH)};
        CERT_CHAIN_PARA para{};
        para.cbSize = sizeof(para);
        para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
        para.RequestedUsage.Usage.cUsageIdentifier = 1;
        para.RequestedUsage.Usage.rgpszUsageIdentifier = usage;
        PCCERT_CHAIN_CONTEXT ctx = nullptr;
        if (CertGetCertificateChain(nullptr, leaf, nullptr, store, &para, 0, nullptr, &ctx)) {
            std::wstring whost = widen(host);
            SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
            ssl.cbSize = sizeof(ssl);
            ssl.dwAuthType = AUTHTYPE_SERVER;
            ssl.pwszServerName = whost.data();
            CERT_CHAIN_POLICY_PARA policy{};
            policy.cbSize = sizeof(policy);
            policy.pvExtraPolicyPara = &ssl;
            CERT_CHAIN_POLICY_STATUS status{};
            status.cbSize = sizeof(status);
            if (CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, ctx, &policy, &status)) {
                switch (static_cast<HRESULT>(status.dwError)) {
                    case S_OK: trusted = true; break;
                    case CERT_E_CN_NO_MATCH:
                        *error = en("The server's certificate is for another name than {host}.", host);
                        break;
                    case CERT_E_EXPIRED: *error = en("The server's certificate has expired."); break;
                    case CERT_E_UNTRUSTEDROOT:
                        *error = en("Windows does not trust the server's certificate.");
                        break;
                    default: *error = en("Windows did not accept the server's certificate."); break;
                }
            } else {
                *error = en("Windows could not check the server's certificate.");
            }
            CertFreeCertificateChain(ctx);
        } else {
            *error = en("Windows could not check the server's certificate.");
        }
        CertFreeCertificateContext(leaf);
    } else {
        *error = en("The server's certificate could not be read.");
    }
    CertCloseStore(store, 0);
    return trusted;
}

}  // namespace

struct TlsConnection::Impl {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    bool open = false;

    Impl() {
        mbedtls_net_init(&net);
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
    }
    ~Impl() {
        mbedtls_net_free(&net);
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
    }
};

TlsConnection::TlsConnection() = default;

TlsConnection::~TlsConnection() {
    close();
}

bool TlsConnection::connect(const std::string& host, int port, int read_timeout_seconds, std::string* error) {
    std::string ignored;
    if (error == nullptr) error = &ignored;
    std::lock_guard lk(tls_lock());
    impl_.reset();
    if (!psa_ready()) {
        *error = en("The secure connection could not be set up.");
        return false;
    }
    auto impl = std::make_unique<Impl>();
    const char* pers = "sam-mail";
    int rc = mbedtls_ctr_drbg_seed(&impl->drbg, mbedtls_entropy_func, &impl->entropy,
                                   reinterpret_cast<const unsigned char*>(pers), std::char_traits<char>::length(pers));
    if (rc != 0) {
        *error = en("The secure connection could not be set up: {error}", mbedtls_text(rc));
        return false;
    }
    const std::string port_text = std::to_string(port);
    rc = mbedtls_net_connect(&impl->net, host.c_str(), port_text.c_str(), MBEDTLS_NET_PROTO_TCP);
    if (rc != 0) {
        *error = rc == MBEDTLS_ERR_NET_UNKNOWN_HOST ? en("The server {host} was not found.", host)
                                                    : en("The server {host} did not accept a connection on port {port}.",
                                                         host, port_text);
        return false;
    }
    rc = mbedtls_ssl_config_defaults(&impl->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        *error = en("The secure connection could not be set up: {error}", mbedtls_text(rc));
        return false;
    }
    // Trust is decided by Windows once the handshake has the chain (see the header).
    mbedtls_ssl_conf_authmode(&impl->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&impl->conf, mbedtls_ctr_drbg_random, &impl->drbg);
    mbedtls_ssl_conf_read_timeout(&impl->conf, static_cast<std::uint32_t>(read_timeout_seconds) * 1000U);
    rc = mbedtls_ssl_setup(&impl->ssl, &impl->conf);
    if (rc == 0) rc = mbedtls_ssl_set_hostname(&impl->ssl, host.c_str());
    if (rc != 0) {
        *error = en("The secure connection could not be set up: {error}", mbedtls_text(rc));
        return false;
    }
    mbedtls_ssl_set_bio(&impl->ssl, &impl->net, mbedtls_net_send, nullptr, mbedtls_net_recv_timeout);

    while ((rc = mbedtls_ssl_handshake(&impl->ssl)) != 0) {
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        SAM_LOG_WARN("mail: TLS handshake with {} failed: {}", host, mbedtls_text(rc));
        *error = rc == MBEDTLS_ERR_SSL_TIMEOUT ? en("The server did not answer in time.")
                                               : en("The secure connection to {host} failed ({error}). Check the server "
                                                    "name and the port.",
                                                    host, mbedtls_text(rc));
        return false;
    }
    if (!windows_trusts(mbedtls_ssl_get_peer_cert(&impl->ssl), host, error)) {
        SAM_LOG_WARN("mail: certificate of {} refused: {}", host, *error);
        return false;
    }
    impl->open = true;
    impl_ = std::move(impl);
    return true;
}

bool TlsConnection::write_all(std::string_view data, std::string* error) {
    std::lock_guard lk(tls_lock());
    if (!impl_ || !impl_->open) {
        if (error != nullptr) *error = en("The mailbox is not connected.");
        return false;
    }
    while (!data.empty()) {
        const int rc = mbedtls_ssl_write(&impl_->ssl, reinterpret_cast<const unsigned char*>(data.data()), data.size());
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (rc <= 0) {
            if (error != nullptr) *error = en("The connection broke: {error}", mbedtls_text(rc));
            impl_->open = false;
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(rc));
    }
    return true;
}

int TlsConnection::read_some(char* buffer, std::size_t size, std::string* error) {
    std::lock_guard lk(tls_lock());
    if (!impl_ || !impl_->open) {
        if (error != nullptr) *error = en("The mailbox is not connected.");
        return -1;
    }
    for (;;) {
        const int rc = mbedtls_ssl_read(&impl_->ssl, reinterpret_cast<unsigned char*>(buffer), size);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        // A TLS 1.3 server may send session tickets at any time; they carry no data.
        if (rc == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
        if (rc > 0) return rc;
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            impl_->open = false;
            return 0;
        }
        if (error != nullptr) {
            *error = rc == MBEDTLS_ERR_SSL_TIMEOUT ? en("The server did not answer in time.")
                                                   : en("The connection broke: {error}", mbedtls_text(rc));
        }
        if (rc != MBEDTLS_ERR_SSL_TIMEOUT) impl_->open = false;
        return -1;
    }
}

void TlsConnection::close() {
    std::lock_guard lk(tls_lock());
    if (impl_ && impl_->open) mbedtls_ssl_close_notify(&impl_->ssl);
    impl_.reset();
}

bool TlsConnection::is_open() const {
    return impl_ && impl_->open;
}

}  // namespace sam::mail
