// iPhone / iPad: the TAITO Paddle & Trackball through GameController's GCMouse (apps read no HID on iOS;
// docs/plans/2026-12-18-paddle-trackball-all-platforms.md). Found by its name (rnf_paddle_is_device_name); the
// trackball's motion and the scroll (the paddle: the wheel) go to the core's rnf_paddle. Its buttons are HID
// usages 22-30, past a mouse's usual three: taken as GCMouse button numbers (left 1, right 2, middle 3, then the
// auxiliary buttons) and logged (ControllerLog) - not measured on a device yet.
// SPDX-License-Identifier: GPL-2.0-or-later
#if os(iOS)
import GameController

final class PaddleGCMouse {
    let paddle = rnf_paddle_new()!
    weak var input: InputManager?
    var onChange: (() -> Void)?
    /// A game plays (main thread): the controller's values go to it.
    var live = false {
        // Both ways: a turn made in the menus is not the game's, nor the game's the menus'.
        didSet { if live != oldValue { rnf_paddle_release(paddle, input?.handle) } }
    }
    private var mice: [ObjectIdentifier: GCMouse] = [:]
    private(set) var connected = false {
        didSet { if connected != oldValue { onChange?() } }
    }

    init() {
        let nc = NotificationCenter.default
        nc.addObserver(forName: .GCMouseDidConnect, object: nil, queue: .main) { [weak self] n in
            if let m = n.object as? GCMouse { self?.attach(m) }
        }
        nc.addObserver(forName: .GCMouseDidDisconnect, object: nil, queue: .main) { [weak self] n in
            guard let self, let m = n.object as? GCMouse else { return }
            ControllerLog.write("mouse disconnected: \(m.vendorName ?? "?") (\(m.productCategory))")
            if mice.removeValue(forKey: ObjectIdentifier(m)) != nil {
                connected = !mice.isEmpty
                rnf_paddle_release(paddle, input?.handle)
                input?.updateMouseCapture()   // the menus' polling of the paddle
            }
        }
        GCMouse.mice().forEach { attach($0) }
    }

    deinit { rnf_paddle_free(paddle) }

    private func attach(_ m: GCMouse) {
        let name = m.vendorName ?? ""
        ControllerLog.write("mouse connected: \(name) (\(m.productCategory))")
        guard rnf_paddle_is_device_name(name) != 0, let mi = m.mouseInput else { return }
        mice[ObjectIdentifier(m)] = m
        connected = true
        input?.updateMouseCapture()
        mi.mouseMovedHandler = { [weak self] _, dx, dy in
            guard let self else { return }   // the menus too: the paddle steps them (onPaddleSteps)
            rnf_paddle_motion(self.paddle, 0, Int32(dx.rounded()), Int32((-dy).rounded()))   // GameController: up +
        }
        mi.scroll.yAxis.valueChangedHandler = { [weak self] _, v in
            guard let self, v != 0 else { return }
            rnf_paddle_motion(self.paddle, Int32((-v).rounded()), 0, 0)   // the paddle: right = the wheel down
        }
        var buttons: [(Int, GCControllerButtonInput)] = [(1, mi.leftButton)]
        if let b = mi.rightButton { buttons.append((2, b)) }
        if let b = mi.middleButton { buttons.append((3, b)) }
        for (i, b) in (mi.auxiliaryButtons ?? []).enumerated() { buttons.append((4 + i, b)) }
        ControllerLog.write("paddle controller: \(buttons.count) buttons")
        for (number, b) in buttons {
            b.pressedChangedHandler = { [weak self] _, _, down in self?.button(number, down) }
        }
    }

    private func button(_ number: Int, _ down: Bool) {
        ControllerLog.event("paddle controller button \(number) \(down ? "down" : "up")")
        let usage = number   // a HID button usage, if GameController numbers them so (22-30)
        guard let input else { return }
        // A release always reaches the core (its held state; a press after the menus is a new press).
        if input.routePaddleButton(usage, down), down { return }
        guard live || !down else { return }
        rnf_paddle_button(paddle, input.handle, Int32(usage), down ? 1 : 0)
    }
}
#endif
