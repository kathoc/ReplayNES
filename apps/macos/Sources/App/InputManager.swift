// Keyboard (NSEvent) + GameController.framework -> rn_input (engine input pipeline).
// The engine does mapping, turbo, SOCD and hotkey separation; this file only reports
// physical state changes with stable ids ("kb:<keyCode>", "gc<slot>:<element>").
// Face buttons are reported by position ("gc0:face.east"), see ControllerLayout.swift.
// The Quick Menu (docs/design/UI_REDESIGN.md, "Input model") is the action "hk.menu": pad 1's L+R
// through the shared chord detector and Esc. L or R alone act on their RELEASE (never in the way of
// the chord): their own bindings in play (pause / slow), previous / next page in menus, a frame
// step back / forward while paused (held >= 400 ms: repeated), a held marker move while a seek bar
// marker is edited. Menus confirm with the UI's confirm button (east by default, "southConfirm"
// swaps it) and go back with the cancel one. While paused in play (the seek bar) cancel tapped
// resumes, confirm tapped drops a marker, up tapped goes to the markers, Y tapped picks the next
// A/B slot (taps: they still reach the game, so a held button survives frame steps); with a marker
// focused the pad is the seek bar's (onSeekInput) and nothing reaches the game.
// Same rules as the Linux / Windows frontend (apps/desktop/src/input_router.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#if os(macOS)
import AppKit
#else
import UIKit
#endif
import GameController

/// Main-thread state for the controller diagram in Settings: connected controllers and, while a
/// diagram is visible (`setLive`), the controller ids currently held.
final class ControllerMonitor: ObservableObject {
    @Published fileprivate(set) var controllers: [ControllerInfo] = []
    @Published fileprivate(set) var pressed: Set<String> = []
    private let lock = NSLock()
    private var live = false

    var isLive: Bool { lock.lock(); defer { lock.unlock() }; return live }

    func setLive(_ on: Bool) {
        lock.lock(); live = on; lock.unlock()
        if !on { pressed = [] }
    }
}

/// Menu / library navigation from a controller or the keyboard (docs/design/UI_REDESIGN.md,
/// "Input model"). `menu` = the L+R chord (open / close the Quick Menu); `escape` = the Esc key.
enum NavInput: Equatable {
    case up, down, left, right, confirm, back, x, y, pagePrev, pageNext, menu, escape
    case options  // View / Select / − (the library: next sort order)
    case search   // "/" (the library: search)
}

final class InputManager {
    let handle: OpaquePointer // rn_input (internally synchronized)
    let controllerMonitor = ControllerMonitor()

    /// Main thread: navigation input (menus open / library shown, the L+R chord and Esc always).
    var onNav: ((NavInput) -> Void)?
    /// Main thread: the UI's cancel button tapped while the game is paused = resume
    /// (ConfirmTap.swift: holding it for a frame advance never resumes).
    var onPausedResume: (() -> Void)?
    /// Main thread: Y while practicing (playing, paused or in the countdown): stop practice.
    var onPracticeStop: (() -> Void)?
    /// The paused seek bar's controller input: taps on the bar (ok, up, y: press only), everything
    /// while a marker is focused / edited (press and release). Main thread.
    enum SeekInput { case ok, cancel, up, down, left, right, x, y }
    var onSeekInput: ((SeekInput, Bool) -> Void)?
    /// Main thread: L / R alone while paused: a frame step (-1 / +1) at the release, repeated while held.
    var onPausedShoulder: ((Int) -> Void)?
    /// Main thread: pad 1's gestures (docs/design/UI_REDESIGN.md): L held + R = +1, R held + L = -1 (at
    /// the press, repeated = true while held; EmulationController.followGesture decides), L or R held +
    /// START = 0 (pause: the seek bar).
    var onPauseGesture: ((Int, Bool) -> Void)?
    /// Main thread: L / R held while a marker is edited: the marker moves (-1 / +1) until released.
    var onMarkerHold: ((Int, Bool) -> Void)?

    // Navigation mode: the Quick Menu or the library is on screen. Controller and keyboard input
    // then drive it and never reach the game.
    private let navLock = NSLock()
    private var navOn = false                         // navLock
    private var isNavMode: Bool { navLock.lock(); defer { navLock.unlock() }; return navOn }
    private var navRepeat: [String: DispatchWorkItem] = [:]   // gcQueue only

    // The Quick Menu is the action "hk.menu": combos bound to it (pad 1's L+R) go through the shared
    // core's chord detector (ChordDetector.swift, gcQueue only); single inputs bound to it (Esc)
    // open it directly and never reach the game.
    private let chord = ChordDetector()
    /// Combo members bound to game input: held for the game from ALONE_DOWN (gcQueue only).
    private var gameMembers: Set<String> = []
    /// Combo members whose solo press was handed on (their release follows).
    private var forwardedMembers: Set<String> = []  // gcQueue only
    /// Combo members moving an edited marker now -> -1 / +1 (gcQueue only).
    private var holdMembers: [String: Int] = [:]
    private var chordTickWork: DispatchWorkItem?    // gcQueue only
    // Undo of a retry ("hk.undo_take", layout 9: pad 1's L3+R3): a second chord detector, as the Linux
    // app's InputRouter. Both together press the combo id; a member alone goes on as its own press (R3:
    // the menu) once the window has passed, or at its tap. gcQueue only.
    private let undoChord = ChordDetector()
    private var undoCombo: String?
    private var undoAlone: Set<String> = []
    private var undoTickWork: DispatchWorkItem?
    private var menuIDs: Set<String> = []           // stepLock
    /// Paused seek bar: cancel / confirm / up / Y taps (gcQueue only).
    private var confirmTap = ConfirmTap()
    /// Settings › Controls › Confirm Button: south confirms (default: east). gcQueue only.
    private var southConfirm = false
    /// The paused seek bar's focus: 0 = the bar, 1 = a marker, 2 = a marker being edited. gcQueue only.
    private var seekFocus = 0
    /// The practice countdown is shown (any thread sets it; gcQueue reads); cancel presses in it.
    private let practiceLock = NSLock()
    private var practicingOn = false              // practiceLock
    private var practiceStops: Set<String> = []   // Y pressed to stop practice (gcQueue only)
    /// Presses taken by "press a key" (keys only): their releases are swallowed too. gcQueue only.
    private var captureSwallowed: Set<String> = []
    /// START pressed with L / R held (a pause): never the game's, nor its release. gcQueue only.
    private var swallowedStarts: Set<String> = []

    /// Called (main thread) with the physical id while capturing a binding (keys only). Esc and the
    /// controller's cancel button cancel (nil); other controller input is ignored meanwhile.
    var captureHandler: ((String?) -> Void)? {
        didSet {
            captureLock.lock(); capturing = captureHandler != nil; captureLock.unlock()
            // L3 / R3 held into the capture are not a chord any more.
            if captureHandler != nil { gcQueue.async { [weak self] in self?.resetUndoChord() } }
        }
    }
    private let captureLock = NSLock()
    private var capturing = false
    private var isCapturing: Bool { captureLock.lock(); defer { captureLock.unlock() }; return capturing }
    /// Main thread: controller list changed.
    var onControllersChanged: (([String]) -> Void)?
    /// Main thread: a controller was disconnected (frontend pauses).
    var onDisconnect: ((String) -> Void)?
    /// Main thread: binding/turbo/SOCD configuration changed.
    var onConfigChanged: ((InputCatalog.Config) -> Void)?

    /// Whether keyboard events should reach the game (false while a text field has focus, etc).
    var keyboardEnabled: () -> Bool = { true }
    /// gcQueue: paused D-pad frame stepping (direction -1/+1, pressed). Wired to the emulation thread.
    var onPausedStep: ((Int, Bool) -> Void)?

    // Paused stepping: while the emulation is paused, controller D-pad ←/→ step frames and are
    // NOT sent to the game (so a frame advance never records them).
    private let stepLock = NSLock()
    private var stepModeOn = false              // stepLock
    private var stepEnabled = true              // stepLock (setting)
    private var stepDirs: [String: Int] = [:]   // stepLock
    private var routedSteps: Set<String> = []   // gcQueue only

    private var monitor: Any?
    private var slots: [GCController?] = [nil, nil, nil, nil]
    private var infos: [ControllerInfo?] = [nil, nil, nil, nil] // main thread
    private let gcQueue = DispatchQueue(label: "replaynes.gamecontroller", qos: .userInteractive)
    private var lastState: [String: Bool] = [:] // gcQueue only
    private let eventLock = NSLock()
    private var eventTime: UInt64 = 0
    private var eventSeq: UInt64 = 0
    private var consumedSeq: UInt64 = 0

