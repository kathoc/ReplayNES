// The mouse for games with analog controls on the Mac (docs/plans/2026-12-18-mac-mouse-paddle.md): a dial or
// trackball follows the motion, buttons 1-3 are the left / right / middle buttons - the physical ids of the
// desktop app's InputRouter (ms:dx, ms:dy, ms:x, ms:y, ms:wheel, ms:left ...), which the frontend core's
// default bindings of another core's layout already use (Arkanoid's dial = ms:dx).
//
// Read raw from IOHID (Input Monitoring permission): the wheel's counts arrive without the system's scroll
// acceleration. The TAITO USB Paddle & Trackball Controller (Egret II mini; 0x0ae4:0x0701, measured 2026-12-18)
// reports its paddle as the wheel (right = negative, about 8x the trackball's counts) and its buttons as
// usages 23-30: the paddle turns the dial with the trackball, pink / white / blue are buttons 1-3.
// SPDX-License-Identifier: GPL-2.0-or-later
#if os(macOS)
import AppKit
import IOKit.hid

final class MouseInput {
    /// The TAITO paddle & trackball: its paddle is the wheel.
    static let taitoVendor = 0x0ae4, taitoProduct = 0x0701
    /// Raw counts per dial unit and frame (the desktop's kDialPixels counts accelerated pointer pixels, 40;
    /// a raw count is far coarser): the trackball about 1.7 counts a frame turned by hand, the paddle about 15;
    /// 8 / 40 at first, twice as fast after the user tried Arkanoid ("2段階くらい感度を上げて")
    /// (measured 2026-12-18). The dial is a speed past the core's dead zone (InputManager.beginMouseFrame).
    /// Tunable while trying them: defaults write <bundle id> mouseTrackballCounts / mousePaddleCounts.
    static var trackballCounts: Float { tuned("mouseTrackballCounts", 4) }
    static var paddleCounts: Float { tuned("mousePaddleCounts", 20) }
    static let stickCounts: Float = 400, leverNotch: Float = 0.1
    private static func tuned(_ key: String, _ value: Float) -> Float {
        let v = UserDefaults.standard.double(forKey: key)
        return v > 0 ? Float(v) : value
    }

    private let manager = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
    private let lock = NSLock()
    private var dx: Float = 0, dy: Float = 0        // dial units since the last frame (lock)
    private var x: Float = 0, y: Float = 0, lever: Float = 0
    private var pressed: [String: Bool] = [:]
    private var buttonsDown: [Int: Bool] = [:]       // by HID button usage (lock)
    private func idFor(taito: Bool, usage: Int) -> String? {
        if taito { return [29: "ms:left", 30: "ms:left", 23: "ms:coin", 24: "ms:start", 26: "ms:right"][usage] }
        return [1: "ms:left", 2: "ms:right", 3: "ms:middle"][usage]
    }
    private(set) var opened = false
    /// The game has the mouse (main thread): the pointer is hidden and held still, motion goes to the game.
    private(set) var captured = false
    weak var input: InputManager?

    init() {
        IOHIDManagerSetDeviceMatching(manager, [kIOHIDDeviceUsagePageKey: kHIDPage_GenericDesktop,
                                                kIOHIDDeviceUsageKey: kHIDUsage_GD_Mouse] as CFDictionary)
        let me = Unmanaged.passUnretained(self).toOpaque()
        IOHIDManagerRegisterInputValueCallback(manager, { ctx, _, _, value in
            guard let ctx else { return }
            Unmanaged<MouseInput>.fromOpaque(ctx).takeUnretainedValue().handle(value)
        }, me)
        IOHIDManagerScheduleWithRunLoop(manager, CFRunLoopGetMain(), CFRunLoopMode.defaultMode.rawValue)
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
        if !on { pressed.removeAll(); buttonsDown.removeAll() }
        lock.unlock()
        if !on, let h = input?.handle { for id in held { rn_input_set_pressed(h, id, 0) } }
    }

    private func handle(_ value: IOHIDValue) {
        guard captured else { return }
        let e = IOHIDValueGetElement(value)
        let page = Int(IOHIDElementGetUsagePage(e)), usage = Int(IOHIDElementGetUsage(e))
        let v = Float(IOHIDValueGetIntegerValue(value))
        let device = IOHIDElementGetDevice(e)
        let vendor = IOHIDDeviceGetProperty(device, kIOHIDVendorIDKey as CFString) as? Int ?? 0
        let product = IOHIDDeviceGetProperty(device, kIOHIDProductIDKey as CFString) as? Int ?? 0
        let taito = vendor == Self.taitoVendor && product == Self.taitoProduct
        if page == kHIDPage_GenericDesktop {
            guard v != 0 else { return }
            lock.lock()
            switch usage {
            case kHIDUsage_GD_X:
                dx += v / Self.trackballCounts
                x = min(1, max(-1, x + v / Self.stickCounts))
            case kHIDUsage_GD_Y:
                dy += v / Self.trackballCounts
                y = min(1, max(-1, y + v / Self.stickCounts))
            case kHIDUsage_GD_Wheel:
                if taito { dx -= v / Self.paddleCounts }   // the paddle: right = negative = the dial to the right
                else { lever = min(1, max(-1, lever + v * Self.leverNotch)) }
            default: break
            }
            lock.unlock()
            input?.setMouseAxes(x: x, y: y, lever: lever)
        } else if page == kHIDPage_Button {
            // The TAITO controller (the user's choice, 2026-12-18): the two purple buttons fire (button 1), pink
            // is the coin, light blue the start, white button 2. Another mouse: left / right / middle.
            let id: String?
            if taito {
                switch usage {
                case 29, 30: id = "ms:left"
                case 23: id = "ms:coin"
                case 24: id = "ms:start"
                case 26: id = "ms:right"
                default: id = nil
                }
            } else {
                id = usage == 1 ? "ms:left" : usage == 2 ? "ms:right" : usage == 3 ? "ms:middle" : nil
            }
            guard let id, let h = input?.handle else { return }
            // Two buttons on one id (the purple pair): held while either is.
            lock.lock()
            buttonsDown[usage] = v != 0
            let down = buttonsDown.contains { $0.value && idFor(taito: taito, usage: $0.key) == id }
            pressed[id] = down
            lock.unlock()
            rn_input_set_pressed(h, id, down ? 1 : 0)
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
