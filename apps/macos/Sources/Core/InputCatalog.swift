// Action names, localized labels, default bindings, layout migrations and physical-id display
// names. The binding table itself lives in the engine (rn_input JSON); the catalog and its rules
// live in the shared frontend core (frontend/src/input.cpp); this file adapts them to Swift.
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

struct InputAction: Identifiable, Hashable {
    let id: String      // engine action name, e.g. "p1.a", "hk.pause"
    let label: String
    let group: Group

    enum Group: String, CaseIterable {
        // The shared core's groups (rnf_action_group): another core's layout has players 3 / 4 and the
        // system's buttons (coin, service); before 2026-11-19 those read as hotkeys here.
        case player1, player2, player3, player4, system, hotkey

        var title: String { rnfString(rnf_input_group_title(cValue)) }

        init(_ c: rnf_action_group) {
            switch c {
            case RNF_GROUP_PLAYER1: self = .player1
            case RNF_GROUP_PLAYER2: self = .player2
            case RNF_GROUP_PLAYER3: self = .player3
            case RNF_GROUP_PLAYER4: self = .player4
            case RNF_GROUP_SYSTEM: self = .system
            default: self = .hotkey
            }
        }

        var cValue: rnf_action_group {
            switch self {
            case .player1: return RNF_GROUP_PLAYER1
            case .player2: return RNF_GROUP_PLAYER2
            case .player3: return RNF_GROUP_PLAYER3
            case .player4: return RNF_GROUP_PLAYER4
            case .system: return RNF_GROUP_SYSTEM
            case .hotkey: return RNF_GROUP_HOTKEY
            }
        }

        /// "1P " ... "4P " before a player's action in a list of every player's (the action picker).
        var playerPrefix: String {
            switch self {
            case .player1: return "1P "
            case .player2: return "2P "
            case .player3: return "3P "
            case .player4: return "4P "
            case .system, .hotkey: return ""
            }
        }
    }
}

enum InputCatalog {
    /// Keyboard ids are macOS virtual key codes ("kb:<kVK>").
    static let keyboardScheme = RNF_KEYBOARD_MACOS

    /// The shared core's actions now: they follow the game's input layout (rnf_input_set_layout_json), so
    /// they are read each time, never kept. A list kept from the first use (a `static let` until
    /// 2026-11-19) named only that layout's actions: in ReplayArcade, after a game with two buttons, the
    /// action picker showed "None" for Button 3 (Turbo) and the rest of another game's buttons.
    private static var catalog: [InputAction] {
        (0..<rnf_input_action_count()).compactMap { i in
            var a = rnf_action_info()
            guard rnf_input_action_get(i, &a) != 0 else { return nil }
            let id = String(cString: a.id)
            return InputAction(id: id, label: rnfString(rnf_input_action_label(id)), group: .init(a.group))
        }
    }

    static var gameActions: [InputAction] { catalog.filter { $0.group != .hotkey } }
    static var hotkeyActions: [InputAction] { catalog.filter { $0.group == .hotkey } }
    static func action(_ id: String) -> InputAction? { catalog.first { $0.id == id } }
    static var allActions: [InputAction] { let c = catalog; return c.filter { $0.group != .hotkey } + c.filter { $0.group == .hotkey } }

    /// Default keyboard + controller layout (macOS virtual key codes; face buttons by position).
    /// (The game's input layout decides them: read each time, as `catalog`.)
    static var defaultBindings: [(String, String)] {
        (0..<rnf_input_default_binding_count(keyboardScheme)).compactMap { i in
            var b = rnf_binding()
            guard rnf_input_default_binding_get(keyboardScheme, i, &b) != 0 else { return nil }
            return (String(cString: b.input), String(cString: b.action))
        }
    }

    /// Controller hotkeys of layout 1 (ReplayNES <= 0.1.x defaults).
    static let legacyControllerHotkeys: [(String, String)] = rnfPairs(rnf_input_legacy_controller_hotkeys())
    /// Controller hotkeys of layout 2 (0.2.0+).
    static let controllerHotkeys: [(String, String)] = rnfPairs(rnf_input_controller_hotkeys())
    /// 3: face buttons are positional ids ("face.east"...) instead of GameController names.
    static let controllerLayoutVersion = Int(RNF_CONTROLLER_LAYOUT_VERSION)

    /// Face-button bindings of layout 2 (GameController names) for slot 0 / 1.
    static func legacyFaceDefaults(slot: Int) -> [(String, String)] { rnfPairs(rnf_input_legacy_face_defaults(Int32(slot))) }