    static var configURL: URL {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent(RNProduct.dataDirectory, isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("bindings.json")
    }

    init() {
        handle = rn_input_new()!
        profiles = [rn_input_new()!, rn_input_new()!]
        loadConfig()
        loadControllerChoices()
    }

    deinit { rn_input_free(handle); profiles.forEach { rn_input_free($0) } }

    // MARK: the session's input layout (emulation thread)

    /// The game actions of another core's layout are in use (not the NES pads).
    private(set) var layoutActive = false
    /// Player 1's fire buttons ("p1.b1" ...) of the active layout (useLayout); 2 for the NES pads.
    private(set) var fireButtons = 2

    /// Another core's layout: the pad and the arcade stick profile of the game (index = kind, 1 = stick),
    /// each read from / saved to its own file (kindURL); `handle` plays their composition (rebuildRuntime).
    /// The NES pads use `handle` alone (bindings.json). As the Linux / Windows / Android app's InputRouter
    /// (docs/plans/2026-11-21-apple-controller-kind-family.md).
    private let profiles: [OpaquePointer]

    /// A kind's bindings file for the active layout: rnf_input_bindings_filename_for_kind,
    /// "bindings-fbneo%3Agradius.json" (pad) / "bindings-fbneo%3Agradius@stick.json" (arcade stick), next to
    /// the NES pads' bindings.json, as the desktop's InputRouter::kindFile. Until 2026-11-19 another layout's
    /// bindings were never read back and a change was saved over bindings.json.
    private func kindURL(_ kind: Int) -> URL {
        Self.configURL.deletingLastPathComponent().appendingPathComponent(rnfString(rnf_input_bindings_filename_for_kind(Int32(kind))))
    }
    /// Where the bindings being edited are read from and saved to.
    private var activeConfigURL: URL { layoutActive ? kindURL(editingKind) : Self.configURL }

    /// The bindings being edited (the UI's `config`, assignments, resets, turbo): the NES pads' `handle`, or
    /// the profile of the kind of the pad being edited.
    private var edit: OpaquePointer { layoutActive ? profiles[editingKind] : handle }

    /// The pad the Controller page shows (-1: none, edits follow player 1's pad).
    var editingSlot = -1 {
        didSet { if editingSlot != oldValue && layoutActive { notifyConfigChanged() } }
    }
    var editingKind: Int { kind(slot: editingSlot >= 0 ? editingSlot : 0) }

    /// A session's input layout (rn_session_input_layout_json; nil or the NES layout = the NES pads and
    /// bindings.json). Another layout gets its own saved bindings (layoutConfigURL), else the frontend
    /// core's default bindings for it (pad 1 and the keyboard, per-button turbo), plus `extra` (the touch
    /// controls). As the Linux app's EmulationController::install / InputRouter.
    func useLayout(_ json: String?, extra: ((Set<String>) -> [(input: String, action: String)])? = nil) {
        rnf_input_set_layout_json(json)
        let nes = String(cString: rnf_input_layout_name()) == "nes"
        if nes {
            guard layoutActive else { return }
            layoutActive = false
            _ = rn_input_set_layout_json(handle, nil)
            loadConfig()
            notifyConfigChanged()
            DispatchQueue.main.async { [weak self] in self?.updateMouseCapture() }   // the NES pads: the mouse back
            return
        }
        layoutActive = true
        readDeadzones(json)
        _ = rn_input_set_layout_json(handle, json)
        var saved = [false, false]
        for k in 0..<2 {
            _ = rn_input_set_layout_json(profiles[k], json)
            var text = try? String(contentsOf: kindURL(k), encoding: .utf8)
            // Saved before a device came (the paddle, 2026-12-18): its defaults join (as the desktop's InputRouter).
            if let t = text, let more = rnf_input_add_device_defaults(t, InputCatalog.keyboardScheme, Int32(k)) {
                text = rnfString(more)
            }
            saved[k] = text.map { rn_input_load_json(profiles[k], $0) == RN_OK } ?? false
            if !saved[k] {
                _ = rn_input_load_json(profiles[k], rnfString(rnf_input_default_config_json_for_kind(InputCatalog.keyboardScheme, Int32(k))))
            }
        }
        var actions = Set<String>()
        var info = rnf_action_info()
        for i in 0..<rnf_input_action_count() where rnf_input_action_get(i, &info) != 0 && info.group != RNF_GROUP_HOTKEY {
            actions.insert(String(cString: info.id))
        }
        fireButtons = (1...8).filter { actions.contains("p1.b\($0)") }.count
        let added = extra?(actions) ?? []
        for p in profiles { for b in added { _ = rn_input_bind(p, b.input, b.action) } }
        NSLog("ReplayNES input layout: %@, pad %@ / stick %@ bindings, %d game actions, %d extra bindings (%@)", String(cString: rnf_input_layout_name()),
              saved[0] ? "saved" : "default", saved[1] ? "saved" : "default", actions.count, added.count,
              added.map { "\($0.input)=\($0.action)" }.joined(separator: " "))
        rebuildRuntime()
        refreshBindingState()
        notifyConfigChanged()
        DispatchQueue.main.async { [weak self] in self?.updateMouseCapture() }   // a game with a dial takes the mouse
    }

    // MARK: per-controller kind and button layout (docs/plans/2026-11-21-apple-controller-kind-family.md)

    /// A physical controller's key in the choice files (GameController has no GUID): its name and category.
    static func controllerKey(_ c: GCController) -> String { "\(c.vendorName ?? "?")|\(c.productCategory)" }
    private let choiceLock = NSLock()
    private var keys: [String?] = [nil, nil, nil, nil]          // per slot (choiceLock)
    private var detectedStick = [false, false, false, false]     // per slot (choiceLock)
    private var kindChoices: [String: String] = [:]    // key -> "pad" | "stick" (controller-kinds.json, the desktop's format)
    private var familyChoices: [String: String] = [:]  // key -> ControllerFamily raw value (controller-families.json)

    private static func choiceURL(_ name: String) -> URL { configURL.deletingLastPathComponent().appendingPathComponent(name) }

    private func loadControllerChoices() {
        func read(_ name: String) -> [String: String] {
            (try? Data(contentsOf: Self.choiceURL(name))).flatMap { (try? JSONSerialization.jsonObject(with: $0)) as? [String: String] } ?? [:]
        }
        choiceLock.lock(); kindChoices = read("controller-kinds.json"); familyChoices = read("controller-families.json"); choiceLock.unlock()
    }

    private func saveChoices(_ m: [String: String], _ name: String) {
        guard let d = try? JSONSerialization.data(withJSONObject: m, options: [.sortedKeys, .prettyPrinted]) else { return }
        do { try d.write(to: Self.choiceURL(name), options: .atomic) } catch { NSLog("ReplayNES: cannot save \(name): \(error)") }
    }

    /// The kind whose bindings a slot plays: 1 = arcade stick, 0 = pad. The NES pads, an empty slot: a pad.
    func kind(slot: Int) -> Int {
        guard layoutActive, (0..<4).contains(slot) else { return 0 }
        choiceLock.lock(); defer { choiceLock.unlock() }
        guard let key = keys[slot] else { return 0 }
        if let c = kindChoices[key] { return c == "stick" ? 1 : 0 }
        return detectedStick[slot] ? 1 : 0
    }

    enum KindChoice: String, CaseIterable { case automatic, pad, stick }

    /// The kind chosen for the controller in a slot (automatic = from its name).
    func kindChoice(slot: Int) -> KindChoice {
        guard (0..<4).contains(slot) else { return .automatic }
        choiceLock.lock(); defer { choiceLock.unlock() }
        return keys[slot].flatMap { kindChoices[$0] }.flatMap(KindChoice.init(rawValue:)) ?? .automatic
    }

    /// Remembers the kind for the controller in `slot` (every slot with the same controller follows) and plays
    /// that kind's bindings at once.
    func setKindChoice(_ choice: KindChoice, slot: Int) {
        guard (0..<4).contains(slot) else { return }
        choiceLock.lock()
        guard let key = keys[slot] else { choiceLock.unlock(); return }
        if choice == .automatic { kindChoices[key] = nil } else { kindChoices[key] = choice.rawValue }
        let all = kindChoices
        choiceLock.unlock()
        saveChoices(all, "controller-kinds.json")
        rebuildRuntime()
        refreshBindingState()
        notifyConfigChanged()
    }

    /// The button layout chosen for the controller in a slot (nil = from its name).
    func familyChoice(slot: Int) -> ControllerFamily? {
        guard (0..<4).contains(slot) else { return nil }
        choiceLock.lock(); defer { choiceLock.unlock() }
        return keys[slot].flatMap { familyChoices[$0] }.flatMap(ControllerFamily.init(rawValue:))
    }

    /// Remembers the button layout for the controller in `slot`; the controller is attached again so its face
    /// positions and labels follow at once.
    func setFamilyChoice(_ family: ControllerFamily?, slot: Int) {
        guard (0..<4).contains(slot) else { return }
        choiceLock.lock()
        guard let key = keys[slot] else { choiceLock.unlock(); return }
        familyChoices[key] = family?.rawValue
        let all = familyChoices
        choiceLock.unlock()
        saveChoices(all, "controller-families.json")
        if let c = slots[slot] { detach(c); attach(c) }
    }

    // MARK: configuration (persisted as the engine's own JSON in Application Support)

    private func loadConfig() {
        defer { refreshBindingState() }
        if let text = try? String(contentsOf: Self.configURL, encoding: .utf8),
           rn_input_load_json(handle, text) == RN_OK {
            migrateControllerLayout()
            return
        }
        _ = rn_input_load_json(handle, InputCatalog.defaultConfigJSON())
        UserDefaults.standard.set(InputCatalog.controllerLayoutVersion, forKey: "controllerLayoutVersion")
    }

    /// One-time upgrades of saved bindings, unless the user customised the part concerned:
    /// layout 2 (0.2.0): 0.1.x controller hotkeys (L1 rewind, R1 FF, L2/R2 step) -> new hotkeys.
    /// layout 3: GameController face-button names -> positional ids (fixes A/B, X/Y on Nintendo
    /// controllers). Customised face buttons are translated when their controller attaches.
    /// layout 4: untouched trigger hotkeys swap to L2 rewind / R2 fast-forward.
    /// layout 5: the Quick Menu ("hk.menu"): pad 1's L+R and Esc (unless Esc is taken).
    /// layout 6: bindings to HOME / guide (never assignable) are dropped.
    /// layout 7: pad 1's L3 = "hk.undo_take" (Undo of a retry) unless L3 is taken.
    /// layout 8: pad 1's L slow / R pause dropped (L / R alone do nothing in play: no misfires).
    /// layout 9: pad 1's Undo of a retry moves from L3 alone to L3 + R3 together (L3 alone misfired).
    private func migrateControllerLayout() {
        let d = UserDefaults.standard
        let from = d.integer(forKey: "controllerLayoutVersion")
        guard from < InputCatalog.controllerLayoutVersion else { return }
        d.set(InputCatalog.controllerLayoutVersion, forKey: "controllerLayoutVersion")
        var changed = false
        if from < 2 { changed = apply(InputCatalog.controllerLayoutMigration(config)) || changed }
        if from < 3 { changed = apply(InputCatalog.faceLayoutMigration(config)) || changed }
        if from < 4 { changed = apply(InputCatalog.triggerSwapMigration(config)) || changed }
        if from < 5 { changed = apply(InputCatalog.menuMigration(config)) || changed }
        if from < 6 { changed = apply(InputCatalog.homeMigration(config)) || changed }
        if from < 7 { changed = apply(InputCatalog.undoMigration(config)) || changed }
        if from < 8 { changed = apply(InputCatalog.shoulderStepMigration(config)) || changed }
        if from < 9 { changed = apply(InputCatalog.undoChordMigration(config)) || changed }
        guard changed else { return }
        if let p = rn_input_save_json(handle) {
            try? String(cString: p).write(to: Self.configURL, atomically: true, encoding: .utf8)
            rn_string_free(p)
        }
    }

    /// Applies an (unbind, bind) plan to the engine table without saving. Returns whether it did anything.
    @discardableResult
    private func apply(_ plan: (unbind: [(String, String)], bind: [(String, String)])) -> Bool {
        for (i, a) in plan.unbind { _ = rn_input_unbind(edit, i, a) }
        for (i, a) in plan.bind { _ = rn_input_bind(edit, i, a) }
        return !plan.unbind.isEmpty || !plan.bind.isEmpty
    }

    /// After the bindings changed: paused-step directions, the Quick Menu's inputs and combos.
    /// The bindings in use changed (saved, or read: a game's layout, the NES pads): the UI's copy follows,
    /// on the main thread (useLayout runs on the emulation thread). Until 2026-11-19 only a save told the UI,
    /// so after a game's saved bindings were read the Controller page showed the previous ones (the game
    /// itself played with the saved ones).
    private func notifyConfigChanged() {
        let c = config
        if Thread.isMainThread { onConfigChanged?(c) } else { DispatchQueue.main.async { [weak self] in self?.onConfigChanged?(c) } }
    }

    private func refreshBindingState() {
        let c = runtimeConfig
        let dirs = InputCatalog.pausedStepDirections(c)
        let menu = Set(c.bindings.filter { $0.action == "hk.menu" && !InputCatalog.isCombo($0.input) }.map(\.input))
        stepLock.lock(); stepDirs = dirs; menuIDs = menu; stepLock.unlock()
        gcQueue.async { [weak self] in
            guard let self else { return }
            // Reconfiguring drops the detector's state: members handed on are released here.
            self.releaseForwardedMembers()
            self.endMarkerHolds()
            self.chord.configure(c.bindings)
            self.resetUndoChord()
            self.undoChord.configure(c.bindings, action: "hk.undo_take")
            // A combo member bound to a game button is held for the game (from the end of the window).
            self.gameMembers = Set(c.bindings.filter { self.chord.isMember($0.input) && !$0.action.hasPrefix("hk.") }.map(\.input))
            self.updateRepeat()
        }
    }

    /// gcQueue
    private func releaseForwardedMembers() {
        for id in forwardedMembers { setPressed(id, false) }
        forwardedMembers.removeAll()
    }

    /// gcQueue: members moving a marker stop (the marker stops).
    private func endMarkerHolds() {
        for (_, dir) in holdMembers { DispatchQueue.main.async { [weak self] in self?.onMarkerHold?(dir, false) } }
        holdMembers.removeAll()
    }

    /// gcQueue: paused frame steps repeat while L / R is held (not while a marker is edited: it moves).
    private func updateRepeat() {
        stepLock.lock(); let paused = stepModeOn; stepLock.unlock()
        let on = paused && !isNavMode && seekFocus < 2
        if chord.repeatMode != on {
            chord.repeatMode = on
            scheduleChordTick()
        }
    }

    /// Paused in play: the seek bar (not a menu / the library).
    private var isPausedInPlay: Bool {
        stepLock.lock(); let paused = stepModeOn; stepLock.unlock()
        return paused && !isNavMode
    }

    private var confirmElement: String { String(cString: rnf_ui_confirm_element(southConfirm ? 1 : 0)) }
    private var cancelElement: String { String(cString: rnf_ui_cancel_element(southConfirm ? 1 : 0)) }

    /// Settings › Controls › Confirm Button (any thread).
    func setSouthConfirm(_ on: Bool) {
        gcQueue.async { [weak self] in self?.southConfirm = on }
    }

    /// Main thread: the paused seek bar's focus (0 the bar, 1 a marker, 2 editing). Entering a marker
    /// releases what the game had held: the pad is the seek bar's then.
    func setSeekFocus(_ focus: Int) {
        gcQueue.async { [weak self] in
            guard let self, focus != self.seekFocus else { return }
            let entering = self.seekFocus == 0 && focus > 0
            self.seekFocus = focus
            if entering {
                rn_input_release_prefix(self.handle, "gc")
                rn_input_release_prefix(self.handle, "kb:")
                self.confirmTap.clear()
                self.forwardedMembers.removeAll()
                for id in self.routedSteps {
                    self.stepLock.lock(); let d = self.stepDirs[id]; self.stepLock.unlock()
                    if let d { self.onPausedStep?(d, false) }
                }
                self.routedSteps.removeAll()
            }
            if focus < 2 { self.endMarkerHolds() }
            self.updateRepeat()
        }
    }

    private func isMenuInput(_ id: String) -> Bool {
        stepLock.lock(); defer { stepLock.unlock() }
        return menuIDs.contains(id)
    }

    // MARK: the mouse (Mac: MouseInput; docs/plans/2026-12-18-mac-mouse-paddle.md)

    #if os(macOS)
    private lazy var mouse: MouseInput = {
        let m = MouseInput()
        m.input = self
        m.onPaddleChange = { [weak self] in self?.notifyConfigChanged() }   // Controls shows its page
        return m
    }()

    /// The TAITO Paddle & Trackball is plugged in (Settings › Controls › Paddle & Trackball).
    var paddleConnected: Bool { mouse.paddleConnected }
    /// The core's paddle state, read on the emulation thread (made with `mouse` on the main thread).
    private var paddle: OpaquePointer { mouse.paddle }
    #else
    private lazy var gcPaddle: PaddleGCMouse = {
        let p = PaddleGCMouse()
        p.input = self
        p.onChange = { [weak self] in self?.notifyConfigChanged() }
        return p
    }()
    var paddleConnected: Bool { gcPaddle.connected }
    private var paddle: OpaquePointer { gcPaddle.paddle }

    /// Main thread: a game plays, not behind the menu (the controller's values go to it).
    func updatePaddleLive() {
        navLock.lock(); let nav = navOn; navLock.unlock()
        gcPaddle.live = layoutActive && !nav
    }
    #endif

    /// The paddle controller (main thread): its button pressed while Controls waits for one. True when taken.
    func capturePaddleButton(_ id: String) -> Bool {
        guard let capture = captureHandler else { return false }
        captureHandler = nil
        capture(id)
        return true
    }

    // MARK: the paddle controller in the menus (docs/plans/2026-12-18-paddle-trackball-all-platforms.md)

    /// Main thread: the paddle turned while a menu, a dialog or the library has the controller (steps, + = right;
    /// a step is 17 counts: rnf_paddle_menu_steps).
    var onPaddleSteps: ((Int) -> Void)?
    private var paddleNavTimer: Timer?

    /// Main thread: the controller's button, before the game. Controls waiting for a button takes it; a button
    /// bound to the Quick Menu (white by default) opens / closes it, in a game or the menus, and is never the
    /// game's; in the menus right purple confirms, left purple goes back. True when taken (a release taken here
    /// still reaches rnf_paddle_button: the core's held state stays true to the controller).
    func routePaddleButton(_ usage: Int, _ down: Bool) -> Bool {
        let id = "pd:b\(usage)"
        if down, capturePaddleButton(id) { return true }
        if isMenuInput(id) {
            if down { post(.menu) }
            return true
        }
        guard usage == 29 || usage == 30, isNavMode else { return false }
        if down { post(usage == 30 ? .confirm : .back) }
        return true
    }

    /// Main thread: polls the paddle's turn for the menus while they have the controller and it is plugged in.
    private func updatePaddleNav() {
        let on = isNavMode && paddleConnected
        if !on { paddleNavTimer?.invalidate(); paddleNavTimer = nil; return }
        guard paddleNavTimer == nil else { return }
        _ = rnf_paddle_menu_steps(paddle)   // a turn from before the menus is not a step
        let t = Timer(timeInterval: 1.0 / 60, repeats: true) { [weak self] _ in
            guard let self else { return }
            let steps = Int(rnf_paddle_menu_steps(self.paddle))
            if steps != 0 { self.onPaddleSteps?(steps) }
        }
        RunLoop.main.add(t, forMode: .common)
        paddleNavTimer = t
    }

    /// The game's bindings use the mouse (an ms: id bound to a game action: another core's analog controls).
    private var mouseGame: Bool {
        layoutActive && runtimeConfig.bindings.contains { $0.input.hasPrefix("ms:") && !$0.action.hasPrefix("hk.") }
    }

    /// Main thread: the mouse belongs to the game while it plays one that uses it, not behind a menu.
    func updateMouseCapture() {
        updatePaddleNav()
        #if os(macOS)
        navLock.lock(); let nav = navOn; navLock.unlock()
        let active = NSApplication.shared.isActive, game = mouseGame
        mouse.setCaptured(active && !nav && game)
        mouse.setPaddleLive(active && !nav && layoutActive)
        #else
        updatePaddleLive()
        #endif
    }

    /// The layout's dead zones (its axes' "deadzone": a dial's, FBNeo's 6400 / 32767; a stick's) that the mouse
    /// starts past, as the desktop's InputRouter (dialDeadzone_, stickDeadzone_). Set by useLayout.
    private var dialDeadzone: Float = 0, stickDeadzone: Float = 0

    /// A value past a dead zone: any motion at all moves the game (the desktop's pastDeadzone).
    private static func pastDeadzone(_ v: Float, _ dz: Float) -> Float {
        if v == 0 { return 0 }
        return (dz + (1 - dz) * min(1, abs(v))) * (v < 0 ? -1 : 1)
    }

    /// MouseInput: the stick (position) and the lever (the wheel) of a mouse game.
    func setMouseAxes(x: Float, y: Float, lever: Float) {
        rn_input_set_axis_value(handle, "ms:x", Self.pastDeadzone(x, stickDeadzone))
        rn_input_set_axis_value(handle, "ms:y", Self.pastDeadzone(y, stickDeadzone))
        rn_input_set_axis_value(handle, "ms:wheel", Self.pastDeadzone(lever, stickDeadzone))
    }

    /// Emulation thread, before a frame's input is sampled: a dial / trackball's motion since the last frame.
    /// Without the dead zone FBNeo ignored a hand's slow turn (below a fifth of the scale: the trackball barely
    /// moved Arkanoid's paddle, the paddle not at all, 2026-12-18).
    func beginMouseFrame() {
        if !isNavMode { rnf_paddle_frame(paddle, handle) }   // behind a menu its turn is the menu's
        #if os(macOS)
        guard mouse.captured else { return }
        let (dx, dy) = mouse.takeMotion()
        rn_input_set_axis_value(handle, "ms:dx", Self.pastDeadzone(dx, dialDeadzone))
        rn_input_set_axis_value(handle, "ms:dy", Self.pastDeadzone(dy, dialDeadzone))
        #endif
    }

    private func readDeadzones(_ json: String?) {
        dialDeadzone = 0; stickDeadzone = 0
        guard let json, let data = json.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let axes = root["axes"] as? [[String: Any]] else { return }
        for a in axes {
            let dz = Float((a["deadzone"] as? Double) ?? 0)
            if (a["relative"] as? Bool) ?? false { dialDeadzone = max(dialDeadzone, dz) } else { stickDeadzone = max(stickDeadzone, dz) }
        }
    }

    // MARK: navigation mode

    /// Main thread: the Quick Menu or the library appeared / went away. Entering releases what
    /// the game had held, so nothing stays pressed behind the menu.
    func setNavMode(_ on: Bool) {
        navLock.lock()
        let changed = navOn != on
        navOn = on
        navLock.unlock()
        guard changed else { return }
        updateMouseCapture()
        if on {
            rn_input_release_prefix(handle, "gc")
            rn_input_release_prefix(handle, "kb:")
        }
        gcQueue.async { [weak self] in
            guard let self else { return }
            for w in self.navRepeat.values { w.cancel() }
            self.navRepeat.removeAll()
            self.updateRepeat()
            guard on else { return }
            self.confirmTap.clear()
            self.forwardedMembers.removeAll()
            self.endMarkerHolds()
            for id in self.routedSteps {
                self.stepLock.lock(); let d = self.stepDirs[id]; self.stepLock.unlock()
                if let d { self.onPausedStep?(d, false) }
            }
            self.routedSteps.removeAll()
        }
    }

    private func post(_ n: NavInput) {
        DispatchQueue.main.async { [weak self] in self?.onNav?(n) }
    }

    /// gcQueue: a controller element while navigating. Directions repeat while held.
    private func routeNav(_ id: String, _ name: String, _ down: Bool) {
        let dir: NavInput?
        switch name {
        case "dpad.up", "lstick.up": dir = .up
        case "dpad.down", "lstick.down": dir = .down
        case "dpad.left", "lstick.left": dir = .left
        case "dpad.right", "lstick.right": dir = .right
        default: dir = nil
        }
        if let dir {
            navRepeat[id]?.cancel()
            navRepeat[id] = nil
            guard down else { return }
            post(dir)
            scheduleNavRepeat(id, dir, delay: 0.35)
            return
        }
        // Pads 2-4 (pad 1's L / R come through the chord detector): pages, on the release.
        if !down {
            if name == "leftShoulder" { post(.pagePrev) } else if name == "rightShoulder" { post(.pageNext) }
            return
        }
        switch name {
        case confirmElement: post(.confirm)
        case cancelElement: post(.back)
        case "face.west": post(.x)
        case "face.north": post(.y)
        case "menu": post(.menu)
        case "options": post(.options)
        default: break
        }
    }

    private func scheduleNavRepeat(_ id: String, _ n: NavInput, delay: Double) {
        let w = DispatchWorkItem { [weak self] in
            guard let self, self.isNavMode, self.lastState[id] == true else { return }
            self.post(n)
            self.scheduleNavRepeat(id, n, delay: 0.09)
        }
        navRepeat[id] = w
        gcQueue.asyncAfter(deadline: .now() + delay, execute: w)
    }

    // MARK: Undo chord (gcQueue)

    private func emitUndoChord(_ events: [ChordEvent]) {
        for e in events {
            switch e {
            case .comboDown(let id):
                guard !isNavMode, !isCapturing else { continue }
                undoCombo = id
                rn_input_set_pressed(handle, id, 1)
            case .comboUp:
                if let c = undoCombo { rn_input_set_pressed(handle, c, 0) }
                undoCombo = nil
            case .alone(let id, true, _, _), .follow(let id, true, _, _):
                if undoAlone.insert(id).inserted { routeID(id, true) }
            case .alone(let id, false, _, _), .follow(let id, false, _, _), .suppressed(let id, _):
                if undoAlone.remove(id) != nil { routeID(id, false) }
            default: break
            }
        }
    }

    private func routeID(_ id: String, _ down: Bool) {
        guard let colon = id.firstIndex(of: ":") else { return }
        route(String(id[...colon]), String(id[id.index(after: colon)...]), down)
    }

    private func scheduleUndoTick() {
        undoTickWork?.cancel()
        undoTickWork = nil
        guard let deadline = undoChord.nextDeadline else { return }
        let w = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.undoTickWork = nil
            self.emitUndoChord(self.undoChord.tick(now: self.now()))
            self.scheduleUndoTick()
        }
        undoTickWork = w
        gcQueue.asyncAfter(deadline: .now() + max(0, deadline - now()) + 0.001, execute: w)
    }

