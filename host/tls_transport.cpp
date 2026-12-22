#include "tls_transport.hpp"
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace tabdisplay::host {

TlsServerContext::~TlsServerContext() {
    if (m_cert) CertFreeCertificateContext(m_cert);
    if (m_store) CertCloseStore(m_store, 0);
}

bool TlsServerContext::EnsureHostCertificate() {
    m_store = CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_SYSTEM_STORE_CURRENT_USER, L"MY");
    if (!m_store) return false;

    // Look for existing DeskWing-Host cert
    PCCERT_CONTEXT found = nullptr;
    while ((found = CertEnumCertificatesInStore(m_store, found)) != nullptr) {
        WCHAR name[128]{};
        CertGetNameStringW(found, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, ARRAYSIZE(name));
        if (wcscmp(name, L"DeskWing-Host") == 0) {
            m_cert = found;
            break;
        }
    }

    if (!m_cert) {
        BYTE subjectEncoded[256]{};
        DWORD subjectLen = sizeof(subjectEncoded);
        if (!CertStrToNameW(X509_ASN_ENCODING, L"CN=DeskWing-Host", CERT_X500_NAME_STR, nullptr,
                            subjectEncoded, &subjectLen, nullptr)) {
            return false;
        }
        CERT_NAME_BLOB subjectBlob{ subjectLen, subjectEncoded };

        CRYPT_KEY_PROV_INFO keyProv{};
        keyProv.pwszContainerName = const_cast<LPWSTR>(L"DeskWingHostTlsKey");
        keyProv.pwszProvName = const_cast<LPWSTR>(MS_ENH_RSA_AES_PROV_W);
        keyProv.dwProvType = PROV_RSA_AES;
        keyProv.dwKeySpec = AT_KEYEXCHANGE;

        SYSTEMTIME exp{};
        GetSystemTime(&exp);
        exp.wYear += 5;

        m_cert = CertCreateSelfSignCertificate(
            0, &subjectBlob, 0, &keyProv, nullptr, nullptr, &exp, nullptr);
        if (!m_cert) return false;

        PCCERT_CONTEXT added = nullptr;
        if (CertAddCertificateContextToStore(m_store, m_cert, CERT_STORE_ADD_REPLACE_EXISTING, &added)) {
            CertFreeCertificateContext(m_cert);
            m_cert = added;
        }
    }

    BYTE sha256[32]{};
    DWORD hashLen = sizeof(sha256);
    if (CryptHashCertificate(0, CALG_SHA_256, 0, m_cert->pbCertEncoded, m_cert->cbCertEncoded, sha256, &hashLen)) {
        std::ostringstream oss;
        for (DWORD i = 0; i < hashLen; ++i) {
            oss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(sha256[i]);
        }
        m_fingerprintHex = oss.str();
    }
    return !m_fingerprintHex.empty();
}

TlsStream::TlsStream(SOCKET sock, PCCERT_CONTEXT cert) : m_sock(sock), m_cert(cert) {}

TlsStream::~TlsStream() {
    Close();
}

void TlsStream::Close() {
    if (m_hasCtx) {
        DeleteSecurityContext(&m_ctx);
        m_hasCtx = false;
    }
    if (m_hasCred) {
        FreeCredentialsHandle(&m_cred);
        m_hasCred = false;
    }
}

bool TlsStream::Handshake() {
    if (!m_cert || m_sock == INVALID_SOCKET) return false;

    SCHANNEL_CRED credData{};
    credData.dwVersion = SCHANNEL_CRED_VERSION;
    credData.cCreds = 1;
    credData.paCred = &m_cert;
    credData.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO;

    TimeStamp expiry{};
    SECURITY_STATUS ss = AcquireCredentialsHandleW(
        nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND,
        nullptr, &credData, nullptr, nullptr, &m_cred, &expiry);
    if (ss != SEC_E_OK) return false;
    m_hasCred = true;

    std::vector<uint8_t> inBuf;
    bool firstCall = true;

    for (;;) {
        uint8_t tmp[16384];
        int n = recv(m_sock, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
        if (n <= 0) return false;
        inBuf.insert(inBuf.end(), tmp, tmp + n);

        SecBuffer inSec[2]{};
        inSec[0].BufferType = SECBUFFER_TOKEN;
        inSec[0].pvBuffer = inBuf.data();
        inSec[0].cbBuffer = static_cast<unsigned long>(inBuf.size());
        inSec[1].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc inDesc{ SECBUFFER_VERSION, 2, inSec };

        SecBuffer outSec[1]{};
        outSec[0].BufferType = SECBUFFER_TOKEN;
        SecBufferDesc outDesc{ SECBUFFER_VERSION, 1, outSec };

        DWORD outFlags = 0;
        DWORD reqFlags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT |
                         ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY;
        ss = AcceptSecurityContext(
            &m_cred,
            firstCall ? nullptr : &m_ctx,
            &inDesc,
            reqFlags,
            0,
            &m_ctx,
            &outDesc,
            &outFlags,
            nullptr);
        firstCall = false;
        m_hasCtx = true;

        if (outSec[0].cbBuffer > 0 && outSec[0].pvBuffer) {
            size_t sent = 0;
            auto* p = static_cast<const char*>(outSec[0].pvBuffer);
            while (sent < outSec[0].cbBuffer) {
                int w = send(m_sock, p + sent, static_cast<int>(outSec[0].cbBuffer - sent), 0);
                if (w <= 0) {
                    FreeContextBuffer(outSec[0].pvBuffer);
                    return false;
                }
                sent += static_cast<size_t>(w);
            }
            FreeContextBuffer(outSec[0].pvBuffer);
        }

        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            continue;
        }
        if (inSec[1].BufferType == SECBUFFER_EXTRA && inSec[1].cbBuffer > 0) {
            size_t consumed = inBuf.size() - inSec[1].cbBuffer;
            inBuf.erase(inBuf.begin(), inBuf.begin() + consumed);
        } else {
            inBuf.clear();
        }

        if (ss == SEC_E_OK) {
            if (!inBuf.empty()) m_encryptedPending = std::move(inBuf);
            QueryContextAttributesW(&m_ctx, SECPKG_ATTR_STREAM_SIZES, &m_sizes);
            return true;
        }
        if (ss != SEC_I_CONTINUE_NEEDED) {
            return false;
        }
    }
}

