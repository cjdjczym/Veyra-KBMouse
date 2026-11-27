// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "veyra/ui/Ps5KeyboardMouse.h"
#include "veyra/ui/Ps5RawMouse.h"
#include <mutex>

namespace veyra::ui {

// Raw Input, the controller sender and GUI commands share only the mapper.
// Never call the engine, Qt signals or disk I/O while holding its lock.
class Ps5CaptureState {
public:
    template<class F> auto edit(F&& fn) {
        std::lock_guard lock(mutex_);
        return fn(mapper_);
    }

    std::uint64_t begin(HWND window) {
        std::lock_guard lock(mutex_);
        window_ = window;
        lastSample_ = 0;
        nextKeyCheck_ = 0;
        return ++generation_;
    }

    void end() {
        std::lock_guard lock(mutex_);
        window_ = nullptr;
        ++generation_;
        mapper_.reset();
    }

    void rawMouse(const Ps5MouseReport& report, HWND foregroundWindow) {
        std::lock_guard lock(mutex_);
        if (!foreground(foregroundWindow)) return;
        // A HID report can contain motion and a button edge together. Select
        // the new camera mode before adding those counts to its accumulator.
        if (report.aimDown) mapper_.mouseButton(3, true);
        if (report.aimUp) mapper_.mouseButton(3, false);
        if (report.dx || report.dy) mapper_.mouseMove(report.dx, report.dy);
    }

    struct Sample {
        remoteplay::ControllerState pad;
        Ps5KeyboardMouse::MouseMotion motion;
        bool driving = false;
        bool calibrating = false;
        double seconds = 0;
    };
    void guiPoll(remoteplay::HostTime now) {
        std::lock_guard lock(mutex_);
        nextKeyCheck_ = now + keyTimeout;
    }

    Sample sample(std::uint64_t generation, remoteplay::HostTime now, HWND foregroundWindow,
                  bool (*keyDown)(unsigned) = physicalKeyDown) {
        std::lock_guard lock(mutex_);
        if (generation != generation_ || !foreground(foregroundWindow)) return {};
        if (!nextKeyCheck_) nextKeyCheck_ = now + keyTimeout;
        else if (now >= nextKeyCheck_) {
            mapper_.releaseMissingKeys(keyDown);
            nextKeyCheck_ = now + 160'000; // 16 ms between checks during a GUI stall
        }
        Sample result;
        result.seconds = lastSample_ ? std::clamp(double(now - lastSample_) / 1e7, 0.0, .1) : .004;
        lastSample_ = now;
        result.pad = mapper_.sample(result.seconds, &result.motion);
        if (result.motion.lookDelta) result.motion.lookDelta->sampledOnSender = true;
        result.driving = mapper_.driving();
        result.calibrating = mapper_.calibration.active() || mapper_.lowCalibration.active();
        return result;
    }

private:
    static bool physicalKeyDown(unsigned vk) {
        if ((vk == VK_LBUTTON || vk == VK_RBUTTON) && GetSystemMetrics(SM_SWAPBUTTON))
            vk = vk == VK_LBUTTON ? VK_RBUTTON : VK_LBUTTON;
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
    }
    static constexpr remoteplay::HostTime keyTimeout = 1'000'000; // Existing 100 ms input watchdog
    bool foreground(HWND foregroundWindow) {
        if (window_ && foregroundWindow != window_) {
            window_ = nullptr;
            mapper_.reset();
        }
        return window_ != nullptr;
    }
    std::mutex mutex_;
    Ps5KeyboardMouse mapper_;
    HWND window_ = nullptr;
    std::uint64_t generation_ = 0;
    remoteplay::HostTime lastSample_ = 0;
    remoteplay::HostTime nextKeyCheck_ = 0;
};

} // namespace veyra::ui
