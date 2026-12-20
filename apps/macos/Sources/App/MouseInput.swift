// The mouse for games with analog controls on the Mac (docs/plans/2026-12-18-mac-mouse-paddle.md): a dial or
// trackball follows the motion, buttons 1-3 are the left / right / middle buttons - the physical ids of the
// desktop app's InputRouter (ms:dx, ms:dy, ms:x, ms:y, ms:wheel, ms:left ...), which the frontend core's
// default bindings of another core's layout already use (Arkanoid's dial = ms:dx).
//
// Read raw from IOHID (Input Monitoring permission): the wheel's counts arrive without the system's scroll
// acceleration. The TAITO USB Paddle & Trackball Controller (Egret II mini) is not a mouse here: its values go to
// the frontend core's rnf_paddle ("pd:" ids, its own speeds and buttons;
// docs/plans/2026-12-18-paddle-trackball-all-platforms.md), whether or not the game takes the pointer.
// SPDX-License-Identifier: GPL-2.0-or-later
#if os(macOS)
import AppKit
import IOKit
import IOKit.hid

final class MouseInput {
    static let stickCounts: Float = 400, leverNotch: Float = 0.1
    /// Raw counts per dial unit and frame of a mouse (the desktop's kDialPixels).
    static let dialCounts: Float = 40

    private let manager = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
    private let lock = NSLock()
    private var dx: Float = 0, dy: Float = 0        // dial units since the last frame (lock)
    private var x: Float = 0, y: Float = 0, lever: Float = 0
    private var pressed: [String: Bool] = [:]       // ms: ids (lock)
    private(set) var opened = false
    /// The game has the mouse (main thread): the pointer is hidden and held still, motion goes to the game.
    private(set) var captured = false
    /// A game plays (not behind a menu, the app active; main thread): the paddle controller's values go to it.
    private var paddleLive = false
    weak var input: InputManager?

    /// The TAITO Paddle & Trackball (rnf_paddle): its report parsed by the core, its "pd:" ids.
    let paddle = rnf_paddle_new()!
    /// Plugged in (main thread; IOKit's notifications, which need no permission).
    private(set) var paddleConnected = false {
        didSet { if paddleConnected != oldValue { onPaddleChange?() } }
    }
    var onPaddleChange: (() -> Void)?
    private var notifyPort: IONotificationPortRef?
    private var arrived: io_iterator_t = 0, left: io_iterator_t = 0