    /// Forget the Undo chord's state (bindings changed, a controller detached, a capture began);
    /// a combo pressed now is released.
    private func resetUndoChord() {
        undoChord.reset()
        undoTickWork?.cancel()
        undoTickWork = nil
        if let c = undoCombo { rn_input_set_pressed(handle, c, 0) }
        undoCombo = nil
        undoAlone.removeAll()
    }

    // MARK: L+R chord (gcQueue)

    private func now() -> Double { ProcessInfo.processInfo.systemUptime }

    /// One pending tick at the detector's next deadline (the window's end, a repeat).
    private func scheduleChordTick() {
        chordTickWork?.cancel()
        chordTickWork = nil
        guard let deadline = chord.nextDeadline else { return }
        let delay = max(0, deadline - now())
        let w = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.chordTickWork = nil
            self.emitChord(self.chord.tick(now: self.now()))
            self.scheduleChordTick()
        }
        chordTickWork = w
        gcQueue.asyncAfter(deadline: .now() + delay + 0.001, execute: w)
    }

    private func onMain(_ f: @escaping (InputManager) -> Void) {
        DispatchQueue.main.async { [weak self] in if let self { f(self) } }
    }

    /// gcQueue: the chord detector's outcome: the Quick Menu, or L / R alone (on their release).
    private func emitChord(_ events: [ChordEvent]) {
        for e in events {
            switch e {
            case .comboDown:
                post(.menu)
            case .comboUp:
                break
            case .alone(let id, true, let member, _):   // held alone: a game button is held, a marker moves
                let dir = member == 0 ? -1 : 1
                stepLock.lock(); let paused = stepModeOn; stepLock.unlock()
                if paused && !isNavMode && seekFocus == 2 {
                    holdMembers[id] = dir
                    onMain { $0.onMarkerHold?(dir, true) }
                } else if !isNavMode && !paused && gameMembers.contains(id) {
                    forwardedMembers.insert(id)
                    confirmTap.cancel()
                    setPressed(id, true)
                }
            case .repeated(_, let member):
                let dir = member == 0 ? -1 : 1
                if isPausedInPlay && seekFocus < 2 { onMain { $0.onPausedShoulder?(dir) } }
            case .suppressed(let id, let member):   // held for a gesture: no action of its own
                let dir = member == 0 ? -1 : 1
                if holdMembers.removeValue(forKey: id) != nil {
                    onMain { $0.onMarkerHold?(dir, false) }
                } else if forwardedMembers.remove(id) != nil {
                    setPressed(id, false)
                }
            case .follow(let id, true, let member, _):
                // Pressed while the other member is held on its own: L held + R = +1, R held + L = -1
                // (EmulationController.followGesture: in play pause / slow, paused a frame step). A
                // member bound to a game button is the game's.
                let dir = member == 0 ? -1 : 1
                stepLock.lock(); let paused = stepModeOn; stepLock.unlock()
                if isNavMode || (paused && seekFocus == 2) { break }
                if !paused && gameMembers.contains(id) {
                    forwardedMembers.insert(id)
                    confirmTap.cancel()
                    setPressed(id, true)
                } else {
                    onMain { $0.onPauseGesture?(dir, false) }
                }
            case .followRepeated(let id, let member):
                let dir = member == 0 ? -1 : 1
                if !isNavMode && seekFocus < 2 && !forwardedMembers.contains(id) { onMain { $0.onPauseGesture?(dir, true) } }
            case .follow(let id, false, let member, _):
                let dir = member == 0 ? -1 : 1
                if forwardedMembers.remove(id) != nil {
                    setPressed(id, false)
                } else if isNavMode {
                    post(dir < 0 ? .pagePrev : .pageNext)   // a page, on the release
                }
            case .alone(let id, false, let member, let repeats):   // the trigger of a single press
                let dir = member == 0 ? -1 : 1
                if holdMembers.removeValue(forKey: id) != nil {
                    onMain { $0.onMarkerHold?(dir, false) }
                } else if forwardedMembers.remove(id) != nil {
                    setPressed(id, false)
                } else if isNavMode {
                    post(dir < 0 ? .pagePrev : .pageNext)
                } else if isPausedInPlay {
                    if repeats == 0 { onMain { $0.onPausedShoulder?(dir) } }
                } else {
                    // A tap of its own action (none by default since layout 8): the hotkey fires on the press edge.
                    confirmTap.cancel()
                    setPressed(id, true)
                    setPressed(id, false)
                }
            }
        }
    }

    private enum PausedTap { case resume, seek(SeekInput) }

    /// Practicing (any thread sets it; gcQueue reads): Y (face.north) stops practice (onPracticeStop)
    /// while playing, paused or in the countdown, and never reaches the game then. The practice
    /// countdown has no cancel tap: NES buttons there are game input typed ahead (docs/design/VTR_UX.md).
    func setPracticing(_ on: Bool) {
        practiceLock.lock(); practicingOn = on; practiceLock.unlock()
    }

    /// gcQueue: Y while practicing (true: taken, also its release).
    private func routePracticeStop(_ id: String, _ name: String, _ down: Bool) -> Bool {
        guard id.hasPrefix("gc") else { return false }
        if !down { return practiceStops.remove(id) != nil }
        practiceLock.lock(); let on = practicingOn; practiceLock.unlock()
        guard on, !isNavMode, name == "face.north" else { return false }
        practiceStops.insert(id)
        confirmTap.cancel()
        onMain { $0.onPracticeStop?() }
        return true
    }

    /// gcQueue: paused in play (the seek bar), taps (ConfirmTap.swift) of the UI's cancel (resume),
    /// confirm (a marker), up (to the markers), Y (practice the slot's section) and X (the next A/B slot). They still reach the game,
    /// so a button can be held for a frame advance; holding one and stepping never counts as a tap.
    private func trackPausedTap(_ id: String, _ name: String, _ down: Bool) -> PausedTap? {
        if down {
            confirmTap.cancel()
            guard isPausedInPlay, [cancelElement, confirmElement, "dpad.up", "face.north", "face.west"].contains(name) else { return nil }
            confirmTap.press(id)
            return nil
        }
        guard confirmTap.release(id), isPausedInPlay else { return nil }
        switch name {
        case cancelElement: return .resume
        case "dpad.up": return .seek(.up)
        case "face.north": return .seek(.y)
        case "face.west": return .seek(.x)
        default: return .seek(.ok)
        }
    }

    /// gcQueue: a marker focused / edited: the pad is the seek bar's (D-pad / left stick, confirm,
    /// cancel, X, Y); nothing reaches the game. L2 / R2 (rewind / fast-forward) keep working.
    private func routeSeek(_ name: String, _ down: Bool) -> Bool {
        guard seekFocus > 0, isPausedInPlay, name != "leftTrigger", name != "rightTrigger" else { return false }
        let input: SeekInput?
        switch name {
        case confirmElement: input = .ok
        case cancelElement: input = .cancel
        case "dpad.up", "lstick.up": input = .up
        case "dpad.down", "lstick.down": input = .down
        case "dpad.left", "lstick.left": input = .left
        case "dpad.right", "lstick.right": input = .right
        case "face.west": input = .x
        case "face.north": input = .y
        default: input = nil
        }
        if let input { onMain { $0.onSeekInput?(input, down) } }
        return true
    }

    /// Any thread: a key or a menu command (frame advance, ...) while a confirm button may be held.
    func cancelPausedConfirm() {
        gcQueue.async { [weak self] in self?.confirmTap.cancel() }
    }

    /// Setting "While paused, the D-pad ←/→ steps frames".
    func setPausedStepEnabled(_ on: Bool) {
        stepLock.lock(); stepEnabled = on; stepLock.unlock()
    }

    /// Emulation thread: paused state changed. Entering pause releases D-pad ←/→ held for the
    /// game so a following frame advance does not record them.
    /// Leaving pause (play resumes, the resume countdown first) hands a D-pad direction still held
    /// from stepping back to the game, so it counts from the first frame (docs/design/VTR_UX.md,
    /// "Countdown type-ahead"). The queued work follows the state at the time it runs: a pause that
    /// is over at once (`paused = true; resume()`) never takes a held direction from the game.
    func setPausedStepMode(_ on: Bool) {
        stepLock.lock()
        let changed = stepModeOn != on
        stepModeOn = on
        stepLock.unlock()
        guard changed else { return }
        gcQueue.async { [weak self] in
            guard let self else { return }
            self.stepLock.lock()
            let paused = self.stepModeOn
            let dirs = self.stepDirs
            self.stepLock.unlock()
            self.updateRepeat()
            if !paused {
                self.confirmTap.clear()
                self.endMarkerHolds()
                for id in self.routedSteps {
                    if self.lastState[id] == true { rn_input_set_pressed(self.handle, id, 1) }
                    if let d = dirs[id] { self.onPausedStep?(d, false) }
                }
                self.routedSteps.removeAll()
                return
            }
            for id in dirs.keys where self.lastState[id] == true && !self.routedSteps.contains(id) {
                rn_input_set_pressed(self.handle, id, 0)
                self.routedSteps.insert(id) // its release is then swallowed too
            }
        }
    }

    /// gcQueue: returns true if the change was consumed by paused stepping.
    private func routePausedStep(_ id: String, _ down: Bool) -> Bool {
        stepLock.lock()
        let dir = stepDirs[id]
        let active = stepModeOn && stepEnabled
        stepLock.unlock()
        guard let dir else { return false }
        if down {
            guard active else { return false }
            confirmTap.cancel()
            routedSteps.insert(id)
            onPausedStep?(dir, true)
            return true
        }
        if routedSteps.remove(id) != nil {
            onPausedStep?(dir, false)
            return true
        }
        return false
    }

    /// The bindings being edited (the Controller page; `edit`).
    var config: InputCatalog.Config { Self.config(of: edit) }
    /// The bindings being played (`handle`: the composition of the kinds' profiles for another layout).
    var runtimeConfig: InputCatalog.Config { Self.config(of: handle) }

    private static func config(of input: OpaquePointer) -> InputCatalog.Config {
        guard let p = rn_input_save_json(input) else { return InputCatalog.parse(InputCatalog.defaultConfigJSON())! }
        defer { rn_string_free(p) }
        return InputCatalog.parse(String(cString: p)) ?? InputCatalog.parse(InputCatalog.defaultConfigJSON())!
    }

    /// Another layout: `handle` gets each controller's bindings from its kind's profile and the rest (keyboard,
    /// touch, turbo, SOCD) from player 1's kind, never saved (the desktop's InputRouter::rebuildRuntime).
    private func rebuildRuntime() {
        guard layoutActive else { return }
        let configs: [[String: Any]] = profiles.map { p in
            guard let t = rn_input_save_json(p) else { return [:] }
            defer { rn_string_free(t) }
            return (try? JSONSerialization.jsonObject(with: Data(String(cString: t).utf8))) as? [String: Any] ?? [:]
        }
        let primary = kind(slot: 0)
        var runtime = configs[primary]
        var bindings: [Any] = []
        for k in 0..<2 {
            for case let b as [String: Any] in (configs[k]["bindings"] as? [Any] ?? []) {
                var slot: Int32 = -1
                if rnf_input_controller_slot(b["input"] as? String ?? "", &slot) != 0 {
                    if k == kind(slot: Int(slot)) { bindings.append(b) }
                } else if k == primary {
                    bindings.append(b)
                }
            }
        }
        runtime["bindings"] = bindings
        guard let data = try? JSONSerialization.data(withJSONObject: runtime), let text = String(data: data, encoding: .utf8) else { return }
        if rn_input_load_json(handle, text) != RN_OK { NSLog("ReplayNES: the composed bindings were refused") }
    }

    private func persist() {
        if let p = rn_input_save_json(edit) {
            let text = String(cString: p)
            rn_string_free(p)
            do {
                try text.write(to: activeConfigURL, atomically: true, encoding: .utf8)
            } catch {
                NSLog("ReplayNES: failed to save bindings: \(error)")
            }
        }
        rebuildRuntime()
        refreshBindingState()
        notifyConfigChanged()
    }

    func bind(_ physical: String, to action: String) {
        _ = rn_input_bind(edit, physical, action)
        persist()
    }

    func unbind(_ physical: String, from action: String) {
        _ = rn_input_unbind(edit, physical, action)
        persist()
    }

    /// Diagram: `physical` does exactly `action` from now on (nil = nothing).
    func setAssignment(_ physical: String, action: String?) {
        _ = rn_input_unbind(edit, physical, nil)
        if let action { _ = rn_input_bind(edit, physical, action) }
        persist()
    }

    /// "Reset to Defaults" for one controller slot only (keyboard and other pads untouched).
    func resetController(slot: Int) {
        apply(InputCatalog.controllerResetPlan(config, slot: slot))
        persist()
    }

    func resetToDefaults() {
        _ = rn_input_load_json(edit, layoutActive ? rnfString(rnf_input_default_config_json_for_kind(InputCatalog.keyboardScheme, Int32(editingKind)))
                                                    : InputCatalog.defaultConfigJSON())
        persist()
    }

    func setTurbo(period: Int, duty: Int) {
        let p = max(1, period), d = min(max(1, duty), p)
        _ = rn_input_set_turbo(edit, UInt32(p), UInt32(d))
        persist()
    }

    func setSOCD(_ policy: String) {
        let v: rn_socd = policy == "last_wins" ? RN_SOCD_LAST_WINS : policy == "allow" ? RN_SOCD_ALLOW : RN_SOCD_NEUTRAL
        _ = rn_input_set_socd(edit, v)
        persist()
    }

    func setAnalogThreshold(_ t: Double) {
        _ = rn_input_set_analog_threshold(edit, Float(min(max(t, 0.05), 0.95)))
        persist()
    }

    /// A device setting kept with the bindings (the paddle's speeds: RNF_PADDLE_SPEED ...).
    func setInputSetting(_ key: String, _ value: Double) {
        _ = rn_input_set_setting(edit, key, value)
        persist()
    }

    /// Settings › Controls › Paddle & Trackball › Buttons: `physical` (a "pd:" button) does `action` alone; a
    /// paddle button does one thing (it leaves the other game actions it had).
    func bindPaddleButton(_ physical: String, to action: String) {
        var saved = ""
        if let t = rn_input_save_json(edit) { saved = String(cString: t); rn_string_free(t) }
        if let c = InputCatalog.parse(saved) {
            for b in c.bindings where b.input == physical && b.action != action {   // a button does one thing
                _ = rn_input_unbind(edit, b.input, b.action)
            }
        }
        _ = rn_input_bind(edit, physical, action)
        persist()
    }

    // MARK: latency bookkeeping

    /// `at`: the event's own timestamp (seconds on the host clock: NSEvent.timestamp, GameController
    /// lastEventTimestamp), so input->display latency includes any delay before it was handled.
    private func noteEvent(at: Double? = nil) {
        let now = HostClock.now()
        var t = now
        if let at, at > 0 { let ev = HostClock.ticks(seconds: at); if ev <= now { t = ev } }
        eventLock.lock(); eventTime = t; eventSeq &+= 1; eventLock.unlock()
    }

    /// gcQueue: timestamp of the controller event being handled.
    private var gcEventTime: Double?

    /// Emulation thread: time of the latest physical change not yet consumed by a frame (0 = none).
    func consumeEventTime() -> UInt64 {
        eventLock.lock()
        defer { eventLock.unlock() }
        if eventSeq == consumedSeq { return 0 }
        consumedSeq = eventSeq
        return eventTime
    }

    private var pressSeq: UInt64 = 0 // guarded by eventLock

    /// Count of physical key/button presses so far (any thread). Lets the emulation thread
    /// notice "a button was pressed while paused" without sampling (sampling consumes latches).
    var pressSequence: UInt64 { eventLock.lock(); defer { eventLock.unlock() }; return pressSeq }

    private var takeoverSeq: UInt64 = 0 // guarded by eventLock

    /// Count of presses that may take over Playback (docs/design/VTR_UX.md: a game button while
    /// watching plays from there): every press except the paused seek bar's own taps (cancel,
    /// confirm, up, X, Y), which still reach the game. Any thread.
    var takeoverSequence: UInt64 { eventLock.lock(); defer { eventLock.unlock() }; return takeoverSeq }

    /// A press that reached the engine some other way (iOS touch controls: rn_input_set_pressed)
    /// may take over Playback too.
    func noteTakeoverPress() { eventLock.lock(); takeoverSeq &+= 1; eventLock.unlock() }

    private func setPressed(_ id: String, _ down: Bool, at: Double? = nil, takeover: Bool = true) {
        rn_input_set_pressed(handle, id, down ? 1 : 0)
        if down { eventLock.lock(); pressSeq &+= 1; if takeover { takeoverSeq &+= 1 }; eventLock.unlock() }
        noteEvent(at: at)
    }

    // MARK: keyboard

