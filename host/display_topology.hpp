#pragma once

#include "tabdisplay_protocol.hpp"
#include <optional>
#include <string>

namespace tabdisplay::host {

struct DriverHealth {
    bool installed = false;
    bool active = false;
    bool amyuni = false;
    std::string message;
};

DriverHealth CheckDeskWingIddHealth();
std::optional<tabdisplay::proto::MonitorBounds> FindDeskWingMonitorBounds();
std::optional<tabdisplay::proto::MonitorBounds> WaitForDeskWingMonitorBounds(uint32_t timeoutMs = 4000);

} // namespace tabdisplay::host
