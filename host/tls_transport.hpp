#pragma once

#define SECURITY_WIN32
#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#include <security.h>
#include <schannel.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace tabdisplay::host {

class TlsServerContext {
public:
    TlsServerContext() = default;
    ~TlsServerContext();

    bool EnsureHostCertificate();
    std::string HostFingerprintHex() const { return m_fingerprintHex; }
    PCCERT_CONTEXT Cert() const { return m_cert; }

private:
    HCERTSTORE m_store = nullptr;
    PCCERT_CONTEXT m_cert = nullptr;
    std::string m_fingerprintHex;
};

class TlsStream {
public:
    explicit TlsStream(SOCKET sock, PCCERT_CONTEXT cert);
    ~TlsStream();

    bool Handshake();
    bool SendAll(const uint8_t* data, size_t len);
    bool RecvExact(uint8_t* data, size_t len);
    void Close();

private:
    SOCKET m_sock = INVALID_SOCKET;
    PCCERT_CONTEXT m_cert = nullptr;
    CredHandle m_cred{};
    CtxtHandle m_ctx{};
    bool m_hasCred = false;
    bool m_hasCtx = false;
    SecPkgContext_StreamSizes m_sizes{};
    std::vector<uint8_t> m_decryptedPending;
    std::vector<uint8_t> m_encryptedPending;
    std::mutex m_sendMtx;
};

} // namespace tabdisplay::host
