#include "named_pipe_server.hpp"
#include <sddl.h>
#include <algorithm>

namespace tabdisplay::host {
namespace {
// A blocking reader on a synchronous duplex handle can stall status writes.
// Each concurrent operation owns its event until completion or cancellation.
struct PipeOperation {
    OVERLAPPED op{};
    PipeOperation() { op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~PipeOperation() { if (op.hEvent) CloseHandle(op.hEvent); }
    bool finish(HANDLE pipe, DWORD& bytes, DWORD timeout) {
        if (WaitForSingleObject(op.hEvent, timeout) != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &op);
            GetOverlappedResult(pipe, &op, &bytes, TRUE);
            return false;
        }
        return GetOverlappedResult(pipe, &op, &bytes, FALSE) != FALSE;
    }
};
}

NamedPipeServer::~NamedPipeServer() {
    Stop();
}

std::wstring NamedPipeServer::GetCurrentUserSidString() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return L"";
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    std::vector<BYTE> buf(len);
    std::wstring sidStr;
    if (len > 0 && GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
        auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR raw = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &raw)) {
            sidStr = raw;
            LocalFree(raw);
        }
    }
    CloseHandle(token);
    return sidStr;
}

bool NamedPipeServer::Start(CommandHandler onCommand) {
    if (m_running.exchange(true)) return true;
    m_onCommand = std::move(onCommand);

    std::wstring sid = GetCurrentUserSidString();
    if (sid.empty()) sid = L"LOCAL";
    m_pipeName = L"\\\\.\\pipe\\DeskWingHost_" + sid;
#ifdef DESKWING_ISOLATED_PIPE_TEST
    // Never send the test's stop command to a live desktop session.
    m_pipeName += L"_test_" + std::to_wstring(GetCurrentProcessId());
#endif
    // Restrict pipe access strictly to the current user SID + LocalSystem
    m_sddl = L"D:(A;;GA;;;" + sid + L")(A;;GA;;;SY)";

    m_acceptThread = std::thread(&NamedPipeServer::AcceptLoop, this);
    return true;
}

void NamedPipeServer::Stop() {
    if (!m_running.exchange(false)) return;
    if (m_acceptThread.joinable()) m_acceptThread.join();
    {
        std::lock_guard<std::mutex> lock(m_clientsMtx);
        // Reader threads own the handles and close them after completion.
        for (HANDLE h : m_clients) CancelIoEx(h, nullptr);
    }
    std::vector<std::thread> threads;
    {
        std::lock_guard<std::mutex> lock(m_clientsMtx);
        threads.swap(m_clientThreads);
    }
    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }
}

void NamedPipeServer::AcceptLoop() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(m_sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return;
    SECURITY_ATTRIBUTES sa{ sizeof(SECURITY_ATTRIBUTES), sd, FALSE };

    while (m_running.load()) {
        HANDLE pipe = CreateNamedPipeW(
            m_pipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            sd ? &sa : nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(100);
            continue;
        }

        PipeOperation accept;
        BOOL connected = accept.op.hEvent && ConnectNamedPipe(pipe, &accept.op);
        if (!connected && accept.op.hEvent) {
            DWORD error = GetLastError();
            if (error == ERROR_IO_PENDING) {
                DWORD bytes = 0;
                while (m_running && WaitForSingleObject(accept.op.hEvent, 100) == WAIT_TIMEOUT) {}
                connected = accept.finish(pipe, bytes, 0);
            } else connected = error == ERROR_PIPE_CONNECTED;
        }
        if (!m_running.load()) {
            CloseHandle(pipe);
            break;
        }
        if (connected) {
            std::lock_guard<std::mutex> lock(m_clientsMtx);
            m_clients.push_back(pipe);
            m_clientThreads.emplace_back(&NamedPipeServer::ClientReaderLoop, this, pipe);
        } else {
            CloseHandle(pipe);
        }
    }

    if (sd) LocalFree(sd);
}

void NamedPipeServer::ClientReaderLoop(HANDLE pipe) {
    std::string accum;
    char buf[4096];
    DWORD readBytes = 0;
    while (m_running.load()) {
        PipeOperation read;
        if (!read.op.hEvent) break;
        {
            std::lock_guard<std::mutex> lock(m_clientsMtx);
            if (!m_running.load()) break;
            if (!ReadFile(pipe, buf, sizeof(buf), &readBytes, &read.op) &&
                GetLastError() != ERROR_IO_PENDING) break;
        }
        if (!read.finish(pipe, readBytes, INFINITE) || !readBytes) break;
        if (accum.size() + readBytes > 65536) break;
        accum.append(buf, readBytes);
        size_t pos = 0;
        while ((pos = accum.find('\n')) != std::string::npos) {
            std::string line = accum.substr(0, pos);
            accum.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && m_onCommand) m_onCommand(line);
        }
    }

    std::lock_guard<std::mutex> lock(m_clientsMtx);
    auto it = std::find(m_clients.begin(), m_clients.end(), pipe);
    if (it != m_clients.end()) {
        m_clients.erase(it);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void NamedPipeServer::BroadcastLine(const std::string& jsonLine) {
    std::string msg = jsonLine + "\n";
    std::lock_guard<std::mutex> lock(m_clientsMtx);
    for (HANDLE pipe : m_clients) {
        PipeOperation write;
        DWORD written = 0;
        if (!write.op.hEvent) continue;
        if ((!WriteFile(pipe, msg.data(), static_cast<DWORD>(msg.size()), &written, &write.op) &&
             GetLastError() != ERROR_IO_PENDING) ||
            !write.finish(pipe, written, 500) || written != msg.size()) {
            CancelIoEx(pipe, nullptr);
            DisconnectNamedPipe(pipe);
        }
    }
}

} // namespace tabdisplay::host
