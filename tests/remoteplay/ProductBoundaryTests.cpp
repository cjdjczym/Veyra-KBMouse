#include "veyra/source/RemotePlaySessionSource.h"
#include "veyra/remoteplay/ControllerInput.h"
#include "veyra/ui/Ps5KeyboardMouse.h"
#include "veyra/ui/Ps5CaptureState.h"
#include "veyra/ui/Ps5RawMouse.h"
#include "veyra/ui/Ps5VehicleEntryDetector.h"
#include "veyra/remoteplay/Discovery.h"
#include <string_view>
#include <SDL3/SDL.h>
#include <cmath>
#include <iostream>
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}
#include <stdexcept>
#include <algorithm>
#include <vector>
namespace veyra::source {
struct RemotePlaySessionSourceTestAccess {
static bool slowConsumer(){
    RemotePlaySessionSource s;s.started_=true;
    const auto base=remoteplay::monotonic100ns();
    unsigned neutral=0,lagged=0;size_t highWater=0;
    // UI at 125 Hz; decoder/controller owner at 62.5 Hz, matching the field
    // backlog. No real device, console, sleeping or altered expiry threshold.
    for(int tick=0;tick<625;++tick){
        const auto now=base+tick*80000LL;
        remoteplay::ControllerState held;held.inputActive=true;held.r2=255;held.rightX=int16_t(tick%100);
        s.controller(held);s.controllerStamp_=now;s.pendingControllers_.back().timestamp=now;
        highWater=std::max(highWater,s.pendingControllers_.size());
        if(tick%2==0){const auto out=s.takeControllerLocked(now);if(!out.inputActive||out.r2!=255)++neutral;if(out.rightX!=held.rightX)++lagged;}
    }
    std::cout<<"HELD_RT_SLOW_CONSUMER neutral="<<neutral<<" lagged="<<lagged<<" highWater="<<highWater<<"\n";
    // A stale edge before a fresh held state must not synthesize a release.
    s.pendingControllers_.clear();
    remoteplay::ControllerState old;old.inputActive=true;old.buttons=remoteplay::ControllerState::Cross;
    auto current=old;current.buttons=0;current.r2=255;
    auto pressed=current;
    pressed.buttons=remoteplay::ControllerState::Circle;
    pressed.touches[0].id=2;
    s.pendingControllers_.push_back({base,old});
    s.pendingControllers_.push_back({base+1100000,pressed});
    s.pendingControllers_.push_back({base+1200000,current});
    s.controllerStamp_=base+1200000;
    const bool fresh=s.takeControllerLocked(base+1200000)==pressed
                     &&s.takeControllerLocked(base+1200000)==current;
    const bool stale=s.takeControllerLocked(base+2300001)==remoteplay::ControllerState{};
    s.controller(current);s.controller({});
    const bool focus=s.takeControllerLocked(remoteplay::monotonic100ns())==remoteplay::ControllerState{};
    // Coalescing preserves every sensor sample up to the existing bound.
    for(unsigned i=1;i<=20;++i){
        auto motion=current;motion.motionValid=true;motion.motionSampleCount=1;
        motion.motionTimestampUs=i;motion.motionSamples[0].timestampUs=i;
        s.controller(motion);
    }
    const auto sensor=s.pendingControllers_.back().state;
    const bool ordered=sensor.motionSampleCount==16&&sensor.motionSamples[0].timestampUs==5&&sensor.motionSamples[15].timestampUs==20;
    s.pendingControllers_.clear();auto released=current;released.r2=0;
    s.controller(released);s.controller(current);s.controller(released);
    const auto tapTime=remoteplay::monotonic100ns();
    const auto beforeTap=s.takeControllerLocked(tapTime),duringTap=s.takeControllerLocked(tapTime),afterTap=s.takeControllerLocked(tapTime);
    const bool triggerEdges=beforeTap.r2==0&&duringTap.r2==255&&afterTap.r2==0;
    s.pendingControllers_.clear();
    for(int i=0;i<40;++i){auto edge=current;edge.buttons=(i%2)?remoteplay::ControllerState::Cross:0;s.controller(edge);}
    const bool bounded=s.pendingControllers_.size()<=16;
    std::cout<<"INPUT_SAFETY fresh_after_stale="<<fresh<<" stale_producer_release="<<stale<<" focus_release="<<focus<<" bounded_ordered_motion="<<ordered<<" trigger_edges="<<triggerEdges<<" bounded_edges="<<bounded<<"\n";
    return neutral==0&&lagged==0&&fresh&&stale&&focus&&ordered&&triggerEdges&&bounded;
}
static void mailbox(){
    RemotePlaySessionSource s;s.started_=true;
    const auto now=remoteplay::monotonic100ns();
    auto inbox=std::make_shared<remoteplay::SessionInbox>();auto token=inbox->begin(now-20000000);token.connected();
    inbox->decodeStarted(now-15000000,now-15050000);inbox->decodeFinished(now-14900000);inbox->frameDecoded(now-14900000);
    s.telemetryInbox_=inbox;
    auto progress=s.sessionSnapshot();
    if(progress.decodedFrames!=1||progress.decodedFps!=0||progress.decodeMeanMs||!progress.ratesReady)throw std::runtime_error("stale decode telemetry");
    inbox->decodeStarted(now-100000,now-150000);inbox->decodeFinished(now);inbox->frameDecoded(now);
    progress=s.sessionSnapshot();
    if(progress.decodedFrames!=2||progress.decodedFps!=1||progress.decodeMeanMs!=10.0||progress.ingressWaitMeanMs!=5.0||progress.decodeStarted100ns)throw std::runtime_error("independent decode telemetry");
    remoteplay::ControllerState down;down.inputActive=true;down.touches[0].id=1;
    s.controller(down);s.controller({});
    if(s.takeControllerLocked(now)!=remoteplay::ControllerState{})throw std::runtime_error("focus loss must cancel pending actions");
    s.controller(down);auto up=down;up.touches[0].id=-1;s.controller(up);
    if(s.takeControllerLocked(now).touches[0].id!=1||s.takeControllerLocked(now).touches[0].id!=-1)throw std::runtime_error("input edges overwritten by decoder owner");
    for(int i=0;i<40;++i)s.controller(down);
    if(s.pendingControllers_.size()>16||s.takeControllerLocked(now+2000000)!=remoteplay::ControllerState{})throw std::runtime_error("input queue bound or stale release");
    AVFrame* raw=av_frame_alloc();raw->width=16;raw->height=16;raw->format=AV_PIX_FMT_YUV420P;
    if(av_frame_get_buffer(raw,32)<0)throw std::bad_alloc();
    pipeline::FramePacket packet;SourceInfo info;info.width=16;info.height=16;
    packet.sequence=1;packet.flags=static_cast<pipeline::FrameFlags>(pipeline::FrameFlagBits::Open);s.publishDecoded(raw,packet,info);
    packet.sequence=2;packet.flags=0;s.publishDecoded(raw,packet,info);av_frame_free(&raw);
    const AVFrame* frame=nullptr;pipeline::FramePacket out;
    if(s.read(out,&frame)!=SourceReadStatus::Frame||!frame||out.sequence!=2||s.skipped()!=1||!pipeline::breaksHistory(out.flags))throw std::runtime_error("latest decoded mailbox");
    if(!pipeline::hasFrameFlag(out.flags,pipeline::FrameFlagBits::Drop)||pipeline::hasFrameFlag(out.flags,pipeline::FrameFlagBits::Discontinuity))throw std::runtime_error("decoded overwrite must be a soft Drop, not a clock discontinuity");
    if(s.read(out,&frame)!=SourceReadStatus::Waiting)throw std::runtime_error("mailbox replay");
    raw=av_frame_alloc();raw->width=16;raw->height=16;raw->format=AV_PIX_FMT_YUV420P;
    if(av_frame_get_buffer(raw,32)<0)throw std::bad_alloc();
    packet.sequence=1;packet.sourceEpoch=uint64_t(1)<<32;
    packet.flags=static_cast<pipeline::FrameFlags>(pipeline::FrameFlagBits::Discontinuity);
    s.publishDecoded(raw,packet,info);packet.sequence=2;packet.flags=0;s.publishDecoded(raw,packet,info);av_frame_free(&raw);
    if(s.read(out,&frame)!=SourceReadStatus::Frame||out.sequence!=4||out.sourceEpoch!=(uint64_t(1)<<32)||!pipeline::hasFrameFlag(out.flags,pipeline::FrameFlagBits::Discontinuity))throw std::runtime_error("reconnect keeps application sequence and pending clock reset across mailbox overwrite");
}
static void aimDispatchTrace() {
    RemotePlaySessionSource source;
    const auto sweep = remoteplay::monotonic100ns();
    remoteplay::ControllerState full;
    full.inputActive = true;
    full.rightX = 32767;
    auto neutral = full;
    neutral.rightX = 0;
    source.controller(full, sweep);
    source.controller(neutral, sweep);
    RemotePlaySessionSource::AimDelivery delivery;
    const auto read = [&] { return source.takeControllerLocked(remoteplay::monotonic100ns(), &delivery); };
    if (read() != neutral || delivery.sweep != sweep || delivery.overwrittenX != 1
        || delivery.overwrittenFullX != 1)
        throw std::runtime_error("coalesced near-full aim sample was not attributed to its sweep");
    if (read() != neutral || delivery.sweep != sweep || delivery.overwrittenX)
        throw std::runtime_error("repeated controller submission counted coalescing twice");
    source.controller(full, sweep);
    if (read() != full || delivery.sweep != sweep || delivery.overwrittenX)
        throw std::runtime_error("ordinary aim sample was reported as coalesced");
    source.controller({});
    if (read() != remoteplay::ControllerState{} || delivery.sweep)
        throw std::runtime_error("focus loss kept a stale sweep ID");
    std::cout << "AIM_DISPATCH_TRACE coalescing, repeated state and focus release passed\n";
}
static void independentMouseCapture() {
    using namespace veyra;
    const auto require = [](bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); };
    // Windows permits only one raw mouse target per process. Confirm its queue
    // belongs to a different thread without generating or reading any user input.
    ui::Ps5RawMouse receiver;
    const auto rawTarget = [] {
        UINT count = 0;
        GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
        std::vector<RAWINPUTDEVICE> devices(count);
        if (count && GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) != UINT(-1))
            for (const auto& d : devices) if (d.usUsagePage == 1 && d.usUsage == 2) return d.hwndTarget;
        return HWND{};
    };
    for (int cycle = 0; cycle < 2; ++cycle) {
        require(receiver.start([](const ui::Ps5MouseReport&) {}), "raw mouse registration failed");
        HWND target = rawTarget();
        require(target && GetWindowThreadProcessId(target, nullptr) != GetCurrentThreadId(),
                "raw input is still routed to the GUI thread");
        receiver.stop();
        require(!rawTarget(), "raw mouse registration survived release");
    }
    // No GUI polls for this entire replay. The source consumes four 1 ms HID
    // reports at each 4 ms send, including across its 100 ms stale-input limit.
    const auto window = reinterpret_cast<HWND>(1);
    for (bool ads : {false, true}) for (int start : {0, 30}) {
        ui::Ps5CaptureState input;
        const auto generation = input.begin(window);
        input.edit([&](auto& mapper) {
            mapper.setControlScheme(ui::Ps5KeyboardMouse::ControlScheme::Default);
            mapper.setLookSpeedPercent(300);
            mapper.setAimSpeedPercent(300);
            mapper.setMouseStartPercent(start);
            mapper.mouseButton(3, ads);
        });
        RemotePlaySessionSource session;
        HWND foreground = window;
        session.setControllerSampler([&](remoteplay::HostTime now) {
            auto s = input.sample(generation, now, foreground, [](unsigned) { return true; });
            return remoteplay::ControllerSample{s.pad, s.motion.lookDelta};
        });
        remoteplay::HostTime now = 10'000'000;
        const auto tick = [&](int dx) {
            for (int i = 0; i < 4; ++i) input.rawMouse({dx, 0}, foreground);
            now += remoteplay::MouseLookSender::tick;
            return session.takeControllerLocked(now);
        };
        for (int i = 0; i < 400; ++i)
            require(tick(1).rightX > 0, "continuous motion recentered while the GUI was stalled");
        require(tick(-1).rightX <= 0 && tick(-1).rightX < 0,
                "reversal continued in the previous direction");
        for (int i = 0; i < 8; ++i) tick(0);
        require(tick(0).rightX == 0, "mouse stop left a stuck stick");
        for (int interval : {2, 4, 5}) {
            for (int i = 0; i < 120; ++i) {
                // The same counts/second at 125, 62.5 and 50 mouse reports/s.
                const auto report = tick(i % interval == 0 ? interval : 0);
                if (i >= 2 * interval) require(report.rightX > 0, "low-rate mouse pulsed to neutral");
            }
            for (int i = 0; i < 8; ++i) tick(0);
            require(tick(0).rightX == 0, "low-rate mouse stop left a stuck stick");
        }
        tick(1);
        foreground = nullptr;
        require(tick(1) == remoteplay::ControllerState{}, "focus loss leaked captured motion");
        foreground = window;
        require(tick(1) == remoteplay::ControllerState{}, "focus return rearmed an expired capture");
        input.end();
        input.begin(window);
        require(tick(1) == remoteplay::ControllerState{}, "old session consumed a newer capture");
        session.setControllerSampler({});
        require(tick(1) == remoteplay::ControllerState{}, "release left captured input attached");
    }
    ui::Ps5CaptureState stalled;
    const auto generation = stalled.begin(window);
    stalled.edit([](auto& mapper) { mapper.key('W', true); });
    remoteplay::HostTime now = 10'000'000;
    stalled.guiPoll(now);
    for (int i = 0; i < 30; ++i) {
        stalled.rawMouse({4, 0}, window);
        now += remoteplay::MouseLookSender::tick;
        const auto s = stalled.sample(generation, now, window, [](unsigned) { return false; });
        require(s.motion.x == 4, "stale keyboard release interrupted raw motion");
        require((s.pad.leftY != 0) == (i < 24), "lost key-up stuck during GUI stall");
    }
    // No GUI event or poll between any of these reports and the session samples.
    for (const bool swapped : {false, true}) {
        ui::Ps5CaptureState input;
        const auto id = input.begin(window);
        auto time = now;
        RemotePlaySessionSource session;
        ui::Ps5CaptureState::Sample captured;
        session.setControllerSampler([&](remoteplay::HostTime t) {
            captured = input.sample(id, t, window);
            return remoteplay::ControllerSample{captured.pad, captured.motion.lookDelta};
        });
        const auto sample = [&] { return session.takeControllerLocked(time += remoteplay::MouseLookSender::tick); };
        RAWMOUSE raw{};
        raw.usButtonFlags = swapped ? RI_MOUSE_LEFT_BUTTON_DOWN : RI_MOUSE_RIGHT_BUTTON_DOWN;
        raw.lLastX = 3;
        input.rawMouse(ui::Ps5MouseReport::decode(raw, swapped), window);
        auto pad = sample();
        require(pad.l2 == 255 && pad.rightX > 0 && captured.motion.x == 3 &&
                captured.motion.lookDelta->mode == remoteplay::MouseLookMode::Aim,
                "aim edge and motion did not reach the same controller tick");
        raw.usButtonFlags = swapped ? RI_MOUSE_LEFT_BUTTON_UP : RI_MOUSE_RIGHT_BUTTON_UP;
        raw.lLastX = -2;
        input.rawMouse(ui::Ps5MouseReport::decode(raw, swapped), window);
        pad = sample();
        require(!pad.l2 && pad.rightX < 0 && captured.motion.x == -2 &&
                captured.motion.lookDelta->mode == remoteplay::MouseLookMode::OnFoot,
                "releasing aim did not restore free look on the next tick");
        raw.usFlags = MOUSE_MOVE_ABSOLUTE;
        raw.usButtonFlags = swapped ? RI_MOUSE_LEFT_BUTTON_DOWN : RI_MOUSE_RIGHT_BUTTON_DOWN;
        input.rawMouse(ui::Ps5MouseReport::decode(raw, swapped), window);
        input.rawMouse({.aimUp = true}, window);
        pad = sample();
        require(pad.l2 == 255 && captured.motion.x == 0 && !sample().l2, "short raw tap lost or absolute motion leaked");
        input.rawMouse({.aimDown = true}, nullptr);
        require(!sample().l2, "unfocused mouse rearmed aim");
    }
    std::cout << "PS5_MOUSE_CAPTURE raw_thread=separate aim_edges=pass continuous=1600 neutral=0 stop/reverse/focus/release=pass\n";
}

