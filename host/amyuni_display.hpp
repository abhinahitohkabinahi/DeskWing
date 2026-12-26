#pragma once
#include "window_capture.hpp"

namespace tabdisplay::host {
class AmyuniDisplay {
public:
    AmyuniDisplay() = default;
    AmyuniDisplay(const AmyuniDisplay&) = delete;
    AmyuniDisplay& operator=(const AmyuniDisplay&) = delete;
    ~AmyuniDisplay() { Stop(); }
    bool Start(UINT width = 1920, UINT height = 1200);
    bool Current() const;
    bool Stop();
    HMONITOR monitor = nullptr;
    proto::MonitorBounds bounds{};
private:
    HANDLE guard = nullptr;
    std::wstring name, child;
    bool added = false;
};
}
