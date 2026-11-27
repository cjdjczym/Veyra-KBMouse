// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <functional>
#include <thread>
#include <windows.h>

namespace veyra::ui {

class Ps5RawMouse {
public:
    bool start(std::function<void(int, int)> move);
    void stop();
    ~Ps5RawMouse() { stop(); }

private:
    HWND window_ = nullptr;
    std::thread worker_;
};

} // namespace veyra::ui
