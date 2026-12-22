#pragma once

#include "trust_store.hpp"
#include "tabdisplay_protocol.hpp"
#include <cstdint>
#include <string>

namespace tabdisplay::host {

struct AuthSessionState {
    bool authorized = false;
    bool initialControlAllowed = false;
    bool controlAllowed = false;
    std::string deviceId;
    std::string deviceName;
    std::string requestNonce;
    std::string sessionChallenge;
    std::string verificationCode;
};

// Enforces mandatory authorization before any ModeSet, AvcConfig, VideoFrame, or InputEvent.
class AuthSessionGate {
public:
    AuthSessionGate(PersistentTrustStore& store, std::string hostFingerprint)
        : m_store(store), m_hostFingerprint(std::move(hostFingerprint)) {}

    std::string BeginChallenge(uint64_t nowSec, uint32_t ttlSec = 120) {
        m_state = AuthSessionState{};
        m_state.sessionChallenge = m_store.IssueChallenge(nowSec, ttlSec);
        return m_state.sessionChallenge;
    }

    bool IsChallengeActive(const std::string& challenge, uint64_t nowSec) const {
        return !m_state.authorized && m_store.IsChallengeActive(challenge, nowSec);
    }

    uint64_t ChallengeExpiresAtSec() const {
        return m_store.ChallengeExpiresAtSec();
    }

    const std::string& HostFingerprint() const {
        return m_hostFingerprint;
    }

    // Ephemeral session pairing: challenge + ephemeral deviceId + requestNonce + explicit PC approval.
    // Never persists trust for USB/ADB development sessions.
    bool TryPair(const std::string& challenge, const std::string& deviceId,
                 const std::string& deviceName, const std::string& requestNonce,
                 bool pcApproved, bool allowControl, uint64_t nowSec) {
        if (m_state.authorized) return false;
        if (!pcApproved) return false;
        if (deviceId.empty() || requestNonce.empty()) return false;
        if (!m_store.ValidateAndConsumeChallenge(challenge, nowSec)) return false;

        m_state.authorized = true;
        m_state.initialControlAllowed = allowControl;
        m_state.controlAllowed = allowControl;
        m_state.deviceId = deviceId;
        m_state.deviceName = deviceName;
        m_state.requestNonce = requestNonce;
        m_state.verificationCode = tabdisplay::proto::DeriveVerificationCode(
            m_hostFingerprint, requestNonce, challenge);
        return true;
    }

    // Remembered auth is disabled on this ADB development path; every non-demo session
    // requires fresh explicit PC approval via TryPair.
    bool TryAuthenticate(const std::string&, const std::string&,
                         const std::string&, const std::string&) {
        return false;
    }

    bool SetControlAllowed(bool allowed) {
        if (!m_state.authorized || m_state.deviceId.empty()) return false;
        if (allowed && !m_state.initialControlAllowed) return false;
        m_state.controlAllowed = allowed;
        return true;
    }

    bool CanSendVideo() const { return m_state.authorized; }
    bool CanInjectInput() const { return m_state.authorized && m_state.controlAllowed; }

    void RevokeActive() {
        m_state.authorized = false;
        m_state.controlAllowed = false;
        m_state.initialControlAllowed = false;
    }

    const AuthSessionState& State() const { return m_state; }

private:
    PersistentTrustStore& m_store;
    std::string m_hostFingerprint;
    AuthSessionState m_state;
};

} // namespace tabdisplay::host
