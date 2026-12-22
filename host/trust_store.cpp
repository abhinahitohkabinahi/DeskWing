#include "trust_store.hpp"
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace tabdisplay::host {

std::wstring PersistentTrustStore::DefaultStoragePath() {
    PWSTR appData = nullptr;
    std::wstring dir = L".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\DeskWing";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir + L"\\trust.dat";
}

PersistentTrustStore::PersistentTrustStore(std::wstring storagePath)
    : m_path(storagePath.empty() ? DefaultStoragePath() : std::move(storagePath)) {}

bool PersistentTrustStore::Load() {
    m_devices.clear();
    std::ifstream ifs(m_path, std::ios::binary);
    if (!ifs.is_open()) return true; // No file yet is valid empty store

    std::vector<uint8_t> cipher((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (cipher.empty()) return true;

    DATA_BLOB inBlob{ static_cast<DWORD>(cipher.size()), cipher.data() };
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, 0, &outBlob)) {
        return false;
    }

    std::string plain(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    LocalFree(outBlob.pbData);

    std::istringstream iss(plain);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        // Format: deviceId|deviceName|publicKeyHex|controlAllowed|revoked|enrolledAt
        std::vector<std::string> parts;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '|')) parts.push_back(item);
        if (parts.size() >= 6) {
            TrustedDeviceRecord r;
            r.deviceId = parts[0];
            r.deviceName = parts[1];
            r.publicKeyHex = parts[2];
            r.controlAllowed = (parts[3] == "1");
            r.revoked = (parts[4] == "1");
            r.enrolledAtEpochSec = std::stoull(parts[5]);
            m_devices[r.deviceId] = std::move(r);
        }
    }
    return true;
}

bool PersistentTrustStore::Save() const {
    std::ostringstream oss;
    for (const auto& [id, r] : m_devices) {
        oss << r.deviceId << "|" << r.deviceName << "|" << r.publicKeyHex << "|"
            << (r.controlAllowed ? "1" : "0") << "|" << (r.revoked ? "1" : "0") << "|"
            << r.enrolledAtEpochSec << "\n";
    }
    std::string plain = oss.str();

    DATA_BLOB inBlob{ static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data()) };
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"DeskWingTrustStore", nullptr, nullptr, nullptr, 0, &outBlob)) {
        return false;
    }

    std::ofstream ofs(m_path, std::ios::binary | std::ios::trunc);
    bool ok = ofs.is_open();
    if (ok) {
        ofs.write(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
        ok = ofs.good();
    }
    LocalFree(outBlob.pbData);
    return ok;
}

std::string PersistentTrustStore::IssueChallenge(uint64_t nowSec, uint32_t ttlSec) {
    uint8_t rnd[16]{};
    BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    std::ostringstream oss;
    for (uint8_t b : rnd) {
        oss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(b);
    }
    m_activeChallenge = oss.str();
    m_challengeExpiresAtSec = nowSec + ttlSec;
    m_challengeConsumed = false;
    return m_activeChallenge;
}

bool PersistentTrustStore::IsChallengeActive(const std::string& challenge, uint64_t nowSec) const {
    if (m_challengeConsumed || m_activeChallenge.empty()) return false;
    if (nowSec > m_challengeExpiresAtSec) return false;
    return challenge == m_activeChallenge;
}

bool PersistentTrustStore::ValidateAndConsumeChallenge(const std::string& challenge, uint64_t nowSec) {
    if (!IsChallengeActive(challenge, nowSec)) return false;
    m_challengeConsumed = true;
    return true;
}

bool PersistentTrustStore::ConsumeActiveChallenge(const std::string& challenge) {
    if (m_challengeConsumed || m_activeChallenge.empty() || challenge != m_activeChallenge) return false;
    m_challengeConsumed = true;
    return true;
}

static std::string SanitizeField(std::string s) {
    for (char& c : s) {
        if (c == '|' || c == '\n' || c == '\r') c = '_';
    }
    return s;
}

bool PersistentTrustStore::EnrollDevice(const TrustedDeviceRecord& rec) {
    if (rec.deviceId.empty() || rec.publicKeyHex.empty()) return false;
    TrustedDeviceRecord clean = rec;
    clean.deviceId = SanitizeField(clean.deviceId);
    clean.deviceName = SanitizeField(clean.deviceName);
    clean.publicKeyHex = SanitizeField(clean.publicKeyHex);
    m_devices[clean.deviceId] = std::move(clean);
    return Save();
}

bool PersistentTrustStore::IsAuthorized(const std::string& deviceId, const std::string& publicKeyHex, bool& outControlAllowed) const {
    auto it = m_devices.find(deviceId);
    if (it == m_devices.end()) return false;
    if (it->second.revoked) return false;
    if (it->second.publicKeyHex != publicKeyHex) return false;
    outControlAllowed = it->second.controlAllowed;
    return true;
}

std::string PersistentTrustStore::DeviceNameFor(const std::string& deviceId) const {
    auto it = m_devices.find(deviceId);
    if (it == m_devices.end()) return {};
    return it->second.deviceName;
}

bool PersistentTrustStore::SetControlPermission(const std::string& deviceId, bool allowed) {
    auto it = m_devices.find(deviceId);
    if (it == m_devices.end() || it->second.revoked) return false;
    it->second.controlAllowed = allowed;
    return Save();
}

bool PersistentTrustStore::RevokeDevice(const std::string& deviceId) {
    auto it = m_devices.find(deviceId);
    if (it == m_devices.end()) return false;
    it->second.revoked = true;
    it->second.controlAllowed = false;
    return Save();
}

void PersistentTrustStore::RevokeAll() {
    for (auto& [id, r] : m_devices) {
        r.revoked = true;
        r.controlAllowed = false;
    }
    Save();
}

std::vector<TrustedDeviceRecord> PersistentTrustStore::ListDevices() const {
    std::vector<TrustedDeviceRecord> out;
    out.reserve(m_devices.size());
    for (const auto& [id, r] : m_devices) out.push_back(r);
    return out;
}

std::string PersistentTrustStore::ComputeHmacSha256Hex(const std::string& keyHex, const std::string& message) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return {};
    }
    DWORD hashObjSize = 0, cbData = 0;
    BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(DWORD), &cbData, 0);
    std::vector<UCHAR> hashObj(hashObjSize);

    std::string outHex;
    if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize,
                         reinterpret_cast<PUCHAR>(const_cast<char*>(keyHex.data())),
                         static_cast<ULONG>(keyHex.size()), 0) == 0) {
        BCryptHashData(hHash, reinterpret_cast<PUCHAR>(const_cast<char*>(message.data())),
                       static_cast<ULONG>(message.size()), 0);
        UCHAR digest[32]{};
        if (BCryptFinishHash(hHash, digest, sizeof(digest), 0) == 0) {
            std::ostringstream oss;
            for (UCHAR b : digest) {
                oss << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(b);
            }
            outHex = oss.str();
        }
        BCryptDestroyHash(hHash);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return outHex;
}

} // namespace tabdisplay::host
