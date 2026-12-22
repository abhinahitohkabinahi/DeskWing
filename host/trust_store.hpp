#pragma once

#include <string>
#include <unordered_map>
#include <vector>
#include <cstdint>

namespace tabdisplay::host {

struct TrustedDeviceRecord {
    std::string deviceId;
    std::string deviceName;
    std::string publicKeyHex;
    bool controlAllowed = false; // Default view-only
    bool revoked = false;
    uint64_t enrolledAtEpochSec = 0;
};

class PersistentTrustStore {
public:
    explicit PersistentTrustStore(std::wstring storagePath = L"");

    bool Load();
    bool Save() const;

    // Pairing challenge (single-use, 120s expiry)
    std::string IssueChallenge(uint64_t nowSec, uint32_t ttlSec = 120);
    bool IsChallengeActive(const std::string& challenge, uint64_t nowSec) const;
    bool ValidateAndConsumeChallenge(const std::string& challenge, uint64_t nowSec);
    bool ConsumeActiveChallenge(const std::string& challenge);
    uint64_t ChallengeExpiresAtSec() const { return m_challengeExpiresAtSec; }

    // Enrollment & trust
    bool EnrollDevice(const TrustedDeviceRecord& rec);
    bool IsAuthorized(const std::string& deviceId, const std::string& publicKeyHex, bool& outControlAllowed) const;
    std::string DeviceNameFor(const std::string& deviceId) const;
    bool SetControlPermission(const std::string& deviceId, bool allowed);
    bool RevokeDevice(const std::string& deviceId);
    void RevokeAll();
    std::vector<TrustedDeviceRecord> ListDevices() const;

    static std::string ComputeHmacSha256Hex(const std::string& keyHex, const std::string& message);
    static std::wstring DefaultStoragePath();

private:
    std::wstring m_path;
    std::unordered_map<std::string, TrustedDeviceRecord> m_devices;
    std::string m_activeChallenge;
    uint64_t m_challengeExpiresAtSec = 0;
    bool m_challengeConsumed = true;
};

} // namespace tabdisplay::host
