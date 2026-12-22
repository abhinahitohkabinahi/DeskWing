#pragma once

#include "tabdisplay_protocol.hpp"
#include <windows.h>
#include <string>
#include <unordered_set>

namespace tabdisplay::host {

class InputInjector {
public:
    void SetMonitorBounds(const tabdisplay::proto::MonitorBounds& bounds);
    void Inject(const tabdisplay::proto::InputEventPayload& ev);
    void InjectKey(const tabdisplay::proto::KeyEventPayload& kev);
    void SetClipboardUtf8(const std::string& utf8Text);
    void ReleaseAll();

private:
    void SendMouseVirtual(int32_t physX, int32_t physY, DWORD flags, DWORD mouseData = 0);
    void SendKeyVk(WORD vk, bool down);

    tabdisplay::proto::MonitorBounds m_bounds{};
    bool m_leftDown = false;
    std::unordered_set<WORD> m_pressedVks;
};

} // namespace tabdisplay::host
