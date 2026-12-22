#include "named_pipe_server.hpp"

#include <windows.h>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

using namespace tabdisplay::host;

#define CHECK_PIPE(cond, detail)                                                 \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::cerr << "PIPE CHECK FAILED: " #cond " at " << __FILE__ << ":"   \
                      << __LINE__ << " (" << (detail) << ", err="                \
                      << GetLastError() << ")\n";                                \
            std::exit(1);                                                        \
        }                                                                        \
    } while (0)

namespace {

struct OverlappedIo {
    OVERLAPPED ov{};

    OverlappedIo() { ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~OverlappedIo() {
        if (ov.hEvent) CloseHandle(ov.hEvent);
    }

    OverlappedIo(const OverlappedIo&) = delete;
    OverlappedIo& operator=(const OverlappedIo&) = delete;

    bool WaitAndFinish(HANDLE pipe, DWORD& bytes, DWORD timeoutMs, DWORD& outErr, bool& outTimedOut) {
        outErr = ERROR_SUCCESS;
        outTimedOut = false;
        if (!ov.hEvent) {
            outErr = ERROR_INVALID_HANDLE;
            return false;
        }
        DWORD wait = WaitForSingleObject(ov.hEvent, timeoutMs);
        if (wait != WAIT_OBJECT_0) {
            outTimedOut = (wait == WAIT_TIMEOUT);
            outErr = outTimedOut ? ERROR_TIMEOUT : GetLastError();
            CancelIoEx(pipe, &ov);
            GetOverlappedResult(pipe, &ov, &bytes, TRUE);
            return false;
        }
        if (!GetOverlappedResult(pipe, &ov, &bytes, FALSE)) {
            outErr = GetLastError();
            return false;
        }
        return true;
    }
};

HANDLE ConnectDuplexPipe(const std::wstring& pipeName, DWORD timeoutMs, DWORD& outLastErr) {
    outLastErr = ERROR_SUCCESS;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        HANDLE h = CreateFileW(
            pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            return h;
        }
        outLastErr = GetLastError();
        if (outLastErr == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipeName.c_str(), 50);
        } else {
            Sleep(10);
        }
    }
    return INVALID_HANDLE_VALUE;
}

bool ReadBroadcastLines(HANDLE pipe, size_t expectedCount, DWORD timeoutMs,
                        std::vector<std::string>& outLines, DWORD& outLastErr, bool& outTimedOut) {
    outLastErr = ERROR_SUCCESS;
    outTimedOut = false;
    std::string accum;
    char buf[4096];
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

    while (outLines.size() < expectedCount) {
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            outTimedOut = true;
            outLastErr = ERROR_TIMEOUT;
            return false;
        }
        DWORD remainingMs = static_cast<DWORD>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remainingMs == 0) remainingMs = 1;

        OverlappedIo io;
        DWORD readBytes = 0;
        BOOL ok = ReadFile(pipe, buf, sizeof(buf), &readBytes, &io.ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                outLastErr = err;
                return false;
            }
            if (!io.WaitAndFinish(pipe, readBytes, remainingMs, outLastErr, outTimedOut)) {
                return false;
            }
        }
        if (readBytes == 0) {
            outLastErr = ERROR_HANDLE_EOF;
            return false;
        }
        accum.append(buf, readBytes);
        size_t pos = 0;
        while ((pos = accum.find('\n')) != std::string::npos) {
            std::string line = accum.substr(0, pos);
            accum.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) outLines.push_back(std::move(line));
        }
    }
    return true;
}

bool WriteLineOverlapped(HANDLE pipe, const std::string& line, DWORD timeoutMs,
                         DWORD& outLastErr, bool& outTimedOut) {
    outLastErr = ERROR_SUCCESS;
    outTimedOut = false;
    std::string wire = line + "\n";

    OverlappedIo io;
    DWORD written = 0;
    BOOL ok = WriteFile(pipe, wire.data(), static_cast<DWORD>(wire.size()), &written, &io.ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            outLastErr = err;
            return false;
        }
        if (!io.WaitAndFinish(pipe, written, timeoutMs, outLastErr, outTimedOut)) {
            return false;
        }
    }
    return written == wire.size();
}

} // namespace

