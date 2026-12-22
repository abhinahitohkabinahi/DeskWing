#include "auth_session.hpp"
#include "trust_store.hpp"
#include "tabdisplay_protocol.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>

using namespace tabdisplay::host;
using namespace tabdisplay::proto;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "AUTH E2E CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ << "\n"; \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

struct MockPipelineCounters {
    int transmittedFrames = 0;
    int injectedInputs = 0;

    void TrySendFrame(const AuthSessionGate& gate) {
        if (gate.CanSendVideo()) transmittedFrames++;
    }
    void TryInjectInput(const AuthSessionGate& gate) {
        if (gate.CanInjectInput()) injectedInputs++;
    }
};

int main() {
    std::wstring tempStorePath = L"build_test_trust.dat";
    std::filesystem::remove(tempStorePath);

    const std::string hostFp = "a1b2c3d4e5f60718293a4b5c6d7e8f90";
    const std::string wrongHostFp = "ffffffffffffffffffffffffffffffff";
    const std::string devId = "tab-s9-test";
    const std::string devPubKey = "04aabbccddeeff112233445566778899";

    // 1. Unapproved / Denied pairing -> 0 frames, 0 inputs
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        AuthSessionGate gate(store, hostFp);
        std::string ch = gate.BeginChallenge(1000);
        CHECK(!gate.TryPair(ch, devId, "Tab S9", devPubKey, /*pcApproved=*/false, false, 1005));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 0 && c.injectedInputs == 0);
    }

    // 2. Expired challenge (> 120s) -> 0 frames, 0 inputs
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        AuthSessionGate gate(store, hostFp);
        std::string ch = gate.BeginChallenge(1000);
        CHECK(!gate.TryPair(ch, devId, "Tab S9", devPubKey, true, false, 1125));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 0 && c.injectedInputs == 0);
    }

    // 3. Approved View-Only pairing + Replay rejection + No trust persisted + No control escalation
    std::string usedChallenge;
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        AuthSessionGate gate(store, hostFp);
        usedChallenge = gate.BeginChallenge(2000);
        CHECK(gate.TryPair(usedChallenge, devId, "Tab S9", devPubKey, true, /*allowControl=*/false, 2010));

        // Replay of same challenge must fail
        CHECK(!gate.TryPair(usedChallenge, "other-dev", "Other", "deadbeef", true, false, 2011));

        // USB/ADB pairing must never persist trust
        CHECK(store.ListDevices().empty());

        // Control cannot be escalated beyond initially approved view-only capability
        CHECK(!gate.SetControlAllowed(true));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate); // View-only must block input!
        CHECK(c.transmittedFrames == 1 && c.injectedInputs == 0);
    }

    // 4. Remembered auth (TryAuthenticate) is disabled even if TrustStore has an entry
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        TrustedDeviceRecord legacyRec{};
        legacyRec.deviceId = devId;
        legacyRec.deviceName = "Tab S9";
        legacyRec.publicKeyHex = devPubKey;
        legacyRec.controlAllowed = true;
        legacyRec.revoked = false;
        legacyRec.enrolledAtEpochSec = 2500;
        CHECK(store.EnrollDevice(legacyRec));

        AuthSessionGate gate(store, hostFp);
        std::string ch = gate.BeginChallenge(3000);
        std::string proof = PersistentTrustStore::ComputeHmacSha256Hex(devPubKey, ch + "|" + hostFp + "|" + devId);
        CHECK(!gate.TryAuthenticate(devId, devPubKey, hostFp, proof));
        CHECK(!gate.TryAuthenticate(devId, devPubKey, wrongHostFp, proof));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 0 && c.injectedInputs == 0);
    }

    // 5. Approved with control -> downgrade & restore within initial capability -> RevokeActive stops all
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        AuthSessionGate gate(store, hostFp);
        std::string ch = gate.BeginChallenge(4000);
        CHECK(gate.TryPair(ch, devId, "Tab S9", devPubKey, true, /*allowControl=*/true, 4005));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 1 && c.injectedInputs == 1);

        // Downgrade to view-only and restore within initially approved capability
        CHECK(gate.SetControlAllowed(false));
        c.TryInjectInput(gate);
        CHECK(c.injectedInputs == 1);
        CHECK(gate.SetControlAllowed(true));
        c.TryInjectInput(gate);
        CHECK(c.injectedInputs == 2);

        // Revoke active session immediately stops video & input
        gate.RevokeActive();
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 1 && c.injectedInputs == 2);
    }

    // 6. Subsequent session still requires fresh explicit PC approval via TryPair
    {
        PersistentTrustStore store(tempStorePath);
        CHECK(store.Load());
        AuthSessionGate gate(store, hostFp);
        std::string ch = gate.BeginChallenge(5000);
        std::string proof = PersistentTrustStore::ComputeHmacSha256Hex(devPubKey, ch + "|" + hostFp + "|" + devId);
        CHECK(!gate.TryAuthenticate(devId, devPubKey, hostFp, proof));
        CHECK(gate.TryPair(ch, devId, "Tab S9", "fresh-nonce-5000", true, false, 5001));

        MockPipelineCounters c;
        c.TrySendFrame(gate);
        c.TryInjectInput(gate);
        CHECK(c.transmittedFrames == 1 && c.injectedInputs == 0);
    }

    std::filesystem::remove(tempStorePath);
    std::cout << "ALL_AUTH_E2E_TESTS_PASSED\n";
    return 0;
}
