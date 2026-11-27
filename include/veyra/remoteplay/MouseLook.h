// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "veyra/remoteplay/Types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <utility>

namespace veyra::remoteplay {

struct MouseLookCurve {
    // GTA free look at sensitivity/acceleration 14. Full stick was measured
    // at 360 / 1.293 deg/s; intermediate rates are estimates until calibrated.
    std::array<double, 3> rates{42.0, 90.0, 278.0};
    static constexpr std::array<double, 3> stick{0.40, 0.70, 1.0};
    static constexpr std::array<double, 5> lowStick{.10, .15, .20, .25, .30};
    std::optional<std::array<double, 5>> lowRates;

    bool valid() const {
        if (!(rates[0] >= 4 && rates[0] < rates[1] && rates[1] < rates[2] && rates[2] <= 1200)) return false;
        if (lowRates) {
            double previous = 0;
            for (double r : *lowRates) {
                if (!(r >= 0 && r < rates[0]) || (previous > 0 && r <= previous)) return false;
                previous = r;
            }
        }
        return true;
    }

    double deflection(double rate, double startDeflection) const {
        if (rate <= 0.0) return 0.0;
        if (lowRates) return measuredDeflection(rate, startDeflection);
        double previousStick = startDeflection, lowRate = 0;
        for (std::size_t i = 0; i < rates.size(); ++i) {
            if (rate <= rates[i])
                return std::lerp(previousStick, stick[i], (rate - lowRate) / (rates[i] - lowRate));
            previousStick = stick[i];
            lowRate = rates[i];
        }
        return 1.0;
    }

    // Express the measured low-speed shape on a 0–1 scale, excluding the
    // stationary stick floor before borrowing it for a different camera mode.
    double lowSpeedShape(double fraction) const {
        if (!lowRates || fraction <= 0.0 || fraction >= 1.0) return fraction;
        double stationaryStick = 0.0;
        for (std::size_t i = 0; i < lowStick.size() && (*lowRates)[i] == 0.0; ++i)
            stationaryStick = lowStick[i];
        const double measured = measuredDeflection(fraction * rates.front(), 0.0);
        return std::clamp((measured - stationaryStick) / (stick.front() - stationaryStick), 0.0, 1.0);
    }

private:
    double measuredDeflection(double rate, double start) const {
        // Measured stationary points form one dead zone. A positive rate
        // starts at its outer edge; exact zero always returns a neutral stick.
        std::array<double, 9> x{}, y{};
        std::size_t count = 1;
        for (std::size_t i = 0; i < lowStick.size(); ++i) {
            if ((*lowRates)[i] == 0) y[0] = lowStick[i];
            else { x[count] = (*lowRates)[i]; y[count++] = lowStick[i]; }
        }
        for (std::size_t i = 0; i < stick.size(); ++i) {
            x[count] = rates[i]; y[count++] = stick[i];
        }
        y[0] = std::clamp(start, y[0], y[1]);
        // Preserve all measured low-speed anchors and the old fast-turn
        // segment above 70%. Shared tangents avoid abrupt changes in gain.
        const auto slope = [&](std::size_t i) { return (y[i+1]-y[i]) / (x[i+1]-x[i]); };
        const auto tangent = [&](std::size_t i) {
            if (i == 0) return slope(0);
            const double left = slope(i-1), right = slope(i);
            if (i == count-2) return std::min(right, 3*left);
            if (left == 0 || right == 0) return 0.0;
            const double h0 = x[i]-x[i-1], h1 = x[i+1]-x[i];
            return 3*(h0+h1) / ((2*h1+h0)/left + (h1+2*h0)/right);
        };
        if (rate >= rates[1])
            return std::lerp(stick[1], stick[2], std::min(1.0, (rate-rates[1])/(rates[2]-rates[1])));
        std::size_t i = 0;
        while (x[i+1] < rate) ++i;
        const double width = x[i+1]-x[i], t = (rate-x[i])/width, u = 1-t;
        return u*u*((1+2*t)*y[i] + t*width*tangent(i))
             + t*t*((1+2*u)*y[i+1] - u*width*tangent(i+1));
    }
};

enum class MouseLookMode { OnFoot, Vehicle, Aim };

struct MouseLookDelta {
    // Travel in model degrees for free look and full-stick seconds for aim.
    double xTravel = 0, yTravel = 0;
    MouseLookCurve curve;
    double startDeflection = 0;
    MouseLookMode mode = MouseLookMode::OnFoot;
    double inputSeconds = .008;
    bool smoothPrecision = true;
    bool sampledOnSender = false;
    double maxRate() const { return mode == MouseLookMode::Aim ? 1.0 : curve.rates.back(); }

