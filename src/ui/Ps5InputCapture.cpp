// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/ui/Ps5InputCapture.h"

#include <utility>

#include "veyra/Log.h"
#include "veyra/ui/Ps5CaptureState.h"

namespace veyra::ui {
namespace {
unsigned shortcutVirtualKey(Qt::Key key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return unsigned(key);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return VK_F1 + unsigned(key - Qt::Key_F1);
    switch (key) {
    case Qt::Key_Home: return VK_HOME;
    case Qt::Key_End: return VK_END;
    case Qt::Key_PageUp: return VK_PRIOR;
    case Qt::Key_PageDown: return VK_NEXT;
    case Qt::Key_Insert: return VK_INSERT;
    case Qt::Key_Delete: return VK_DELETE;
    case Qt::Key_Space: return VK_SPACE;
    case Qt::Key_Tab: return VK_TAB;
    case Qt::Key_Backspace: return VK_BACK;
    case Qt::Key_Return: case Qt::Key_Enter: return VK_RETURN;
    default: return 0;
    }
}

Qt::KeyboardModifiers messageModifiers(const MSG& msg) {
    // Use the state at message dequeue, even if the physical modifier is already up.
    Qt::KeyboardModifiers mods;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= Qt::ControlModifier;
    if (GetKeyState(VK_SHIFT) & 0x8000) mods |= Qt::ShiftModifier;
    if ((GetKeyState(VK_MENU) & 0x8000) || (msg.message == WM_SYSKEYDOWN && (msg.lParam & (1L << 29))))
        mods |= Qt::AltModifier;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) mods |= Qt::MetaModifier;
    return mods;
}

bool registerTouchpadThread(bool enable) {
    using RegisterThread = BOOL (WINAPI*)(BOOL);
    static const auto registerThread = [] {
        const auto user32 = GetModuleHandleW(L"user32.dll");
        auto entry = GetProcAddress(user32, "RegisterTouchpadCapableThread");
        // Some Windows 11 builds export this API only by ordinal.
        if (!entry) entry = GetProcAddress(user32, MAKEINTRESOURCEA(2688));
        return reinterpret_cast<RegisterThread>(entry);
    }();
    return registerThread && registerThread(enable ? TRUE : FALSE);
}
}

Ps5InputCapture::Ps5InputCapture(Ps5CaptureState& keyboardMouse, std::function<bool(Ps5CalibrationKey)> canCalibrate)
    : StreamInputCapture(moonlight::InputRouter::Hotkeys::Disabled, "remoteplay-input"),
      keyboardMouse_(keyboardMouse), canCalibrate_(std::move(canCalibrate)) {}

Ps5InputCapture::~Ps5InputCapture() { capture(false); }

Ps5InputCapture::Shortcut Ps5InputCapture::Shortcut::fromSequence(const QKeySequence& sequence) {
    if (sequence.count() != 1) return {};
    const auto chord = sequence[0];
    Shortcut shortcut{shortcutVirtualKey(chord.key()), chord.keyboardModifiers()};
    // The shortcut editor also accepts printable punctuation on the active layout.
    if (!shortcut.vk && chord.key() >= Qt::Key_Space && chord.key() <= 0xffff) {
        const SHORT scan = VkKeyScanW(static_cast<wchar_t>(chord.key()));
        if (scan != -1) {
            shortcut.vk = LOBYTE(scan);
            if (HIBYTE(scan) & 1) shortcut.modifiers |= Qt::ShiftModifier;
            if (HIBYTE(scan) & 2) shortcut.modifiers |= Qt::ControlModifier;
            if (HIBYTE(scan) & 4) shortcut.modifiers |= Qt::AltModifier;
        }
    }
    return shortcut;
}

void Ps5InputCapture::setLocalShortcuts(const QVariantMap& shortcuts) {
    screenshot_ = Shortcut::fromSequence(QKeySequence(shortcuts.value("screenshot").toString(), QKeySequence::PortableText));
    fullscreen_ = Shortcut::fromSequence(QKeySequence(shortcuts.value("fullscreen").toString(), QKeySequence::PortableText));
}

bool Ps5InputCapture::startRawMouse(HWND window) {
    generation_ = keyboardMouse_.begin(window);
    if (!rawMouse_.start([this](const Ps5MouseReport& report) {
        keyboardMouse_.rawMouse(report, GetForegroundWindow());
    })) {
        keyboardMouse_.end();
        return false;
    }
    return true;
}

void Ps5InputCapture::stopRawMouse() {
    keyboardMouse_.end();
    rawMouse_.stop();
}

void Ps5InputCapture::captureStarted() {
    veyra::log::info("remoteplay-input", "PS5 mouse capture rawInput=worker aimButton=raw sampleClock=session");
    touchpadRegistered_ = registerTouchpadThread(true);
    touchpadClickSeen_ = false;
    veyra::log::info("remoteplay-input", touchpadRegistered_ ? "touchpad source detection enabled"
                                                           : "touchpad source detection unavailable");
}

void Ps5InputCapture::captureEnded() {
    keys_.fill(KeyRoute::Unclaimed);
    if (touchpadRegistered_) {
        registerTouchpadThread(false);
        touchpadRegistered_ = false;
    }
}

