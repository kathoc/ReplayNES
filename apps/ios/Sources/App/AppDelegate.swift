// UIKit delegates for what SwiftUI's App has no API for: the supported orientations
// (OrientationLock) and every URL of a multi-item "Open in" (SceneDelegate).
// SPDX-License-Identifier: GPL-2.0-or-later
import GameController
import UIKit

/// UIApplicationDelegate for what SwiftUI's App has no API for: the supported orientations and
/// the scene delegate below.
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        // The build in the log: which build ran is read from here (devicectl's list of apps is wrong for TestFlight builds).
        let info = Bundle.main.infoDictionary
        ControllerLog.write("launch \(info?["CFBundleShortVersionString"] as? String ?? "?") (\(info?["CFBundleVersion"] as? String ?? "?"))")
        KeyboardWatch.start()
        ArrowKeys.watch()
        return true
    }

    func application(_ application: UIApplication, supportedInterfaceOrientationsFor window: UIWindow?) -> UIInterfaceOrientationMask {
        UIDevice.current.userInterfaceIdiom == .phone ? OrientationLock.current.mask : .all
    }

    func application(_ application: UIApplication, configurationForConnecting connectingSceneSession: UISceneSession,
                     options: UIScene.ConnectionOptions) -> UISceneConfiguration {
        let c = UISceneConfiguration(name: nil, sessionRole: connectingSceneSession.role)
        c.delegateClass = SceneDelegate.self
        return c
    }
}

/// Files opened from other apps. SwiftUI's onOpenURL hands over only the first URL of a
/// multi-item open (Files › select several › Share › ReplayNES delivers one UIOpenURLAction with
/// every file), so the scene delegate takes all of them, at launch and while running. SwiftUI keeps
/// creating the window; this class only sees the URL contexts.
final class SceneDelegate: NSObject, UIWindowSceneDelegate {
    var window: UIWindow?

    func scene(_ scene: UIScene, willConnectTo session: UISceneSession, options connectionOptions: UIScene.ConnectionOptions) {
        deliver(connectionOptions.urlContexts)
    }

    func scene(_ scene: UIScene, openURLContexts URLContexts: Set<UIOpenURLContext>) {
        deliver(URLContexts)
    }

    private func deliver(_ contexts: Set<UIOpenURLContext>) {
        guard !contexts.isEmpty else { return }
        NSLog("ReplayNES: open \(contexts.count) URL(s)")
        AppModel.shared.open(urls: contexts.map(\.url))
    }
}

/// The arrow keys are the app's navigation (the library, the Quick Menu, dialogs), ahead of UIKit's own: iPadOS's
/// keyboard focus took the up / left arrow to the library's search field, opened the keyboard and the arrows then
/// moved nothing (2026-12-20; LibraryFocusUITests reproduces it). Key commands with priority over the system's
/// behaviour on each window's root view controller (SwiftUI's hosting controller: in every responder chain; the
/// app delegate SwiftUI wraps is not). While a text field is edited they are taken off: its arrows move its caret.
enum ArrowKeys {
    private static let inputs = [UIKeyCommand.inputUpArrow, UIKeyCommand.inputDownArrow,
                                 UIKeyCommand.inputLeftArrow, UIKeyCommand.inputRightArrow]
    private static var editing = 0

    static func watch() {
        let nc = NotificationCenter.default
        for name in [UIWindow.didBecomeKeyNotification, UIWindow.didBecomeVisibleNotification] {
            nc.addObserver(forName: name, object: nil, queue: .main) { n in
                if let w = n.object as? UIWindow { update(w) }
            }
        }
        nc.addObserver(forName: UITextField.textDidBeginEditingNotification, object: nil, queue: .main) { _ in
            editing += 1; updateAll()
        }
        nc.addObserver(forName: UITextField.textDidEndEditingNotification, object: nil, queue: .main) { _ in
            editing = max(0, editing - 1); updateAll()
        }
    }

