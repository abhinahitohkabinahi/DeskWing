#pragma once

#include "auth_session.hpp"
#include "tabdisplay_protocol.hpp"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace tabdisplay::host {

inline bool IsExactSessionMatch(uint64_t commandSessionId, uint64_t activeSessionId) {
    return commandSessionId != 0 && activeSessionId != 0 && commandSessionId == activeSessionId;
}

struct AuthSyncSignal {
    std::mutex mtx;
    std::condition_variable cv;
    std::atomic<bool> authComplete{ false };
    std::atomic<bool> authFailed{ false };
    std::atomic<bool> connected{ true };

    void MarkAuthComplete() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            authComplete.store(true);
        }
        cv.notify_all();
    }

    void MarkDisconnected() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            connected.store(false);
            authFailed.store(!authComplete.load());
        }
        cv.notify_all();
    }

    void NotifyStop(std::atomic<bool>& stopRequested) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stopRequested.store(true);
        }
        cv.notify_all();
    }

    void WaitUntilResolved(const std::atomic<bool>& stopRequested) {
        std::unique_lock<std::mutex> lk(mtx);
        cv.wait(lk, [&]() {
            return authComplete.load() || authFailed.load() ||
                   !connected.load() || stopRequested.load();
        });
    }
};

struct ApprovalResult {
    bool approved = false;
    bool allowControl = false;
    bool timedOut = false;
};

struct SessionCallbacks {
    std::function<bool(const std::string& deviceId, const std::string& deviceName, bool controlRequested)> onApprovalPrompt;
    std::function<ApprovalResult(const std::string& deviceId, const std::string& deviceName, const std::string& verificationCode, bool controlRequested, uint64_t expiresAtSec)> onApprovalDecision;
    std::function<uint64_t()> onNowSec;
    std::function<bool(const tabdisplay::proto::MessageHeader&, const std::vector<uint8_t>&)> onSendPacket;
    std::function<void()> onAuthorizedCreateMonitorAndStart;
    std::function<void(const tabdisplay::proto::InputEventPayload&)> onInjectInput;
    std::function<void(const tabdisplay::proto::KeyEventPayload&)> onInjectKey;
    std::function<void(const std::string&)> onClipboardSync;
    std::function<void()> onReleaseAllInputs;
    std::function<void()> onDestroyMonitor;
};

class HostSessionHandler {
public:
    HostSessionHandler(PersistentTrustStore& store, std::string hostFingerprint, bool allowUnauthViewOnlyDemo = false)
        : m_gate(store, std::move(hostFingerprint)),
          m_allowUnauthDemo(allowUnauthViewOnlyDemo) {}

    std::string StartSession(uint64_t nowSec, SessionCallbacks cb, uint64_t sessionId = 0) {
        m_cb = std::move(cb);
        m_sessionId = sessionId;
        m_closed.store(false);
        std::string ch = m_gate.BeginChallenge(nowSec);
        if (m_allowUnauthDemo) {
            // Explicit view-only local demo: never enables input or monitor creation
            return ch;
        }
        SendControl(tabdisplay::proto::MessageType::AuthChallenge, ch);
        return ch;
    }

    bool IsVideoAuthorized() const {
        return m_allowUnauthDemo || m_gate.CanSendVideo();
    }

    bool IsInputAuthorized() const {
        return !m_allowUnauthDemo && m_gate.CanInjectInput();
    }

    bool SetControlPermission(bool allowed) {
        if (m_allowUnauthDemo) return false;
        bool ok = m_gate.SetControlAllowed(allowed);
        if (ok && !allowed && m_cb.onReleaseAllInputs) {
            m_cb.onReleaseAllInputs();
        }
        return ok;
    }