bool Ps5InputCapture::filterInput(const MSG& msg, qintptr* result) {
    switch (msg.message) {
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: case WM_RBUTTONUP: {
        // The worker already owns hardware mouse edges. Replaying their
        // legacy messages after a busy GUI frame can briefly re-enter aim.
        INPUT_MESSAGE_SOURCE source{};
        if (GetCurrentInputMessageSource(&source) &&
            (source.deviceType == IMDT_TOUCHPAD || source.deviceType == IMDT_TOUCH ||
             source.deviceType == IMDT_PEN || source.originId == IMO_INJECTED)) break;
        if (result) *result = 0;
        return true;
    }
    case WM_POINTERDOWN: case WM_POINTERUP: case WM_POINTERUPDATE:
    case WM_POINTERENTER: case WM_POINTERLEAVE: {
        POINTER_INPUT_TYPE type{};
        if (!touchpadRegistered_ || !GetPointerType(GET_POINTERID_WPARAM(msg.wParam), &type)
            || type != PT_TOUCHPAD) break;
        // Keep Windows' conversion of two-finger pans into wheel events.
        const auto value = DefWindowProcW(msg.hwnd, msg.message, msg.wParam, msg.lParam);
        if (result) *result = value;
        return true;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP: {
        INPUT_MESSAGE_SOURCE source{};
        if (!GetCurrentInputMessageSource(&source) || source.deviceType != IMDT_TOUCHPAD) break;
        keyboardMouse_.edit([&](auto& m) { m.touchpadButton(msg.message != WM_LBUTTONUP); });
        if (msg.message != WM_LBUTTONUP && !touchpadClickSeen_) {
            touchpadClickSeen_ = true;
            veyra::log::info("remoteplay-input", "received touchpad-originated click");
        }
        if (result) *result = 0;
        return true;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP: case WM_SYSKEYUP:
        return filterKey(msg, result);
    }
    return routeInput(msg, result);
}

bool Ps5InputCapture::filterKey(const MSG& msg, qintptr* result) {
    const auto vk = msg.wParam;
    if (vk >= keys_.size()) return routeInput(msg, result);
    auto& route = keys_[vk];
    const auto consume = [result] {
        if (result) *result = 0;
        return true;
    };
    const bool down = msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN;
    if (!down) {
        switch (std::exchange(route, KeyRoute::Unclaimed)) {
        case KeyRoute::Forward: return false;
        case KeyRoute::Consume: return consume();
        case KeyRoute::Help: emit helpRequested(); return consume();
        case KeyRoute::Release: capture(false); emit releaseRequested(); return consume();
        case KeyRoute::Unclaimed: break;
        }
    } else {
        if (vk == VK_LWIN || vk == VK_RWIN) {
            capture(false);
            return false;
        }
        // Mode switching clears the old controls. Wait for a fresh physical press.
        if (msg.lParam & (1L << 30)) return consume();
        if (vk != VK_MENU && vk != VK_LMENU) keyboardMouse_.edit([](auto& m) { m.cancelPendingPartner(); });

        const auto mods = messageModifiers(msg);
        if (vk == VK_F10) {
            route = KeyRoute::Release;  // Release on key-up so repeats can't reach Qt.
            return consume();
        }
        if (vk == 'Z' && mods == (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier)) {
            capture(false);
            emit releaseRequested();
            return consume();
        }
        // F6 is reserved for the manual driving toggle. Veyra's configured
        // shortcuts take priority over help and calibration.
        if (vk != VK_F6 && screenshot_.matches(vk, mods)) {
            route = KeyRoute::Consume;
            emit screenshotRequested();
            return consume();
        }
        // The player's default F is also the game's interact/exit button.
        const bool gameInteract = vk == 'F' && mods == Qt::NoModifier;
        if ((vk != VK_F6 && !gameInteract && fullscreen_.matches(vk, mods))
            || (vk == VK_F11 && mods == Qt::NoModifier)
            || ((vk == VK_RETURN || vk == VK_TAB) && mods == Qt::AltModifier)) {
            route = KeyRoute::Forward;
            return false;  // Let Qt handle fullscreen or Windows handle Alt+Tab.
        }
        if (vk == VK_F1 && mods == Qt::NoModifier) {
            route = KeyRoute::Help;
            return consume();
        }
        if ((vk == VK_F2 && mods == Qt::NoModifier)
            || (vk == VK_F3 && (mods == Qt::NoModifier || mods == Qt::ShiftModifier))) {
            const auto calibration = vk == VK_F2 ? Ps5CalibrationKey::TurnRate
                : mods == Qt::ShiftModifier ? Ps5CalibrationKey::Stationary : Ps5CalibrationKey::LowSpeed;
            if (!canCalibrate_(calibration)) {
                route = KeyRoute::Forward;
                return false;
            }
            route = KeyRoute::Consume;
            emit calibrationRequested(calibration);
            return consume();
        }
    }
    const bool consumed = routeInput(msg, result);
    // Observe Alt while leaving it available to desktop shortcuts.
    return vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ? false : consumed;
}

void Ps5InputCapture::key(uint32_t virtualKey, uint32_t scanCode, bool extended, bool down) {
    if (virtualKey == VK_MENU) virtualKey = extended ? VK_RMENU : VK_LMENU;
    else if (virtualKey == VK_CONTROL) virtualKey = extended ? VK_RCONTROL : VK_LCONTROL;
    else if (virtualKey == VK_SHIFT)
        virtualKey = MapVirtualKeyW(scanCode, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? VK_RSHIFT : VK_LSHIFT;
    keyboardMouse_.edit([&](auto& m) { m.key(virtualKey, down); });
}
void Ps5InputCapture::mouseButton(int button, bool down) { keyboardMouse_.edit([&](auto& m) { m.mouseButton(button, down); }); }
void Ps5InputCapture::scroll(int delta, bool horizontal) { if (!horizontal) keyboardMouse_.edit([&](auto& m) { m.scroll(delta); }); }

} // namespace veyra::ui