    double stickForRate(double rate) const {
        if (rate <= 0.0) return 0.0;
        if (mode == MouseLookMode::Aim) {
            const bool precision = smoothPrecision && startDeflection == 0.0;
            const double normalized = precision ? aimPrecisionRate(rate) : std::min(rate, 1.0);
            return std::lerp(startDeflection, 1.0, fineStick(normalized, precision ? 9.0 : 6.0));
        }
        const double stick = curve.deflection(rate, startDeflection);
        // Until F3 supplies low-speed measurements, the line below the 40% anchor
        // under-drives free look. Leave measured curves and manual offsets alone.
        if (smoothPrecision && !curve.lowRates && startDeflection == 0.0)
            return fineStick(stick, 6.0);
        return stick;
    }

private:
    double aimPrecisionRate(double rate) const {
        constexpr double knee = MouseLookCurve::stick.front();
        if (!curve.lowRates || rate >= knee) return std::min(rate, 1.0);
        const double fraction = rate / knee;
        const double rise = std::max(0.0, curve.lowSpeedShape(fraction) - fraction);
        // ADS still uses its own scale. Borrow a small part of the measured
        // free-look shape only at low speeds, tapering back to the ADS knee.
        const double taper = 1.0 - fraction;
        return rate + knee * 0.18 * taper * taper * rise;
    }

    static double fineStick(double value, double gain) {
        constexpr double knee = MouseLookCurve::stick.front();
        if (value >= knee) return value;
        const double t = value / knee;
        // Continuous from zero; rejoins the original response with unit slope.
        return knee - (knee - value) / (1.0 + gain * t * (1.0 - t));
    }
};

// The session owner submits controller state every 4 ms. A free-look sample
// spans two of those ticks, including isolated one-count mouse reports.
class MouseLookSender {
public:
    static constexpr HostTime tick = 40'000; // 100 ns units
    struct Output {
        std::int16_t x = 0, y = 0;
        double requestedTravel = 0, rate = 0;
    };

    MouseLookMode mode() const { return pending_.mode; }

    void add(const MouseLookDelta& input, HostTime now) {
        if (input.mode != pending_.mode || (lastInput_ && now - lastInput_ > 1'000'000))
            *this = {};
        pending_.curve = input.curve;
        pending_.startDeflection = input.startDeflection;
        pending_.mode = input.mode;
        pending_.smoothPrecision = input.smoothPrecision && input.startDeflection == 0.0;
        if (!pending_.smoothPrecision) precision_ = {};
        if (input.xTravel == 0 && input.yTravel == 0) return;
        if (pendingSince_ && now - pendingSince_ > 1'000'000) {
            pending_.xTravel = pending_.yTravel = 0;
            requestedX_ = requestedY_ = 0;
            pendingSince_ = 0;
        }
        if (!pendingSince_) pendingSince_ = now;
        // Opposite raw reports in this window add algebraically. Give a fresh
        // reversal priority over the remainder of an already playing window.
        const double alongPrevious = input.xTravel * unitX_ + input.yTravel * unitY_;
        if (alongPrevious < 0 || (alongPrevious == 0 && precision_.hasDeferred())) {
            releaseAt_ = 0;
            overflow_ = 0;
            precision_ = {};
        }
        // Clip only the travel that was impossible during this producer sample.
        // A 12 ms sample can legitimately contain more than 8 ms of travel.
        const double length = std::hypot(input.xTravel, input.yTravel);
        double producerSeconds = std::clamp(input.inputSeconds, 0.0, .024);
        playTicks_ = 2;
        if (input.sampledOnSender && lastInput_) {
            // A 125 Hz (or slower) mouse can leave several real sender ticks
            // empty. Play measured travel over its report interval. A pause
            // exceeding 20 ms starts a new stroke on the normal short window.
            const auto gap = now - lastInput_;
            const auto ticks = std::lround(double(gap) / tick);
            if (gap > 0 && ticks <= 5) {
                producerSeconds = std::max(producerSeconds, double(gap) / 1e7);
                playTicks_ = std::clamp<long>(ticks, 2, 5);
            }
        }
        const double limit = input.maxRate() * producerSeconds;
        const double scale = std::min(1.0, limit / length);
        producerSeconds_ += producerSeconds;
        pending_.xTravel += input.xTravel * scale;
        pending_.yTravel += input.yTravel * scale;
        requestedX_ += input.xTravel;
        requestedY_ += input.yTravel;
        lastInput_ = now;
    }

