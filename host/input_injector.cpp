#include "input_injector.hpp"
#include <windows.h>
#include <cstring>
#include <vector>

namespace tabdisplay::host {

void InputInjector::SetMonitorBounds(const tabdisplay::proto::MonitorBounds& bounds) {
    m_bounds = bounds;
}

void InputInjector::SendMouseVirtual(int32_t physX, int32_t physY, DWORD flags, DWORD mouseData) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) return;

    LONG absX = static_cast<LONG>(((static_cast<double>(physX - vx) * 65535.0) / static_cast<double>(vw - 1)) + 0.5);
    LONG absY = static_cast<LONG>(((static_cast<double>(physY - vy) * 65535.0) / static_cast<double>(vh - 1)) + 0.5);
    if (absX < 0) absX = 0;
    if (absX > 65535) absX = 65535;
    if (absY < 0) absY = 0;
    if (absY > 65535) absY = 65535;

    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dx = absX;
    input.mi.dy = absY;
    input.mi.mouseData = mouseData;
    input.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | flags;
    SendInput(1, &input, sizeof(INPUT));
}

void InputInjector::Inject(const tabdisplay::proto::InputEventPayload& ev) {
    using tabdisplay::proto::InputAction;
    if (ev.action == InputAction::CancelAll) {
        ReleaseAll();
        return;
    }
    if (m_bounds.width <= 0 || m_bounds.height <= 0) return;

    auto pt = tabdisplay::proto::MapNormalizedToMonitor(ev.normX, ev.normY, m_bounds);
    switch (ev.action) {
        case InputAction::Move:
            SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_MOVE);
            break;
        case InputAction::Down:
            m_leftDown = true;
            SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTDOWN);
            break;
        case InputAction::Up:
            m_leftDown = false;
            SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTUP);
            break;
        case InputAction::RightClick:
            SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_MOVE | MOUSEEVENTF_RIGHTDOWN);
            SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_MOVE | MOUSEEVENTF_RIGHTUP);
            break;
        case InputAction::Scroll:
            if (ev.scrollDeltaY != 0) {
                SendMouseVirtual(pt.x, pt.y, MOUSEEVENTF_WHEEL, static_cast<DWORD>(ev.scrollDeltaY));
            }
            break;
        default:
            break;
    }
}

void InputInjector::SendKeyVk(WORD vk, bool down) {
    if (vk == 0) return;
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_INSERT || vk == VK_DELETE ||
        vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
        vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof(INPUT));
    if (down) m_pressedVks.insert(vk);
    else m_pressedVks.erase(vk);
}

void InputInjector::InjectKey(const tabdisplay::proto::KeyEventPayload& kev) {
    using tabdisplay::proto::KeyAction;
    if (kev.action == KeyAction::Unicode) {
        if (kev.unicodeChar == 0 || kev.unicodeChar > 0xFFFF) return;
        INPUT inputs[2]{};
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wScan = static_cast<WORD>(kev.unicodeChar);
        inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
        inputs[1].type = INPUT_KEYBOARD;
        inputs[1].ki.wScan = static_cast<WORD>(kev.unicodeChar);
        inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, inputs, sizeof(INPUT));
        return;
    }

    const bool down = (kev.action == KeyAction::Down);
    if (down) {
        if (kev.modifiers & 0x01) SendKeyVk(VK_CONTROL, true);
        if (kev.modifiers & 0x02) SendKeyVk(VK_SHIFT, true);
        if (kev.modifiers & 0x04) SendKeyVk(VK_MENU, true);
        if (kev.modifiers & 0x08) SendKeyVk(VK_LWIN, true);
        SendKeyVk(kev.vkCode, true);
    } else {
        SendKeyVk(kev.vkCode, false);
        if (kev.modifiers & 0x08) SendKeyVk(VK_LWIN, false);
        if (kev.modifiers & 0x04) SendKeyVk(VK_MENU, false);
        if (kev.modifiers & 0x02) SendKeyVk(VK_SHIFT, false);
        if (kev.modifiers & 0x01) SendKeyVk(VK_CONTROL, false);
    }
}

void InputInjector::SetClipboardUtf8(const std::string& utf8Text) {
    if (utf8Text.empty()) return;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8Text.data(), static_cast<int>(utf8Text.size()), nullptr, 0);
    if (wlen <= 0) return;

    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(wlen + 1) * sizeof(wchar_t));
    if (hMem) {
        auto* ptr = static_cast<wchar_t*>(GlobalLock(hMem));
        if (ptr) {
            MultiByteToWideChar(CP_UTF8, 0, utf8Text.data(), static_cast<int>(utf8Text.size()), ptr, wlen);
            ptr[wlen] = L'\0';
            GlobalUnlock(hMem);
            if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void InputInjector::ReleaseAll() {
    if (m_leftDown) {
        m_leftDown = false;
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &input, sizeof(INPUT));
    }
    if (!m_pressedVks.empty()) {
        std::vector<WORD> keys(m_pressedVks.begin(), m_pressedVks.end());
        for (WORD vk : keys) {
            SendKeyVk(vk, false);
        }
    }
}

} // namespace tabdisplay::host