#if os(macOS)  // iOS: touch controls (apps/ios) and game controllers only

    private static let modifierMasks: [UInt16: UInt] = [
        56: 0x02, 60: 0x04,          // left / right shift
        59: 0x01, 62: 0x2000,        // left / right control
        58: 0x20, 61: 0x40,          // left / right option
        55: 0x08, 54: 0x10,          // left / right command
    ]

    func startKeyboard() {
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp, .flagsChanged]) { [weak self] ev in
            guard let self else { return ev }
            return self.handleKey(ev)
        }
        _ = mouse   // made on the main thread: it watches for the paddle controller from the start
        NotificationCenter.default.addObserver(forName: NSApplication.didResignActiveNotification, object: nil, queue: .main) { [weak self] _ in
            guard let self else { return }
            rn_input_release_prefix(self.handle, "kb:")
            self.updateMouseCapture()   // another app has the pointer
        }
        NotificationCenter.default.addObserver(forName: NSApplication.didBecomeActiveNotification, object: nil, queue: .main) { [weak self] _ in
            self?.updateMouseCapture()
        }
    }

    private func handleKey(_ ev: NSEvent) -> NSEvent? {
        let id = "kb:\(ev.keyCode)"
        if let capture = captureHandler {
            switch ev.type {
            case .keyDown:
                if ev.keyCode == 53 { captureHandler = nil; capture(nil); return nil } // Esc
                captureHandler = nil
                capture(id)
                return nil
            case .flagsChanged:
                if let mask = Self.modifierMasks[ev.keyCode], ev.modifierFlags.rawValue & mask != 0, ev.keyCode != 55, ev.keyCode != 54 {
                    captureHandler = nil
                    capture(id)
                }
                return nil
            default:
                return nil
            }
        }
        switch ev.type {
        case .keyUp:
            setPressed(id, false, at: ev.timestamp)
            return keyboardEnabled() ? nil : ev
        case .keyDown:
            // Any key (also ⌘→ frame advance) while a pad's confirm is held: not a resume tap.
            if !ev.isARepeat { cancelPausedConfirm() }
            // Command shortcuts belong to the menu; text fields keep their keys.
            if ev.modifierFlags.contains(.command) || !keyboardEnabled() { return ev }
            if isNavMode {
                if let n = Self.navKey(ev) {
                    // Arrows follow the key repeat; other keys act once per press.
                    if !ev.isARepeat || [.up, .down, .left, .right].contains(n) { onNav?(n) }
                } else if isMenuInput(id) && !ev.isARepeat {
                    onNav?(.menu)
                }
                return nil   // nothing reaches the game behind a menu
            }
            // Keys bound to the Quick Menu ("hk.menu": Esc by default) open it; never game input.
            if isMenuInput(id) {
                if !ev.isARepeat { onNav?(.menu) }
                return nil
            }
            if !ev.isARepeat { setPressed(id, true, at: ev.timestamp) }
            return nil
        case .flagsChanged:
            if let mask = Self.modifierMasks[ev.keyCode] {
                let down = ev.modifierFlags.rawValue & mask != 0
                if !down || !isNavMode { setPressed(id, down, at: ev.timestamp) }
            }
            return ev
        default:
            return ev
        }
    }

    /// Keys of menus / the library: arrows, Return / Space (confirm), Delete (back), Esc, Tab (pages).
    private static func navKey(_ ev: NSEvent) -> NavInput? {
        switch ev.keyCode {
        case 126: return .up
        case 125: return .down
        case 123: return .left
        case 124: return .right
        case 36, 76, 49: return .confirm
        case 51: return .back
        case 53: return .escape
        case 48: return ev.modifierFlags.contains(.shift) ? .pagePrev : .pageNext
        case 7: return .x
        case 16: return .y
        case 1: return .options   // S
        case 44: return .search   // /
        default: return nil
        }
    }