    Output sample(HostTime now) {
        Output out;
        if (lastInput_ && now - lastInput_ > 1'000'000) { *this = {}; return out; }
        // A consistently offset sender still holds commands for full 4 ms
        // ticks. Predict that offset only while consecutive ticks agree.
        constexpr HostTime phaseTolerance = 2'500; // 0.25 ms
        const HostTime interval = now - std::exchange(lastSample_, now);
        const HostTime phase = std::abs(interval - tick) <= phaseTolerance ? now % tick : 0;
        if (now >= releaseAt_) {
            const double elapsed = std::exchange(producerSeconds_, 0.0);
            if (playTicks_ > 2) {
                // The longer window already spreads sparse travel. Preserve
                // outstanding precision travel without adding another tail.
                pending_.xTravel += precision_.next.x + precision_.following.x;
                pending_.yTravel += precision_.next.y + precision_.following.y;
                precision_ = {};
            } else if (pending_.smoothPrecision)
                precision_.distribute(pending_.xTravel, pending_.yTravel, elapsed, pending_.maxRate(), now,
                                      pending_.mode != MouseLookMode::Aim, lastInput_);
            // Account for how long the last state was actually held. Recover
            // capped travel within the existing tail budget. A late release
            // can overrun, so debit only fresh travel in the same direction.
            // Never synthesize a reverse move after the mouse stops.
            const double unserved = remaining_ - rate_ * double(now - lastSend_) / 1e7;
            const double continuing = std::max(0.0, pending_.xTravel * unitX_ + pending_.yTravel * unitY_);
            const double adjustment = std::clamp(unserved, -continuing, overflow_);
            pending_.xTravel += unitX_ * adjustment;
            pending_.yTravel += unitY_ * adjustment;
            overflow_ = 0;
            out.requestedTravel = std::hypot(requestedX_, requestedY_);
            requestedX_ = requestedY_ = 0;
            const double length = std::hypot(pending_.xTravel, pending_.yTravel);
            pendingSince_ = 0;
            if (length < 1e-10) { unitX_ = unitY_ = rate_ = 0; return out; }
            unitX_ = pending_.xTravel / length;
            unitY_ = pending_.yTravel / length;
            pending_.xTravel = pending_.yTravel = 0;
            // Both the deadline and rate use the session owner's 4 ms grid.
            // A late first send has less time before the planned release.
            releaseAt_ = (now / tick + playTicks_) * tick;
            remaining_ = length;
            const double windowCapacity = pending_.maxRate() * double(releaseAt_ + phase - now) / 1e7;
            const double tailCapacity = pending_.maxRate() * (2 * tick / 1e7);
            overflow_ = pending_.mode == MouseLookMode::Aim ? 0.0 : std::clamp(length - windowCapacity, 0.0, tailCapacity);
        } else {
            remaining_ = std::max(0.0, remaining_ - rate_ * double(now - lastSend_) / 1e7);
        }
        // Use the time left until the scheduled release. At the intermediate
        // send, account for the time the previous command actually held.
        const double seconds = double(releaseAt_ + phase - now) / 1e7;
        rate_ = std::min(remaining_ / seconds, pending_.maxRate());
        lastSend_ = now;
        const double radius = 32767 * pending_.stickForRate(rate_);
        out.x = static_cast<std::int16_t>(std::lround(radius * unitX_));
        out.y = static_cast<std::int16_t>(std::lround(radius * unitY_));
        out.rate = rate_;
        return out;
    }
private:
    struct PrecisionTravel {
        struct Delta { double x = 0.0, y = 0.0; };
        Delta next, following, previous;
        HostTime lastMotion = 0;
        double previousSpeed = 0.0;
        double previousProducerSpeed = 0.0;
        double previousShare = 0.0;
        HostTime irregularUntil = 0;
        double timedMix = 0.0;
        double streamSpeed = 0.0;

        bool hasDeferred() const { return next.x || next.y || following.x || following.y; }

