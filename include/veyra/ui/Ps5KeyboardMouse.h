// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <optional>
#include <span>
#include <utility>
#include <windows.h>

#include "veyra/remoteplay/Types.h"
#include "veyra/ui/Ps5LookCurve.h"
#include "veyra/ui/Ps5VehicleEntryDetector.h"

namespace veyra::ui {

// The game receives one ordinary DualSense input state per Remote Play controller tick.
class Ps5KeyboardMouse {
    using Pad = remoteplay::ControllerState;

public:
    enum class ControlScheme { Classic, Default };

    static constexpr std::uint32_t schemeButtonFor(ControlScheme scheme, bool driving, unsigned key) {
        for (const auto& binding : schemeBindings(driving))
            if (binding.key == key) return binding.button(scheme);
        return 0;
    }

    struct MouseMotion {
        double x = 0;
        double y = 0;
        bool saturated = false;
        double pendingCounts = 0;
        double discardedCounts = 0;
        std::optional<remoteplay::MouseLookDelta> lookDelta;
    };

    void key(unsigned vk, bool down) {
        if (vk == 'H') {
            held_.set('H', down && !calibration.active() && !lowCalibration.active());
            dx_ = dy_ = 0;
            return;
        }
        if (vk >= 256 || calibration.active() || lowCalibration.active()) return;
        if (vk == VK_LMENU && down && !held_[vk]) {
            partnerSolo_ = held_.none() && !touchpadHeld_;
            partnerWait_ = 0.30;
        } else if (vk == VK_LMENU || down) {
            cancelPendingPartner();
        }
        if ((vk == VK_MBUTTON || vk == VK_F6) && down && !held_[vk]) {
            setDriving(!driving_);
        }
        if (vk == 'B' && driving_ && down && !held_[vk]) {
            throttleGear_ = throttleGear_ == fullThrottleGear ? 1 : throttleGear_ + 1;
        }
        if (vk == 'F' && !down && driving_ && held_[vk]) {
            // Keep Triangle's tap if F went down and up before the next tick.
            const bool pendingExit = pressed_[vk];
            setDriving(false);
            pressed_.set(vk, pendingExit);
        }
        if (vk == 'Q' && driving_ && down != held_[vk]) {
            radioHoldSeconds_ = 0.0;
            clearScroll();
            if (down) {
                loadoutHoldSeconds_ = 0.0;
                loadoutX_ = loadoutY_ = 0.0;
            }
        }
        if (vk == VK_TAB && down && !held_[vk]) {
            loadoutHoldSeconds_ = 0.0;
            loadoutX_ = loadoutY_ = 0.0;
        }
        if (vk == VK_RBUTTON && down != held_[vk]) {
            if (!driving_) dx_ = dy_ = 0;
        }
        if ((vk == 'E' || vk == 'F') && down && !held_[vk] && !driving_) interactSinceFeedback_ = true;
        if (down && !held_[vk]) pressed_.set(vk);
        held_.set(vk, down);
    }

    void mouseMove(int dx, int dy) {
        if (held_['H'] || calibration.active() || lowCalibration.turning()) return;
        if (held_[VK_TAB] && loadoutHoldSeconds_ >= menuHoldSeconds) {
            loadoutX_ += dx;
            loadoutY_ += dy;
            const double distance = std::hypot(loadoutX_, loadoutY_);
            if (distance > loadoutRadius) {
                loadoutX_ *= loadoutRadius / distance;
                loadoutY_ *= loadoutRadius / distance;
            }
            return;
        }
        // Preserve small opposite HID reports as net displacement. A
        // saturated burst still waiting in this tick yields to a reversal.
        const double tickCapacity = (freeLook() ? lookCurve.rates.back() / degreesPerCount() : aimCountsPerSecond()) * lastLookSeconds_;
        if (dx_ * dx < 0 && std::abs(dx_) >= tickCapacity) dx_ = 0;
        if (dy_ * dy < 0 && std::abs(dy_) >= tickCapacity) dy_ = 0;
        dx_ += dx;
        dy_ += dy;
    }