#endif

    // MARK: game controllers

    func startControllers() {
        #if os(iOS)
        _ = gcPaddle   // made on the main thread: it watches for the paddle controller from the start
        #endif
        // Controller input keeps working while another app (e.g. OBS) is frontmost. The keyboard
        // stays foreground-only (local event monitor).
        GCController.shouldMonitorBackgroundEvents = true
        let nc = NotificationCenter.default
        nc.addObserver(forName: .GCControllerDidConnect, object: nil, queue: .main) { [weak self] n in
            if let c = n.object as? GCController { self?.attach(c) }
        }
        nc.addObserver(forName: .GCControllerDidDisconnect, object: nil, queue: .main) { [weak self] n in
            if let c = n.object as? GCController { self?.detach(c) }
        }
        GCController.controllers().forEach { attach($0) }
        GCController.startWirelessControllerDiscovery {}
    }

    /// Positional element names for GameController's buttonA/B/X/Y on one controller.
    private struct FaceNames {
        let a: String, b: String, x: String, y: String
        init(_ p: [String: FacePosition]) {
            a = (p["buttonA"] ?? .south).element
            b = (p["buttonB"] ?? .east).element
            x = (p["buttonX"] ?? .west).element
            y = (p["buttonY"] ?? .north).element
        }
    }

    private static func faceSymbols(_ c: GCController) -> [String: String?] {
        if let g = c.extendedGamepad {
            return ["buttonA": g.buttonA.sfSymbolsName, "buttonB": g.buttonB.sfSymbolsName,
                    "buttonX": g.buttonX.sfSymbolsName, "buttonY": g.buttonY.sfSymbolsName]
        }
        guard hasFullProfile(c) else { return [:] }
        let b = c.physicalInputProfile.buttons
        return ["buttonA": b[GCInputButtonA]?.sfSymbolsName, "buttonB": b[GCInputButtonB]?.sfSymbolsName,
                "buttonX": b[GCInputButtonX]?.sfSymbolsName, "buttonY": b[GCInputButtonY]?.sfSymbolsName]
    }

    /// A controller that attaches without an extended gamepad profile but whose physical input profile has a
    /// whole gamepad's buttons: iOS 26 gives the 8BitDo FlipPad ("8BitDo FlipPad", category "HID") only a
    /// micro gamepad (A, X, menu, D-pad) while its profile lists B, Y, Options, the shoulders and the triggers
    /// too (2026-11-19, the controller log). Those are read by name, each by its own handler (attach).
    private static func hasFullProfile(_ c: GCController) -> Bool {
        c.extendedGamepad == nil && c.physicalInputProfile.buttons[GCInputButtonB] != nil
    }

    private func attach(_ c: GCController) {
        if slots.contains(where: { $0 === c }) { return }
        guard let slot = slots.firstIndex(where: { $0 == nil }) else { return }
        slots[slot] = c
        c.playerIndex = GCControllerPlayerIndex(rawValue: slot) ?? .indexUnset
        c.handlerQueue = gcQueue
        let prefix = "gc\(slot):"
        let category = c.productCategory
        let key = Self.controllerKey(c)
        let stick = rnf_controller_kind_from_name(c.vendorName ?? category) != 0
        choiceLock.lock()
        keys[slot] = key
        detectedStick[slot] = stick
        let chosen = familyChoices[key].flatMap(ControllerFamily.init(rawValue:))
        choiceLock.unlock()
        let detected = ControllerFamily.from(productCategory: category, vendorName: c.vendorName)
        let family = chosen ?? detected
        let full = Self.hasFullProfile(c)
        let positions = c.extendedGamepad != nil || full
            ? (chosen.map { GCFaceMapping.positions(family: $0, symbols: Self.faceSymbols(c)) }
               ?? GCFaceMapping.positions(productCategory: category, vendorName: c.vendorName, symbols: Self.faceSymbols(c)))
            : GCFaceMapping.micro
        let face = FaceNames(positions)
        var labels: [String: String] = [:]
        if let g = c.extendedGamepad {
            g.valueChangedHandler = { [weak self] pad, _ in self?.update(extended: pad, prefix: prefix, face: face) }
            for (name, button) in [("buttonA", g.buttonA), ("buttonB", g.buttonB), ("buttonX", g.buttonX), ("buttonY", g.buttonY)] {
                if let pos = positions[name], let l = GCFaceMapping.label(fromSymbol: button.sfSymbolsName) { labels[pos.element] = l }
            }
        } else if full {
            let profile = c.physicalInputProfile
            let b = profile.buttons
            for (name, key) in [("buttonA", GCInputButtonA), ("buttonB", GCInputButtonB), ("buttonX", GCInputButtonX), ("buttonY", GCInputButtonY)] {
                if let pos = positions[name], let l = GCFaceMapping.label(fromSymbol: b[key]?.sfSymbolsName) { labels[pos.element] = l }
            }
            // Each element reports its own change: the profile's valueDidChangeHandler only came for Options on the
            // FlipPad (2026-11-19, the controller log), and reading every button there left the others as they
            // were (stuck pressed). No GCInputButtonHome: HOME belongs to the system (rnf_input_element_ignored).
            let buttons: [(String, String)] = [
                (GCInputButtonA, face.a), (GCInputButtonB, face.b), (GCInputButtonX, face.x), (GCInputButtonY, face.y),
                (GCInputLeftShoulder, "leftShoulder"), (GCInputRightShoulder, "rightShoulder"),
                (GCInputLeftTrigger, "leftTrigger"), (GCInputRightTrigger, "rightTrigger"),
                (GCInputButtonMenu, "menu"), (GCInputButtonOptions, "options"),
                (GCInputLeftThumbstickButton, "leftThumb"), (GCInputRightThumbstickButton, "rightThumb"),
            ]
            for (key, element) in buttons {
                b[key]?.pressedChangedHandler = { [weak self] _, _, pressed in
                    ControllerLog.event("slot \(slot + 1) button \(key) -> \(element) pressed=\(pressed)")
                    self?.gcEventTime = profile.lastEventTimestamp
                    self?.set(prefix, element, pressed)
                    self?.gcEventTime = nil
                }
            }
            if let d = profile.dpads[GCInputDirectionPad] {
                d.valueChangedHandler = { [weak self] pad, x, y in
                    ControllerLog.event("slot \(slot + 1) dpad x=\(x) y=\(y)")
                    self?.gcEventTime = profile.lastEventTimestamp
                    self?.set(prefix, "dpad.up", pad.up.isPressed)
                    self?.set(prefix, "dpad.down", pad.down.isPressed)
                    self?.set(prefix, "dpad.left", pad.left.isPressed)
                    self?.set(prefix, "dpad.right", pad.right.isPressed)
                    self?.gcEventTime = nil
                }
            }
        } else if let m = c.microGamepad {
            m.reportsAbsoluteDpadValues = true
            m.valueChangedHandler = { [weak self] pad, _ in self?.update(micro: pad, prefix: prefix, face: face) }
        }
        NSLog("ReplayNES: controller \(slot + 1) \"\(c.vendorName ?? "?")\" category=\"\(category)\" family=\(family.rawValue) buttonA=\(face.a)")
        ControllerLog.restartCount()   // a controller connected again: its presses are logged as well
        ControllerLog.write(ControllerLog.describe(c, slot: slot) + " -> family \(family.rawValue), A=\(face.a) B=\(face.b) X=\(face.x) Y=\(face.y)")
        // The raw changes, whatever ReplayNES maps them to (GCPhysicalInputProfile's own handler: the profile
        // handlers above stay as they are).
        c.physicalInputProfile.valueDidChangeHandler = { _, e in
            if let b = e as? GCControllerButtonInput {
                ControllerLog.event("slot \(slot + 1) \(e.localizedName ?? "?") (\(e.aliases.sorted().joined(separator: "|"))) pressed=\(b.isPressed) value=\(b.value)")
            } else if let d = e as? GCControllerDirectionPad {
                ControllerLog.event("slot \(slot + 1) \(e.localizedName ?? "?") (\(e.aliases.sorted().joined(separator: "|"))) x=\(d.xAxis.value) y=\(d.yAxis.value)")
            }
        }
        infos[slot] = ControllerInfo(slot: slot, name: c.vendorName ?? String(localized: "Controller"), productCategory: category, family: family,
                                     labels: labels, detectedFamily: detected, detectedStick: stick)
        // This slot's kind may differ from the empty slot's (a pad): its bindings are played from now on.
        if layoutActive { rebuildRuntime(); refreshBindingState(); notifyConfigChanged() }
        // Customised bindings saved with GameController names (layout 2) keep their meaning on
        // this controller.
        if apply(InputCatalog.legacyFaceTranslation(config, slot: slot, positions: positions)) { persist() }
        publishControllers()
    }

    private func detach(_ c: GCController) {
        guard let slot = slots.firstIndex(where: { $0 === c }) else { return }
        ControllerLog.write("detach slot \(slot + 1): vendor \"\(c.vendorName ?? "?")\" category \"\(c.productCategory)\"")
        slots[slot] = nil
        infos[slot] = nil
        choiceLock.lock(); keys[slot] = nil; detectedStick[slot] = false; choiceLock.unlock()
        let prefix = "gc\(slot):"
        rn_input_release_prefix(handle, prefix)
        if layoutActive { rebuildRuntime(); refreshBindingState(); notifyConfigChanged() }   // the slot is a pad again
        gcQueue.async { [weak self] in
            guard let self else { return }
            // The detector's state is shared by every pad: forget it and release what it handed on.
            self.chord.reset()
            self.resetUndoChord()
            self.swallowedStarts = self.swallowedStarts.filter { !$0.hasPrefix(prefix) }
            self.releaseForwardedMembers()
            self.endMarkerHolds()
            self.confirmTap.clear()
            self.lastState = self.lastState.filter { !$0.key.hasPrefix(prefix) }
            for id in self.routedSteps where id.hasPrefix(prefix) {
                self.routedSteps.remove(id)
                self.stepLock.lock(); let d = self.stepDirs[id]; self.stepLock.unlock()
                if let d { self.onPausedStep?(d, false) }
            }
        }
        publishControllers()
        onDisconnect?(c.vendorName ?? String(localized: "Controller"))
    }

    private func publishControllers() {
        let names = slots.enumerated().compactMap { i, c in c.map { String(localized: "Pad \(i + 1): \($0.vendorName ?? String(localized: "Controller"))") } }
        controllerMonitor.controllers = infos.compactMap { $0 }
        onControllersChanged?(names)
    }

    /// gcQueue: live highlight for the settings diagram (only while it is visible).
    private func notePressed(_ id: String, _ down: Bool) {
        guard controllerMonitor.isLive else { return }
        DispatchQueue.main.async { [weak self] in
            guard let m = self?.controllerMonitor, m.isLive else { return }
            if down { m.pressed.insert(id) } else { m.pressed.remove(id) }
        }
    }

    /// gcQueue
    private func set(_ prefix: String, _ name: String, _ down: Bool) {
        let id = prefix + name
        if lastState[id] == down { return }
        lastState[id] = down
        notePressed(id, down)
        // "Press a key": keys only; the controller's cancel button cancels, the rest waits.
        if down, isCapturing {
            captureSwallowed.insert(id)
            if name == cancelElement {
                onMain { m in
                    guard let cap = m.captureHandler else { return }
                    m.captureHandler = nil
                    cap(nil)
                }
            }
            return
        }
        if !down, captureSwallowed.remove(id) != nil { return }
        // The Undo chord's members (L3+R3) first: they reach the rest only alone (emitUndoChord).
        let undo = undoChord.feed(id, down: down, now: now())
        emitUndoChord(undo.events)
        if undo.taken { scheduleUndoTick(); return }
        route(prefix, name, down)
    }

    /// gcQueue: a press / release past the capture and the Undo chord.
    private func route(_ prefix: String, _ name: String, _ down: Bool) {
        let id = prefix + name
        // The Quick Menu: a combo member (L+R) or an input of its own.
        let fed = chord.feed(id, down: down, now: now())
        if fed.taken {
            if down { confirmTap.cancel() }   // L / R step while paused: a held confirm is no longer a tap
            emitChord(fed.events)
            scheduleChordTick()
            return
        }
        emitChord(fed.events)   // a member held alone may have fired just now
        // L or R held + START: pause (the seek bar). START never reaches the game then, nor its
        // release; the held member does nothing of its own when released.
        if name == "menu", down, !isNavMode {
            let claim = chord.claimHeld(prefix: prefix, now: now())
            emitChord(claim.events)
            if claim.claimed > 0 {
                swallowedStarts.insert(id)
                confirmTap.cancel()
                scheduleChordTick()
                onMain { $0.onPauseGesture?(0, false) }
                return
            }
        }
        if !down, swallowedStarts.remove(id) != nil { return }
        if isMenuInput(id) {
            if down { post(.menu) }
            return
        }
        if isNavMode { routeNav(id, name, down); return }
        if routeSeek(name, down) { return }
        if routePracticeStop(id, name, down) { return }
        if routePausedStep(id, down) { return }
        let tap = trackPausedTap(id, name, down)
        // The seek bar's taps (cancel / confirm / up / X / Y while paused) never take over Playback.
        let seekTap = down && isPausedInPlay && [cancelElement, confirmElement, "dpad.up", "face.north", "face.west"].contains(name)
        setPressed(id, down, at: gcEventTime, takeover: !seekTap)
        switch tap {
        case .resume: onMain { $0.onPausedResume?() }
        case .seek(let input): onMain { $0.onSeekInput?(input, true) }
        case nil: break
        }
    }

    /// Test hook (--fake-controller <family>): a controller of that family listed on slot 0 (hint
    /// glyphs, the diagram, the pill) without a device; its input comes from --inject-pad.
    func addFakeController(family: ControllerFamily) {
        infos[0] = ControllerInfo(slot: 0, name: "Test Pad", productCategory: "Test", family: family, labels: [:])
        publishControllers()
    }

    /// Test hook (--inject-pad): a controller element change on slot 0, through the same path
    /// as a real controller (hotkeys, paused stepping, game input).
    func injectController(_ element: String, _ down: Bool) {
        gcQueue.async { [weak self] in self?.set("gc0:", element, down) }
    }

    private func stick(_ prefix: String, _ name: String, _ x: Float, _ y: Float) {
        let nav = isNavMode
        let seek = !nav && seekFocus > 0 && isPausedInPlay   // the markers have the pad
        rn_input_set_axis(handle, prefix + name, nav || seek ? 0 : x, nav || seek ? 0 : y)
        // Track virtual direction ids for change detection / capture (threshold 0.5).
        let t: Float = 0.5
        for (dir, on) in [("left", x <= -t), ("right", x >= t), ("up", y >= t), ("down", y <= -t)] {
            let id = prefix + name + "." + dir
            if lastState[id] == on { continue }
            lastState[id] = on
            notePressed(id, on)
            if isCapturing {
                continue   // keys only
            } else if nav {
                routeNav(id, name + "." + dir, on)
            } else if routeSeek(name + "." + dir, on) {
                continue
            } else {
                if on { confirmTap.cancel() }
                noteEvent(at: gcEventTime)
            }
        }
    }

    private func update(extended g: GCExtendedGamepad, prefix p: String, face: FaceNames) {
        gcEventTime = g.lastEventTimestamp
        defer { gcEventTime = nil }
        set(p, face.a, g.buttonA.isPressed)
        set(p, face.b, g.buttonB.isPressed)
        set(p, face.x, g.buttonX.isPressed)
        set(p, face.y, g.buttonY.isPressed)
        set(p, "dpad.up", g.dpad.up.isPressed)
        set(p, "dpad.down", g.dpad.down.isPressed)
        set(p, "dpad.left", g.dpad.left.isPressed)
        set(p, "dpad.right", g.dpad.right.isPressed)
        set(p, "leftShoulder", g.leftShoulder.isPressed)
        set(p, "rightShoulder", g.rightShoulder.isPressed)
        set(p, "leftTrigger", g.leftTrigger.isPressed)
        set(p, "rightTrigger", g.rightTrigger.isPressed)
        set(p, "menu", g.buttonMenu.isPressed)
        if let o = g.buttonOptions { set(p, "options", o.isPressed) }
        // No buttonHome: HOME / guide belongs to the system (rnf_input_element_ignored), never an input.
        if let l3 = g.leftThumbstickButton { set(p, "leftThumb", l3.isPressed) }
        if let r3 = g.rightThumbstickButton { set(p, "rightThumb", r3.isPressed) }
        stick(p, "lstick", g.leftThumbstick.xAxis.value, g.leftThumbstick.yAxis.value)
        stick(p, "rstick", g.rightThumbstick.xAxis.value, g.rightThumbstick.yAxis.value)
    }

    private func update(micro g: GCMicroGamepad, prefix p: String, face: FaceNames) {
        gcEventTime = g.lastEventTimestamp
        defer { gcEventTime = nil }
        set(p, face.a, g.buttonA.isPressed)
        set(p, face.x, g.buttonX.isPressed)
        set(p, "menu", g.buttonMenu.isPressed)
        set(p, "dpad.up", g.dpad.up.isPressed)
        set(p, "dpad.down", g.dpad.down.isPressed)
        set(p, "dpad.left", g.dpad.left.isPressed)
        set(p, "dpad.right", g.dpad.right.isPressed)
    }
}

