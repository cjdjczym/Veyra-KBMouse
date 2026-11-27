// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/ui/Ps5RawMouse.h"

#include <future>

namespace veyra::ui {
namespace {
using Move = std::function<void(int, int)>;

LRESULT CALLBACK rawMouseProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (message == WM_INPUT) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) == sizeof(input) && input.header.dwType == RIM_TYPEMOUSE) {
            const auto& mouse = input.data.mouse;
            if (!(mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (mouse.lLastX || mouse.lLastY)) {
                const auto* move = reinterpret_cast<Move*>(GetWindowLongPtrW(window, GWLP_USERDATA));
                (*move)(mouse.lLastX, mouse.lLastY);
            }
        }
    } else if (message == WM_DESTROY) {
        PostQuitMessage(0);
    }
    // DefWindowProc performs the required foreground WM_INPUT cleanup.
    return DefWindowProcW(window, message, wp, lp);
}
}

bool Ps5RawMouse::start(Move move) {
    std::promise<HWND> ready;
    auto result = ready.get_future();
    worker_ = std::thread([ready = std::move(ready), move = std::move(move)]() mutable {
        WNDCLASSW cls{};
        cls.lpfnWndProc = rawMouseProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"VeyraPs5RawMouse";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            ready.set_value(nullptr);
            return;
        }
        const auto window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0,
                                            HWND_MESSAGE, nullptr, cls.hInstance, &move);
        RAWINPUTDEVICE mouse{0x01, 0x02, RIDEV_INPUTSINK, window};
        if (!window || !RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) {
            if (window) DestroyWindow(window);
            ready.set_value(nullptr);
            return;
        }
        ready.set_value(window);
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        RAWINPUTDEVICE remove{0x01, 0x02, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&remove, 1, sizeof(remove));
    });
    window_ = result.get();
    if (!window_) worker_.join();
    return window_ != nullptr;
}

void Ps5RawMouse::stop() {
    if (window_) {
        PostMessageW(window_, WM_CLOSE, 0, 0);
        worker_.join();
        window_ = nullptr;
    }
}
} // namespace veyra::ui
