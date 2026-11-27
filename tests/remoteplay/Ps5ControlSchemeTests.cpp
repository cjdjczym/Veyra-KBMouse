// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/ui/Ps5KeyboardMouse.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using Mapper = veyra::ui::Ps5KeyboardMouse;
using Scheme = Mapper::ControlScheme;
using Pad = veyra::remoteplay::ControllerState;
constexpr double tick = .008;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void expectTap(Mapper& mapper, unsigned key, std::uint32_t expected) {
    mapper.key(key, true);
    mapper.key(key, false); // Both edges before the next controller tick.
    const auto buttons = mapper.sample(tick).buttons;
    if (buttons != expected || mapper.sample(tick).buttons != 0)
        throw std::runtime_error("VK " + std::to_string(key) + ": expected " + std::to_string(expected)
                                 + ", received " + std::to_string(buttons));
}

void checkBindings(Scheme scheme) {
    Mapper mapper;
    mapper.setControlScheme(scheme);
    const bool standard = scheme == Scheme::Default;
    const auto run = standard ? Pad::L3 : Pad::Cross;
    const auto jump = standard ? Pad::Cross : Pad::Square;
    const auto crouch = standard ? Pad::Circle : Pad::L3;
    const auto melee = standard ? Pad::Square : Pad::Circle;

    // The game interprets the same states while aiming, in melee, underwater and in freefall.
    for (bool aiming : {false, true}) {
        mapper.mouseButton(3, aiming);
        require(mapper.sample(tick).l2 == (aiming ? 255 : 0), "aim trigger");
        for (unsigned key : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT}) expectTap(mapper, key, run);
        for (unsigned key : {VK_CONTROL, VK_LCONTROL, VK_RCONTROL}) expectTap(mapper, key, crouch);
        expectTap(mapper, VK_SPACE, jump);
        expectTap(mapper, 'G', melee);
        expectTap(mapper, 'R', melee);
        expectTap(mapper, 'Q', Pad::R1);
        expectTap(mapper, 'E', Pad::Triangle);
        expectTap(mapper, VK_LEFT, Pad::Left);
    }
    mapper.mouseButton(1, true);
    auto pad = mapper.sample(tick);
    require(pad.l2 == 255 && pad.r2 == 255 && pad.buttons == 0, "aim/fire or both parachute brakes");
    mapper.reset();

    for (bool driving : {false, true}) {
        mapper.restoreDrivingMode(driving);
        expectTap(mapper, VK_RETURN, Pad::Cross);
        expectTap(mapper, 'T', Pad::Cross);
        expectTap(mapper, VK_BACK, Pad::Circle);
        expectTap(mapper, VK_CAPITAL, Pad::L3 | Pad::R3);
        for (int side : {4, 5}) {
            mapper.mouseButton(side, true);
            mapper.mouseButton(side, false);
            require(mapper.sample(tick).buttons == (side == 4 ? Pad::Circle : Pad::Square), "mouse side button");
        }
    }

    expectTap(mapper, 'X', standard ? Pad::Circle : Pad::Square); // Headlights / bicycle hop.
    expectTap(mapper, VK_SPACE, Pad::Cross); // Handbrake / bicycle sprint.
    for (unsigned key : {VK_CONTROL, VK_LCONTROL, VK_RCONTROL}) {
        const std::uint32_t button = standard ? Pad::Circle : 0;
        const int axis = !standard && key == VK_LCONTROL ? 32767 : 0;
        expectTap(mapper, key, button);
        mapper.key(key, true);
        mapper.key(VK_SPACE, true);
        for (int i = 0; i < 2; ++i) {
            pad = mapper.sample(tick);
            require(pad.buttons == (button | Pad::Cross) && pad.leftX == 0 && pad.leftY == axis,
                    "driving Ctrl and Space must hold their own buttons and axes");
        }
        mapper.key(key, false);
        pad = mapper.sample(tick);
        require(pad.buttons == Pad::Cross && pad.leftY == 0, "releasing Ctrl interrupted the handbrake");
        mapper.key(VK_SPACE, false);
        require(mapper.sample(tick).buttons == 0, "handbrake stuck after release");
    }
    for (unsigned key : std::array<unsigned, 2>{'K', VK_NUMPAD5}) {
        mapper.key(key, true);
        pad = mapper.sample(tick);
        require(pad.buttons == 0 && pad.leftY == 32767, "driving lean back must stay available");
        mapper.key(key, false);
    }
    expectTap(mapper, 'E', Pad::L3);
    expectTap(mapper, 'G', Pad::L3);
    expectTap(mapper, 'U', Pad::Square);
    expectTap(mapper, VK_NUMPAD7, Pad::Square);
    expectTap(mapper, 'O', Pad::Circle);
    expectTap(mapper, VK_NUMPAD9, Pad::Circle);
    mapper.key('W', true);
    mapper.key('S', true);
    mapper.mouseButton(1, true);
    pad = mapper.sample(tick);
    require(pad.r2 == 255 && pad.l2 == 255 && pad.buttons == Pad::R1, "vehicle throttle/brake/fire");
    mapper.reset();
    mapper.key(VK_F6, true);
    require(!mapper.driving(), "manual switch back to foot");
    expectTap(mapper, VK_SPACE, jump);
}