/// What GameController reports for each controller, before ReplayNES's mapping: the profile it attaches
/// as (extended / micro), its elements, and the raw element changes (at most `maxEvents` per launch). iOS:
/// Library/Caches/controller-log.txt, read from the iPhone with devicectl (apps/ios/README.md). Added
/// 2026-11-19 for the 8BitDo FlipPad, whose A and some other buttons did nothing on an iPhone.
enum ControllerLog {
    private static let queue = DispatchQueue(label: "replaynes.controller.log", qos: .utility)
    private static let lock = NSLock()
    private static var events = 0
    static let maxEvents = 400
    static let maxBytes = 128 * 1024

    static var fileURL: URL? {
        #if os(iOS)
        return FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first?.appendingPathComponent("controller-log.txt")
        #else
        return nil
        #endif
    }

    /// An element change: counted against maxEvents (a held stick would fill the file).
    /// A controller (re)connected: the element changes after it count from zero again.
    static func restartCount() { lock.lock(); events = 0; lock.unlock() }

    static func event(_ message: String) {
        lock.lock(); events += 1; let n = events; lock.unlock()
        if n <= maxEvents { write(message + (n == maxEvents ? " (no more element changes logged this launch)" : "")) }
    }

    static func write(_ message: String) {
        NSLog(("ReplayNES: controller log: " + message).replacingOccurrences(of: "%", with: "%%"))
        guard let url = fileURL else { return }
        let line = ISO8601DateFormatter.string(from: Date(), timeZone: .current, formatOptions: [.withInternetDateTime, .withFractionalSeconds])
            + " " + message + "\n"
        queue.async {
            let fm = FileManager.default
            if let size = (try? fm.attributesOfItem(atPath: url.path))?[.size] as? Int, size > maxBytes,
               let data = try? Data(contentsOf: url) {
                try? data.suffix(maxBytes / 2).write(to: url)
            }
            if let h = try? FileHandle(forWritingTo: url) {
                h.seekToEndOfFile(); h.write(Data(line.utf8)); try? h.close()
            } else {
                try? Data(line.utf8).write(to: url)
            }
        }
    }

    /// One line per controller: names, profile, every element with its aliases and glyph.
    static func describe(_ c: GCController, slot: Int) -> String {
        let p = c.physicalInputProfile
        let elements = p.elements.keys.sorted().map { key -> String in
            let e = p.elements[key]!
            let aliases = e.aliases.sorted().filter { $0 != key }
            let kind = e is GCControllerButtonInput ? "button" : e is GCControllerDirectionPad ? "dpad" : e is GCControllerAxisInput ? "axis" : "other"
            return "\(key)[\(kind)\(aliases.isEmpty ? "" : " aka " + aliases.joined(separator: "|"))\(e.sfSymbolsName.map { " sym " + $0 } ?? "")]"
        }
        return "attach slot \(slot + 1): vendor \"\(c.vendorName ?? "?")\" category \"\(c.productCategory)\" extended=\(c.extendedGamepad != nil) micro=\(c.microGamepad != nil) elements: " + elements.joined(separator: " ")
    }
}
