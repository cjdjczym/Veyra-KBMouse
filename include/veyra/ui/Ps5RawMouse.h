// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <functional>
#include <thread>
#include <windows.h>

namespace veyra::ui {

struct Ps5MouseReport {
    int dx = 0, dy = 0;
    bool aimDown = false, aimUp = false;

    static Ps5MouseReport decode(const RAWMOUSE& mouse, bool swapped) {
        const bool relative = !(mouse.usFlags & MOUSE_MOVE_ABSOLUTE);
        return {relative ? int(mouse.lLastX) : 0, relative ? int(mouse.lLastY) : 0,
                (mouse.usButtonFlags & (swapped ? RI_MOUSE_LEFT_BUTTON_DOWN : RI_MOUSE_RIGHT_BUTTON_DOWN)) != 0,
                (mouse.usButtonFlags & (swapped ? RI_MOUSE_LEFT_BUTTON_UP : RI_MOUSE_RIGHT_BUTTON_UP)) != 0};
    }
};

class Ps5RawMouse {
public:
    using Handler = std::function<void(const Ps5MouseReport&)>;
    bool start(Handler handle);
    void stop();
    ~Ps5RawMouse() { stop(); }

private:
    HWND window_ = nullptr;
    std::thread worker_;
};

} // namespace veyra::ui
