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
        GamepadEvents.watch()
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

    func sceneDidBecomeActive(_ scene: UIScene) {
        (scene as? UIWindowScene)?.windows.forEach(GamepadEvents.claim)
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

/// The app reads the game controllers itself (InputManager): without a GCEventInteraction iPadOS also turned the
/// D-pad into UIKit's focus moves, which went to the library's search field and opened the keyboard (2026-12-20).
/// Every window SwiftUI shows takes one (a window made later too: became visible / key). Logged to the controller
/// log, with the keyboard's showing and who has it, to see on a device whether the D-pad still reaches UIKit.
enum GamepadEvents {
    static func watch() {
        let nc = NotificationCenter.default
        for name in [UIWindow.didBecomeVisibleNotification, UIWindow.didBecomeKeyNotification] {
            nc.addObserver(forName: name, object: nil, queue: .main) { n in
                if let w = n.object as? UIWindow { claim(w) }
            }
        }
        nc.addObserver(forName: UIResponder.keyboardWillShowNotification, object: nil, queue: .main) { _ in
            let windows = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }.flatMap(\.windows)
            let claimed = windows.filter { w in w.interactions.contains { isClaim($0) } }.count
            ControllerLog.write("keyboard shown; first responder \(FirstResponder.find().map { String(describing: type(of: $0)) } ?? "none"), windows \(windows.count), claimed \(claimed)")
        }
    }

    static func claim(_ w: UIWindow) {
        guard #available(iOS 18.0, *), !w.interactions.contains(where: isClaim) else { return }
        let i = GCEventInteraction()
        i.handledEventTypes = .gamepad
        w.addInteraction(i)
        ControllerLog.write("gamepad events claimed: \(type(of: w)) root \(w.rootViewController.map { String(describing: type(of: $0)) } ?? "none")")
    }

    private static func isClaim(_ i: UIInteraction) -> Bool {
        if #available(iOS 18.0, *) { return i is GCEventInteraction }
        return false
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