void checkMouseGain() {
    for (bool aiming : {false, true}) {
        Mapper mapper;
        mapper.mouseButton(3, aiming);
        const auto travel = [&] {
            Mapper::MouseMotion motion;
            mapper.mouseMove(1, 0);
            mapper.sample(tick, &motion);
            return motion.lookDelta.value().xTravel;
        };
        const auto set = [&](int value) {
            if (aiming) mapper.setAimSpeedPercent(value);
            else mapper.setLookSpeedPercent(value);
        };
        const double defaultTravel = travel();
        set(500);
        require(travel() == defaultTravel, "new profiles must start at 500 percent");
        set(300);
        require(std::abs(travel() / defaultTravel - .6) < 1e-9, "legacy gain changed");
        set(1000);
        require(travel() == 2 * defaultTravel, "gain stopped below 1000 percent");
        set(1001);
        require(travel() == 2 * defaultTravel, "upper gain bound ignored");
        set(0);
        require(std::abs(travel() / defaultTravel - .1) < 1e-9, "lower gain bound ignored");
    }
}

void checkChangingScheme() {
    Mapper mapper;
    expectTap(mapper, VK_SPACE, Pad::Square); // Existing profiles without a scheme.
    mapper.key('W', true);
    mapper.key(VK_SPACE, true);
    mapper.key('R', true);
    mapper.key('R', false);
    mapper.setControlScheme(Scheme::Default);
    auto pad = mapper.sample(tick);
    require(pad.buttons == 0 && pad.leftY < 0, "scheme change replayed a held or queued action");
    mapper.key(VK_SPACE, false);
    mapper.key(VK_SPACE, true);
    mapper.setControlScheme(Scheme::Default);
    require(mapper.sample(tick).buttons == Pad::Cross, "reapplying scheme dropped a held key");

    mapper.reset(); // Focus loss or F10.
    pad = mapper.sample(tick);
    require(pad.leftY == 0 && pad.buttons == 0, "capture release did not neutralize input");
    expectTap(mapper, VK_SPACE, Pad::Cross);
    mapper.restoreDrivingMode(true);
    mapper.key('B', true); // Select the lowest throttle gear.
    mapper.key('W', true);
    mapper.key('X', true);
    mapper.key(VK_LCONTROL, true);
    mapper.key(VK_SPACE, true);
    mapper.setControlScheme(Scheme::Classic);
    pad = mapper.sample(tick);
    require(mapper.driving() && pad.r2 == 89 && pad.buttons == Pad::Cross && pad.leftY == 0,
            "vehicle scheme change must clear remapped keys and preserve the handbrake and throttle");
    mapper.key('X', false);
    mapper.key(VK_SPACE, false);
    expectTap(mapper, 'X', Pad::Square);
    mapper.key(VK_LCONTROL, false);
    mapper.key(VK_LCONTROL, true);
    require(mapper.sample(tick).leftY == 32767, "classic left Ctrl did not lean back");
    mapper.setControlScheme(Scheme::Default);
    pad = mapper.sample(tick);
    require(pad.buttons == 0 && pad.leftY == 0, "held classic lean became Circle on switching to Default");
}

void checkVehicleEntryAndExit() {
    Mapper mapper;
    mapper.setControlScheme(Scheme::Default);
    veyra::remoteplay::ControllerFeedback feedback;
    feedback.triggers = true;
    feedback.leftTrigger[0] = feedback.rightTrigger[0] = 0x05;
    mapper.updateVehicleFeedback(feedback, 0, true);
    mapper.key('E', true);
    mapper.key('W', true);
    mapper.updateVehicleFeedback({}, 1, true);
    mapper.sample(tick);
    feedback.leftTrigger = feedback.rightTrigger = {0x21, 0xff, 0x03};
    require(mapper.updateVehicleFeedback(feedback, 2, true), "trigger feedback did not select vehicle controls");
    require(mapper.sample(tick).r2 == 255, "automatic entry lost held throttle");
    expectTap(mapper, VK_LCONTROL, Pad::Circle);
    expectTap(mapper, VK_SPACE, Pad::Cross);
    expectTap(mapper, 'X', Pad::Circle);
    expectTap(mapper, 'F', Pad::Triangle);
    require(!mapper.driving(), "exit did not restore foot controls");
    expectTap(mapper, VK_SPACE, Pad::Cross);
}
}

int main() {
    try {
        checkBindings(Scheme::Classic);
        checkBindings(Scheme::Default);
        checkChangingScheme();
        checkMouseGain();
        checkVehicleEntryAndExit();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "PS5 Classic and Default control schemes passed\n";
}
