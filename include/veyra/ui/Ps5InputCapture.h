// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "veyra/ui/Ps5RawMouse.h"
#include <QKeySequence>
#include <QVariantMap>

#include <array>
#include <functional>

#include "veyra/ui/StreamInputCapture.h"

namespace veyra::ui {

class Ps5CaptureState;
enum class Ps5CalibrationKey { TurnRate, LowSpeed, Stationary };

class Ps5InputCapture final : public StreamInputCapture {
    Q_OBJECT
public:
    Ps5InputCapture(Ps5CaptureState& keyboardMouse, std::function<bool(Ps5CalibrationKey)> canCalibrate);
    ~Ps5InputCapture() override;

    std::uint64_t generation() const { return generation_; }
    void setLocalShortcuts(const QVariantMap& shortcuts);

signals:
    void helpRequested();
    void calibrationRequested(Ps5CalibrationKey key);
    void screenshotRequested();

private:
    enum class KeyRoute { Unclaimed, Consume, Forward, Help, Release };
    struct Shortcut {
        unsigned vk = 0;
        Qt::KeyboardModifiers modifiers{};
        static Shortcut fromSequence(const QKeySequence& sequence);
        bool matches(WPARAM key, Qt::KeyboardModifiers mods) const { return vk && key == vk && mods == modifiers; }
    };

    bool startRawMouse(HWND window) override;
    void stopRawMouse() override;
    void captureStarted() override;
    void captureEnded() override;
    bool filterInput(const MSG& msg, qintptr* result) override;
    bool filterKey(const MSG& msg, qintptr* result);
    void key(uint32_t virtualKey, uint32_t scanCode, bool extended, bool down) override;
    void mouseMove(int, int) override {} // Only the raw-input worker supplies PS5 motion.
    void mouseButton(int button, bool down) override;
    void scroll(int delta, bool horizontal) override;

    Ps5CaptureState& keyboardMouse_;
    std::function<bool(Ps5CalibrationKey)> canCalibrate_;
    Ps5RawMouse rawMouse_;
    std::uint64_t generation_ = 0;
    Shortcut screenshot_, fullscreen_;
    std::array<KeyRoute, 256> keys_{};
    bool touchpadRegistered_ = false;
    bool touchpadClickSeen_ = false;
};

} // namespace veyra::ui
