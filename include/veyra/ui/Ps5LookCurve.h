// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "veyra/remoteplay/MouseLook.h"

namespace veyra::ui {

using Ps5LookCurve = remoteplay::MouseLookCurve;

struct Ps5MouseDefaults {
    static constexpr int minSpeed = 50;
    static constexpr int maxSpeed = 1000;
    static constexpr int lookSpeed = 500;
    static constexpr int aimSpeed = 500;
    static constexpr int startPercent = 0;
    static constexpr bool precisionSmoothing = true;
    static constexpr Ps5LookCurve lookCurve{
        .rates = {15.469432896879827, 85.41923749784294, 288.17802484342417},
        .lowRates = std::array{0.0, 0.7071821490118161, 1.6720691769127107,
                               3.6017795650995876, 5.99843880221432},
    };
};

// Mark the same landmark on two successive passes. Measuring a complete
// revolution excludes spin-up and cancels a constant stream/display delay.
struct Ps5LookCalibration {
    int step = -1;
    bool timing = false;
    double since = 0;
    Ps5LookCurve measured;
    enum class Result { Started, Wait, FirstPass, Next, Complete, Invalid };

    bool active() const { return step >= 0; }
    bool expired(double now) const { return active() && now - since >= 90; }

    Result mark(double now) {
        if (!active()) {
            step = 0;
            timing = false;
            since = now;
            return Result::Started;
        }
        const double interval = now - since;
        if (expired(now)) { step = -1; return Result::Invalid; }
        if (interval < (timing ? 0.30 : 0.60)) return Result::Wait;
        since = now;
        if (!timing) {
            timing = true;
            return Result::FirstPass;
        }
        const double rate = 360.0 / interval;
        if (rate < 4 || rate > 1200 || (step > 0 && rate <= measured.rates[step - 1])) {
            step = -1;
            return Result::Invalid;
        }
        measured.rates[step++] = rate;
        timing = false;
        if (step < int(measured.rates.size())) return Result::Next;
        step = -1;
        return Result::Complete;
    }
};

// Compare times between the same two landmarks at steady rightward speed.
// The first pass at 40% establishes their angular separation. The player
// can freely reposition before every pass and explicitly mark a stationary
// stick. Incomplete or inconsistent readings never replace a saved curve.
struct Ps5LowLookCalibration {
    enum class Phase { Off, Position, FirstMark, SecondMark };
    enum class Result { Advanced, Wait, Retry, Complete };
    Phase phase = Phase::Off;
    int step = 0;
    double since = 0, arcDegrees = 0;
    Ps5LookCurve measured;

    bool active() const { return phase != Phase::Off; }
    bool turning() const { return phase == Phase::FirstMark || phase == Phase::SecondMark; }
    bool expired(double now) const { return active() && now - since >= 180; }
    double stick() const { return step == 0 ? .40 : Ps5LookCurve::lowStick[step-1]; }

    void begin(const Ps5LookCurve& curve, double now) {
        *this = {};
        measured = curve;
        measured.lowRates.emplace();
        phase = Phase::Position;
        since = now;
    }
    Result mark(double now, bool stationary) {
        if (!active() || expired(now)) return Result::Wait;
        const double elapsed = now - since;
        if (stationary) {
            if (!step || phase != Phase::FirstMark || elapsed < 2.0) return Result::Wait;
        } else if (phase == Phase::Position || phase == Phase::FirstMark) {
            if (phase == Phase::FirstMark && elapsed < .30) return Result::Wait;
            phase = phase == Phase::Position ? Phase::FirstMark : Phase::SecondMark;
            since = now;
            return Result::Advanced;
        }
        phase = Phase::Position;
        since = now;
        if (!stationary && elapsed < .30) return Result::Retry;
        if (step == 0) arcDegrees = measured.rates[0] * elapsed;
        else {
            const double rate = stationary ? 0 : arcDegrees / elapsed;
            const double previous = step == 1 ? 0 : (*measured.lowRates)[step-2];
            if (!(rate >= 0 && rate < measured.rates[0]) || (previous > 0 && rate <= previous))
                return Result::Retry;
            (*measured.lowRates)[step-1] = rate;
        }
        if (++step <= int(Ps5LookCurve::lowStick.size())) return Result::Advanced;
        phase = Phase::Off;
        return Result::Complete;
    }
};

} // namespace veyra::ui