    static let legacyFaceNames: Set<String> = ["buttonA", "buttonB", "buttonX", "buttonY"]

    static func isLegacyFace(_ input: String, slot: Int) -> Bool { rnf_input_is_legacy_face(input, Int32(slot)) != 0 }

    typealias Plan = (unbind: [(String, String)], bind: [(String, String)])

    private static func plan(_ c: Config, _ fn: (UnsafePointer<rnf_binding>?, Int, UnsafeMutablePointer<OpaquePointer?>,
                                                 UnsafeMutablePointer<OpaquePointer?>) -> Void) -> Plan {
        withBindings(c.bindings) { b, n in
            var u: OpaquePointer?, a: OpaquePointer?
            fn(b, n, &u, &a)
            return (rnfPairs(u), rnfPairs(a))
        }
    }

    /// Layout 2 -> 3, step 1 (on load): slots whose face buttons still have the untouched layout-2
    /// defaults get the new positional defaults. Customised slots keep their bindings.
    static func faceLayoutMigration(_ c: Config) -> Plan { plan(c) { rnf_input_face_layout_migration($0, $1, $2, $3) } }

    /// Layout 3 -> 4: pad 1's triggers, if still the layout-3 defaults (R2 rewind, L2 fast-forward),
    /// swap to L2 rewind / R2 fast-forward. Customised triggers are kept.
    static func triggerSwapMigration(_ c: Config) -> Plan { plan(c) { rnf_input_trigger_swap_migration($0, $1, $2, $3) } }

    /// Layout 4 -> 5: the Quick Menu action "hk.menu": pad 1's L+R combo (unless pad 1 has one) and
    /// Esc (unless Esc is bound or hk.menu is bound anywhere). R (pause) and L (slow) stay.
    static func menuMigration(_ c: Config) -> Plan {
        plan(c) { rnf_input_menu_migration($0, $1, keyboardScheme, $2, $3) }
    }

    /// Layout 5 -> 6: HOME / guide (the system's button) is never assignable: its bindings are dropped.
    static func homeMigration(_ c: Config) -> Plan { plan(c) { rnf_input_home_migration($0, $1, $2, $3) } }

    /// Layout 6 -> 7: pad 1's L3 = "hk.undo_take" (Undo of a retry, docs/design/VTR_UX.md) unless L3
    /// is taken or the action already has a pad 1 button.
    static func undoMigration(_ c: Config) -> Plan { plan(c) { rnf_input_undo_migration($0, $1, $2, $3) } }

    /// Layout 7 -> 8: pad 1's L (slow) / R (pause) alone do nothing in play any more (they misfired next
    /// to L+R): those default bindings are dropped. L held + R / R held + L step, L / R held + START pauses.
    static func shoulderStepMigration(_ c: Config) -> Plan { plan(c) { rnf_input_shoulder_step_migration($0, $1, $2, $3) } }

    /// Layout 8 -> 9: pad 1's Undo of a retry moves from L3 alone to L3 + R3 together (a soft stick
    /// clicked L3 alone by accident), unless an R3 combo is already bound.
    static func undoChordMigration(_ c: Config) -> Plan { plan(c) { rnf_input_undo_chord_migration($0, $1, $2, $3) } }

    /// The pad 1 control bound to `action` ("gc0:<element>"), or the first keyboard key.
    static func boundInput(_ c: Config, action: String, pad: Bool) -> String? {
        c.bindings.first { $0.action == action && !isCombo($0.input) && $0.input.hasPrefix(pad ? "gc0:" : "kb:") }?.input
    }

    /// HOME / guide ("home"): never assignable, captured or routed.
    static func isIgnoredElement(_ element: String) -> Bool { rnf_input_element_ignored(element) != 0 }

    /// A two-input combo id ("gc0:leftShoulder+gc0:rightShoulder": both held).
    static func isCombo(_ input: String) -> Bool { rnf_input_combo_split(input, nil, nil) != 0 }

    /// Layout 2 -> 3, step 2 (when a controller attaches to `slot`): customised bindings that still
    /// use GameController names move to the position that name has on THAT controller.
    static func legacyFaceTranslation(_ c: Config, slot: Int, positions: [String: FacePosition]) -> Plan {
        let entries = Array(positions)
        return withCStrings(entries.map(\.key)) { names in
            let pos = entries.map { Int32($0.value.cValue.rawValue) }
            return plan(c) { b, n, u, a in
                rnf_input_legacy_face_translation(b, n, Int32(slot), names, pos, pos.count, u, a)
            }
        }
    }