static void mouseLookDispatch() {
    using Sender = remoteplay::MouseLookSender;
    using Pad = remoteplay::ControllerState;
    const auto tick = Sender::tick;
    const auto start = (remoteplay::monotonic100ns() / tick + 1) * tick;
    const auto require = [](bool ok, const char* what) {
        if (!ok) { std::cerr << what << '\n'; throw std::runtime_error(what); }
    };
    const remoteplay::MouseLookCurve measuredCurve{{15.5, 85.4, 288.2}, std::array{0.0, .71, 1.67, 3.60, 6.00}};
    // A delayed first send still closes on the same 4 ms grid. The
    // release may be shorter, but the sub-cap travel must be preserved.
    for (const auto mode : {remoteplay::MouseLookMode::OnFoot, remoteplay::MouseLookMode::Vehicle,
                            remoteplay::MouseLookMode::Aim}) {
        for (const auto firstOffset : {0, 16'000, 30'000}) {
            Sender sender;
            remoteplay::MouseLookDelta move;
            move.mode = mode;
            move.xTravel = mode == remoteplay::MouseLookMode::Aim ? .00036 : .06;
            move.inputSeconds = .008;
            move.smoothPrecision = false;
            sender.add(move, start + firstOffset);
            const auto first = sender.sample(start + firstOffset);
            const auto second = sender.sample(start + tick + 9'000);
            const auto end = sender.sample(start + 2*tick);
            const double travel = (first.rate * (tick + 9'000 - firstOffset) + second.rate * (tick - 9'000)) / 1e7;
            require(std::abs(travel - move.xTravel) < 1e-9, "late first send dropped sub-cap travel");
            require(!end.x && !end.y, "late first send extended a sub-cap stop");
        }
    }
    for (const bool driving : {false, true}) {
        RemotePlaySessionSource session;
        ui::Ps5KeyboardMouse mouse;
        if (driving) { mouse.key(VK_F6,true); mouse.key(VK_F6,false); }
        auto now = start;
        const auto poll = [&] {
            ui::Ps5KeyboardMouse::MouseMotion motion;
            const auto pad = mouse.sample(.008, &motion);
            session.queueControllerLocked(pad, 0, motion.lookDelta ? &*motion.lookDelta : nullptr, now);
            return session.takeControllerLocked(now);
        };
        mouse.mouseMove(30,5);
        require(poll().rightX > 0, "expected a pending camera move before H");
        mouse.key('H',true);
        for (int i=0; i<250; ++i) {
            now += 2*tick;
            mouse.mouseMove(12,-4);
            const auto pad = poll();
            require(pad.leftX == 32767 && pad.rightX == -32767 && !pad.leftY && !pad.rightY
                    && !pad.buttons && !pad.l2 && !pad.r2, "H did not hold just the two inward axes");
            require(session.takeControllerLocked(now+tick) == pad, "H was released between UI ticks");
        }
        mouse.key('H',false);
        now += 2*tick;
        const auto released = poll();
        require(!released.leftX && !released.rightX && !released.rightY, "H replayed mouse motion on release");
        mouse.mouseMove(-3,1);
        now += 2*tick;
        require(poll().rightX < 0, "releasing H did not restore mouse look");
        mouse.key('H',true);
        mouse.key(VK_F6,true);
        now += 2*tick;
        require(!poll().leftX, "switching mode left H held");
        mouse.key('H',false);
        mouse.key('H',true);
        now += 2*tick;
        require(poll().leftX == 32767, "fresh H did not re-engage");
        mouse.reset();
        session.queueControllerLocked({},0,nullptr,now+tick);
        require(session.takeControllerLocked(now+tick) == Pad{}, "focus loss kept H active");
    }
    for (const int compensation : {0, 14, 30}) {
        RemotePlaySessionSource session;
        ui::Ps5KeyboardMouse mouse;
        mouse.setLookSpeedPercent(300);
        mouse.setMouseStartPercent(compensation);
        const auto enqueue = [&](int x, int y, double seconds) {
            mouse.mouseMove(x, y);
            ui::Ps5KeyboardMouse::MouseMotion motion;
            const auto pad = mouse.sample(seconds, &motion);
            session.controller(pad, start, motion.lookDelta ? &*motion.lookDelta : nullptr);
        };
        RemotePlaySessionSource::AimDelivery info;
        const auto read = [&](remoteplay::HostTime t) { return session.takeControllerLocked(t, &info); };
        enqueue(1, 0, .0131);  // recorded lost pulse: neutral arrived before the owner read it
        enqueue(0, 0, .0013);
        auto pad = read(start);
        require(pad.rightX > 0 && pad.rightY == 0 && info.overwrittenX == 0, "single count overwritten");
        require(std::abs(info.requestedDegrees - .06) < 1e-10, "wrong single-count target");
        const double firstRate = info.lookRate;
        pad = read(start + 51'000); // delayed intermediate send
        require(pad.rightX > 0 && info.requestedDegrees == 0, "mouse displacement consumed twice");
        const double angle = firstRate * .0051 + info.lookRate * .0029;
        require(std::abs(angle - .06) < 1e-9, "single count modeled angle depends on producer jitter");
        require(read(start + 2*tick).rightX == 0 && read(start + 3*tick).rightX == 0, "mouse stop replayed");

        enqueue(1, -1, .004);
        enqueue(2, -2, .012);
        pad = read(start + 4*tick);
        require(pad.rightX == -pad.rightY && pad.rightX > 0 &&
                std::abs(info.requestedDegrees - .18*std::sqrt(2.)) < 1e-9, "coalesced diagonal displacement");
        enqueue(-1, 0, .008);
        require(read(start + 5*tick).rightX < 0, "reversal delayed behind previous direction");
        session.controller({});
        require(read(start + 6*tick) == Pad{}, "capture loss kept active mouse motion");
        enqueue(6, 0, .008);
        session.controller({});
        require(read(start + 7*tick) == Pad{}, "capture loss kept unsent mouse motion");
        enqueue(2, 0, .008);
        mouse.mouseButton(3, true);
        enqueue(0, 0, .008);
        require(read(start + 8*tick).rightX == 0, "entering aim replayed free-look movement");
    }
    {
        RemotePlaySessionSource session;
        ui::Ps5KeyboardMouse mouse;
        mouse.setMouseStartPercent(0);
        mouse.setAimSpeedPercent(100); // Reference gain for the one-count stick bounds below.
        remoteplay::MouseLookDelta aim;
        aim.mode = remoteplay::MouseLookMode::Aim;
        const double oneCountRate = .0003625 / .008;
        const double microAt145 = aim.stickForRate(oneCountRate);
        aim.smoothPrecision = false;
        require(microAt145 > .21 && microAt145 < .22 && aim.stickForRate(oneCountRate) < .18,
                "aim precision toggle did not select the expected fine response");
        aim.smoothPrecision = true;
        double previous = 0;
        for (int i = 1; i <= 1000; ++i) {
            const double rate = i / 1000.0;
            const double value = aim.stickForRate(rate);
            require(value > previous && (rate < .4 || std::abs(value-rate) < 1e-12), "aim curve lost ordering or fast gain");
            previous = value;
        }
        auto calibratedAim = aim;
        calibratedAim.curve = measuredCurve;
        const double calibratedMicro = calibratedAim.stickForRate(oneCountRate);
        require(calibratedMicro > microAt145 + .005 && calibratedMicro < microAt145 + .035,
                "measured low-speed shape made micro aim too weak or too strong");
        require(calibratedAim.stickForRate(0.0) == 0.0 && calibratedAim.stickForRate(1e-7) < .001,
                "aim inherited the free-look deadzone floor");
        previous = 0;
        for (int i = 1; i <= 1000; ++i) {
            const double rate = i / 1000.0;
            const double baseline = aim.stickForRate(rate);
            const double value = calibratedAim.stickForRate(rate);
            require(value > previous && value >= baseline && (rate < .4 || value == baseline),
                    "calibrated aim folded, weakened light input or changed fast gain");
            previous = value;
        }
        calibratedAim.smoothPrecision = aim.smoothPrecision = false;
        require(calibratedAim.stickForRate(oneCountRate) == aim.stickForRate(oneCountRate),
                "aim precision switch no longer restores the original fine response");
        calibratedAim.smoothPrecision = aim.smoothPrecision = true;
        calibratedAim.startDeflection = aim.startDeflection = .14;
        require(calibratedAim.stickForRate(oneCountRate) == aim.stickForRate(oneCountRate),
                "measured aim assistance changed manual start compensation");
        const auto push = [&](int x, int y, double dt) {
            ui::Ps5KeyboardMouse::MouseMotion motion;
            mouse.mouseMove(x,y);
            auto pad = mouse.sample(dt, &motion);
            session.controller(pad,start,&motion.lookDelta.value());
        };
        const auto read = [&](int n) { return session.takeControllerLocked(start + n*tick); };
        push(18,0,.008);
        mouse.mouseButton(3,true);
        push(0,1,.013);
        push(0,0,.003);
        auto pad = read(0);
        require(!pad.l2 && !pad.rightX && !pad.rightY, "aim motion leaked across queued L2 press");
        pad = read(1);
        const auto micro = pad.rightY;
        require(pad.l2 == 255 && !pad.rightX && micro > 4 * 1024 && micro < 6 * 1024, "vertical micro aim was lost or exaggerated");
        require(read(2).rightY == micro && !read(3).rightY, "micro aim escaped its two sender ticks");
        push(1,0,.005);
        require(read(4).rightX == micro, "identical horizontal and vertical displacement had different gain");
        push(-1,0,.009);
        require(read(5).rightX == -micro, "aim reversal was delayed");
        push(400,0,.008);
        require(read(7).rightX == 32767 && !read(9).rightX, "saturated aim continued after stopping");
        push(0,2,.008);
        mouse.mouseButton(3,false);
        push(-1,0,.008);
        pad = read(10);
        require(pad.l2 && !pad.rightY && !pad.rightX, "a queued aim edge used free-look movement");
        pad = read(11);
        require(!pad.l2 && pad.rightX < 0 && !pad.rightY, "leaving aim replayed old movement");
        session.controller({});
        require(read(12) == Pad{}, "aim capture release was not neutral");
    }
    // Decode the emitted 16-bit stick independently of the sender's rate telemetry.
    const auto decodedFreeLookRate = [](double stick, bool precision) {
        if (stick >= .7) return 90 + 188 * (stick - .7) / .3;
        if (stick >= .4) return 42 + 48 * (stick - .4) / .3;
        const double y = stick / .4;
        if (!precision) return 42 * y;
        // Invert y = (t + 6*t*(1-t)) / (1 + 6*t*(1-t)) on the first segment.
        const double q = 6 * (1-y);
        return 42 * (2*y) / (1+q + std::sqrt((1+q)*(1+q) - 4*q*y));
    };
    const auto sweepAngle = [&](int countsPerReport, bool driving, bool smoothing) {
        RemotePlaySessionSource session;
        ui::Ps5KeyboardMouse mouse;
        mouse.setLookSpeedPercent(300);
        mouse.setMouseStartPercent(0);
        mouse.setPrecisionSmoothing(smoothing);
        if (driving) { mouse.key(VK_F6, true); mouse.key(VK_F6, false); mouse.key('S', true); }
        double degrees = 0;
        auto now = start;
        for (int counts = 0; counts < 24; counts += countsPerReport) {
            ui::Ps5KeyboardMouse::MouseMotion motion;
            mouse.mouseMove(countsPerReport, 0);
            const auto pad = mouse.sample(.008, &motion);
            // The queue and its mouse sender must use the same clock as the consumer.
            session.queueControllerLocked(pad, start, &motion.lookDelta.value(), now);
            for (int half = 0; half < 2; ++half) {
                const auto sent = session.takeControllerLocked(now);
                const double stick = sent.rightX / 32767.;
                degrees += decodedFreeLookRate(stick, smoothing) * .004;
                require(!driving || sent.l2 == 255, "vehicle brake lost during look");
                now += tick;
            }
        }
        for (int n = 0; smoothing && n < 4; ++n, now += tick) {
            const double stick = session.takeControllerLocked(now).rightX / 32767.0;
            require(stick >= 0 && stick <= .40, "unexpected tail after precision sweep");
            degrees += decodedFreeLookRate(stick, true) * .004;
        }
        require(session.takeControllerLocked(now).rightX == 0, "unbounded tail after distance sweep");
        return degrees;
    };
    for (bool driving : {false,true}) for (bool smoothing : {false,true}) {
        const auto slow = sweepAngle(2, driving, smoothing);
        const auto fast = sweepAngle(12, driving, smoothing);
        require(std::abs(slow - 1.44) < .001 && std::abs(fast - 1.44) < .001, "slow/fast encoded target angle mismatch");
    }
    for (const auto mode : {remoteplay::MouseLookMode::OnFoot, remoteplay::MouseLookMode::Vehicle}) {
        remoteplay::MouseLookDelta delta;
        delta.mode = mode;
        require(delta.stickForRate(0) == 0 && delta.stickForRate(.00001) < .00001,
                "uncalibrated free look added a fixed starting jump");
        const double single = delta.stickForRate(.06/.008);
        require(single > .22 && single < .23, "one-count free look did not reach its tuned range");
        double previous = 0;
        for (int n=1; n<=2800; ++n) {
            const double rate = n * .1;
            const double output = delta.stickForRate(rate);
            require(output >= previous && output <= 1, "uncalibrated free-look curve folded");
            if (rate >= 42) require(output == delta.curve.deflection(rate,0), "fast turn gain changed");
            previous = output;
        }
        delta.smoothPrecision = false;
        require(delta.stickForRate(7.5) == delta.curve.deflection(7.5,0), "precision off lost old curve");
        delta.smoothPrecision = true;
        delta.startDeflection = .14;
        require(delta.stickForRate(7.5) == delta.curve.deflection(7.5,.14), "manual compensation stacked");
        delta.startDeflection = 0;
        delta.curve.lowRates = std::array{0., 1., 3., 8., 19.};
        require(delta.stickForRate(7.5) == delta.curve.deflection(7.5,0), "F3 calibration overridden");
    }
    // Constant 4000 counts/s at 300% is 240 deg/s, below the 278 deg/s
    // game cap. A jittering producer must achieve the same steady-state
    // gain as even 8 ms reports at every phase of the 4 ms sender clock.
    for (int shortMs : {8, 7, 6, 4}) for (int phase = 0; phase < 4; ++phase) {
        Sender jitter;
        ui::Ps5KeyboardMouse mouse;
        mouse.setLookSpeedPercent(300);
        mouse.setMouseStartPercent(0);
        int gap = shortMs, next = phase + gap;
        double angle = 0;
        for (int ms = 0; ms < 2016; ++ms) {
            const auto t = start + ms * 10000LL;
            if (ms == next) {
                ui::Ps5KeyboardMouse::MouseMotion motion;
                mouse.mouseMove(gap * 4, 0);
                mouse.sample(gap / 1000., &motion);
                jitter.add(*motion.lookDelta, t);
                gap = 16-gap;
                next += gap;
            }
            if (ms % 4 == 0) {
                const auto out = jitter.sample(t);
                const double stick = out.x / 32767.;
                const double rate = stick <= .4 ? stick * 42/.4 :
                    stick <= .7 ? 42 + (stick-.4)*48/.3 : 90 + (stick-.7)*188/.3;
                if (ms >= 416) angle += rate * .004;
            }
        }
        require(std::abs(angle/1.6 - 240) < .02, "sub-cap turn travel lost under input jitter");
    }
    // Check both clocks drifting. A late release must be accounted for
    // in the remaining swipe without emitting an opposite move at rest.
    {
        Sender sender;
        remoteplay::MouseLookDelta delta;
        constexpr std::array<remoteplay::HostTime, 12> delay{16'000, 0, 0, 18'000, 4'000, 12'000,
                                                            0, 1'000, 28'000, 2'000, 7'000, 25'000};
        int inputSlot = 0, inputGap = 2;
        double expected = 0, sent = 0, heldRate = 0;
        auto last = start;
        for (int slot = 0; slot < 1012; ++slot) {
            const auto scheduled = start + slot * tick;
            if (slot == inputSlot && slot < 1000) {
                delta.inputSeconds = .004 * inputGap;
                delta.xTravel = 235 * delta.inputSeconds;
                expected += delta.xTravel;
                sender.add(delta, scheduled);
                inputGap = inputGap == 1 ? 3 : 1;
                inputSlot += inputGap;
            }
            const auto now = scheduled + delay[slot % delay.size()];
            sent += heldRate * double(now - last) / 1e7;
            const auto out = sender.sample(now);
            require(out.x >= 0, "sender jitter created an opposite movement");
            heldRate = out.rate;
            last = now;
        }
        require(!heldRate && std::abs(sent - expected) < .15, "sender jitter changed sustained swipe distance");
    }
    // Constant speed and a rising input ramp under irregular GUI polling.
    // Measure the encoded stick at the session's actual sender cadence.
    for (bool constantSpeed : {false,true}) for (int phase = 0; phase < 4; ++phase) {
        Sender ramp;
        remoteplay::MouseLookDelta move;
        constexpr std::array<int,8> intervals{8,16,4,24,4,4,8,12};
        double fractional = .32, sentTravel = 0.0, stickSteps = 0.0;
        double inputMoment = 0.0, outputMoment = 0.0;
        int previousX = 0, counts = 0, allCounts = 0, samples = 0, pauses = 0;
        int previousInput = 0, batch = phase, nextInput = phase + 1;
        for (int ms = 1; ms <= 2096; ++ms) {
            if (ms < 2000) {
                const double countsPerSecond = constantSpeed ? 1000.0 : 100.0 + 2200.0 * std::min(ms,1800) / 1800;
                fractional += countsPerSecond / 1000;
                const int whole = static_cast<int>(fractional);
                fractional -= whole;
                counts += whole;
                allCounts += whole;
            }
            const auto time = start + ms * 10000LL;
            if (ms == nextInput) {
                move.xTravel = counts * .06;
                move.inputSeconds = (ms - previousInput) / 1000.0;
                inputMoment += ms * move.xTravel;
                ramp.add(move, time);
                counts = 0;
                previousInput = ms;
                nextInput += intervals[++batch % intervals.size()];
            }
            if (ms % 4 != phase) continue;
            const auto out = ramp.sample(time);
            sentTravel += out.rate * .004;
            outputMoment += ms * out.rate * .004;
            if (ms > 80 && ms < 1850) {
                stickSteps += std::abs(out.x - previousX) / 32767.0;
                pauses += out.x == 0;
                ++samples;
            }
            if (ms >= 2056) require(out.x == 0, "medium ramp continued after stopping");
            previousX = out.x;
        }
        require(pauses == 0 && stickSteps / samples < (constantSpeed ? .061 : .050),
                "medium motion produced neutral gaps or sharp steps");
        require(std::abs(sentTravel - allCounts * .06) < .03, "medium ramp changed total travel");
        const double sendDelayMs = outputMoment / sentTravel - inputMoment / (allCounts * .06);
        require(sendDelayMs < (constantSpeed ? 15.5 : 13.3), "medium motion waited too long in the mouse sender");
    }
    // Reproduce irregular input delivery during a continuous aimed pan.
    for (const bool calibrated : {false, true}) for (const int speed : {600, 800}) for (int phase = 0; phase < 4; ++phase) {
        Sender sender;
        remoteplay::MouseLookDelta aim;
        aim.mode = remoteplay::MouseLookMode::Aim;
        if (calibrated) aim.curve = measuredCurve;
        constexpr std::array<int,8> intervals{8,16,4,22,6,4,8,12};
        double fraction = .32, requested = 0.0, delivered = 0.0, steps = 0.0;
        int buffered = 0, lastInput = 0, index = phase, nextInput = phase+1, lastX = 0, measured = 0;
        for (int ms = 1; ms <= 2056; ++ms) {
            if (ms < 2000) {
                fraction += speed / 1000.0;
                const int counts = static_cast<int>(fraction);
                fraction -= counts;
                buffered += counts;
            }
            const auto now = start + ms * 10000LL;
            if (ms == nextInput) {
                aim.xTravel = std::exchange(buffered, 0) * .0003625;
                aim.inputSeconds = (ms - lastInput) / 1000.0;
                requested += aim.xTravel;
                sender.add(aim, now);
                lastInput = ms;
                nextInput += intervals[++index % intervals.size()];
            }
            if (ms % 4 != phase) continue;
            const auto out = sender.sample(now);
            delivered += out.rate * .004;
            if (ms >= 150 && ms < 1800) {
                require(out.x > 0, "aim returned to neutral during a steady pan");
                steps += std::abs(out.x - lastX) / 32767.0;
                ++measured;
            }
            if (ms >= 2040) require(out.x == 0, "aim replayed motion after stop");
            lastX = out.x;
        }
        require(steps / measured < (speed == 600 ? .025 : .10), "aim pan had sharp stick steps");
        require(std::abs(delivered - requested) < .00001, "aim smoothing changed total sent travel");
    }
    Sender queued;
    // One count every 20 ms at 0% offset. All timings use the production 4 ms
    // sender cadence; the expected result is command travel, not game rotation.
    for (const auto mode : {remoteplay::MouseLookMode::OnFoot, remoteplay::MouseLookMode::Aim}) {
        {
            Sender steady, original;
            remoteplay::MouseLookDelta delta;
            delta.mode = mode;
            delta.xTravel = mode == remoteplay::MouseLookMode::Aim ? .0003625 : .06;
            for (int i = 0; i < 30; ++i) {
                const auto now = start + i*tick;
                if (i < 20 && i%2 == 0) {
                    delta.smoothPrecision = true; steady.add(delta, now);
                    delta.smoothPrecision = false; original.add(delta, now);
                }
                const auto current = steady.sample(now), old = original.sample(now);
                require(current.rate == old.rate && (current.x == 0) == (old.x == 0),
                        "steady fine motion acquired extra lag");
                if (mode == remoteplay::MouseLookMode::Aim)
                    require(current.x >= old.x, "precision aim weakened a steady fine movement");
            }
        }
        for (const bool smooth : {false, true}) {
            Sender fine;
            remoteplay::MouseLookDelta delta;
            delta.mode = mode;
            delta.smoothPrecision = smooth;
            const double travel = mode == remoteplay::MouseLookMode::Aim ? .0003625 : .06;
            double total = 0;
            int pauses = 0;
            for (int i = 0; i < 210; ++i) {
                const auto now = start + i*tick;
                if (i < 200 && i%5 == 0) {
                    delta.xTravel = travel;
                    fine.add(delta,now);
                }
                const auto out = fine.sample(now);
                total += out.rate * .004;
                if (i > 12 && i < 195 && !out.x) ++pauses;
                if (i >= 203) require(!out.x, "precision motion replayed after its maximum tail");
            }
            require(std::abs(total - 40*travel) < 1e-8, "precision smoothing lost below-cap travel");
            require(smooth ? pauses == 0 : pauses > 80, "precision smoothing did not bridge sparse counts");
        }
        for (const bool turnUp : {false,true}) {
            Sender fine;
            remoteplay::MouseLookDelta delta;
            delta.mode = mode;
            delta.xTravel = mode == remoteplay::MouseLookMode::Aim ? .0003625 : .06;
            fine.add(delta,start);
            fine.sample(start);
            delta.xTravel *= 2; // uneven second sample actually puts travel in the filter
            fine.add(delta,start+2*tick);
            fine.sample(start+2*tick);
            if (turnUp) { delta.yTravel = delta.xTravel; delta.xTravel = 0; }
            else delta.xTravel *= -1;
            fine.add(delta,start+3*tick);
            const auto out = fine.sample(start+3*tick);
            require(turnUp ? out.x == 0 && out.y > 0 : out.x < 0 && out.y == 0,
                    "old precision travel leaked into a new direction");
            require(!fine.sample(start+5*tick).rate, "reversal kept deferred precision travel");
        }
    }
    remoteplay::MouseLookDelta large{4., 0.};
    large.inputSeconds = .016;
    queued.add(large, start);
    require(queued.sample(start).x == 32767, "16 ms turn failed to reach full stick");
    require(queued.sample(start+2*tick).x > 0, "valid turn clipped by output window");
    require(queued.sample(start+4*tick).x == 0, "turn continued beyond bounded tail");
    queued = {};
    queued.add(large, start);
    queued.sample(start);
    queued.add({-.06,0.}, start+tick);
    require(queued.sample(start+tick).x < 0 && queued.sample(start+3*tick).x == 0,
            "reversal replayed saturated travel");

    ui::Ps5LowLookCalibration calibration;
    ui::Ps5LookCurve base;
    double time = 1;
    calibration.begin(base,time);
    using LowResult = ui::Ps5LowLookCalibration::Result;
    require(calibration.mark(time,true) == LowResult::Wait, "stationary reference accepted");
    for (double target : {42., 0., 0., 3., 8., 19.}) {
        calibration.mark(++time,false);
        if (!target) { time += 2.5; calibration.mark(time,true); }
        else {
            calibration.mark(++time,false);
            time += 42./target;
            calibration.mark(time,false);
        }
    }
    const auto& measured = calibration.measured;
    require(!calibration.active() && measured.valid() && measured.lowRates.has_value(), "low calibration failed");
    require(measured.deflection(0,0) == 0 && std::abs(measured.deflection(.00001,0)-.15)<.001,
            "measured stationary threshold lost at zero extra compensation");
    for (unsigned i=2; i<5; ++i)
        require(std::abs(measured.deflection((*measured.lowRates)[i],0)-measured.lowStick[i])<1e-8,
                "curve misses an observed low-speed anchor");
    for (double offset : {0.,.14,.30}) {
        double prev = 0;
        for (double rate = .001; rate < 280; rate += .05) {
            const auto stick = measured.deflection(rate,offset);
            require(std::isfinite(stick) && stick >= prev-1e-12 && stick <= 1, "non-monotone measured curve");
            if (rate >= 90) require(std::abs(stick-base.deflection(rate,offset))<1e-12, "fast curve changed");
            prev = stick;
        }
    }
    std::cout << "MOUSE_LOOK_REGRESSION 16 producer schedules delivered 240 deg/s; reversal, stop and measured low curve passed\n";
    Sender sender;
    remoteplay::MouseLookDelta delta{1000., 0.};
    sender.add(delta, start);
    require(sender.sample(start).x == 32767 && sender.sample(start + 2*tick).x == 0,
            "saturated mouse swipe replayed beyond the window");
    delta.xTravel = .06;
    sender.add(delta, start + 3*tick);
    require(sender.sample(start + 2'000'000).x == 0, "stale mouse displacement after stall");
    std::cout << "MOUSE_LOOK_DISPATCH single-count, jitter, signed accumulation, reversal, release, aim and cap passed\n";
}
// PS5 手柄控制 (from PR #7): the same local validation boundary as a stream, an
// owner loop that is over once the connect failed, and the shared pad queue.
// No console is contacted.
static void controlOnlyBoundary(){
    for(int i=0;i<3;++i){
        RemotePlaySessionSource s;RemotePlayConnectDesc request;
        request.controlOnly=true;request.request.host="invalid://host";
        if(s.connect(std::move(request)))throw std::runtime_error("controller-only connect must reject an invalid host");
        if(s.info().opened)throw std::runtime_error("failed controller-only connect must not report opened");
        if(!s.failed())throw std::runtime_error("failed controller-only connect must report failed");
        s.close();
        if(s.alive())throw std::runtime_error("closed controller-only session must not be alive");
    }
    RemotePlaySessionSource s;s.started_=true;
    const auto now=remoteplay::monotonic100ns();
    remoteplay::ControllerState down;down.inputActive=true;down.buttons=remoteplay::ControllerState::Cross;
    s.controller(down);
    if(s.takeControllerLocked(now)!=down)throw std::runtime_error("controller-only pad state must pass through the shared queue");
    s.controller({});
    if(s.takeControllerLocked(now)!=remoteplay::ControllerState{})throw std::runtime_error("focus loss must neutralize the controller-only queue");
}
};
}

static void vehicleFlightBindings() {
    using Pad = veyra::remoteplay::ControllerState;
    const auto sample = [](unsigned key, bool driving) {
        veyra::ui::Ps5KeyboardMouse mouse;
        mouse.restoreDrivingMode(driving);
        mouse.key(key, true);
        return mouse.sample(.008);
    };
    for (const unsigned key : {unsigned(VK_NUMPAD7), unsigned('U')}) {
        const auto pad = sample(key, true);
        if (pad.leftX != 0 || pad.buttons != Pad::Square) throw std::runtime_error("left yaw moved the roll axis");
    }
    for (const unsigned key : {unsigned(VK_NUMPAD9), unsigned('O')}) {
        const auto pad = sample(key, true);
        if (pad.leftX != 0 || pad.buttons != Pad::Circle) throw std::runtime_error("right yaw moved the roll axis");
    }
    for (const unsigned key : {unsigned(VK_NUMPAD4), unsigned('A'), unsigned('J')}) {
        const auto pad = sample(key, true);
        if (pad.leftX != -32767 || pad.buttons != 0) throw std::runtime_error("left steer/roll changed");
    }
    for (const unsigned key : {unsigned(VK_NUMPAD6), unsigned('D'), unsigned('L')}) {
        const auto pad = sample(key, true);
        if (pad.leftX != 32767 || pad.buttons != 0) throw std::runtime_error("right steer/roll changed");
    }
    for (const unsigned key : {VK_NUMPAD4, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD9}) {
        const auto pad = sample(key, false);
        if (pad.leftX != 0 || pad.buttons != 0) throw std::runtime_error("flight binding leaked into on-foot controls");
    }
}

static void vehicleEntryDetection() {
    using Detector = veyra::ui::Ps5VehicleEntryDetector;
    using Input = Detector::Input;
    using veyra::remoteplay::ControllerFeedback;
    constexpr veyra::remoteplay::HostTime ms = 10'000;

    ControllerFeedback onFoot;
    onFoot.triggers = true;
    onFoot.leftTrigger[0] = onFoot.rightTrigger[0] = 0x05;
    auto driving = onFoot;
    driving.leftTrigger = driving.rightTrigger = {0x21, 0xff, 0x03};
    auto singleTrigger = driving;
    singleTrigger.leftTrigger = onFoot.leftTrigger;

    Detector detector;
    const auto require = [](bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    };
    const auto arm = [&] {
        detector.reset();
        require(!detector.update(Input::Inactive, onFoot, 0), "Idle trigger feedback confirmed entry");
        require(!detector.update(Input::InteractPressed, {}, ms), "Interaction alone confirmed entry");
    };

    arm();
    require(detector.update(Input::OnFoot, driving, 10'000 * ms), "Trigger transition within window was missed");
    arm();
    require(!detector.update(Input::OnFoot, driving, 10'001 * ms), "Expired window confirmed entry");
    arm();
    require(!detector.update(Input::OnFoot, singleTrigger, 2 * ms), "Single trigger confirmed entry");
    arm();
    require(!detector.update(Input::InteractPressed, driving, 2 * ms), "Same-tick feedback confirmed a new press");
    require(!detector.update(Input::OnFoot, driving, 3 * ms), "Repeated feedback confirmed without a new transition");
    arm();
    require(!detector.update(Input::Inactive, {}, 2 * ms), "Loss of input capture confirmed entry");
    require(!detector.update(Input::OnFoot, driving, 3 * ms), "Loss of input capture kept the pending window");
    arm();
    detector.cancel();
    require(!detector.update(Input::InteractPressed, {}, 2 * ms), "Rearming after a manual cancel confirmed entry");
    require(detector.update(Input::OnFoot, driving, 3 * ms), "Cancelling an attempt discarded its trigger baseline");
    arm();
    detector.reset();
    require(!detector.update(Input::InteractPressed, {}, 2 * ms), "Rearming after a reset confirmed entry");
    require(!detector.update(Input::OnFoot, driving, 3 * ms), "Session reset kept an old trigger baseline");
    std::cout << "PS5_VEHICLE_ENTRY transition, deadline, stale feedback and reset passed\n";
}

int virtualInput(){
    using namespace veyra::remoteplay;
    if(!SDL_InitSubSystem(SDL_INIT_GAMEPAD))return 20;
    SDL_VirtualJoystickDesc desc;SDL_INIT_INTERFACE(&desc);desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id=0x054c;desc.product_id=0x0ce6;desc.name="Veyra isolated input fixture";
    desc.naxes=6;desc.nbuttons=21;desc.button_mask=(1u<<21)-1;desc.axis_mask=63;
    SDL_VirtualJoystickTouchpadDesc touch{};touch.nfingers=2;desc.ntouchpads=1;desc.touchpads=&touch;
    SDL_VirtualJoystickSensorDesc sensors[2]={{SDL_SENSOR_GYRO,120},{SDL_SENSOR_ACCEL,120}};desc.nsensors=2;desc.sensors=sensors;
    desc.SetSensorsEnabled=[](void*,bool){return true;};
    struct Fixture {unsigned rumble=0,led=0;Uint8 rgb[3]{};int player=-1;} fixture;desc.userdata=&fixture;
    unsigned& rumbleCalls=fixture.rumble;
    desc.Rumble=[](void* p,Uint16,Uint16){++static_cast<Fixture*>(p)->rumble;return true;};
    desc.SetLED=[](void* p,Uint8 r,Uint8 g,Uint8 b){auto& f=*static_cast<Fixture*>(p);++f.led;f.rgb[0]=r;f.rgb[1]=g;f.rgb[2]=b;return true;};
    desc.SetPlayerIndex=[](void* p,int index){static_cast<Fixture*>(p)->player=index;};
    desc.SendEffect=[](void*,const void*,int){return true;};
    const auto id=SDL_AttachVirtualJoystick(&desc);if(!id)return 21;
    auto* joystick=SDL_OpenJoystick(id);ControllerInput input;
    if(!joystick||!input.start(id))return 22;
    input.poll(true);
    float gyro[3]={.1f,.2f,.3f},accel[3]={0,SDL_STANDARD_GRAVITY,0};
    SDL_SendJoystickVirtualSensorData(joystick,SDL_SENSOR_GYRO,10000000,gyro,3);
    SDL_SendJoystickVirtualSensorData(joystick,SDL_SENSOR_ACCEL,10000000,accel,3);
    SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,.25f,.75f,1);
    SDL_SetJoystickVirtualTouchpad(joystick,0,1,true,1,0,1);
    auto first=input.poll(true);bool ok=first.motionValid&&std::abs(first.accel[1]-1)<1e-5&&std::abs(first.gyro[2]-.3f)<1e-5;
    ok&=first.motionSampleCount>0;
    first=input.poll(true);
    ok&=first.touches[0].id>=0&&first.touches[1].id>=0&&first.touches[0].id!=first.touches[1].id&&first.touches[0].x==479&&first.touches[0].y==809;
    SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,.5f,.5f,1);auto moved=input.poll(true);ok&=moved.touches[0].id==first.touches[0].id&&moved.touches[0].x==959;
    SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,0,0,0);auto up=input.poll(true);ok&=up.touches[0].id==-1;
    // Both edges arrive between UI ticks: a tap must still produce down then up.
    SDL_SetJoystickVirtualTouchpad(joystick,0,0,true,.4f,.4f,1);SDL_UpdateGamepads();
    SDL_SetJoystickVirtualTouchpad(joystick,0,0,false,.4f,.4f,0);SDL_UpdateGamepads();
    auto tapDown=input.poll(true),tapUp=input.poll(true);ok&=tapDown.touches[0].id>=0&&tapUp.touches[0].id<0;
    auto click=touchpadPressOnly(tapDown);
    ok&=click.touches[0].id<0&&!(click.buttons&ControllerState::Touchpad);
    tapDown.buttons|=ControllerState::Touchpad;
    click=touchpadPressOnly(tapDown);
    ok&=click.touches[0].id<0&&(click.buttons&ControllerState::Touchpad);
    ok&=input.calibrate();
    gyro[0]=.01f;gyro[1]=.02f;gyro[2]=.03f;
    for(int i=0;i<121;++i){SDL_SendJoystickVirtualSensorData(joystick,SDL_SENSOR_GYRO,20000000+i*1000000,gyro,3);input.poll(true);}
    auto calibrated=input.poll(true);ok&=std::abs(calibrated.gyro[0])<1e-5&&std::abs(calibrated.gyro[2])<1e-5;
    ControllerFeedback f;f.rumble=true;f.left=5;input.feedback(f,true);ok&=rumbleCalls>0;
    const auto before=rumbleCalls;ok&=input.poll(false)==ControllerState{};ok&=rumbleCalls>before;
    // Console light bar / player indicator: applied when focused; a change while unfocused
    // is kept and applied when focus returns.
    ControllerFeedback lights;lights.led=true;lights.ledColor={255,64,0};lights.playerIndex=true;lights.player=2;
    input.feedback(lights,true);
    ok&=fixture.led>0&&fixture.rgb[0]==255&&fixture.rgb[1]==64&&fixture.rgb[2]==0&&fixture.player==2;
    ControllerFeedback later;later.led=true;later.ledColor={0,0,255};input.feedback(later,false);
    ok&=fixture.rgb[2]==0;
    input.feedback(ControllerFeedback{},true);ok&=fixture.rgb[0]==0&&fixture.rgb[2]==255;
    ControllerFeedback merged;merged.merge(lights);merged.merge(later);ok&=merged.led&&merged.ledColor[2]==255&&merged.playerIndex&&merged.player==2;
    // Held RT must never pulse neutral or become LT; focus loss releases it,
    // and returning focus must resume the held physical state without reconnect.
    SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,-32768);
    SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,32767);
    for(int n=0;n<250;++n){const auto held=input.poll(true);ok&=held.inputActive&&held.r2==255&&held.l2==0;}
    ok&=input.poll(false)==ControllerState{};
    const auto resumed=input.poll(true);ok&=resumed.inputActive&&resumed.r2==255&&resumed.l2==0;
    SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_LEFT_TRIGGER,32767);
    SDL_SetJoystickVirtualAxis(joystick,SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,-32768);
    const auto brake=input.poll(true);ok&=brake.l2==255&&brake.r2==0;
    ControllerFeedback bounded;for(int i=0;i<20;++i){ControllerFeedback packet;packet.haptics.resize(120,1);bounded.merge(std::move(packet));ok&=bounded.haptics.size()<=600;}
    input.stop();SDL_CloseJoystick(joystick);SDL_DetachVirtualJoystick(id);SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    std::cout<<"VIRTUAL_INPUT motion_touch_lifecycle_focus_feedback_bounded="<<ok<<" REAL_PS5_NOT_TESTED=1\n";return ok?0:23;
}
// 谁按键就用谁 (PS5 手柄控制): two virtual pads; the one whose button went down last
// is read. Real pads on the test machine may also be open, so only names of the
// virtual pads are asserted.
int followInput(){
    using namespace veyra::remoteplay;
    if(!SDL_InitSubSystem(SDL_INIT_GAMEPAD))return 30;
    // Distinct unknown product ids: pads with the same vendor/product share one
    // SDL mapping and so one reported name.
    auto attach=[](const char* name,Uint16 product){
        SDL_VirtualJoystickDesc desc;SDL_INIT_INTERFACE(&desc);desc.type=SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.vendor_id=0x1209;desc.product_id=product;desc.name=name;
        desc.naxes=6;desc.nbuttons=15;desc.button_mask=(1u<<15)-1;desc.axis_mask=63;
        return SDL_AttachVirtualJoystick(&desc);
    };
    const auto a=attach("Veyra follow pad A",0x5641),b=attach("Veyra follow pad B",0x5642);if(!a||!b)return 31;
    auto* ja=SDL_OpenJoystick(a);auto* jb=SDL_OpenJoystick(b);if(!ja||!jb)return 32;
    const auto press=[&](SDL_Joystick* j,bool down){SDL_SetJoystickVirtualButton(j,SDL_GAMEPAD_BUTTON_SOUTH,down);};
    ControllerInput input;if(!input.start())return 33;
    input.setFollowLastPressed(true);
    bool ok=true;
    const auto check=[&](bool pass,const char* step){if(!pass)std::cout<<"FOLLOW_STEP_FAILED "<<step<<" active="<<input.capabilities().name<<'\n';ok&=pass;};
    input.poll(true); // opens every pad
    press(jb,true);auto state=input.poll(true);
    check(input.capabilities().name=="Veyra follow pad B"&&(state.buttons&ControllerState::Cross),"press B");
    press(jb,false);input.poll(true);
    press(ja,true);state=input.poll(true);
    check(input.capabilities().name=="Veyra follow pad A"&&(state.buttons&ControllerState::Cross),"press A");
    press(ja,false);input.poll(true);
    // Without focus (and no background permission) a press does not take over.
    press(jb,true);input.poll(false);press(jb,false);input.poll(false);
    check(input.capabilities().name=="Veyra follow pad A","unfocused press B");
    // The read pad leaves: another open pad is read instead.
    SDL_CloseJoystick(ja);SDL_DetachVirtualJoystick(a);input.poll(true);
    check(input.capabilities().connected&&input.capabilities().name!="Veyra follow pad A","detach A");
    // Follow off: a press on another pad no longer switches.
    input.setFollowLastPressed(false);
    const auto before=input.capabilities().name;
    press(jb,true);input.poll(true);press(jb,false);input.poll(true);
    check(input.capabilities().name==before,"follow off");
    input.stop();
    SDL_CloseJoystick(jb);SDL_DetachVirtualJoystick(b);SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    std::cout<<"FOLLOW_INPUT last_pressed_switch_focus_detach_off="<<ok<<" REAL_PS5_NOT_TESTED=1\n";return ok?0:34;
}
int main(int argc,char** argv){
    if(argc==2&&std::string_view(argv[1])=="--virtual")return virtualInput();
    if(argc==2&&std::string_view(argv[1])=="--follow")return followInput();
    if(argc==2&&std::string_view(argv[1])=="--control-stress"){
        for(int i=0;i<200;++i){
            veyra::source::RemotePlaySessionSource s;veyra::source::RemotePlayConnectDesc request;
            request.controlOnly=true;request.request.host="invalid://host";
            if(s.connect(std::move(request)))return 11;
            s.close();if(s.alive())return 12;
        }
        std::cout<<"CONTROL_STRESS_PASS iterations=200 PS5_NOT_TESTED=1\n";
        return 0;
    }
    if(argc==2&&std::string_view(argv[1])=="--discover"){
        const auto report=veyra::remoteplay::discoverLocalPs5({});
        for(const auto& line:report.diagnostics)std::cout<<line<<'\n';
        for(const auto& host:report.hosts)std::cout<<"PS5_HOST="<<host.host<<" standby="<<host.standby<<'\n';
        std::cout<<"DISCOVERY_RESULT hosts="<<report.hosts.size()<<" error="<<report.error<<'\n';
        return report.error&&report.hosts.empty()?5:0;
    }
    std::stop_source cancelled;cancelled.request_stop();
    if(!veyra::remoteplay::discoverLocalPs5(cancelled.get_token()).hosts.empty())return 6;
    veyra::source::RemotePlaySessionSourceTestAccess::mailbox();
    veyra::source::RemotePlaySessionSourceTestAccess::aimDispatchTrace();
    veyra::source::RemotePlaySessionSourceTestAccess::independentMouseCapture();
    veyra::source::RemotePlaySessionSourceTestAccess::mouseLookDispatch();
    vehicleFlightBindings();
    vehicleEntryDetection();
    veyra::source::RemotePlaySessionSourceTestAccess::controlOnlyBoundary();
    if(!veyra::source::RemotePlaySessionSourceTestAccess::slowConsumer())return 44;
    veyra::source::RemotePlaySessionSource source;
    for(int i=0;i<3;++i){
        veyra::source::RemotePlayConnectDesc request;request.request.host="invalid://host";
        if(source.connect(std::move(request)))return 1;
        source.close();if(source.info().opened)return 2;
    }
    veyra::remoteplay::ControllerInput input;
    if(!input.start()){std::cerr<<"SDL_GAMEPAD_INITIALIZATION_FAILED\n";return 3;}
    for(int i=0;i<3;++i)if(input.poll(false)!=veyra::remoteplay::ControllerState{})return 4;
    input.stop();input.stop();
    std::cout<<"REMOTEPLAY_BOUNDARY_PASS invalid_connect_reopen=3 decoded_latest_mailbox=1 control_only_boundary=1 SDL_initialized=1 unfocused_neutral=1 PS5_NOT_TESTED=1\n";
    return 0;
}
