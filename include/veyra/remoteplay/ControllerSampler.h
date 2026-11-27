// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "veyra/remoteplay/MouseLook.h"
#include <functional>

namespace veyra::remoteplay {

struct ControllerSample {
    ControllerState pad;
    std::optional<MouseLookDelta> look;
    HostTime sweep = 0;
};

// Invoked on the session's controller clock, once for each outgoing report.
using ControllerSampler = std::function<ControllerSample(HostTime)>;

} // namespace veyra::remoteplay