bool TlsStream::SendAll(const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(m_sendMtx);
    size_t offset = 0;
    while (offset < len) {
        size_t chunk = std::min<size_t>(len - offset, m_sizes.cbMaximumMessage);
        std::vector<uint8_t> buf(m_sizes.cbHeader + chunk + m_sizes.cbTrailer);
        std::memcpy(buf.data() + m_sizes.cbHeader, data + offset, chunk);

        SecBuffer sb[4]{};
        sb[0] = { m_sizes.cbHeader, SECBUFFER_STREAM_HEADER, buf.data() };
        sb[1] = { static_cast<unsigned long>(chunk), SECBUFFER_DATA, buf.data() + m_sizes.cbHeader };
        sb[2] = { m_sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, buf.data() + m_sizes.cbHeader + chunk };
        sb[3] = { 0, SECBUFFER_EMPTY, nullptr };
        SecBufferDesc sbd{ SECBUFFER_VERSION, 4, sb };

        if (EncryptMessage(&m_ctx, 0, &sbd, 0) != SEC_E_OK) return false;

        size_t total = sb[0].cbBuffer + sb[1].cbBuffer + sb[2].cbBuffer;
        size_t sent = 0;
        while (sent < total) {
            int w = send(m_sock, reinterpret_cast<const char*>(buf.data() + sent), static_cast<int>(total - sent), 0);
            if (w <= 0) return false;
            sent += static_cast<size_t>(w);
        }
        offset += chunk;
    }
    return true;
}

bool TlsStream::RecvExact(uint8_t* data, size_t len) {
    while (m_decryptedPending.size() < len) {
        if (m_encryptedPending.empty()) {
            uint8_t tmp[16384];
            int n = recv(m_sock, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
            if (n <= 0) return false;
            m_encryptedPending.insert(m_encryptedPending.end(), tmp, tmp + n);
        }

        SecBuffer sb[4]{};
        sb[0] = { static_cast<unsigned long>(m_encryptedPending.size()), SECBUFFER_DATA, m_encryptedPending.data() };
        sb[1].BufferType = SECBUFFER_EMPTY;
        sb[2].BufferType = SECBUFFER_EMPTY;
        sb[3].BufferType = SECBUFFER_EMPTY;
        SecBufferDesc sbd{ SECBUFFER_VERSION, 4, sb };

        SECURITY_STATUS ss = DecryptMessage(&m_ctx, &sbd, 0, nullptr);
        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            uint8_t tmp[16384];
            int n = recv(m_sock, reinterpret_cast<char*>(tmp), sizeof(tmp), 0);
            if (n <= 0) return false;
            m_encryptedPending.insert(m_encryptedPending.end(), tmp, tmp + n);
            continue;
        }
        if (ss != SEC_E_OK && ss != SEC_I_RENEGOTIATE) return false;

        std::vector<uint8_t> extra;
        for (int i = 0; i < 4; ++i) {
            if (sb[i].BufferType == SECBUFFER_DATA && sb[i].cbBuffer > 0) {
                auto* p = static_cast<const uint8_t*>(sb[i].pvBuffer);
                m_decryptedPending.insert(m_decryptedPending.end(), p, p + sb[i].cbBuffer);
            } else if (sb[i].BufferType == SECBUFFER_EXTRA && sb[i].cbBuffer > 0) {
                auto* p = static_cast<const uint8_t*>(sb[i].pvBuffer);
                extra.assign(p, p + sb[i].cbBuffer);
            }
        }
        m_encryptedPending = std::move(extra);
    }

    std::memcpy(data, m_decryptedPending.data(), len);
    m_decryptedPending.erase(m_decryptedPending.begin(), m_decryptedPending.begin() + len);
    return true;
}

} // namespace tabdisplay::host