        static double smoothStep(double value, double low, double high) {
            const double t = std::clamp((value - low) / (high - low), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        void distribute(double& x, double& y, double elapsed, double maxRate, HostTime now, bool freeLook,
                        HostTime lastReport) {
            const bool moving = x != 0.0 || y != 0.0;
            if (lastMotion && (now-lastMotion > 8*tick || (moving && x*previous.x + y*previous.y <= 0.0)))
                *this = {};
            double share = 0.0;
            double secondShare = 0.0, thirdShare = 0.0;
            if (moving) {
                // Sparse counts can arrive in a single short UI callback. Classify
                // their speed over at least the window that will actually play them.
                constexpr double windowSeconds = 2.0 * tick / 1e7;
                const double travel = std::hypot(x, y);
                const double speed = travel / (std::max(windowSeconds, elapsed) * maxRate);
                // A steady stream of equal batches already plays evenly.
                const bool uneven = hasDeferred() || now-lastMotion >= 3*tick
                    || std::hypot(x-previous.x, y-previous.y) > .20 * travel;
                // Split uneven fine motion equally across three 8 ms windows.
                // Fade the delayed portion to zero between 16% and 30% of full speed.
                // A short final batch from a fast swipe should stop on the original schedule.
                if (lastMotion && uneven && previousSpeed < .30)
                    share = std::clamp((.30-speed)/.14, 0.0, 1.0) / 3.0;
                const double producerSpeed = travel / (std::max(.001, elapsed) * maxRate);
                if (freeLook && lastMotion) {
                    // Variable producer intervals can make steady motion cross the fine-motion
                    // threshold in adjacent windows. Change the delayed fraction gradually.
                    const double peak = std::max(speed, previousSpeed);
                    const double desired = uneven ? (1.0 - smoothStep(peak, .25, .65)) / 3.0 : 0.0;
                    const double gradual = std::clamp(desired, previousShare - .06, previousShare + .045);
                    // A short batch at the end of a fast swipe still has a high producer speed.
                    const double weight = smoothStep(peak, .13, .20)
                        * (1.0 - smoothStep(std::max(producerSpeed, previousProducerSpeed), .45, .55));
                    share = std::lerp(share, gradual, weight);
                }
                secondShare = thirdShare = share;
                if (lastMotion && elapsed > 0.0) {
                    if (std::abs(elapsed - windowSeconds) > .002)
                        irregularUntil = now + 16*tick;
                    const double span = double(now - lastMotion) / 1e7;
                    streamSpeed += (travel / maxRate - streamSpeed * span) / (.024 + span);
                    timedMix = std::clamp(now < irregularUntil ? timedMix + .18 : timedMix - .18, 0.0, 1.0);
                    // Keep more of the current batch early when the player is aiming.
                    const double blend = (freeLook ? .50 : .35) * timedMix * smoothStep(streamSpeed, .045, .10)
                        * (1.0 - smoothStep(std::max(producerSpeed, previousProducerSpeed), .40, .55));
                    // Fit the measured interval into the three existing output windows.
                    // Aim biases the interval 2 ms earlier to keep micro-corrections prompt.
                    const double alignment = 3 * windowSeconds - (freeLook ? 0.0 : .002);
                    const double end = double(lastReport - now) / 1e7 + alignment;
                    const double afterFirst = std::clamp((end - windowSeconds) / elapsed, 0.0, 1.0);
                    const double afterSecond = std::clamp((end - 2*windowSeconds) / elapsed, 0.0, 1.0);
                    secondShare = std::lerp(share, afterFirst - afterSecond, blend);
                    thirdShare = std::lerp(share, afterSecond, blend);
                    if (!freeLook && thirdShare > share) {
                        // Additional aim smoothing may defer travel by one window.
                        // Keep the last window's share within the original budget.
                        secondShare += thirdShare - share;
                        thirdShare = share;
                    }
                }
                previous = {x,y};
                previousSpeed = speed;
                previousShare = share;
                previousProducerSpeed = producerSpeed;
                lastMotion = now;
            }
            const Delta second{x*secondShare, y*secondShare};
            const Delta third{x*thirdShare, y*thirdShare};
            x += next.x - (second.x + third.x);
            y += next.y - (second.y + third.y);
            next = {following.x + second.x, following.y + second.y};
            following = third;
        }
    } precision_;
    double producerSeconds_ = 0;
    long playTicks_ = 2;
    MouseLookDelta pending_;
    HostTime releaseAt_ = 0, lastSample_ = 0, lastSend_ = 0, lastInput_ = 0, pendingSince_ = 0;
    double remaining_ = 0, rate_ = 0, unitX_ = 0, unitY_ = 0;
    double requestedX_ = 0, requestedY_ = 0, overflow_ = 0;
};

} // namespace veyra::remoteplay