    void mouseButton(int button, bool down) {
        constexpr unsigned keys[] = {0, VK_LBUTTON, VK_MBUTTON, VK_RBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        if (button >= 1 && button <= 5) key(keys[button], down);
    }

    void cancelPendingPartner() { partnerSolo_ = false; }

    // A blocked GUI can delay a legacy key-up message. Only release inputs
    // previously accepted by the shortcut router, never infer a new press.
    void releaseMissingKeys(bool (*down)(unsigned)) {
        for (unsigned vk = 0; vk < held_.size(); ++vk)
            if (held_[vk] && !down(vk)) key(vk, false);
        if (touchpadHeld_ && !down(VK_LBUTTON)) touchpadButton(false);
    }

    void touchpadButton(bool down) {
        if (calibration.active() || lowCalibration.active()) return;
        if (down) cancelPendingPartner();
        if (down && !touchpadHeld_) touchpadPressed_ = true;
        touchpadHeld_ = down;
    }

    void scroll(int delta) {
        if (calibration.active() || lowCalibration.active()) return;
        if (delta) cancelPendingPartner();
        // High-resolution wheels can send fractions of one detent.
        const int total = scrollRemainder_ + delta;
        const int steps = total / WHEEL_DELTA;
        scrollRemainder_ = total % WHEEL_DELTA;
        const bool tuningRadio = driving_ && held_['Q'];
        const auto previous = tuningRadio ? Pad::L1 : Pad::Up;
        const auto next = tuningRadio ? Pad::R1 : Pad::Down;
        const auto button = steps > 0 ? previous : next;
        for (int i = 0; i < std::abs(steps) && scrollCount_ < scrollQueue_.size(); ++i) {
            scrollQueue_[scrollCount_++] = button;
        }
    }

    void setLookSpeedPercent(int percent) {
        lookSpeedPercent_ = std::clamp(percent, Ps5MouseDefaults::minSpeed, Ps5MouseDefaults::maxSpeed);
    }

    void setAimSpeedPercent(int percent) {
        aimSpeedPercent_ = std::clamp(percent, Ps5MouseDefaults::minSpeed, Ps5MouseDefaults::maxSpeed);
    }
    void setPrecisionSmoothing(bool enabled) { smoothPrecision_ = enabled; }

    void setControlScheme(ControlScheme scheme) {
        if (scheme == controlScheme_) return;
        // A key held across a settings change must not start a different action.
        for (const auto& binding : schemeBindings(driving_)) {
            if (binding.classicButton == binding.defaultButton) continue;
            held_.reset(binding.key);
            pressed_.reset(binding.key);
        }
        controlScheme_ = scheme;
    }

    void setMouseStartPercent(int percent) {
        // Keep the low-speed segment below the first measured anchor (40%).
        startDeflection_ = std::clamp(percent, 0, 30) / 100.0;
    }

    Ps5LookCurve lookCurve;
    Ps5LookCalibration calibration;
    Ps5LowLookCalibration lowCalibration;
    // Driving L2 is the brake. Only the on-foot right mouse button enters aim.
    bool freeLook() const { return driving_ || (!held_[VK_RBUTTON] && !pressed_[VK_RBUTTON]); }
    void reset() {
        const int lookSpeed = lookSpeedPercent_;
        const int aimSpeed = aimSpeedPercent_;
        const bool smoothing = smoothPrecision_;
        const auto curve = lookCurve;
        const double start = startDeflection_;
        auto vehicleEntry = vehicleEntry_;
        vehicleEntry.cancel();
        const bool driving = driving_;
        const auto scheme = controlScheme_;
        *this = {};
        lookSpeedPercent_ = lookSpeed;
        aimSpeedPercent_ = aimSpeed;
        smoothPrecision_ = smoothing;
        lookCurve = curve;
        startDeflection_ = start;
        vehicleEntry_ = vehicleEntry;
        driving_ = driving;
        controlScheme_ = scheme;
    }
    bool driving() const { return driving_; }
    int throttleGear() const { return throttleGear_; }
    void restoreDrivingMode(bool driving) { setDriving(driving); }

    void clearVehicleFeedback() {
        vehicleEntry_.reset();
        interactSinceFeedback_ = false;
    }

    bool updateVehicleFeedback(const remoteplay::ControllerFeedback& feedback,
                               remoteplay::HostTime now, bool captured) {
        using Input = Ps5VehicleEntryDetector::Input;
        auto input = Input::Inactive;
        const bool interact = std::exchange(interactSinceFeedback_, false);
        if (captured && !driving_ && !calibration.active() && !lowCalibration.active()) {
            input = interact ? Input::InteractPressed : Input::OnFoot;
        }
        if (!vehicleEntry_.update(input, feedback, now)) return false;
        setDriving(true, true);
        return true;
    }

    remoteplay::ControllerState sample(double seconds, MouseMotion* motion = nullptr) {
        Pad pad;
        pad.inputActive = true;
        if (calibration.active() || lowCalibration.turning()) {
            const double stick = lowCalibration.turning() ? lowCalibration.stick() : Ps5LookCurve::stick[calibration.step];
            dx_ = dy_ = 0;
            pad.rightX = static_cast<int16_t>(std::lround(32767 * stick));
            if (motion) *motion = {};
            return pad;
        }

        // Preserve a press even if it was released between two controller ticks.
        const bool useFreeLook = freeLook();
        const auto keys = held_ | pressed_;
        const bool tuningRadio = driving_ && held_['Q'];
        if (tuningRadio && !pressed_['Q'])
            radioHoldSeconds_ = std::min(menuHoldSeconds, radioHoldSeconds_ + seconds);
        if (!tuningRadio && held_[VK_TAB] && !pressed_[VK_TAB])
            loadoutHoldSeconds_ = std::min(menuHoldSeconds, loadoutHoldSeconds_ + seconds);
        const bool loadout = loadoutHoldSeconds_ >= menuHoldSeconds;
        if (!held_[VK_TAB]) loadoutHoldSeconds_ = 0.0;
        if (partnerButtonDown(seconds)) pad.buttons |= Pad::Right;
        pressed_.reset();
        constexpr std::pair<unsigned, Pad::Button> buttons[] = {
            {VK_RETURN, Pad::Cross}, {'T', Pad::Cross}, {VK_BACK, Pad::Circle}, {'F', Pad::Triangle},
            {VK_XBUTTON1, Pad::Circle}, {VK_XBUTTON2, Pad::Square},
            {VK_TAB, Pad::L1}, {'C', Pad::R3}, {'Z', Pad::Down},
            {'V', Pad::Touchpad}, {VK_ESCAPE, Pad::Options},
            {VK_UP, Pad::Up}, {VK_DOWN, Pad::Down}, {VK_LEFT, Pad::Left}, {VK_RIGHT, Pad::Right}
        };
        for (const auto& [vk, button] : buttons) {
            if (keys[vk]) pad.buttons |= button;
        }
        for (const auto& binding : schemeBindings(driving_)) {
            if (keys[binding.key]) {
                pad.buttons |= binding.button(controlScheme_);
            }
        }
        // Give a quick touchpad tap time to reach the game even after the finger lifts.
        if (std::exchange(touchpadPressed_, false)) touchpadTimeLeft_ = 0.040;
        else touchpadTimeLeft_ = std::max(0.0, touchpadTimeLeft_ - seconds);
        if (touchpadHeld_ || touchpadTimeLeft_ > 0.0) pad.buttons |= Pad::Touchpad;
        if (keys[VK_CAPITAL]) pad.buttons |= Pad::L3 | Pad::R3;
        if (!tuningRadio || radioHoldSeconds_ >= menuHoldSeconds)
            pad.buttons |= sampleScroll(seconds);
        if (driving_) {
            pad.l2 = keys['S'] ? 255 : 0;
            pad.r2 = keys['W'] ? throttleByGear[throttleGear_ - 1] : 0;
            if (keys[VK_RBUTTON]) pad.buttons |= Pad::Up;
            if (keys['E'] || keys['G']) pad.buttons |= Pad::L3;
            if (keys[VK_LBUTTON]) pad.buttons |= Pad::R1;
            if (keys['1'] || keys['Q']) pad.buttons |= Pad::Left;
            if (keys['3']) pad.buttons |= Pad::Right;
            // Both schemes use Square/Circle for aircraft yaw and the left stick for roll.
            if (keys[VK_NUMPAD7] || keys['U']) pad.buttons |= Pad::Square;
            if (keys[VK_NUMPAD9] || keys['O']) pad.buttons |= Pad::Circle;
        } else {
            pad.l2 = keys[VK_RBUTTON] ? 255 : 0;
            pad.r2 = keys[VK_LBUTTON] ? 255 : 0;
            if (keys['Q']) pad.buttons |= Pad::R1;
            if (keys['E']) pad.buttons |= Pad::Triangle;
        }

        // The minigame requires absolute stick positions for as long as H is held.
        // With no mouse delta the session submits these axes directly.
        if (held_['H']) {
            pad.leftX = 32767;
            pad.rightX = -32767;
            if (motion) *motion = {};
            return pad;
        }
        const bool left = keys['A'] || (driving_ && (keys[VK_NUMPAD4] || keys['J']));
        const bool right = keys['D'] || (driving_ && (keys[VK_NUMPAD6] || keys['L']));
        const int x = int(right) - int(left);
        const bool forward = driving_ ? keys[VK_NUMPAD8] || keys['I'] || keys[VK_LSHIFT] : keys['W'];
        const bool classicLeanBack = controlScheme_ == ControlScheme::Classic && keys[VK_LCONTROL];
        const bool backward = driving_ ? keys[VK_NUMPAD5] || keys['K'] || classicLeanBack : keys['S'];
        const int y = int(backward) - int(forward);
        constexpr int stickMax = 32767;
        constexpr int diagonal = 23170; // 32767 / sqrt(2)
        const int walk = x && y ? diagonal : stickMax;
        pad.leftX = static_cast<int16_t>(x * walk);
        pad.leftY = static_cast<int16_t>(y * walk);

        const double rawX = std::exchange(dx_, 0.0);
        const double rawY = std::exchange(dy_, 0.0);
        if (loadout) {
            // Send the same absolute stick direction on the L1 release that selects the slot.
            pad.rightX = static_cast<int16_t>(std::lround(stickMax * loadoutX_ / loadoutRadius));
            pad.rightY = static_cast<int16_t>(std::lround(stickMax * loadoutY_ / loadoutRadius));
            if (motion) *motion = {};
            return pad;
        }
        if (motion) *motion = {rawX, rawY};
        using Mode = remoteplay::MouseLookMode;
        const auto mode = driving_ ? Mode::Vehicle : (useFreeLook ? Mode::OnFoot : Mode::Aim);
        const double perCount = useFreeLook ? degreesPerCount() : 1.0 / aimCountsPerSecond();
        const remoteplay::MouseLookDelta delta{rawX * perCount, rawY * perCount, lookCurve, startDeflection_, mode, seconds, smoothPrecision_};
        if (motion) motion->lookDelta = delta; // An idle report also identifies the active mode.
        if (!(seconds > 0.0)) return pad;
        lastLookSeconds_ = seconds;
        const double distance = std::hypot(rawX, rawY);
        if (distance > 0.0) {
            const double rate = distance * perCount / seconds;
            const double radius = stickMax * delta.stickForRate(rate);
            pad.rightX = static_cast<int16_t>(std::lround(radius * rawX / distance));
            pad.rightY = static_cast<int16_t>(std::lround(radius * rawY / distance));
            if (motion) {
                motion->saturated = rate >= delta.maxRate();
                motion->discardedCounts = std::max(0.0, distance - seconds * delta.maxRate() / perCount);
            }
        }
        return pad;
    }

private:
    bool interactSinceFeedback_ = false;
    struct SchemeBinding {
        unsigned key;
        std::uint32_t classicButton;
        std::uint32_t defaultButton;
        constexpr std::uint32_t button(ControlScheme scheme) const {
            return scheme == ControlScheme::Default ? defaultButton : classicButton;
        }
    };
    // Only action shortcuts change scheme. Menu keys and mouse side buttons
    // always send the symbol shown in a game prompt.
    static constexpr SchemeBinding onFootBindings[] = {
        {VK_SHIFT, Pad::Cross, Pad::L3}, {VK_LSHIFT, Pad::Cross, Pad::L3}, {VK_RSHIFT, Pad::Cross, Pad::L3},
        {VK_SPACE, Pad::Square, Pad::Cross}, // Jump / climb or melee block / dodge
        {VK_CONTROL, Pad::L3, Pad::Circle}, {VK_LCONTROL, Pad::L3, Pad::Circle}, {VK_RCONTROL, Pad::L3, Pad::Circle},
        {'G', Pad::Circle, Pad::Square}, {'R', Pad::Circle, Pad::Square}, // Melee / reload by context
    };
    static constexpr SchemeBinding vehicleBindings[] = {
        {VK_SPACE, Pad::Cross, Pad::Cross},
        // In Classic, only left Ctrl operates the stick. Default uses either Ctrl for Circle.
        {VK_CONTROL, 0, Pad::Circle}, {VK_LCONTROL, 0, Pad::Circle}, {VK_RCONTROL, 0, Pad::Circle},
        {'X', Pad::Square, Pad::Circle}, // Headlights / duck, bunnyhop on a bicycle
    };
    static constexpr std::span<const SchemeBinding> schemeBindings(bool driving) {
        if (driving) return vehicleBindings;
        return onFootBindings;
    }

    // The stream supplies controller inputs, so menu entry follows the game's default hold gesture.
    static constexpr double menuHoldSeconds = 0.50;
    static constexpr double loadoutRadius = 128.0;
    // R2 values for 35%, 65%, and 100% throttle.
    static constexpr std::array<uint8_t, 3> throttleByGear{89, 166, 255};
    static constexpr int fullThrottleGear = static_cast<int>(throttleByGear.size());

    bool partnerButtonDown(double seconds) {
        // Keep short Alt chords local, and give a committed hold time to reach the game.
        partnerMinLeft_ = std::max(0.0, partnerMinLeft_ - seconds);
        if (partnerSolo_ && partnerWait_ > 0.0 && !pressed_[VK_LMENU]) {
            partnerWait_ = std::max(0.0, partnerWait_ - seconds);
            if (partnerWait_ == 0.0) partnerMinLeft_ = 0.65;
        }
        return (partnerSolo_ && partnerWait_ == 0.0) || partnerMinLeft_ > 0.0;
    }

    double aimCountsPerSecond() const { return 4000.0 * 100.0 / aimSpeedPercent_; }
    double degreesPerCount() const { return 0.02 * lookSpeedPercent_ / 100.0; }

    void clearScroll() {
        scrollCount_ = 0;
        scrollRemainder_ = 0;
        scrollButton_ = 0;
        scrollTimeLeft_ = 0.0;
    }

    std::uint32_t sampleScroll(double seconds) {
        constexpr double pulseSeconds = 0.040;
        scrollTimeLeft_ = std::max(0.0, scrollTimeLeft_ - seconds);
        if (scrollTimeLeft_ > 0.0) return scrollButton_;

        // Give the game time to see both the press and the release between detents.
        if (scrollButton_) {
            scrollButton_ = 0;
            scrollTimeLeft_ = pulseSeconds;
        } else if (scrollCount_ > 0) {
            scrollButton_ = scrollQueue_.front();
            std::shift_left(scrollQueue_.begin(), scrollQueue_.begin() + scrollCount_, 1);
            --scrollCount_;
            scrollTimeLeft_ = pulseSeconds;
        }
        return scrollButton_;
    }

    void setDriving(bool driving, bool confirmedEntry = false) {
        // Carry physical movement holds into the driving mapping on automatic entry.
        // Options has the same meaning in both modes.
        const auto previousHeld = held_;
        interactSinceFeedback_ = false;
        const bool optionsPressed = confirmedEntry && pressed_[VK_ESCAPE];
        held_.reset();
        held_.set(VK_MBUTTON, previousHeld[VK_MBUTTON]);
        held_.set(VK_F6, previousHeld[VK_F6]);
        if (confirmedEntry) {
            for (const unsigned key : std::array{'W', 'A', 'S', 'D'}) {
                held_.set(key, previousHeld[key]);
            }
            held_.set(VK_ESCAPE, previousHeld[VK_ESCAPE]);
        }
        pressed_.reset();
        pressed_.set(VK_ESCAPE, optionsPressed);
        vehicleEntry_.cancel();
        partnerSolo_ = false;
        partnerMinLeft_ = 0.0;
        clearScroll();
        radioHoldSeconds_ = loadoutHoldSeconds_ = 0.0;
        loadoutX_ = loadoutY_ = 0.0;
        dx_ = dy_ = 0;
        driving_ = driving;
        throttleGear_ = fullThrottleGear;
    }

    std::bitset<256> held_, pressed_;
    double dx_ = 0;
    double dy_ = 0;
    double lastLookSeconds_ = 0.008;
    double startDeflection_ = 0.14;
    int lookSpeedPercent_ = Ps5MouseDefaults::lookSpeed;
    int aimSpeedPercent_ = Ps5MouseDefaults::aimSpeed;
    bool smoothPrecision_ = true;
    double radioHoldSeconds_ = 0.0;
    double loadoutHoldSeconds_ = 0.0;
    double loadoutX_ = 0.0, loadoutY_ = 0.0;
    std::array<Pad::Button, 8> scrollQueue_{};
    std::size_t scrollCount_ = 0;
    int scrollRemainder_ = 0;
    std::uint32_t scrollButton_ = 0;
    double scrollTimeLeft_ = 0.0;
    double touchpadTimeLeft_ = 0.0;
    bool touchpadPressed_ = false;
    bool touchpadHeld_ = false;
    bool partnerSolo_ = false;
    double partnerWait_ = 0.0;
    double partnerMinLeft_ = 0.0;
    bool driving_ = false;
    ControlScheme controlScheme_ = ControlScheme::Classic;
    int throttleGear_ = fullThrottleGear;
    Ps5VehicleEntryDetector vehicleEntry_;
};

} // namespace veyra::ui
