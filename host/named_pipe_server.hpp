#pragma once

#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tabdisplay::host {

class NamedPipeServer {
public:
    using CommandHandler = std::function<void(const std::string& jsonLine)>;

    NamedPipeServer() = default;
    ~NamedPipeServer();

    bool Start(CommandHandler onCommand);
    void Stop();
    void BroadcastLine(const std::string& jsonLine);

    std::wstring PipeName() const { return m_pipeName; }

private:
    void AcceptLoop();
    void ClientReaderLoop(HANDLE pipe);
    static std::wstring GetCurrentUserSidString();

    std::wstring m_pipeName;
    std::wstring m_sddl;
    CommandHandler m_onCommand;
    std::atomic<bool> m_running{ false };
    std::thread m_acceptThread;
    std::mutex m_clientsMtx;
    std::vector<HANDLE> m_clients;
    std::vector<std::thread> m_clientThreads;
};

} // namespace tabdisplay::host
