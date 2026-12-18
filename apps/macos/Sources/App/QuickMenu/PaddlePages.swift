// Settings › Controls › Paddle & Trackball (the frontend core's "controls.paddle" and "controls.paddle_buttons"):
// the TAITO Paddle & Trackball's speeds and what its buttons do (rnf_paddle;
// docs/plans/2026-12-18-paddle-trackball-all-platforms.md). Shared by the Mac and the iPhone / iPad menus, whose
// QMItem / QMContent have the same shape.
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

enum PaddlePages {
    /// Settings › Controls: the page's row while the controller is plugged in.
    static func link(_ input: InputManager) -> [QMItem] {
        guard input.paddleConnected else { return [] }
        return [QMItem(id: "paddle", icon: "dial.medium", title: String(localized: "Paddle & Trackball"),
                       detail: String(localized: "Speeds and buttons of the TAITO Paddle & Trackball"),
                       page: .paddle, verb: String(localized: "Open"))]
    }

    static func settings(_ input: InputManager, config c: InputCatalog.Config, menu: QuickMenuController) -> [QMItem] {
        [
            speed("paddleSpeed", "dial.medium", String(localized: "Paddle Speed"),
                  String(localized: "How far a turn of the paddle moves"), c.paddleSpeed) {
                input.setInputSetting(RNF_PADDLE_SPEED, $0)
            },
            speed("ballSpeed", "circle.circle", String(localized: "Trackball Speed"),
                  String(localized: "How far a roll of the trackball moves"), c.ballSpeed) {
                input.setInputSetting(RNF_PADDLE_BALL_SPEED, $0)
            },
            QMItem(id: "paddleButtons", icon: "gamecontroller", title: String(localized: "Buttons"),
                   detail: String(localized: "What each of its buttons does"), page: .paddleButtons,
                   verb: String(localized: "Open")),
        ]
    }

    /// A speed factor on the core's nine steps (0.25 - 4, 1 in the middle).
    private static func speed(_ id: String, _ icon: String, _ title: String, _ detail: String, _ value: Double,
                              _ set: @escaping (Double) -> Void) -> QMItem {
        let position = Double(rnf_paddle_speed_slider(value))
        return QMItem(id: id, icon: icon, title: title, detail: detail,
                      value: .slider(position, 0...1, String(format: "×%.2g", value)),
                      adjust: { d in set(rnf_paddle_speed_from_slider(Float(position + Double(d) / 8))) },
                      setFraction: { f in set(rnf_paddle_speed_from_slider(Float(f))) })
    }

    /// The game's actions, six a page: Enter waits for a button of the controller, which then does that action
    /// alone (InputManager.bindPaddleButton); X clears the action's paddle buttons.
    static func buttons(_ input: InputManager, config c: InputCatalog.Config, menu: QuickMenuController,
                        capturing: String?, setCapturing: @escaping (String?) -> Void) -> QMContent {
        let actions = InputCatalog.allActions.filter { $0.group != .hotkey || $0.id == "hk.menu" }
        var pages: [[InputAction]] = []
        var i = 0
        while i < actions.count { pages.append(Array(actions[i..<min(actions.count, i + 6)])); i += 6 }
        guard !pages.isEmpty else { return QMContent(items: []) }
        let k = min(menu.listPageIndex(.paddleButtons), pages.count - 1)
        let items = pages[k].map { a -> QMItem in
            let ids = c.inputs(for: a.id).filter { $0.hasPrefix("pd:") }.sorted()
            let names = ids.map { InputCatalog.displayName($0) }
            let waiting = capturing == a.id
            return QMItem(id: a.id, icon: "gamecontroller", title: a.label,
                          detail: names.isEmpty ? String(localized: "Not assigned · Enter, then press a button on the controller")
                                                : String(localized: "Assigned: \(names.joined(separator: ", "))"),
                          value: .text(waiting ? String(localized: "Press a button on the controller…")
                                               : (names.isEmpty ? String(localized: "None") : names.joined(separator: ", "))),
                          confirm: {
                              setCapturing(a.id)
                              input.captureHandler = { [weak menu] id in
                                  setCapturing(nil)
                                  if let id, id.hasPrefix("pd:") { input.bindPaddleButton(id, to: a.id) }
                                  menu?.touch()
                              }
                          },
                          x: ids.isEmpty ? nil : QMAction(label: String(localized: "Clear")) {
                              for id in ids { input.unbind(id, from: a.id) }
                          },
                          verb: String(localized: "Assign"))
        }
        return QMContent(items: items, pageCount: pages.count, caption: pages.count > 1 ? "\(k + 1)/\(pages.count)" : nil)
    }
}
