// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/ui/StreamInputCapture.h"

#include <QCoreApplication>
#include <QGuiApplication>

#include "veyra/Log.h"

namespace veyra::ui {

StreamInputCapture::StreamInputCapture(moonlight::InputRouter::Hotkeys hotkeys, const char* logCategory)
    : router_(*this, hotkeys), logCategory_(logCategory) {
    QCoreApplication::instance()->installNativeEventFilter(this);
    // Focus lost (Alt+Tab, another window on top): give the keyboard and mouse back at once.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive && captured_) capture(false);
    });
}

StreamInputCapture::~StreamInputCapture() {
    if (auto* app = QCoreApplication::instance()) app->removeNativeEventFilter(this);
}

bool StreamInputCapture::startRawMouse(HWND window) {
    RAWINPUTDEVICE device{0x01, 0x02, 0, window};
    return RegisterRawInputDevices(&device, 1, sizeof(device)) != FALSE;
}

void StreamInputCapture::stopRawMouse() {
    RAWINPUTDEVICE device{0x01, 0x02, RIDEV_REMOVE, nullptr};
    RegisterRawInputDevices(&device, 1, sizeof(device));
}

bool StreamInputCapture::capture(bool on) {
    if (on == captured_) return true;
    if (on) {
        if (!window_ || GetForegroundWindow() != window_) return false;
        if (!startRawMouse(window_)) {
            veyra::log::warn(logCategory_,
                             "RegisterRawInputDevices failed; mouse capture not started");
            return false;
        }
        captured_ = true;
        router_.reset();
        captureStarted();
        clipToWindow();
        SetCursor(nullptr);
    } else {
        captured_ = false;
        stopRawMouse();
        ClipCursor(nullptr);
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        router_.reset();
        captureEnded();
    }
    emit capturedChanged(captured_);
    return true;
}

void StreamInputCapture::clipToWindow() {
    RECT client{};
    if (!window_ || !GetClientRect(window_, &client)) return;
    POINT topLeft{client.left, client.top}, bottomRight{client.right, client.bottom};
    ClientToScreen(window_, &topLeft);
    ClientToScreen(window_, &bottomRight);
    const RECT screen{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
    ClipCursor(&screen);
}

bool StreamInputCapture::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) {
    if (!captured_ || eventType != "windows_generic_MSG") return false;
    const MSG* msg = static_cast<const MSG*>(message);
    if (!msg->hwnd || GetAncestor(msg->hwnd, GA_ROOT) != window_) return false;

    switch (msg->message) {
    case WM_INPUT: {
        alignas(8) BYTE buffer[128];
        UINT size = sizeof(buffer);
        const UINT got = GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam), RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER));
        if (got != UINT(-1)) {
            const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer);
            if (raw->header.dwType == RIM_TYPEMOUSE && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
                router_.rawMouse(raw->data.mouse.lLastX, raw->data.mouse.lLastY);
        }
        if (GET_RAWINPUT_CODE_WPARAM(msg->wParam) == RIM_INPUT)
            DefWindowProcW(msg->hwnd, msg->message, msg->wParam, msg->lParam);
        if (result) *result = 0;
        return true;
    }
    case WM_SETCURSOR:
        SetCursor(nullptr);
        if (result) *result = TRUE;
        return true;
    case WM_SIZE: case WM_MOVE:
        clipToWindow();
        return false;   // the UI still needs the resize
    case WM_ACTIVATE:
        if (LOWORD(msg->wParam) == WA_INACTIVE) capture(false);
        return false;
    case WM_KILLFOCUS:
        capture(false);
        return false;
    default: return filterInput(*msg, result);
    }
}

bool StreamInputCapture::routeInput(const MSG& msg, qintptr* result) {
    const bool consumed = router_.message(msg.message, msg.wParam, msg.lParam);
    if (consumed && result) *result = 0;
    return consumed;
}

} // namespace veyra::ui