    /// "Reset to Defaults" for one controller: every binding of `gc<slot>:` replaced by the defaults.
    static func controllerResetPlan(_ c: Config, slot: Int) -> Plan {
        plan(c) { rnf_input_controller_reset_plan($0, $1, Int32(slot), $2, $3) }
    }

    /// One-time upgrade of saved bindings to the 0.2.0 controller layout (untouched old hotkeys only).
    static func controllerLayoutMigration(_ c: Config) -> Plan {
        plan(c) { rnf_input_controller_layout_migration($0, $1, $2, $3) }
    }

    /// Frame-step direction for a physical id while paused (-1 = back, +1 = forward).
    /// The face position a hint draws as the position glyph (rnf_ui_face_glyph: 0 north, 1 east,
    /// 2 south, 3 west) for "face.*" / "ui.confirm" / "ui.cancel"; nil for anything else.
    static func faceGlyph(_ element: String, southConfirm: Bool) -> Int? {
        let g = rnf_ui_face_glyph(element, southConfirm ? 1 : 0)
        return g == RNF_FACE_GLYPH_NONE ? nil : Int(g.rawValue)
    }

    static func pausedStepDirections(_ c: Config) -> [String: Int] {
        let l = withBindings(c.bindings) { b, n in rnfValues(rnf_input_paused_step_directions(b, n)) }
        var out: [String: Int] = [:]
        for (input, dir) in l { out[input] = Int(dir) }
        return out
    }

    static func defaultConfigJSON() -> String { rnfString(rnf_input_default_config_json(keyboardScheme)) }

    struct Config: Equatable {
        var bindings: [(input: String, action: String)]
        var turboPeriod: Int
        var turboDuty: Int
        var socd: String
        var analogThreshold: Double
        /// The TAITO Paddle & Trackball's speed factors (rnf_paddle; 1 = the default).
        var paddleSpeed: Double = 1, ballSpeed: Double = 1

        static func == (a: Config, b: Config) -> Bool {
            a.bindings.map { $0.input + "→" + $0.action } == b.bindings.map { $0.input + "→" + $0.action }
                && a.turboPeriod == b.turboPeriod && a.turboDuty == b.turboDuty && a.socd == b.socd && a.analogThreshold == b.analogThreshold
                && a.paddleSpeed == b.paddleSpeed && a.ballSpeed == b.ballSpeed
        }

        func inputs(for action: String) -> [String] { bindings.filter { $0.action == action }.map(\.input) }
    }

    static func parse(_ json: String) -> Config? {
        var c: OpaquePointer?
        guard rnf_input_config_parse(json, &c) == RN_OK, let c else { return nil }
        defer { rnf_input_config_free(c) }
        let bindings: [(input: String, action: String)] = (0..<rnf_input_config_binding_count(c)).compactMap { i in
            var b = rnf_binding()
            guard rnf_input_config_binding_get(c, i, &b) != 0 else { return nil }
            return (input: String(cString: b.input), action: String(cString: b.action))
        }
        return Config(bindings: bindings, turboPeriod: Int(rnf_input_config_turbo_period(c)),
                      turboDuty: Int(rnf_input_config_turbo_duty(c)), socd: String(cString: rnf_input_config_socd(c)),
                      analogThreshold: rnf_input_config_analog_threshold(c),
                      paddleSpeed: rnf_input_config_setting(c, RNF_PADDLE_SPEED, 1),
                      ballSpeed: rnf_input_config_setting(c, RNF_PADDLE_BALL_SPEED, 1))
    }

    // MARK: display names

    /// `controllers`: connected controllers, used to add the printed label of face buttons
    /// ("Pad 1 Right Button(A)").
    static func displayName(_ physicalID: String, controllers: [ControllerInfo]) -> String {
        var slot: Int32 = 0
        var label: String?
        if rnf_input_controller_slot(physicalID, &slot) != 0, let info = controllers.first(where: { $0.slot == Int(slot) }),
           let colon = physicalID.firstIndex(of: ":") {
            label = info.label(String(physicalID[physicalID.index(after: colon)...]))
        }
        return rnfString(rnf_input_display_name(keyboardScheme, physicalID, label))
    }

    static func displayName(_ physicalID: String) -> String {
        rnfString(rnf_input_display_name(keyboardScheme, physicalID, nil))
    }
}