int main() {
    NamedPipeServer server;

    std::mutex cmdMtx;
    std::condition_variable cmdCv;
    std::vector<std::string> commands;

    CHECK_PIPE(server.Start([&](const std::string& jsonLine) {
        {
            std::lock_guard<std::mutex> lk(cmdMtx);
            commands.push_back(jsonLine);
        }
        cmdCv.notify_all();
    }), "server.Start failed");
    CHECK_PIPE(!server.PipeName().empty(), "pipe name must not be empty");

    DWORD connectErr = 0;
    HANDLE clientPipe = ConnectDuplexPipe(server.PipeName(), 2000, connectErr);
    CHECK_PIPE(clientPipe != INVALID_HANDLE_VALUE,
               "ConnectDuplexPipe failed with err=" + std::to_string(connectErr));

    // Allow AcceptLoop to register the client and ClientReaderLoop to block on its
    // overlapped ReadFile while the client sends zero commands.
    Sleep(100);
    {
        std::lock_guard<std::mutex> lk(cmdMtx);
        CHECK_PIPE(commands.empty(), "expected 0 commands before broadcasts");
    }

    const std::string b1 = R"({"event":"status","state":"waiting","seq":1})";
    const std::string b2 = R"({"event":"status","state":"streaming","seq":2})";

    auto bStart = std::chrono::steady_clock::now();
    server.BroadcastLine(b1);
    server.BroadcastLine(b2);
    auto broadcastMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - bStart).count();
    CHECK_PIPE(broadcastMs < 900,
               "BroadcastLine stalled on duplex pipe; elapsedMs=" + std::to_string(broadcastMs));

    std::vector<std::string> received;
    DWORD readErr = 0;
    bool readTimedOut = false;
    bool readOk = ReadBroadcastLines(clientPipe, 2, 2000, received, readErr, readTimedOut);
    CHECK_PIPE(readOk,
               "ReadBroadcastLines failed; count=" + std::to_string(received.size()) +
               " timedOut=" + std::to_string(readTimedOut) +
               " err=" + std::to_string(readErr));
    CHECK_PIPE(received.size() == 2, "expected 2 broadcast lines");
    CHECK_PIPE(received[0] == b1, "first broadcast mismatch: " + received[0]);
    CHECK_PIPE(received[1] == b2, "second broadcast mismatch: " + received[1]);

    {
        std::lock_guard<std::mutex> lk(cmdMtx);
        CHECK_PIPE(commands.empty(), "client must have sent no commands during broadcasts");
    }

    const std::string stopCmd = R"({"cmd":"stop"})";
    DWORD writeErr = 0;
    bool writeTimedOut = false;
    CHECK_PIPE(WriteLineOverlapped(clientPipe, stopCmd, 2000, writeErr, writeTimedOut),
               "WriteLineOverlapped(stop) failed; timedOut=" + std::to_string(writeTimedOut) +
               " err=" + std::to_string(writeErr));

    {
        std::unique_lock<std::mutex> lk(cmdMtx);
        bool gotStop = cmdCv.wait_for(lk, std::chrono::milliseconds(2000), [&]() {
            return !commands.empty();
        });
        CHECK_PIPE(gotStop, "timed out waiting for stop command on server callback");
        CHECK_PIPE(commands.size() == 1 && commands[0] == stopCmd,
                   "unexpected command received: count=" + std::to_string(commands.size()));
    }

    // Stop server while client pipe handle is still open to verify bounded teardown
    auto stopStart = std::chrono::steady_clock::now();
    server.Stop();
    auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stopStart).count();
    CHECK_PIPE(stopMs < 2000,
               "NamedPipeServer::Stop exceeded bounded teardown; stopMs=" + std::to_string(stopMs));

    // Client read after server.Stop() should fail immediately due to pipe disconnect
    std::vector<std::string> afterStop;
    DWORD afterErr = 0;
    bool afterTimedOut = false;
    bool afterOk = ReadBroadcastLines(clientPipe, 1, 500, afterStop, afterErr, afterTimedOut);
    CHECK_PIPE(!afterOk && !afterTimedOut,
               "expected immediate disconnect after Stop; afterOk=" + std::to_string(afterOk) +
               " timedOut=" + std::to_string(afterTimedOut) + " err=" + std::to_string(afterErr));

    CloseHandle(clientPipe);
    std::cout << "ALL_PIPE_TESTS_PASSED\n";
    return 0;
}