    init() {
        IOHIDManagerSetDeviceMatching(manager, [kIOHIDDeviceUsagePageKey: kHIDPage_GenericDesktop,
                                                kIOHIDDeviceUsageKey: kHIDUsage_GD_Mouse] as CFDictionary)
        let me = Unmanaged.passUnretained(self).toOpaque()
        IOHIDManagerRegisterInputValueCallback(manager, { ctx, _, _, value in
            guard let ctx else { return }
            Unmanaged<MouseInput>.fromOpaque(ctx).takeUnretainedValue().handle(value)
        }, me)
        IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), CFRunLoopMode.defaultMode.rawValue)
        watchPaddle()
    }

    deinit { rnf_paddle_free(paddle) }

    /// IOKit matching notifications for the paddle controller (vendor / product): arrivals and removals.
    private func watchPaddle() {
        guard let port = IONotificationPortCreate(kIOMainPortDefault) else { return }
        notifyPort = port
        CFRunLoopAddSource(CFRunLoopGetMain(), IONotificationPortGetRunLoopSource(port).takeUnretainedValue(), .defaultMode)
        let me = Unmanaged.passUnretained(self).toOpaque()
        func matching() -> CFDictionary {
            let d = IOServiceMatching(kIOHIDDeviceKey) as NSMutableDictionary
            d[kIOHIDVendorIDKey] = Int(RNF_PADDLE_VENDOR)
            d[kIOHIDProductIDKey] = Int(RNF_PADDLE_PRODUCT)
            return d
        }
        let callback: IOServiceMatchingCallback = { ctx, iterator in
            guard let ctx else { return }
            Unmanaged<MouseInput>.fromOpaque(ctx).takeUnretainedValue().paddleDevicesChanged(iterator)
        }
        IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, matching(), callback, me, &arrived)
        IOServiceAddMatchingNotification(port, kIOTerminatedNotification, matching(), callback, me, &left)
        paddleDevicesChanged(arrived)
        paddleDevicesChanged(left)
    }

    private func paddleDevicesChanged(_ iterator: io_iterator_t) {
        var any = false
        while case let s = IOIteratorNext(iterator), s != 0 { any = true; IOObjectRelease(s) }
        guard any else { return }
        // Count what is there now (an arrival and a removal can come in either order).
        var it: io_iterator_t = 0
        let d = IOServiceMatching(kIOHIDDeviceKey) as NSMutableDictionary
        d[kIOHIDVendorIDKey] = Int(RNF_PADDLE_VENDOR)
        d[kIOHIDProductIDKey] = Int(RNF_PADDLE_PRODUCT)
        var count = 0
        if IOServiceGetMatchingServices(kIOMainPortDefault, d, &it) == KERN_SUCCESS {
            while case let s = IOIteratorNext(it), s != 0 { count += 1; IOObjectRelease(s) }
            IOObjectRelease(it)
        }
        paddleConnected = count > 0
        NSLog("ReplayNES: paddle & trackball %@", paddleConnected ? "connected" : "not connected")
        if paddleConnected { requestAndOpen() } else { rnf_paddle_release(paddle, input?.handle) }
        input?.updateMouseCapture()   // the menus' polling of the paddle
    }

    /// Opens the mice, asking for Input Monitoring when it is not given yet (the dialog once; System Settings later).
    private func requestAndOpen() {
        openIfNeeded()
        if !opened && IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted {
            _ = IOHIDRequestAccess(kIOHIDRequestTypeListenEvent)
        }
    }

    /// Opens the mice (asks for Input Monitoring the first time). Started when a game that uses the mouse plays.
    func openIfNeeded() {
        guard !opened else { return }
        guard IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) == kIOHIDAccessTypeGranted else {
            NSLog("ReplayNES: mouse input: no Input Monitoring permission")
            return
        }
        let r = IOHIDManagerOpen(manager, IOOptionBits(kIOHIDOptionsTypeNone))
        opened = r == kIOReturnSuccess
        NSLog("ReplayNES: mouse input %@ (IOHIDManagerOpen %d)", opened ? "open" : "not open", r)
    }

    /// Main thread: a game plays (or a menu / the library / another app took over: nothing held, nothing pending).
    func setPaddleLive(_ on: Bool) {
        guard on != paddleLive else { return }
        paddleLive = on
        // Both ways: a turn made in the menus is not the game's, nor the game's the menus'.
        rnf_paddle_release(paddle, input?.handle)
        if on, paddleConnected { requestAndOpen() }
    }

    /// Main thread: the game takes the mouse, or gives it back (a menu, the library, Esc, the app inactive).
    func setCaptured(_ on: Bool) {
        var on = on
        if on {
            openIfNeeded()
            // Without Input Monitoring nothing arrives: the pointer stays the user's (2026-12-18: a rebuilt app's
            // new signature no longer matched the permission, IOHID gave nothing and the held pointer left the
            // user with no mouse at all). Ask once; the game gets the mouse once it is allowed.
            if !opened {
                if IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted {
                    _ = IOHIDRequestAccess(kIOHIDRequestTypeListenEvent)
                }
                on = false
            }
        }
        guard on != captured else { return }
        captured = on
        if on { NSCursor.hide(); CGAssociateMouseAndMouseCursorPosition(0) }
        else { CGAssociateMouseAndMouseCursorPosition(1); NSCursor.unhide() }
        lock.lock()
        dx = 0; dy = 0
        if !on { x = 0; y = 0; lever = 0 }
        let held = pressed.filter(\.value).map(\.key)
        if !on { pressed.removeAll() }
        lock.unlock()
        if !on, let h = input?.handle { for id in held { rn_input_set_pressed(h, id, 0) } }
    }

    private func handle(_ value: IOHIDValue) {
        let e = IOHIDValueGetElement(value)
        let page = Int(IOHIDElementGetUsagePage(e)), usage = Int(IOHIDElementGetUsage(e))
        let raw = IOHIDValueGetIntegerValue(value)
        let device = IOHIDElementGetDevice(e)
        let vendor = IOHIDDeviceGetProperty(device, kIOHIDVendorIDKey as CFString) as? Int ?? 0
        let product = IOHIDDeviceGetProperty(device, kIOHIDProductIDKey as CFString) as? Int ?? 0
        if rnf_paddle_is_device(Int32(vendor), Int32(product)) != 0 {
            handlePaddle(page: page, usage: usage, value: raw)
            return
        }
        guard captured else { return }
        let v = Float(raw)
        if page == kHIDPage_GenericDesktop {
            guard v != 0 else { return }
            lock.lock()
            switch usage {
            case kHIDUsage_GD_X:
                dx += v / Self.dialCounts
                x = min(1, max(-1, x + v / Self.stickCounts))
            case kHIDUsage_GD_Y:
                dy += v / Self.dialCounts
                y = min(1, max(-1, y + v / Self.stickCounts))
            case kHIDUsage_GD_Wheel:
                lever = min(1, max(-1, lever + v * Self.leverNotch))
            default: break
            }
            lock.unlock()
            input?.setMouseAxes(x: x, y: y, lever: lever)
        } else if page == kHIDPage_Button {
            let id = usage == 1 ? "ms:left" : usage == 2 ? "ms:right" : usage == 3 ? "ms:middle" : nil
            guard let id, let h = input?.handle else { return }
            lock.lock(); pressed[id] = v != 0; lock.unlock()
            rn_input_set_pressed(h, id, v != 0 ? 1 : 0)
        }
    }

    /// The paddle controller (main thread, IOHID's run loop): a button press waited for by Controls › Paddle &
    /// Trackball › Buttons, or the game's input while one plays.
    private func handlePaddle(page: Int, usage: Int, value: Int) {
        guard let input else { return }
        if page == kHIDPage_Button {
            // A release always reaches the core (its held state; a press after the menus is a new press).
            if input.routePaddleButton(usage, value != 0), value != 0 { return }
            guard paddleLive || value == 0 else { return }
            rnf_paddle_button(paddle, input.handle, Int32(usage), value != 0 ? 1 : 0)
        } else if page == kHIDPage_GenericDesktop, value != 0 {
            // The motion goes to the core in the menus too: the paddle steps them (InputManager.onPaddleSteps).
            let v = Int32(truncatingIfNeeded: value)
            switch usage {
            case kHIDUsage_GD_X: rnf_paddle_motion(paddle, 0, v, 0)
            case kHIDUsage_GD_Y: rnf_paddle_motion(paddle, 0, 0, v)
            case kHIDUsage_GD_Wheel: rnf_paddle_motion(paddle, -v, 0, 0)   // the paddle: right = negative
            default: break
            }
        }
    }

    /// Emulation thread, before a frame's input is sampled: the motion since the last frame (dial units).
    func takeMotion() -> (Float, Float) {
        lock.lock(); defer { lock.unlock() }
        let m = (dx, dy)
        dx = 0; dy = 0
        return m
    }
}
#endif