    bool HandleIncomingPacket(const tabdisplay::proto::MessageHeader& hdr,
                              const std::vector<uint8_t>& payload,
                              uint64_t nowSec) {
        using tabdisplay::proto::MessageType;
        if (m_closed.load()) return false;

        if (hdr.type == MessageType::Close) {
            Terminate(false);
            return false;
        }
        if (hdr.type == MessageType::Heartbeat) {
            SendControl(MessageType::Heartbeat, "");
            return true;
        }
        if (hdr.type == MessageType::Hello) {
            return true;
        }

        if (hdr.type == MessageType::PairRequest) {
            if (m_allowUnauthDemo) {
                SendControl(MessageType::PairResponse, "OK|DEMO|demo|" + std::to_string(m_sessionId) + "|0");
                return true;
            }
            if (m_gate.State().authorized) {
                SendControl(MessageType::PairResponse, "DENIED|ALREADY_AUTH");
                Terminate(false);
                return false;
            }
            // Format: challenge|deviceId|deviceName|requestNonce|allowControl(0/1)
            auto parts = SplitPipe(payload);
            if (parts.size() < 5 || parts[1].empty() || parts[3].empty()) {
                SendControl(MessageType::PairResponse, "DENIED|MALFORMED");
                Terminate(false);
                return false;
            }
            if (!m_gate.IsChallengeActive(parts[0], nowSec)) {
                SendControl(MessageType::PairResponse, "DENIED|CHALLENGE_INVALID");
                Terminate(false);
                return false;
            }
            bool reqCtrl = (parts[4] == "1");
            std::string code = tabdisplay::proto::DeriveVerificationCode(
                m_gate.HostFingerprint(), parts[3], parts[0]);

            ApprovalResult decision{};
            if (m_cb.onApprovalDecision) {
                decision = m_cb.onApprovalDecision(
                    parts[1], parts[2], code, reqCtrl, m_gate.ChallengeExpiresAtSec());
            } else if (m_cb.onApprovalPrompt) {
                bool ok = m_cb.onApprovalPrompt(parts[1], parts[2], reqCtrl);
                decision.approved = ok;
                decision.allowControl = ok && reqCtrl;
            }

            uint64_t evalNowSec = m_cb.onNowSec ? m_cb.onNowSec() : nowSec;
            if (!m_gate.TryPair(parts[0], parts[1], parts[2], parts[3],
                                 decision.approved, decision.approved && decision.allowControl, evalNowSec)) {
                SendControl(MessageType::PairResponse, decision.timedOut ? "DENIED|TIMEOUT" : "DENIED");
                Terminate(false);
                return false;
            }
            SendControl(MessageType::PairResponse,
                        "OK|" + m_gate.State().verificationCode + "|" + m_gate.HostFingerprint() + "|" +
                        std::to_string(m_sessionId) + "|" + (m_gate.CanInjectInput() ? "1" : "0"));
            if (m_cb.onAuthorizedCreateMonitorAndStart) m_cb.onAuthorizedCreateMonitorAndStart();
            return true;
        }

        if (hdr.type == MessageType::AuthProof) {
            if (m_allowUnauthDemo) {
                SendControl(MessageType::PairResponse, "DENIED|DEMO_ONLY");
                return true;
            }
            SendControl(MessageType::PairResponse, "DENIED|PAIRING_REQUIRED");
            Terminate(false);
            return false;
        }

        // Everything below requires completed authorization
        if (!IsVideoAuthorized()) {
            Terminate(false);
            return false;
        }

        if (hdr.type == MessageType::InputEvent) {
            if (!IsInputAuthorized()) {
                return true; // Drop unauthorized input silently (view-only)
            }
            auto ev = tabdisplay::proto::DecodeInputEvent(payload.data(), payload.size());
            if (ev.has_value() && m_cb.onInjectInput) {
                m_cb.onInjectInput(*ev);
            }
            return true;
        }

        if (hdr.type == MessageType::KeyEvent) {
            if (!IsInputAuthorized()) {
                return true;
            }
            auto kev = tabdisplay::proto::DecodeKeyEvent(payload.data(), payload.size());
            if (kev.has_value() && m_cb.onInjectKey) {
                m_cb.onInjectKey(*kev);
            }
            return true;
        }

        if (hdr.type == MessageType::ClipboardSync) {
            if (!IsInputAuthorized()) {
                return true;
            }
            if (!payload.empty() && m_cb.onClipboardSync) {
                m_cb.onClipboardSync(std::string(reinterpret_cast<const char*>(payload.data()), payload.size()));
            }
            return true;
        }

        return true;
    }

    void RevokeAndTerminate() {
        m_gate.RevokeActive();
        Terminate(true);
    }

    void Terminate(bool sendBlank) {
        if (m_closed.exchange(true)) return;
        if (m_cb.onReleaseAllInputs) m_cb.onReleaseAllInputs();
        if (sendBlank) SendControl(tabdisplay::proto::MessageType::ScreenBlank, "");
        SendControl(tabdisplay::proto::MessageType::Close, "");
        if (m_cb.onDestroyMonitor) m_cb.onDestroyMonitor();
    }

    const AuthSessionGate& Gate() const { return m_gate; }

private:
    static std::vector<std::string> SplitPipe(const std::vector<uint8_t>& p) {
        std::string s(reinterpret_cast<const char*>(p.data()), p.size());
        std::vector<std::string> out;
        std::stringstream ss(s);
        std::string item;
        while (std::getline(ss, item, '|')) out.push_back(item);
        return out;
    }

    void SendControl(tabdisplay::proto::MessageType t, const std::string& text) {
        if (!m_cb.onSendPacket) return;
        tabdisplay::proto::MessageHeader h{};
        h.type = t;
        h.payloadLen = static_cast<uint32_t>(text.size());
        h.sequence = ++m_seq;
        std::vector<uint8_t> buf(text.begin(), text.end());
        m_cb.onSendPacket(h, buf);
    }

    AuthSessionGate m_gate;
    bool m_allowUnauthDemo = false;
    SessionCallbacks m_cb;
    uint32_t m_seq = 0;
    uint64_t m_sessionId = 0;
    std::atomic<bool> m_closed{ false };
};

} // namespace tabdisplay::host
