#pragma once

// A TLS client connection for the mailbox reader: Mbed TLS carries the bytes, Windows decides
// whether the server is trusted. After the handshake the server's certificate chain goes
// through the same check a Windows program gets from SChannel (CertGetCertificateChain and the
// SSL chain policy with the host name), so the user's certificate store, its root updates and
// its enterprise roots apply; nothing is sent before that check passed.
//
// Mbed TLS keeps PSA crypto state that is not thread-safe in this build (no
// MBEDTLS_THREADING_C) and TLS 1.3 uses it, so every call on any connection runs under one
// process-wide lock. Connections are meant for the few, short IMAP sessions of this app.

#include <memory>
#include <string>
#include <string_view>

namespace sam::mail {

class TlsConnection {
public:
    TlsConnection();
    ~TlsConnection();
    TlsConnection(const TlsConnection&) = delete;
    TlsConnection& operator=(const TlsConnection&) = delete;

    // Connects to host:port, runs the handshake and checks the certificate. Reads give up after
    // `read_timeout_seconds`. false with a sentence for the user in `error`.
    bool connect(const std::string& host, int port, int read_timeout_seconds, std::string* error);
    bool write_all(std::string_view data, std::string* error);
    // Up to `size` bytes into `buffer`: the count read, 0 when the server closed the
    // connection, -1 on a timeout or an error (with `error`).
    int read_some(char* buffer, std::size_t size, std::string* error);
    void close();
    bool is_open() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sam::mail