    private static func updateAll() {
        UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }.flatMap(\.windows).forEach(update)
    }

    private static func update(_ w: UIWindow) {
        if !(w.gestureRecognizers ?? []).contains(where: { $0 is PressWatch }) { w.addGestureRecognizer(PressWatch()) }
        guard let vc = w.rootViewController else { return }
        let ours = vc.keyCommands?.filter { $0.action == #selector(UIViewController.replaynesArrowKey(_:)) } ?? []
        if editing > 0 { ours.forEach(vc.removeKeyCommand); return }
        guard ours.isEmpty else { return }
        for input in inputs {
            let c = UIKeyCommand(input: input, modifierFlags: [], action: #selector(UIViewController.replaynesArrowKey(_:)))
            c.wantsPriorityOverSystemBehavior = true
            vc.addKeyCommand(c)
        }
    }

    fileprivate static func pressed(_ input: String?) {
        let n: NavInput = input == UIKeyCommand.inputUpArrow ? .up : input == UIKeyCommand.inputDownArrow ? .down
            : input == UIKeyCommand.inputLeftArrow ? .left : .right
        ControllerLog.event("arrow key \(n)")
        AppModel.shared.handleNav(n)
    }
}

/// For the controller log: every press a window sees (a key's code or a press type), then it steps aside.
final class PressWatch: UIGestureRecognizer {
    override init(target: Any? = nil, action: Selector? = nil) {
        super.init(target: target, action: action)
        cancelsTouchesInView = false
        delaysTouchesBegan = false
        delaysTouchesEnded = false
    }
    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent) {
        for p in presses {
            ControllerLog.event("press: type \(p.type.rawValue)" + (p.key.map { " key \($0.keyCode.rawValue) \"\($0.charactersIgnoringModifiers)\"" } ?? ""))
        }
        state = .failed
    }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) { state = .failed }
}

extension UIViewController {
    @objc fileprivate func replaynesArrowKey(_ c: UIKeyCommand) { ArrowKeys.pressed(c.input) }
}

/// For the controller log (a device's evidence): keyboards connecting (a game controller may also be one) and the
/// on-screen keyboard showing, with who has the focus then.
enum KeyboardWatch {
    static func start() {
        let nc = NotificationCenter.default
        nc.addObserver(forName: .GCKeyboardDidConnect, object: nil, queue: .main) { n in
            ControllerLog.write("keyboard connected: \((n.object as? GCKeyboard)?.vendorName ?? "?")")
        }
        nc.addObserver(forName: .GCKeyboardDidDisconnect, object: nil, queue: .main) { n in
            ControllerLog.write("keyboard disconnected: \((n.object as? GCKeyboard)?.vendorName ?? "?")")
        }
        if let k = GCKeyboard.coalesced { ControllerLog.write("keyboard at launch: \(k.vendorName ?? "?")") }
        // In the background iPadOS may let the controllers go: when the app came and went is in the log too.
        nc.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil, queue: .main) { _ in
            ControllerLog.write("app active")
        }
        nc.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { _ in
            ControllerLog.write("app in background")
        }
        // Which way UIKit's focus moved and where to (a device's D-pad: an arrow key, a press, or none).
        nc.addObserver(forName: UIFocusSystem.didUpdateNotification, object: nil, queue: .main) { n in
            guard let c = n.userInfo?[UIFocusSystem.focusUpdateContextUserInfoKey] as? UIFocusUpdateContext else { return }
            let next = c.nextFocusedItem.map { String(describing: type(of: $0)) } ?? "none"
            ControllerLog.write("focus moved to \(next), heading \(c.focusHeading.rawValue)")
        }
        nc.addObserver(forName: UIResponder.keyboardWillShowNotification, object: nil, queue: .main) { _ in
            ControllerLog.write("keyboard shown; first responder \(FirstResponder.find().map { String(describing: type(of: $0)) } ?? "none")")
        }
    }
}

/// The first responder (UIKit has no getter): an action sent to nil reaches it.
private final class FirstResponder: NSObject {
    private static weak var found: UIResponder?
    static func find() -> UIResponder? {
        found = nil
        UIApplication.shared.sendAction(#selector(UIResponder.replaynesReportFirstResponder), to: nil, from: nil, for: nil)
        return found
    }
    fileprivate static func report(_ r: UIResponder) { found = r }
}

extension UIResponder {
    @objc fileprivate func replaynesReportFirstResponder() { FirstResponder.report(self) }
}
