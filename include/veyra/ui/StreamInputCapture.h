// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <windows.h>

#include "veyra/moonlight/InputRouter.h"

namespace veyra::ui {

// Owns the Win32 mouse registration, cursor clipping and focus lifetime.
// Each stream chooses how to handle captured input and local shortcuts.
class StreamInputCapture : public QObject, public QAbstractNativeEventFilter, protected moonlight::InputSink {
    Q_OBJECT
public:
    ~StreamInputCapture() override;

    void setWindow(HWND topLevel) { window_ = topLevel; }
    bool captured() const { return captured_; }
    // Returns false when it cannot start (no window, or the window is not in the foreground).
    bool capture(bool on);
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) final;

signals:
    void capturedChanged(bool captured);
    void releaseRequested();   // release shortcut used (capture is already released)
protected:
    StreamInputCapture(moonlight::InputRouter::Hotkeys hotkeys, const char* logCategory);
    virtual bool startRawMouse(HWND window);
    virtual void stopRawMouse();
    virtual void captureStarted() {}
    virtual void captureEnded() = 0;
    virtual bool filterInput(const MSG& msg, qintptr* result) = 0;
    bool routeInput(const MSG& msg, qintptr* result);
    moonlight::Reserved takeReservedInput() { return router_.takeReserved(); }

private:
    void clipToWindow();

    moonlight::InputRouter router_;
    const char* logCategory_;
    HWND window_ = nullptr;
    bool captured_ = false;
};

} // namespace veyra::ui
