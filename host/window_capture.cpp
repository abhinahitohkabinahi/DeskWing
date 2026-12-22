#include "window_capture.hpp"
#include <dwmapi.h>
#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace tabdisplay::host {

static std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::vector<ShareTargetInfo> EnumerateMonitorTargets() {
    std::vector<ShareTargetInfo> list;
    struct Ctx { std::vector<ShareTargetInfo>* out; int idx; } ctx{ &list, 0 };
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hMon, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(data);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            ShareTargetInfo info;
            info.monitorIndex = c->idx++;
            info.isWindow = false;
            info.hmonitor = hMon;
            info.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            info.bounds.originX = mi.rcMonitor.left;
            info.bounds.originY = mi.rcMonitor.top;
            info.bounds.width = mi.rcMonitor.right - mi.rcMonitor.left;
            info.bounds.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
            info.id = "mon:" + std::to_string(info.monitorIndex);
            info.label = "Display " + std::to_string(info.monitorIndex + 1) +
                         (info.isPrimary ? " (Primary) " : " ") +
                         std::to_string(info.bounds.width) + "x" + std::to_string(info.bounds.height);
            c->out->push_back(std::move(info));
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return list;
}

std::vector<ShareTargetInfo> EnumerateWindowTargets() {
    std::vector<ShareTargetInfo> list;
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        if (GetAncestor(hwnd, GA_ROOT) != hwnd) return TRUE;
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (exStyle & WS_EX_TOOLWINDOW) return TRUE;
        BOOL cloaked = FALSE;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
            return TRUE;
        }
        int len = GetWindowTextLengthW(hwnd);
        if (len <= 0) return TRUE;
        std::wstring title(len + 1, L'\0');
        GetWindowTextW(hwnd, title.data(), len + 1);
        title.resize(len);
        if (title == L"Program Manager" || title == L"DeskWing") return TRUE;

        RECT rc{};
        if (!GetWindowRect(hwnd, &rc)) return TRUE;
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (w < 120 || h < 80) return TRUE;

        auto* out = reinterpret_cast<std::vector<ShareTargetInfo>*>(data);
        ShareTargetInfo info;
        info.isWindow = true;
        info.hwnd = hwnd;
        info.id = "hwnd:" + std::to_string(reinterpret_cast<uintptr_t>(hwnd));
        info.label = WideToUtf8(title);
        info.bounds = { rc.left, rc.top, w, h };
        out->push_back(std::move(info));
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    return list;
}

bool WindowOrMonitorCapture::InitMonitor(ID3D11Device* device, ID3D11DeviceContext* context, const tabdisplay::proto::MonitorBounds& bounds) {
    m_device = device;
    m_context = context;
    m_isWindow = false;
    m_hwnd = nullptr;
    m_bounds = bounds;
    return m_bounds.width > 0 && m_bounds.height > 0;
}

bool WindowOrMonitorCapture::InitWindow(ID3D11Device* device, ID3D11DeviceContext* context, HWND hwnd) {
    if (!IsWindow(hwnd)) return false;
    m_device = device;
    m_context = context;
    m_isWindow = true;
    m_hwnd = hwnd;
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    m_bounds = { rc.left, rc.top, std::max<LONG>(2, rc.right - rc.left), std::max<LONG>(2, rc.bottom - rc.top) };
    return true;
}

void WindowOrMonitorCapture::Shutdown() {
    m_context.Reset();
    m_device.Reset();
    m_hwnd = nullptr;
    m_dibPixels.clear();
}

bool WindowOrMonitorCapture::EnsureTex(uint32_t w, uint32_t h, ComPtr<ID3D11Texture2D>& tex) {
    if (tex) {
        D3D11_TEXTURE2D_DESC cur{};
        tex->GetDesc(&cur);
        if (cur.Width == w && cur.Height == h) return true;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    return SUCCEEDED(m_device->CreateTexture2D(&desc, nullptr, &tex));
}

bool WindowOrMonitorCapture::AcquireFrame(ComPtr<ID3D11Texture2D>& outBgraTex, uint32_t& outW, uint32_t& outH) {
    if (!m_device || !m_context) return false;

    int capX = m_bounds.originX;
    int capY = m_bounds.originY;
    int w = m_bounds.width;
    int h = m_bounds.height;

    if (m_isWindow) {
        if (!IsWindow(m_hwnd) || IsIconic(m_hwnd)) return false;
        RECT rc{};
        if (!GetWindowRect(m_hwnd, &rc)) return false;
        capX = rc.left;
        capY = rc.top;
        w = rc.right - rc.left;
        h = rc.bottom - rc.top;
        m_bounds = { capX, capY, w, h };
    }

    // NV12 requires even dimensions
    w = std::max(2, w & ~1);
    h = std::max(2, h & ~1);
    outW = static_cast<uint32_t>(w);
    outH = static_cast<uint32_t>(h);

    if (!EnsureTex(outW, outH, outBgraTex)) return false;

    HDC srcDc = m_isWindow ? GetWindowDC(m_hwnd) : GetDC(nullptr);
    if (!srcDc) return false;
    HDC memDc = CreateCompatibleDC(srcDc);
    HBITMAP bmp = CreateCompatibleBitmap(srcDc, w, h);
    HGDIOBJ old = SelectObject(memDc, bmp);

    BOOL ok = FALSE;
    if (m_isWindow) {
        ok = PrintWindow(m_hwnd, memDc, PW_RENDERFULLCONTENT);
        if (!ok) {
            ok = PrintWindow(m_hwnd, memDc, 0);
        }
        // Keep ShareWindow strictly isolated to the selected window; never BitBlt overlapping desktop windows.
    } else {
        ok = BitBlt(memDc, 0, 0, w, h, srcDc, capX, capY, SRCCOPY);
    }

    if (ok) {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        m_dibPixels.resize(static_cast<size_t>(w) * h * 4);
        if (GetDIBits(memDc, bmp, 0, static_cast<UINT>(h), m_dibPixels.data(), &bmi, DIB_RGB_COLORS)) {
            m_context->UpdateSubresource(outBgraTex.Get(), 0, nullptr, m_dibPixels.data(), static_cast<UINT>(w * 4), 0);
        } else {
            ok = FALSE;
        }
    }

    SelectObject(memDc, old);
    DeleteObject(bmp);
    DeleteDC(memDc);
    ReleaseDC(m_isWindow ? m_hwnd : nullptr, srcDc);
    return ok != FALSE;
}

} // namespace tabdisplay::host
