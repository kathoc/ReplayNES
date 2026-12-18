// Emulation thread: the only owner of the rn_session.
// The display decides only WHEN rn_step is called (pacing, pause, slow, advance, rewind);
// WHAT is emulated is fully determined by the recorded input/event stream.
// Pacing (docs/FRAME_PACING.md): a CAMetalDisplayLink on this thread's run loop calls back once
// per display refresh. Refreshes that start a frame (DisplayCadence: every 2nd at 120 Hz) wait
// until just before the commit deadline (InputDeadline), sample input, emulate one frame, render
// and present it for that refresh, then do housekeeping (autosave, status). Other refreshes
// present the same picture again (steady cadence). Without a visible viewport the host clock
// paces at the NTSC rate.
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation
import QuartzCore

/// The viewport the display link presents to (created on the main thread by GameLayerView).
final class DisplayTarget {
    let layer: CAMetalLayer
    let renderer: GameRenderer
    let maxFPS: Int   // the screen's highest refresh rate (120 on ProMotion)
    let variableRefresh: Bool   // ProMotion / Adaptive-Sync (NSScreen min != max refresh interval)
    init(layer: CAMetalLayer, renderer: GameRenderer, maxFPS: Int, variableRefresh: Bool) {
        self.layer = layer
        self.renderer = renderer
        self.maxFPS = maxFPS
        self.variableRefresh = variableRefresh
    }
    private let lock = NSLock()
    private var visible_ = true
    /// The viewport can be seen (window not occluded / minimised, app in the foreground). Set by
    /// the view (main thread); the display watchdog expects pictures on screen only while true.
    var visible: Bool {
        get { lock.lock(); defer { lock.unlock() }; return visible_ }
        set { lock.lock(); visible_ = newValue; lock.unlock() }
    }
}

/// Presentation feedback from Metal's presented handlers to the emulation thread: detects a
/// steady backlog (every present a whole refresh behind its target: one drawable too many in the
/// queue, which a constant present-per-refresh cadence never drains by itself) and latch misses.
private final class PresentFeedback {
    private let lock = NSLock()
    private var lateRun = 0
    private var misses = 0
    func presented(late: Bool) { lock.lock(); lateRun = late ? lateRun + 1 : 0; lock.unlock() }
    /// A new frame's own present was dropped or late while the present before it was on time (not
    /// a backlog): direct to the display, its commit missed the window server's latch.
    func newFrameMissed() { lock.lock(); if lateRun == 0 { misses += 1 }; lock.unlock() }
    func takeMisses() -> Int { lock.lock(); defer { lock.unlock() }; let n = misses; misses = 0; return n }
    /// True (once) when the last `n` presents were all late.
    func takeSteadyBacklog(_ n: Int) -> Bool {
        lock.lock(); defer { lock.unlock() }
        guard lateRun >= n else { return false }
        lateRun = 0
        return true
    }
}

/// CAMetalDisplayLinkDelegate for the emulation thread (EmulationController is not an NSObject).
private final class DisplayLinkProxy: NSObject, CAMetalDisplayLinkDelegate {
    weak var owner: EmulationController?
    init(owner: EmulationController) { self.owner = owner }
    func metalDisplayLink(_ link: CAMetalDisplayLink, needsUpdate update: CAMetalDisplayLink.Update) {
        guard let owner else { return }
        if owner.isEmulationThread {
            autoreleasepool { owner.displayRefresh(update) }
            return
        }
        // Core Animation sometimes delivers an update on the main thread instead of the run loop
        // the link was added to: AppKit's transaction flush dispatches "deferred" display links
        // (stepTransactionFlush -> CA::Display::DisplayLink::dispatch_deferred_display_links), e.g.
        // on every key event in full screen. The emulation state is owned by the emulation thread,
        // so the update is handed to it (microseconds later) instead of being dropped: a dropped
        // update cost that refresh (judder) and, on a frame refresh, half a frame of emulated
        // time (audio underruns at a high key rate).
        owner.latency.recordForeignCallback()
        owner.forwardDisplayUpdate(update, from: link)
    }
}

/// UI-facing snapshot of the emulation state (published ~20 Hz).
struct EmuStatus: Equatable {
    /// The session's picture geometry (the viewport's size, rotation and pixel aspect).
    var geometry = PictureGeometry.nes
    /// Player 1's fire buttons in the session's layout (the NES: A and B).
    var fireButtons = 2
    var hasSession = false
    var frame: UInt64 = 0
    var takeLength: UInt64 = 0
    var recording = true
    var live = false
    var paused = true
    var slow: SlowRate = .normal
    var rewinding = false
    var fastForward = false
    var endOfTake = false
    var activeTake: UInt64 = 0
    var takeCount = 0
    var undoDepth = 0
    var unsaved = false
    var projectPath = ""
    var romPath = ""
    var advancePending = 0
    var flashActive = false   // the flash reduction filter changed the picture recently
    // Practice (A/B repeat). frame/takeLength above stay the take's (frozen while practicing).
    var practicing = false
    var practiceSlot = -1            // slot being looped (-1 = none / free practice)
    var practiceFrame: UInt64 = 0    // frames since A
    var practiceLength: UInt64 = 0   // slot length A->B (0 = no B: no loop)
    var practiceLooping = false      // hold / rewind animation in progress
    var practiceLoops = 0            // completed A->B loops since entering
    var countdown = 0                // the countdown at A (practice) or before play resumes: 3, 2, 1 (0 = none)
    // VTR transport (docs/design/VTR_UX.md).
    var canUndo = false              // the Undo chip: a retry started less than 10 s ago
    var endOfTape = false            // paused at the end of the tape (length > 0, not practicing)

    var mode: rn_mode { live ? RN_MODE_LIVE : practicing ? RN_MODE_PRACTICE : recording ? RN_MODE_RECORD : RN_MODE_REPLAY }
    /// The bottom-left status label ("" in normal play; "End of tape" when playback / fast-forward
    /// stopped there).
    var tapeLabel: String {
        if live { return String(localized: "ReplayNEScore · Development · No recording") }
        return Tape.statusLabel(mode: mode, rewinding: rewinding, fastForward: fastForward, slow: slow,
                         endOfTape: endOfTake && !practicing)
    }
    /// Practicing: the label without "Practice (not recorded)" (the "■ Stop Practice" button stands there).
    var tapeLabelBesidePractice: String {
        Tape.statusLabel(mode: RN_MODE_RECORD, rewinding: rewinding, fastForward: fastForward, slow: slow, endOfTape: false)
    }
}

/// Bookmarks, takes and practice slots (published when they change).
struct SessionStructure: Equatable {
    var bookmarks: [BookmarkInfo] = []
    var takes: [TakeInfo] = []
    var practiceSlots: [PracticeSlotInfo] = []
}

final class EmulationController {
    let frames = FrameBuffer()
    let audio = AudioOutput()
    let latency = LatencyMeter()
    /// Filmstrip thumbnails of the active take (see Filmstrip.swift / TimelineActions.swift).
    let thumbnails = ThumbnailCache()
    let input: InputManager

    // Callbacks, always invoked on the main thread.
    var onStatus: ((EmuStatus) -> Void)?
    var onStructure: ((SessionStructure) -> Void)?
    var onError: ((String, String) -> Void)?   // title, message
    var onNotice: ((String) -> Void)?

    private var thread: Thread?
    private let cmdLock = NSLock()
    private var commands: [(EmulationController) -> Void] = []
    private var running = true

    // ---- emulation-thread state (never touched from other threads) ----
    private(set) var session: EngineSession?
    var paused = true {
        didSet {
            if paused != oldValue { statusDirty = true; if !paused { pauseHintShown = false; stepRepeater.reset() } }
            if paused { resumeCountdown.cancel() }   // a pause (hotkey, menu, dialog, step, cancel tap) aborts it
            if paused && !oldValue { autosaveSoon = true } // pausing persists right away (resume)
            input.setPausedStepMode(paused)
        }
    }
    var slow: SlowRate = .normal { didSet { statusDirty = true } }
    var advanceRemaining = 0
    var uiRewindHeld = false
    var uiFastForwardHeld = false
    var pendingEvents: UInt8 = 0
    var scrubTarget: UInt64?
    var pauseAfterRewind = false
    var autosaveInterval: Double = 5
    /// The session is the temporary project (SessionResume.swift): when paused it is also folded
    /// into a full save now and then, so a resume after a force quit starts from recent checkpoints.
    var tempSession = false
    private var rewinding = false
    private var fastForward = false
    private var rewindTicks = 0
    private var ffTicks = 0   // ticks of the fast-forward hold (rnf_hold_speed)
    private var tickCount: UInt64 = 0
    private var statusDirty = true
    private var structureDirty = true
    private var endOfTake = false
    private var cachedTakeCount = 0
    private var lastAutosave: UInt64 = 0
    private var lastPressSeq: UInt64 = 0
    private var pauseHintShown = false
    private var autosaveFailed = false
    private var autosaveSoon = false
    private var lastFullSave: UInt64 = 0
    private var nextDeadline: UInt64 = 0
    // Fast-forward (replays the recorded take only; never records).
    private var ff = FastForwardSession()
    var fastForwardActive: Bool { ff.active }
    private var ffBlocked = false           // hold started where nothing is recorded ahead
    private var pausedBeforeFF = true
    private var followFromPlay = false      // the current follow hold began in play (followGesture)
    // Paused D-pad stepping.
    private var stepRepeater = StepRepeater()
    // Practice.
    private var practiceSlot: Int?          // slot being looped
    private var practiceLength: UInt64 = 0  // its A->B length (0 = no B)
    private var practiceLoop = PracticeLoop()
    private var practiceSeq: UInt64 = 1 << 40 // input sampling clock while practicing (turbo phase)
    private var modeBeforePractice = RN_MODE_RECORD
    private let reel = PracticeReel()   // pictures of the run for the 1 s sweep back to A
    private var practiceRewindStarted = false
    /// The practice / resume countdown (3, 2, 1). NES buttons there are game input typed ahead
    /// (docs/design/VTR_UX.md, "Countdown type-ahead"); Y stops practice (InputManager.setPracticing).
    private var countdown = 0
    private var countdownFraction = 0.0
    /// 3, 2, 1 over the paused picture before play resumes from a pause (resume()).
    private var resumeCountdown = ResumeCountdown()
    /// A modal UI (menu, dialog) is up: a practice run waits (hold, sweep, countdown too).
    var modalHold = false
    // VTR transport (docs/design/VTR_UX.md).
    /// Retry undo (10 s) and burst collapse: live play steps go through it.
    private let retry = RetryTracker()
    /// The running resume countdown starts an overwrite: "Retrying from here" under the numeral.
    private var resumeOverwrite = false
    private var countdownNoteShown: Bool { resumeOverwrite && countdown > 0 && resumeCountdown.active }
    private var canUndoShown = false
    private var rewindStartedPaused = true      // the current L2 hold began while paused
    private var rewindStoppedTick = false        // a tape rewind ended this tick (coach)
    private var lastTakeoverSeq: UInt64 = 0      // InputManager.takeoverSequence seen (Playback -> play)
    /// First-run coach lines (nil: off, e.g. scripted runs). Shown bits go to onCoach.
    private var coach: CoachTips?
    var onCoach: ((rnf_coach_tip, UInt32) -> Void)?
    // VTR effect (display only): while active, the shown picture is vtrBase through the effect.
    private let vtr = VTREffect()
    private var vtrEnabled = true
    private var vtrOn = false
    private var vtrBase = [UInt32](repeating: 0xFF00_0000, count: Int(RN_VIDEO_WIDTH * RN_VIDEO_HEIGHT))
    private var vtrOut = [UInt32](repeating: 0xFF00_0000, count: Int(RN_VIDEO_WIDTH * RN_VIDEO_HEIGHT))
    private var vtrBaseMeta = FrameMeta()
    // Photosensitive flash reduction (display only: filters the copy that is shown).
    private let flashFilter = FlashFilter(level: .standard)
    private var displayFrame = [UInt32](repeating: 0xFF00_0000, count: Int(RN_VIDEO_WIDTH * RN_VIDEO_HEIGHT))
    private var displayCodes = [UInt16](repeating: 0x0F, count: Int(RN_VIDEO_WIDTH * RN_VIDEO_HEIGHT))
    /// Another core's picture, rows packed (showPicture).
    private var picture: [UInt32] = []
    private var flashAltered = false        // last shown frame differs from the emulated one
    private var lastFlashTick: UInt64 = 0   // tick of the last altered frame
    private var flashActiveShown = false
    // CRT reception (no signal / power-on; display + audio output only, docs/CRT_PORT.md): which
    // reception each shown picture has, and the hiss mixed into the sound while it lasts.
    private let crtPower = CRTPowerTracker()
    private var crtPowerStep: (before: UInt64?, events: UInt8)?   // set by stepOnce for its picture
    private var crtLastFrame: UInt64?                             // frame of the last shown picture
    private var noSignalRepeats = 0                               // snow repeats since the last jump
    private var hissPCM: [Int16] = []
    /// The session's frame period (seconds; the NES rate without a session) and in host ticks.
    private var framePeriod = FramePacing.period
    private var period: UInt64 = HostClock.ticks(seconds: FramePacing.period)
    // Display-locked pacing (emulation thread).
    private var link: CAMetalDisplayLink?
    private var linkProxy: DisplayLinkProxy?
    private var linkTarget: DisplayTarget?
    private var linkActive = false
    private var lastLinkCallback: UInt64 = 0
    /// The emulation thread's phase and when it entered it (read by monitors on other threads).
    let probe = ThreadProbe()
    private var cadence = DisplayCadence()
    private var inputDeadline = InputDeadline()
    private let feedback = PresentFeedback()
    private var tickStart: UInt64 = 0           // stamped on frames (latency breakdown)
    private var lastSample: UInt64 = 0          // input sample of the last emulated frame
    private var lastStep: UInt64 = 0            // when a frame was last emulated (repeat presents)
    private var emulationRate = 1 / FramePacing.period
    private var pendingThumbnail: UInt64?       // captured after the frame is presented
    private var lastDrain: UInt64 = 0
    private var lastUpdateTarget = 0.0          // targetPresentationTimestamp of the last update handled
    private var presentPath = PresentPath()
    // Display watchdog (docs/FRAME_PACING.md): pictures published vs confirmed on screen.
    private var watchdog = DisplayWatchdog()
    private var watchedSeq: UInt64 = 0          // FrameBuffer sequence last seen published
    private var watchedConfirmed: UInt64 = 0    // DisplayHealth.confirmedSequence last seen
    private var linkStartedAt = 0.0             // host seconds the display link was (re)created
    private var linkCallbackSinceStart = false
    private var linkFirstCallback = 0.0         // host seconds of the current link's first callback
    private var lastInjectedStall = -100.0      // DisplayFaults.linkStall
    private var skippedUpdates = 0              // DisplayFaults.skipPresents
    private var lastInjectedRestart = 0.0       // DisplayFaults.linkRestart
    private var watchdogRestarted = false       // the current link was created by the watchdog
    private var runLoop: CFRunLoop?             // the emulation thread's (targetLock)
    /// Deadline hint for the frame burst (rn_frame_workgroup.h); -frameWorkgroup NO disables it.
    private var workgroup: OpaquePointer?
    static let useWorkgroup = UserDefaults.standard.flag("frameWorkgroup", default: true)
    /// -repeatPresents NO: present only new frames (every k-th refresh) instead of every refresh.
    static let repeatPresents = UserDefaults.standard.flag("repeatPresents", default: true)
    // Experiment knobs (docs/FRAME_PACING.md): -backlogDrain NO, -latchFeedback NO, -inputLeadMs <ms> (fixed lead).
    static let backlogDrain = UserDefaults.standard.flag("backlogDrain", default: true)
    /// -latchFeedback NO: dropped / late presents on the direct path do not raise the input lead.
    static let latchFeedback = UserDefaults.standard.flag("latchFeedback", default: true)
    static let fixedLead: Double? = UserDefaults.standard.object(forKey: "inputLeadMs") != nil
        ? UserDefaults.standard.double(forKey: "inputLeadMs") / 1000 : nil
    // Requested viewport (any thread -> emulation thread).
    private let targetLock = NSLock()
    private var requestedTarget: DisplayTarget?
    private var targetChanged = false


    init(input: InputManager) {
        self.input = input
    }

    func start() {
        audio.start()
        let t = Thread { [weak self] in self?.threadMain() }
        t.name = "ReplayNES.emulation"
        t.qualityOfService = .userInteractive
        t.stackSize = 4 << 20
        thread = t
        t.start()
    }

    // MARK: command queue

    /// Runs `block` on the emulation thread at the start of the next tick (<= 1 frame).
    func perform(_ block: @escaping (EmulationController) -> Void) {
        cmdLock.lock(); commands.append(block); cmdLock.unlock()
    }

    /// Runs `block` on the emulation thread, then `completion` with its result on the main queue:
    /// the non-blocking form of sync() for UI code (the main thread never waits on the emulation
    /// thread, so there is no hang or priority inversion while a save runs).
    func perform<T>(_ block: @escaping (EmulationController) -> T, completion: @escaping (T) -> Void) {
        perform { emu in
            let out = block(emu)
            DispatchQueue.main.async { completion(out) }
        }
    }

    /// Runs `block` on the emulation thread and waits (main thread use only; emulation thread
    /// never waits on main, so this cannot deadlock).
    func sync<T>(timeout: Double = 30, _ block: @escaping (EmulationController) -> T) -> T? {
        let sem = DispatchSemaphore(value: 0)
        var out: T?
        perform { emu in out = block(emu); sem.signal() }
        return sem.wait(timeout: .now() + timeout) == .success ? out : nil
    }

    /// Stops the emulation thread and releases the session (closing its files) on that thread
    /// before returning, so quitting - including Sparkle's install-and-relaunch - never races
    /// with an in-flight frame or autosave.
    func shutdown() {
        _ = sync(timeout: 10) { emu in
            emu.running = false
            emu.session = nil
        }
    }

    private func onMain(_ f: @escaping () -> Void) { DispatchQueue.main.async(execute: f) }

    func reportError(_ title: String, _ error: Error) {
        let msg = (error as? LocalizedError)?.errorDescription ?? "\(error)"
        onMain { [weak self] in self?.onError?(title, msg) }
    }

    func notice(_ text: String) { onMain { [weak self] in self?.onNotice?(text) } }

    // MARK: session lifecycle (emulation thread)

    /// Bindings a frontend adds for another core's layout (iOS: the touch controls), from its game actions.
    var layoutExtraBindings: ((Set<String>) -> [(input: String, action: String)])?
    /// The session's input is the NES pads (rn_step with p1 / p2); otherwise whole records of its layout.
    private var nesLayout = true
    private var fireButtons = 2

    /// One frame's game input: the NES pads' bytes, or another layout's whole record (byte 2: events).
    private struct GameInput {
        var p1: UInt8 = 0, p2: UInt8 = 0
        var record = rn_input_record()
        var nes = true
        /// Any game button held (the events byte aside).
        var any: Bool {
            if nes { return p1 | p2 != 0 }
            return withUnsafeBytes(of: record.bytes) { b in b.enumerated().contains { $0.offset != 2 && $0.element != 0 } }
        }
    }

    private func sampleGame(_ clock: UInt64) -> GameInput {
        var g = GameInput(nes: nesLayout)
        input.beginMouseFrame()
        if nesLayout { rn_input_sample_game(input.handle, clock, &g.p1, &g.p2) } else { rn_input_sample_record(input.handle, clock, &g.record) }
        return g
    }

    func install(_ s: EngineSession?) {
        session = s
        // The game input of the session's layout (the Linux app's EmulationController::install).
        var layout: String?
        if let s, let p = rn_session_input_layout_json(s.handle) { layout = String(cString: p); rn_string_free(p) }
        input.useLayout(layout, extra: layoutExtraBindings)
        nesLayout = !input.layoutActive
        fireButtons = nesLayout ? 2 : input.fireButtons
        // The game's frame rate and audio (docs/plans/2026-10-24-media-frontend.md): pacing, the
        // display cadence and the audio stream follow the core (the NES values without a session).
        if let s {
            var m = s.media
            framePeriod = rnf_frame_period_for_media(&m)
            let rate = Double(rn_session_samples_before(s.handle, m.fps_num)) / Double(max(1, m.fps_den))
            audio.configure(channels: s.audioChannels, sampleRate: rate, frameRate: 1 / framePeriod)
        } else {
            framePeriod = FramePacing.period
        }
        period = HostClock.ticks(seconds: framePeriod)
        emulationRate = 1 / framePeriod
        cadence = DisplayCadence(framePeriod: framePeriod)
        // A fresh recording (empty take, frame 0) has nothing to review: run immediately so the
        // game boots. Opened projects with recorded input stay paused at their cursor.
        if let s, s.takeLength == 0, s.frame == 0, (s.mode == RN_MODE_RECORD || s.mode == RN_MODE_LIVE) {
            paused = false
        } else {
            paused = true
        }
        slow = .normal
        advanceRemaining = 0
        scrubTarget = nil
        pendingEvents = 0
        endOfTake = false
        lastPressSeq = input.pressSequence
        pauseHintShown = false
        audio.setMuted(true)
        lastAutosave = HostClock.now()
        lastFullSave = 0
        autosaveFailed = false
        structureDirty = true
        statusDirty = true
        resetFlashFilter()
        ff = FastForwardSession()
        ffBlocked = false
        stepRepeater.reset()
        practiceSlot = nil
        practiceLength = 0
        practiceLoop.reset()
        reel.release()
        resumeCountdown.cancel()   // a fresh recording runs at once
        resumeOverwrite = false
        retry.reset()
        canUndoShown = false
        lastTakeoverSeq = input.takeoverSequence
        countdown = 0
        vtr.reset()
        vtrOn = false
        thumbnails.reset(take: s?.activeTake ?? 0)
        crtPower.reset()
        crtPowerStep = nil
        crtLastFrame = nil
        if let s, s.mode == RN_MODE_PRACTICE { try? s.setMode(RN_MODE_RECORD) } // never persisted; defensive
        if let s, let v = s.video { show(v, meta: FrameMeta(frame: s.frame)) } else { frames.clear() }
        publishStatus(force: true)
    }

    func markStructureDirty() { structureDirty = true; statusDirty = true }

    /// Shows the session's current frame. `continuous` = it directly follows the previously shown
    /// frame (playback, rewind steps); otherwise it is a jump and the flash filter is reset first so
    /// unrelated pictures are never blended.
    func publishVideo(continuous: Bool = false) {
        guard let s = session, let v = s.video else { return }
        if !continuous { resetFlashFilter() }
        show(v, meta: FrameMeta(frame: s.frame, emulatedTime: HostClock.now()))
        statusDirty = true
    }

    // MARK: flash reduction (emulation thread)

    func setVTREffect(_ on: Bool) {
        vtrEnabled = on
        vtr.configure(enabled: on, level: flashFilter.level)
    }

    func setPracticeCountdown(_ on: Bool) { practiceLoop.countdownEnabled = on }

    /// The resume countdown setting (independent of the practice countdown).
    func setResumeCountdown(_ on: Bool) { resumeCountdown.enabled = on }

    func setFlashLevel(_ l: FlashLevel) {
        guard l != flashFilter.level else { return }
        flashFilter.setLevel(l)
        vtr.configure(enabled: vtrEnabled, level: l)
        flashAltered = false
        if l == .off { publishVideo() } // show the unfiltered picture right away
    }

    func resetFlashFilter() {
        flashFilter.reset()
        flashAltered = false
    }

    /// Hands a frame to the display, through the flash filter unless it is off. The session's own
    /// buffer is only read; the filtered copy is what the viewport (and snapshots) show.
    private func show(_ v: UnsafePointer<UInt32>, meta: FrameMeta) {
        // Another core's picture (any size, rotation, pixel aspect): shown as it is. The flash filter,
        // the VTR effect and the CRT model are for the NES picture (as in the Linux app).
        if let s = session, v == s.video, let f = s.videoFrame {
            let g = s.pictureGeometry
            if !g.isNESPicture { showPicture(f, geometry: g, meta: meta); return }
        }
        // Raw PPU codes of the same picture for the CRT signal path (display only).
        var meta = meta
        meta.tickStart = tickStart
        meta.countdown = countdown
        meta.countdownFraction = countdownFraction
        meta.countdownNote = countdownNoteShown
        // CRT reception: a stepped picture continues / starts the power-on, a repeat of the shown
        // frame keeps it (animated snow), anything else is a jump (frame 0 = no signal).
        if let st = crtPowerStep {
            meta.reception = crtPower.step(from: st.before, to: meta.frame, events: st.events)
        } else if meta.frame == crtLastFrame || session?.mode == RN_MODE_PRACTICE {
            meta.reception = crtPower.tick()
        } else {
            meta.reception = crtPower.show(meta.frame)
            noSignalRepeats = 0
        }
        crtPowerStep = nil
        crtLastFrame = meta.frame
        meta.receptionCounter = crtPower.counter
        meta.receptionFlashReduced = flashFilter.level != .off
        // Only the session's own frame has PPU codes (not a reel picture of the sweep).
        let signal = v == session?.video ? session?.videoIndices : nil
        if let signal { meta.hasCodes = true; meta.burstPhase = signal.burst_phase; meta.signalFrame = signal.frame }
        if flashFilter.level == .off {
            frames.publish(v, meta: meta, codes: signal?.codes)
            if vtrOn { keepVTRBase(v, meta) }
            return
        }
        // The PPU codes go through the filter too, so a reduced picture keeps the CRT's RF path (no
        // switch to the RGB input and back while flashes are reduced).
        var altered = false, codesOk = false
        if let c = signal?.codes {
            (altered, codesOk) = displayFrame.withUnsafeMutableBufferPointer { px in
                displayCodes.withUnsafeMutableBufferPointer { flashFilter.process(v, into: px.baseAddress!, codes: c, codesOut: $0.baseAddress!) }
            }
        } else {
            altered = displayFrame.withUnsafeMutableBufferPointer { flashFilter.process(v, into: $0.baseAddress!) }
        }
        flashAltered = altered
        if altered { lastFlashTick = tickCount }
        meta.flashFiltered = altered
        meta.flashAltered = altered && !codesOk
        if codesOk {
            displayFrame.withUnsafeBufferPointer { px in
                displayCodes.withUnsafeBufferPointer { frames.publish(px.baseAddress!, meta: meta, codes: $0.baseAddress!) }
            }
        } else {
            displayFrame.withUnsafeBufferPointer { frames.publish($0.baseAddress!, meta: meta, codes: signal?.codes) }
        }
        if vtrOn { displayFrame.withUnsafeBufferPointer { keepVTRBase($0.baseAddress!, meta) } }
    }

    /// A picture that is not the NES picture: its rows packed and published with its geometry.
    private func showPicture(_ f: rn_video_frame_info, geometry g: PictureGeometry, meta: FrameMeta) {
        var meta = meta
        meta.tickStart = tickStart
        meta.countdown = countdown
        meta.countdownFraction = countdownFraction
        meta.countdownNote = countdownNoteShown
        meta.geometry = g
        meta.hasCodes = false
        crtPowerStep = nil
        crtLastFrame = meta.frame
        let w = g.width, h = g.height, stride = Int(f.stride)
        if picture.count < w * h { picture = [UInt32](repeating: 0xFF00_0000, count: w * h) }
        guard let src = f.pixels else { return }
        picture.withUnsafeMutableBufferPointer { out in
            if stride == w {
                out.baseAddress!.update(from: src, count: w * h)
            } else {
                for y in 0..<h { (out.baseAddress! + y * w).update(from: src + y * stride, count: w) }
            }
            frames.publish(out.baseAddress!, meta: meta)
        }
    }

    /// Seek helper used by commands: pauses, mutes, refreshes the picture.
    func seekCommand(_ f: UInt64) {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if s.mode == RN_MODE_PRACTICE {
            // The take cursor is frozen while practicing: "Go to Start" means back to A.
            if f == 0, let slot = practiceSlot { startPractice(slot) } else { notice(Self.practiceBlockedText) }
            return
        }
        if ff.active { endFastForward(s) }
        do {
            try s.seek(min(f, s.takeLength))
            endOfTake = false
        } catch { reportError(String(localized: "Couldn’t move"), error) }
        paused = true
        audio.setMuted(true)
        publishVideo()
        captureThumbnail(s, frame: s.frame)
    }

    // MARK: thread loop

    private var emulationThread: pthread_t?
    fileprivate var isEmulationThread: Bool { emulationThread.map { pthread_equal($0, pthread_self()) != 0 } ?? false }

    private func threadMain() {
        emulationThread = pthread_self()
        targetLock.lock(); runLoop = CFRunLoopGetCurrent(); targetLock.unlock()
        // Real-time (time-constraint) thread, woken every display refresh (8.3 ms at 120 Hz); a frame needs ~1 ms of CPU.
        HostClock.makeCurrentThreadRealtime(period: FramePacing.period / 2, computation: 0.003, constraint: 0.007)
        if Self.useWorkgroup { workgroup = rn_frame_workgroup_join_new("ReplayNES.frame") }
        defer { rn_frame_workgroup_leave_free(workgroup); workgroup = nil }
        nextDeadline = HostClock.now()
        while running {
            probe.mark("loop")
            syncDisplayTarget()
            if link != nil && linkActive {
                // Display callbacks (displayRefresh) run the frames.
                _ = CFRunLoopRunInMode(.defaultMode, 0.05, true)
                if HostClock.seconds(HostClock.now() &- lastLinkCallback) > 0.1 {
                    // Window hidden / occluded / minimised: keep emulating on the host clock.
                    linkActive = false
                    nextDeadline = HostClock.now()
                }
            } else {
                if link != nil {
                    // Wait for the host tick in the run loop: a display link callback (a new link
                    // starting, a stalled one resuming) takes over as soon as it comes.
                    let now = HostClock.now()
                    let wait = nextDeadline > now ? HostClock.seconds(nextDeadline - now) : 0
                    _ = CFRunLoopRunInMode(.defaultMode, wait, true)
                    if linkActive { continue }
                }
                hostTick()
            }
        }
        link?.invalidate()
        link = nil
        // Thread exit: release the session on its own thread.
        session = nil
    }

    /// One frame on the host clock at the NTSC rate (no visible viewport: window hidden, occluded
    /// or minimised; nothing is presented then).
    private func hostTick() {
        let now = HostClock.now()
        if now < nextDeadline { mach_wait_until(nextDeadline) }
        let woke = HostClock.now()
        latency.recordTickWake(lateTicks: woke > nextDeadline ? woke - nextDeadline : 0)
        tickStart = woke
        emulationRate = 1 / framePeriod
        probe.mark("host tick")
        runCommands()
        rn_frame_workgroup_start(workgroup, HostClock.now(), nextDeadline &+ period / 2)
        let s = tickFrame()
        rn_frame_workgroup_finish(workgroup)
        let after = HostClock.now()
        afterTick(s, slack: nextDeadline &+ period > after ? HostClock.seconds(nextDeadline &+ period - after) : 0)
        nextDeadline &+= period
        checkDisplay()
        let end = HostClock.now()
        if end > nextDeadline &+ period * 6 {
            // Stalled (app nap, debugger, heavy seek): resync. Never "catch up" by stepping
            // extra frames for wall-clock reasons.
            latency.recordLateTick()
            nextDeadline = end
        }
    }

    // MARK: display link (emulation thread)

    /// Main thread (GameLayerView): the viewport to present to.
    func setDisplayTarget(_ t: DisplayTarget) {
        targetLock.lock(); requestedTarget = t; targetChanged = true; targetLock.unlock()
    }

    func clearDisplayTarget(_ t: DisplayTarget) {
        targetLock.lock()
        if requestedTarget === t { requestedTarget = nil; targetChanged = true }
        targetLock.unlock()
    }

    private func syncDisplayTarget() {
        targetLock.lock()
        let changed = targetChanged
        let t = requestedTarget
        targetChanged = false
        targetLock.unlock()
        guard changed, t !== linkTarget else { return }
        startLink(t)
    }

    /// (Re)creates the display link for `t` (nil: none).
    private func startLink(_ t: DisplayTarget?) {
        stopLink()
        linkTarget = t
        linkStartedAt = HostClock.seconds(HostClock.now())
        watchdog.reset()
        watchdogRestarted = false
        guard let t else { return }
        let l = CAMetalDisplayLink(metalLayer: t.layer)
        let proxy = DisplayLinkProxy(owner: self)
        l.delegate = proxy
        // As many refreshes as the display offers (120 Hz ProMotion): a frame is emulated on
        // every k-th one (DisplayCadence) and the picture re-presented on the others.
        let maxFPS = Float(max(60, t.maxFPS))
        l.preferredFrameRateRange = CAFrameRateRange(minimum: maxFPS, maximum: maxFPS, preferred: maxFPS)
        l.preferredFrameLatency = 1
        l.add(to: .current, forMode: .default)
        link = l
        linkProxy = proxy
        lastUpdateTarget = 0
        presentPath.reset()
        cadence = DisplayCadence(framePeriod: framePeriod)
        nextDeadline = HostClock.now()
    }

    /// Main thread: a display link update delivered there (DisplayLinkProxy) runs on the
    /// emulation thread's run loop instead, unless the link was replaced meanwhile.
    fileprivate func forwardDisplayUpdate(_ update: CAMetalDisplayLink.Update, from link: CAMetalDisplayLink) {
        targetLock.lock(); let rl = runLoop; targetLock.unlock()
        guard let rl else { return }
        CFRunLoopPerformBlock(rl, CFRunLoopMode.defaultMode.rawValue) { [weak self] in
            guard let self, self.link === link else { return }
            autoreleasepool { self.displayRefresh(update) }
        }
        CFRunLoopWakeUp(rl)
    }

    /// CAMetalDisplayLink callback (emulation thread run loop): one display refresh.
    fileprivate func displayRefresh(_ update: CAMetalDisplayLink.Update) {
        // Fault injection (linkStall): every 10 s the display link stops calling back for 0.6 s
        // (paused, then resumed: a link starved of drawables for a moment).
        if DisplayFaults.shared.on(.linkStall) {
            let t = HostClock.seconds(HostClock.now())
            if DisplayFaults.window(t, period: 10, length: 1.5), t - lastInjectedStall > 5, let l = link {
                lastInjectedStall = t
                l.isPaused = true
                DisplayLog.write("fault injection: display link paused for 0.6 s")
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { [weak self] in self?.perform { _ in l.isPaused = false } }
                return
            }
        }
        // A forwarded update can arrive after a later one: never present out of order.
        guard update.targetPresentationTimestamp > lastUpdateTarget else { return }
        lastUpdateTarget = update.targetPresentationTimestamp
        let cb = HostClock.now()
        probe.mark("display refresh")
        lastLinkCallback = cb
        linkActive = true
        if !linkCallbackSinceStart {
            linkFirstCallback = HostClock.seconds(cb)
            if watchdogRestarted {
                DisplayLog.write(String(format: "display: restarted display link calls back after %.0f ms", (linkFirstCallback - linkStartedAt) * 1000))
            }
        }
        linkCallbackSinceStart = true
        guard let target = linkTarget else { return }
        // Fault injection (skipPresents): callbacks arrive but their drawables are not presented.
        if DisplayFaults.shared.on(.skipPresents), DisplayFaults.window(HostClock.seconds(cb), period: 10, length: 1.5) {
            skippedUpdates += 1
            if skippedUpdates % 30 == 1 { DisplayLog.write("fault injection: update not presented (\(skippedUpdates))") }
            checkDisplay()
            return
        }
        let present = update.targetPresentationTimestamp
        let newFrame = cadence.refresh(presentation: present)
        let refresh = cadence.refresh > 0 ? cadence.refresh : 1.0 / 120
        let fb = feedback, lat = latency
        for _ in 0..<fb.takeMisses() { inputDeadline.observeMiss() }
        // Direct to the display (presentDelay = 1 refresh) a new frame whose present is dropped or
        // late missed the window server's latch: under load (other apps keeping the window server
        // busy) the latch comes earlier, so these raise the input lead like late commits do
        // (measured under such load: drops 225 -> 52 -> 25 per 25 s with a lead of 2.5 -> 4 -> 6
        // ms). Composited, drops do not depend on the lead; a picture built ahead (BuildAhead) is
        // committed a refresh early anyway.
        presentPath.observe(presentDelay: present - update.targetTimestamp)
        let direct = presentPath.isDirect(refresh: refresh)
        let latchFeedback = Self.latchFeedback && direct && !target.renderer.pipelined
        let onRepeat: (UInt64, Double) -> Void = { frame, t in
            // A whole refresh late = behind (a ProMotion panel in full screen may run its refreshes
            // a fraction of a refresh off the display link's timestamps; that is not).
            fb.presented(late: t > present + refresh * 0.75)
            lat.recordRepeatPresented(frame: frame, target: present, presentedSeconds: t)
        }
        // The first present of a new frame's picture (this refresh, or the next one when the
        // picture is built a refresh ahead: GameRenderer.pipelined).
        let onNew: (FrameMeta, UInt64, Double, GPUSpan) -> Void = { meta, commit, t, gpu in
            // Dropped (never shown; a later present showed the picture a refresh late).
            if t <= 0 {
                lat.recordDropped()
                if latchFeedback { fb.newFrameMissed() }
                return
            }
            let late = lat.recordPresent(meta: meta, commit: commit, presentedSeconds: t, gpu: gpu.times)
            if late && latchFeedback { fb.newFrameMissed() }
            fb.presented(late: late)
        }
        // Presents all a refresh behind (BacklogDrain): skipping one present that would only
        // repeat the current picture drains the extra drawable.
        let drain = BacklogDrain.policy(variableRefresh: target.variableRefresh, direct: direct)
        let drainNow = Self.backlogDrain && lastStep != 0 && HostClock.seconds(cb &- lastStep) < 0.5
            && !target.renderer.hasPendingPicture && (!newFrame || target.renderer.pipelined)
            && HostClock.seconds(cb &- lastDrain) > drain.minInterval && fb.takeSteadyBacklog(drain.lateRun)
        if drainNow {
            lastDrain = cb
            latency.recordBacklogDrain()
        }
        guard newFrame else {
            defer { checkDisplay() }
            let playing = Self.repeatPresents && lastStep != 0 && HostClock.seconds(cb &- lastStep) < 0.5
            if drainNow { return }
            probe.mark("present (repeat)")
            if target.renderer.present(drawable: update.drawable, targetPresentation: present,
                                       presentDelay: present - update.targetTimestamp, newFrame: false,
                                       repeatPicture: playing, onPresented: onNew, onRepeatPresented: onRepeat) != nil,
               playing {
                latency.recordRepeat()
            }
            return
        }
        // Commands (seeks, take switches, ...) run before the wait: their cost is absorbed there.
        probe.mark("commands")
        runCommands()
        let lead = Self.fixedLead ?? inputDeadline.lead
        probe.mark("input wait")
        HostClock.wait(untilSeconds: update.targetTimestamp - lead)
        probe.mark("emulate")
        rn_frame_workgroup_start(workgroup, HostClock.now(), HostClock.ticks(seconds: update.targetTimestamp))
        tickStart = cb
        emulationRate = cadence.emulationRate
        let stepsBefore = lastStep
        let s = tickFrame()
        let stepped = lastStep != stepsBefore
        let playing = Self.repeatPresents && lastStep != 0 && HostClock.seconds(HostClock.now() &- lastStep) < 0.5
        probe.mark("present")
        let commit = target.renderer.present(
            drawable: update.drawable, targetPresentation: present, presentDelay: present - update.targetTimestamp,
            newFrame: true, repeatPicture: playing,
            skipRepeat: drainNow, onPresented: onNew, onRepeatPresented: onRepeat)
        rn_frame_workgroup_finish(workgroup)
        // Committed (nearly) past the deadline: sample earlier from now on. (Presentation
        // lateness counts only through latchFeedback above: a queue backlog, a busy compositor or
        // variable refresh also delay frames that were committed in time.)
        if let commit, commit > HostClock.ticks(seconds: update.targetTimestamp - InputDeadline.lateCommit) {
            inputDeadline.observeMiss()
        }
        if stepped, let commit, commit > lastSample {
            // CPU work from the sample to the commit; the GPU part (a few µs for the plain picture,
            // more with the CRT model) is covered by the margin and the miss feedback (Metal's
            // GPU start/end times include waiting for the drawable, so they are not added).
            inputDeadline.observeWork(HostClock.seconds(commit - lastSample))
        }
        latency.recordCadence(pacing: cadence.refreshesPerFrame.map { "display link \(Int((1 / refresh).rounded())) Hz / \($0)" } ?? "display link \(Int((1 / refresh).rounded())) Hz (free)",
                              refresh: refresh, expectedInterval: cadence.expectedFrameInterval, inputLead: inputDeadline.lead)
        let now = HostClock.seconds(HostClock.now())
        probe.mark("housekeeping")
        afterTick(s, slack: update.targetTimestamp + cadence.expectedFrameInterval - inputDeadline.lead - now)
        checkDisplay()
    }

    // MARK: display watchdog (emulation thread)

    /// Feeds the watchdog (new pictures published / confirmed on screen) and runs its recovery:
    /// RECOVER = the renderer drops its in-flight state (fresh command queue, CRT output and
    /// temporal state discarded, plain picture for one present) - plus a new display link when its
    /// callbacks stopped; RESTART = the CRT renderer is rebuilt from scratch and the display link
    /// recreated. Each action is logged with what the display path was doing.
    private func checkDisplay() {
        let now = HostClock.seconds(HostClock.now())
        // Fault injection (linkRestart): the display link is recreated every 2 s.
        if DisplayFaults.shared.on(.linkRestart), linkTarget != nil, now - lastInjectedRestart > 2 {
            lastInjectedRestart = now
            DisplayLog.write("fault injection: display link recreated")
            restartLink()
            return
        }
        let seq = frames.sequence
        if seq != watchedSeq { watchedSeq = seq; watchdog.emulated(at: now) }
        // Nothing is expected on screen while the viewport is hidden, nor in the first second of a new
        // display link (a window appearing; a new link may take a few hundred ms to settle) - longer
        // until it first called back (a link that never starts counts after 2 s).
        // After a watchdog restart the escalation (and its back-off) carries on once the new link runs.
        let sinceStart = now - linkStartedAt
        // A link the watchdog restarted gets a moment from its first callback to show a picture.
        let starting = sinceStart < 1 || (!linkCallbackSinceStart && sinceStart < 2)
            || (watchdogRestarted && linkCallbackSinceStart && now - linkFirstCallback < 2 * DisplayWatchdog.stall)
        guard let target = linkTarget, target.visible else { watchdog.reset(); return }
        if starting { if !watchdogRestarted { watchdog.reset() }; return }
        let health = target.renderer.health.snapshot
        if health.confirmedSequence != watchedConfirmed {
            watchedConfirmed = health.confirmedSequence
            watchdog.presented(at: health.confirmedAt)
        }
        let action = watchdog.check(at: now)
        guard action != .none else { return }
        let linkAge = lastLinkCallback == 0 ? -1 : HostClock.seconds(HostClock.now() &- lastLinkCallback)
        let linkStalled = !linkActive || linkAge > DisplayWatchdog.stall
        var why = String(format: "no new picture on screen for %.0f ms while emulating; display link %@ (last callback %.0f ms ago)",
                         watchdog.waiting(at: now) * 1000, linkStalled ? "stalled" : "running", linkAge * 1000)
        why += "; last shown frame #\(health.confirmedFrame) (seq \(health.confirmedSequence), latest seq \(seq))"
        if health.gpuErrors > 0 {
            why += String(format: "; GPU errors %d (CRT builds %d), last %.0f ms ago: %@", health.gpuErrors, health.buildErrors,
                          (now - health.lastErrorAt) * 1000, health.lastError)
        }
        why += "; " + target.renderer.stateDescription
        // No callbacks: the display link is what stopped (the renderer is not touched); callbacks
        // but nothing new on screen: the renderer first, then the renderer rebuilt + a new link.
        let what: String
        switch (action, linkStalled) {
        case (.fallback, _):
            // Still nothing after a rebuilt renderer and a new link: the plain picture for a while
            // (GameRenderer.fallBack), then the CRT model is built again and retried.
            let hold = watchdog.fallbackLeft(at: now)
            what = String(format: "plain picture for %.0f s (CRT model off), rebuild renderer%@", hold, linkStalled ? ", restart display link" : "")
            target.renderer.recover(rebuild: true)
            target.renderer.fallBack(until: now + hold)
            if linkStalled { restartLink() }
        case (.recover, true): what = "restart display link"; restartLink()
        case (.recover, false): what = "recover renderer"; target.renderer.recover(rebuild: false)
        case (_, true): what = "restart display link, recover renderer"; target.renderer.recover(rebuild: false); restartLink()
        default: what = "rebuild renderer, restart display link"; target.renderer.recover(rebuild: true); restartLink()
        }
        DisplayLog.write("display watchdog: \(what) (action \(watchdog.actions)) - \(why)")
        latency.recordWatchdog(gpuErrors: health.gpuErrors)
    }

    /// Stops the display link (paused before it is invalidated).
    private func stopLink() {
        link?.isPaused = true
        link?.invalidate()
        link = nil
        linkActive = false
        linkCallbackSinceStart = false
    }

    private func restartLink() {
        let t = linkTarget
        let wd = watchdog
        startLink(t)
        watchdog = wd   // keep the escalation state across the new link
        watchdogRestarted = true
        nextDeadline = HostClock.now()
    }

    private func runCommands() {
        cmdLock.lock()
        let cmds = commands
        commands.removeAll(keepingCapacity: true)
        cmdLock.unlock()
        for c in cmds { c(self) }
    }

    /// The frame-critical part of a tick: hotkeys, input sample, emulation, publish. Returns the
    /// session when the housekeeping (autosave) may run afterwards.
    private func tickFrame() -> (EngineSession?, autosave: Bool) {
        let r = tickFrameCore()
        ForegroundPlay.playing = session != nil && !paused
        if paused && countdown != 0, let s = session {
            // Paused in the countdown (the seek bar, the menu): the numeral goes; practice's comes back
            // on resume (the resume countdown starts over).
            countdown = 0
            if let v = s.video { show(v, meta: FrameMeta(frame: s.frame)) }
            statusDirty = true
        }
        if let s = session {
            tickVTR()
            tickTapeUX(s)
        }
        return r
    }

    /// The Undo chip's window and the first-run coach lines (cheap: a few comparisons a tick).
    private func tickTapeUX(_ s: EngineSession) {
        let now = HostClock.seconds(HostClock.now())
        let mode = s.mode
        let cu = retry.canUndo(now: now, activeTake: s.activeTake, mode: mode)
        if cu != canUndoShown { canUndoShown = cu; statusDirty = true }
        defer { rewindStoppedTick = false }
        guard let c = coach else { return }
        let len = s.takeLength
        let playing = !paused && !modalHold && countdown == 0 && !rewinding && !fastForward && mode != RN_MODE_REPLAY && mode != RN_MODE_LIVE
        let atEnd = paused && mode != RN_MODE_PRACTICE && len > 0 && s.frame >= len && !rewinding
        let tip = c.tick(now: now, playing: playing, rewindStopped: rewindStoppedTick, pausedAtEnd: atEnd, takeLength: len)
        if tip != RNF_COACH_NONE {
            let bits = c.shown
            onMain { [weak self] in self?.onCoach?(tip, bits) }
        }
    }

    private func tickFrameCore() -> (EngineSession?, autosave: Bool) {
        tickCount &+= 1
        guard let s = session else { return (nil, false) }

        // Read the press counter before polling hotkeys so a hotkey press is never mistaken
        // for a game-button press below.
        let pressSeq = input.pressSequence
        var edges: UInt32 = 0, held: UInt32 = 0
        rn_input_poll_hotkeys(input.handle, &edges, &held)
        let wasPaused = paused
        if edges != 0 { handleHotkeys(edges, s) }
        // Playback (docs/design/VTR_UX.md): a game button pressed while watching (playing or paused
        // on the seek bar; not behind a menu / dialog, not while winding the tape) plays from here.
        let takeover = input.takeoverSequence
        if takeover != lastTakeoverSeq {
            lastTakeoverSeq = takeover
            let winding = uiRewindHeld || uiFastForwardHeld || held & UInt32(RN_HK_REWIND | RN_HK_FAST_FORWARD) != 0
            if s.mode == RN_MODE_REPLAY && !ff.active && !modalHold && !winding {
                if sampleGame(s.frame).any { playFromHere(s) }
            }
        }
        if pressSeq != lastPressSeq {
            lastPressSeq = pressSeq
            // Game input is not emulated while paused; say so once instead of silently ignoring it.
            if wasPaused && paused && edges == 0 && held == 0 && advanceRemaining == 0 && !pauseHintShown && !uiRewindHeld {
                pauseHintShown = true
                notice(String(localized: "Paused. Press Space, or the back button on the controller, to resume"))
            }
        }

        let practicing = s.mode == RN_MODE_PRACTICE
        let rewindHeld = s.mode != RN_MODE_LIVE && (uiRewindHeld || held & UInt32(RN_HK_REWIND) != 0)
        let ffHeld = s.mode != RN_MODE_LIVE && (uiFastForwardHeld || held & UInt32(RN_HK_FAST_FORWARD) != 0)
        // Rewind / fast-forward held during the resume countdown: back to paused (they then act as
        // when paused; releasing them never starts a countdown).
        // A retry interrupted by another rewind counts as play (its release counts down again).
        let interruptedCountdown = resumeCountdown.active && (rewindHeld || ffHeld)
        if interruptedCountdown { paused = true }
        var wantRewind = rewindHeld
        if practicing {
            // L2 + R2 together: back to A at once (the return of B). Only while playing: paused (the
            // seek bar, the menu, a dialog) the chord latches but does nothing. L2 does not rewind
            // the run while the chord is held or during the return.
            let sh = practiceLoop.shoulders(now: HostClock.seconds(HostClock.now()), hasA: practiceSlot != nil && !paused && !modalHold,
                                            rewindHeld: rewindHeld, ffHeld: ffHeld)
            if sh.fired {
                if rewinding { rewinding = false; rewindTicks = 0 }
                practiceRewindStarted = false
                if slow == .normal { AudioFade.tail(from: s.audio(), channels: s.audioChannels).withUnsafeBufferPointer { audio.push($0, frameRate: emulationRate) } }
                statusDirty = true
            }
            wantRewind = sh.rewind
        }
        let wantFF = !wantRewind && !practicing && ffHeld
        if wantRewind != rewinding || wantFF != fastForward { statusDirty = true }
        if wantFF && !fastForward { beginFastForward(s) }
        if !wantFF && fastForward { endFastForward(s, release: true) }
        fastForward = wantFF

        if wantRewind {
            if !rewinding {
                resetFlashFilter() // rewind start: a new continuous (backwards) sequence
                rewindStartedPaused = paused && !interruptedCountdown
            }
            rewinding = true
            if practicing { practiceLoop.interrupt() }
            audio.setMuted(true)
            rewindTicks += 1
            let n = UInt64(rnf_hold_speed(Int32(rewindTicks)))   // the same curve as fast-forward
            // Practice: rewinds the practice run only (the engine stops at A); take: clamps at 0.
            if practicing ? s.practiceStatus.rewindAvailable > 0 : s.frame > 0 {
                do {
                    try s.rewind(n)
                    endOfTake = false
                    if practicing { reel.truncate(after: s.practiceFrame) }
                    publishVideo(continuous: true)
                } catch { reportError(String(localized: "Rewind failed"), error); uiRewindHeld = false }
            }
            return (s, false)
        }
        if rewinding {
            rewinding = false
            rewindTicks = 0
            if !practicing { rewindStoppedTick = true }
            if pauseAfterRewind {
                paused = true
            } else if !rewindStartedPaused && !practicing {
                // A rewind during play: the resume countdown (with "Retrying from here" before the
                // end of the tape), then play. A hold started while paused ends paused.
                paused = true
                resume()
            }
        }

        if let t = scrubTarget {
            scrubTarget = nil
            if !practicing { seekCommand(t) }
            return (s, false)
        }

        let resumeCounting = !paused && tickResumeCountdown(s)
        if paused {
            let d = stepRepeater.tick()
            if d != 0 { stepFrame(d, s) }
        }

        if resumeCounting {
            // 3, 2, 1 over the paused picture (tickResumeCountdown): nothing is emulated.
        } else if fastForward {
            tickFastForward(s)
        } else if practicing && !paused && modalHold {
            audio.setMuted(true)   // waits for the dialog (the loop does not count the time)
        } else if practicing && !paused {
            tickPractice(s)
        } else {
            var steps = 0
            var audible = false
            if paused {
                // Frame-advance users press buttons while paused on purpose: no hint for them.
                if advanceRemaining > 0 { steps = 1; advanceRemaining -= 1; statusDirty = true; pauseHintShown = true }
            } else {
                if tickCount % UInt64(slow.rawValue) == 0 { steps = 1 }
                audible = slow == .normal
            }
            audio.setMuted(!audible)
            var stepped = 0
            for _ in 0..<steps {
                // Paused steps are navigation: inside the take they replay it (never a new take).
                if !stepOnce(s, audible: audible, frameStep: paused) { break }
                stepped += 1
            }
            // A frame held back by the flash filter while nothing new is emulated (pause, slow
            // motion) is re-filtered every tick, so the picture settles on the real frame within the
            // filter's 1-second budget instead of staying blended.
            if stepped == 0 && flashAltered && !rewinding { publishVideo(continuous: true) }
            if stepped == 0 && !rewinding { tickNoSignal(s) }
        }
        let active = flashFilter.level != .off && tickCount &- lastFlashTick < 45 && lastFlashTick != 0
        if active != flashActiveShown { flashActiveShown = active; statusDirty = true }
        return (s, true)
    }

    /// After the frame is on its way: thumbnail, autosave (when `slack` seconds remain before the
    /// next frame's work must start), status for the UI.
    private func afterTick(_ r: (EngineSession?, autosave: Bool), slack: Double) {
        if let s = r.0, let f = pendingThumbnail {
            pendingThumbnail = nil
            captureThumbnail(s, frame: f)
        }
        if let s = r.0, r.autosave { maybeAutosave(s, slack: slack) }
        if r.0 == nil || tickCount % 3 == 0 || structureDirty { publishStatus(force: false) }
        latency.recordThreadCPU(emulation: HostClock.threadCPUSeconds())
    }

    // MARK: fast-forward (emulation thread)

    private func beginFastForward(_ s: EngineSession) {
        pausedBeforeFF = paused
        ffTicks = 0
        ffBlocked = s.frame >= s.takeLength
        if ffBlocked {
            // At the end of the tape: the status label says so.
            if s.takeLength == 0 { notice(String(localized: "Nothing has been recorded yet, so there is nothing to fast-forward")) }
            else { endOfTake = true; statusDirty = true }
            return
        }
        do { try ff.begin(s) } catch { reportError(String(localized: "Couldn’t fast-forward"), error); ffBlocked = true }
        endOfTake = false
    }

    /// `release`: R2 let go (otherwise another command ends it and decides what follows).
    func endFastForward(_ s: EngineSession, release: Bool = false) {
        let wasActive = ff.active
        do { try ff.end(s) } catch { reportError(String(localized: "Couldn’t return to record mode"), error) }
        fastForward = false
        statusDirty = true
        if wasActive {
            // Like rewind: a hold started during play counts down and plays on from where the user
            // let go (not at the end of the tape: paused there); pauseAfterRewind stops there.
            paused = true
            if release && !pausedBeforeFF && !pauseAfterRewind && s.frame < s.takeLength { resume() }
        }
        ffBlocked = false
    }

    /// Fast-forward replays recorded frames 2x -> 4x (rnf_hold_speed, silent) and stops at the take end, paused there.
    private func tickFastForward(_ s: EngineSession) {
        audio.setMuted(true)
        guard ff.active, !ffBlocked else { return }
        do {
            ffTicks += 1   // the same speed curve as rewind (rnf_hold_speed), forwards
            let (n, atEnd) = try ff.step(s, frames: Int(rnf_hold_speed(Int32(ffTicks))))
            if n > 0 { publishVideo(continuous: true) }
            if atEnd {
                // Paused at the end of the tape; the status label says so (no notice).
                ffBlocked = true
                paused = true
                endOfTake = true
                statusDirty = true
            }
        } catch {
            ffBlocked = true
            paused = true
            reportError(String(localized: "Couldn’t fast-forward"), error)
        }
    }

    // MARK: practice (emulation thread)

    static let practiceBlockedText = String(localized: "Not available while practicing. Use “Stop Practicing” to return to the take first")

    var isPracticing: Bool { session?.mode == RN_MODE_PRACTICE }

    /// Practice loop: play A->B, hold the last frame 0.5 s (audio dies away), sweep back to A over
    /// the reel in 1 s (VTR effect), A's picture with the countdown 3, 2, 1, play again.
    private func tickPractice(_ s: EngineSession) {
        let now = HostClock.seconds(HostClock.now())
        let action = practiceLoop.tick(now: now, counter: s.practiceFrame,
                                       length: practiceSlot != nil && practiceLength > 0 ? practiceLength : nil)
        if case .countdown = action {} else if countdown != 0 { countdown = 0; statusDirty = true }
        switch action {
        case .step:
            practiceRewindStarted = false
            let audible = slow == .normal
            audio.setMuted(!audible)
            if tickCount % UInt64(slow.rawValue) == 0 { stepOnce(s, audible: audible) }
            if flashAltered && tickCount % UInt64(slow.rawValue) != 0 { publishVideo(continuous: true) }
        case .beginHold:
            // Picture stays; a short decaying tail lets the sound end naturally (no click, no black).
            let tail = AudioFade.tail(from: s.audio(), channels: s.audioChannels)
            tail.withUnsafeBufferPointer { audio.push($0, frameRate: emulationRate) }
            dropInput()
            statusDirty = true
        case .hold:
            dropInput()
        case .rewindFrame(let back):
            if !practiceRewindStarted {
                practiceRewindStarted = true
                audio.setMuted(true)
                resetFlashFilter()
                statusDirty = true
            }
            _ = reel.withSweepFrame(back: back) { show($0, meta: FrameMeta(frame: s.frame)) }
            dropInput()
        case .restart:
            practiceRewindStarted = false
            dropInput()
            guard let slot = practiceSlot else { return }
            do {
                try s.practiceGotoA(slot)
                arriveAtA(s)
                statusDirty = true
            } catch {
                practiceSlot = nil
                practiceLength = 0
                practiceLoop.interrupt()
                structureDirty = true
                notice(String(localized: "Point A of section \(slot + 1) can’t be found, so repeating stopped"))
            }
        case .countdown(let count, let fraction):
            // A's picture stays (shown again every tick: the viewport draws the countdown over it).
            if count != countdown { statusDirty = true }
            countdown = count
            countdownFraction = fraction
            audio.setMuted(true)
            dropInput()
            if let v = s.video { show(v, meta: FrameMeta(frame: s.frame)) }   // display only: no latency sample
        }
    }

    /// The run arrived at A (start, loop, L2 + R2): A's own picture (the frame after A, emulated and
    /// taken back: the run does not move).
    private func arriveAtA(_ s: EngineSession) {
        reel.clear()
        _ = rnf_practice_preview_a(s.handle)
        resetFlashFilter()
        // The session's own picture with its PPU codes: the CRT shows it like any frame (the burst
        // phase is part of the machine state, and a still after a discontinuity is drawn as held).
        publishVideo(continuous: true)
    }

    /// The game input of a tick that emulates nothing (hold, sweep, countdown): sampled and dropped,
    /// so a tap there is not latched into the first frame afterwards.
    private func dropInput() {
        _ = sampleGame(practiceSeq)
        practiceSeq &+= 1
    }

    // MARK: resume countdown (emulation thread)

    /// The user resumes play from a pause (the pause hotkey / Space, the seek bar's cancel tap, the
    /// menu's Resume / closing it, Re-record from Here): 3, 2, 1 over the paused picture first when
    /// the resume countdown applies (ResumeCountdown). `paused = false` resumes at once (a fresh
    /// recording, practice start).
    /// Paused at the end of the tape in Playback, play continues the tape (record mode).
    /// Resuming before the end of the tape in record mode overwrites it: "Retrying from here" under
    /// the countdown (a toast when the countdown is off).
    func resume() {
        guard paused else { return }
        guard let s = session else { paused = false; return }
        if s.mode == RN_MODE_REPLAY && !ff.active && s.takeLength > 0 && s.frame >= s.takeLength {
            do { try s.setMode(RN_MODE_RECORD) } catch { reportError(String(localized: "Couldn’t switch modes"), error) }
        }
        endOfTake = false
        paused = false
        let overwrite = Tape.overwrites(mode: s.mode, frame: s.frame, length: s.takeLength)
        let counting = resumeCountdown.start(now: HostClock.seconds(HostClock.now()), mode: s.mode, practicePhase: practiceLoop.phase)
        resumeOverwrite = overwrite && counting
        if overwrite && !counting { notice(String(localized: "Retrying from here")) }
        statusDirty = true
    }

    /// Playback: a game button switches to play (record mode) at the cursor, with the resume
    /// countdown (and "Retrying from here" before the end of the tape).
    private func playFromHere(_ s: EngineSession) {
        do { try s.setMode(RN_MODE_RECORD) } catch { reportError(String(localized: "Couldn’t switch modes"), error); return }
        endOfTake = false
        advanceRemaining = 0
        paused = true
        resume()
    }

    /// The resume countdown's tick (unpaused): true = counting (nothing is emulated; the game input is
    /// typed ahead: a button held through counts from the first frame, a tap meanwhile is pressed on
    /// it); false = not counting or it just ended (play on in this same tick).
    private func tickResumeCountdown(_ s: EngineSession) -> Bool {
        guard resumeCountdown.active else {
            // Ended / cancelled / switched off: outside practice no other countdown is shown.
            if countdown != 0 && !isPracticing { countdown = 0; statusDirty = true }
            return false
        }
        let now = HostClock.seconds(HostClock.now())
        if modalHold {
            resumeCountdown.hold(now: now)   // waits at its start behind a dialog
            if countdown != 0 { countdown = 0; statusDirty = true }
        } else {
            let st = resumeCountdown.tick(now: now)
            if st.done {
                countdown = 0
                statusDirty = true
                return false
            }
            if st.count != countdown { statusDirty = true }
            countdown = st.count
            countdownFraction = st.fraction
        }
        audio.setMuted(true)
        // Type-ahead (docs/design/VTR_UX.md): the game input is sampled and handed to the countdown; a
        // button held through counts from the first frame, one pressed and let go meanwhile is pressed
        // on it (stepOnce: ResumeCountdown.apply).
        let g: GameInput
        if isPracticing {
            g = sampleGame(practiceSeq)
            practiceSeq &+= 1
        } else {
            g = sampleGame(s.frame)
        }
        if g.nes { resumeCountdown.input(p1: g.p1, p2: g.p2) } else { resumeCountdown.input(record: g.record) }
        // The paused picture stays (shown again every tick: the viewport draws the numeral over it).
        if let v = s.video { show(v, meta: FrameMeta(frame: s.frame)) }
        return true
    }

    // MARK: VTR effect (emulation thread)

    /// The tape look over the picture: the return sweep, L2 rewind, R2 fast-forward (lighter). Runs
    /// only while it is active (fading in / out); otherwise nothing is touched (zero cost).
    private func tickVTR() {
        var want = RNF_VTR_NONE
        if isPracticing && practiceLoop.inRewind { want = RNF_VTR_RETURN }
        else if rewinding { want = RNF_VTR_REWIND }
        else if fastForward && ff.active && !ffBlocked { want = RNF_VTR_FAST_FORWARD }
        // The effect works on the NES picture (256x240); another core's picture is shown plain.
        if want != RNF_VTR_NONE, let s = session, !s.pictureGeometry.isNESPicture { want = RNF_VTR_NONE }
        if want == RNF_VTR_NONE && !vtrOn && !vtr.active { return }
        let p = vtr.tick(now: HostClock.seconds(HostClock.now()), want: want)
        if p.strength > 0 {
            if !vtrOn {
                vtrBaseMeta = vtrBase.withUnsafeMutableBufferPointer { frames.copyLatest(into: $0.baseAddress!) }
                vtrOn = true
            }
            vtrBase.withUnsafeBufferPointer { src in
                vtrOut.withUnsafeMutableBufferPointer { vtr.apply(src.baseAddress!, into: $0.baseAddress!, p) }
            }
            var m = vtrBaseMeta
            m.countdown = countdown
            m.countdownFraction = countdownFraction
            m.countdownNote = countdownNoteShown
            vtrBaseMeta.emulatedTime = 0   // shown again next tick: not a newly emulated frame
            vtrOut.withUnsafeBufferPointer { frames.publish($0.baseAddress!, meta: m, codes: nil) }
        } else if vtrOn {
            vtrOn = false
            var m = vtrBaseMeta
            m.countdown = countdown
            m.countdownFraction = countdownFraction
            m.countdownNote = countdownNoteShown
            // The clean picture again, with its PPU codes while they still describe it (a still after
            // a rewind then takes the CRT's RF path like every other frame, not the RGB input).
            // (Not the session's codes for a picture the flash filter changed: the RGB path then.)
            let signal = m.hasCodes && !m.flashFiltered ? session?.videoIndices : nil
            let codes = signal.flatMap { $0.frame == m.signalFrame ? $0.codes : nil }
            if codes == nil { m.hasCodes = false }
            vtrBase.withUnsafeBufferPointer { frames.publish($0.baseAddress!, meta: m, codes: codes) }
        }
    }

    /// show() while the effect runs: the clean picture is its source from now on.
    private func keepVTRBase(_ v: UnsafePointer<UInt32>, _ meta: FrameMeta) {
        vtrBase.withUnsafeMutableBufferPointer { $0.baseAddress!.update(from: v, count: $0.count) }
        vtrBaseMeta = meta
    }

    /// "Practice This Section": enters practice at the slot's A and autoplays (never records).
    func startPractice(_ slot: Int) {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if fastForward { endFastForward(s); uiFastForwardHeld = false }
        let wasMode = s.mode
        do { try s.practiceGotoA(slot) } catch {
            if let e = error as? RNError, e.status == RN_ERR_NOT_FOUND {
                notice(String(localized: "Point A of section \(slot + 1) hasn’t been set yet"))
            } else {
                reportError(String(localized: "Couldn’t start practicing"), error)
            }
            return
        }
        if wasMode != RN_MODE_PRACTICE { modeBeforePractice = wasMode }
        let info = s.practiceSlot(slot)
        practiceSlot = slot
        practiceLength = info.hasB ? info.length : 0
        practiceLoop.reset()
        practiceRewindStarted = false
        stepRepeater.reset()
        advanceRemaining = 0
        endOfTake = false
        paused = false
        audio.setMuted(true)
        arriveAtA(s)
        practiceLoop.arrive(now: HostClock.seconds(HostClock.now()))   // the countdown first, when it is on
        structureDirty = true
        notice(info.hasB ? String(localized: "Practice: \(info.displayName) (returns to A at B and repeats; nothing is recorded)")
                         : String(localized: "Practice: \(info.displayName) (B isn’t set, so it doesn’t repeat; nothing is recorded)"))
    }

    /// "Stop Practicing": back to the take exactly where practice was entered (paused).
    func stopPractice() {
        guard let s = session, s.mode == RN_MODE_PRACTICE else { return }
        do { try s.setMode(modeBeforePractice) } catch { reportError(String(localized: "Couldn’t stop practicing"), error); return }
        practiceSlot = nil
        practiceLength = 0
        practiceLoop.reset()
        practiceRewindStarted = false
        reel.release()
        countdown = 0
        paused = true
        advanceRemaining = 0
        audio.setMuted(true)
        publishVideo()
        structureDirty = true
        notice(String(localized: "Practice stopped"))   // back where the take was before practice
    }

    private func refreshPracticeLength(_ s: EngineSession, _ slot: Int) {
        guard slot == practiceSlot else { return }
        let info = s.practiceSlot(slot)
        practiceLength = info.hasA && info.hasB ? info.length : 0
        if !info.hasA { practiceSlot = nil }
    }

    func practiceSetA(_ slot: Int) {
        guard let s = session else { return }
        do {
            try s.practiceSetA(slot)
            if s.mode == RN_MODE_PRACTICE { practiceSlot = slot; practiceLoop.interrupt(); reel.clear() }
            refreshPracticeLength(s, slot)
            structureDirty = true
            notice(String(localized: "Set A of section \(slot + 1). Keep playing and set B where it should end"))
        } catch { reportError(String(localized: "Couldn’t set A"), error) }
    }

    func practiceSetB(_ slot: Int) {
        guard let s = session else { return }
        do {
            try s.practiceSetB(slot)
            refreshPracticeLength(s, slot)
            structureDirty = true
            let len = s.practiceSlot(slot).length
            notice(String(localized: "Set B of section \(slot + 1) (length \(Engine.timecode(forFrame: len))). Use “Practice” to repeat it"))
        } catch let e as RNError {
            switch e.status {
            case RN_ERR_DISCONTINUITY:
                if practiceSetBFromTake(slot) { return } // A is on this take: B from take frames
                notice(String(localized: "Set B at a point reached by playing on from A (if you rewound, jumped or switched takes after A, start again from A or set A again)"))
            case RN_ERR_NOT_FOUND:
                notice(String(localized: "Set A of section \(slot + 1) first"))
            case RN_ERR_INVALID_ARG:
                notice(String(localized: "A and B are at the same position. Play a little further before setting B"))
            default:
                reportError(String(localized: "Couldn’t set B"), e)
            }
        } catch { reportError(String(localized: "Couldn’t set B"), error) }
    }

    func practiceRename(_ slot: Int, _ name: String) {
        guard let s = session else { return }
        do { try s.practiceRename(slot, name: name); structureDirty = true } catch { reportError(String(localized: "Couldn’t rename"), error) }
    }

    func practiceClear(_ slot: Int) {
        guard let s = session else { return }
        do {
            try s.practiceClear(slot)
            refreshPracticeLength(s, slot)
            structureDirty = true
        } catch { reportError(String(localized: "Couldn’t clear the section"), error) }
    }

    // MARK: stepping / pause (emulation thread)

    /// Paused D-pad (InputManager, routed away from the game): step now, repeat while held.
    func pausedStep(_ dir: Int, down: Bool) {
        guard let s = session else { return }
        if down {
            guard paused else { return }
            stepFrame(stepRepeater.press(dir), s)
        } else {
            stepRepeater.release(dir)
        }
    }

    /// One frame forward (+1) or back (-1), pausing first.
    func stepFrame(_ dir: Int, _ s: EngineSession) {
        paused = true
        if s.mode == RN_MODE_PRACTICE { practiceLoop.interrupt() }
        if dir > 0 { advanceRemaining += 1; return }
        stepBack(s, 1)
    }

    /// Pad 1's sequential shoulder gesture: +1 = L held + R, -1 = R held + L; repeated = the follower held
    /// (every RNF_CHORD_REPEAT_INTERVAL after RNF_CHORD_HOLD_DELAY). In play +1 pauses (the seek bar
    /// shows) and -1 toggles slow 1/2; that hold's repeats then do nothing, so holding the follower never
    /// starts stepping. Paused: one frame step per press and repeat (docs/design/UI_REDESIGN.md).
    func followGesture(_ dir: Int, repeated: Bool, _ s: EngineSession) {
        guard dir != 0 else { return }
        if !repeated {
            followFromPlay = !paused
            if followFromPlay {
                if dir > 0 { paused = true } else { slow = slow.toggled }
                return
            }
        } else if followFromPlay {
            return
        }
        stepFrame(dir, s)
    }

    func stepBack(_ s: EngineSession, _ n: UInt64) {
        paused = true
        advanceRemaining = 0
        if s.mode == RN_MODE_PRACTICE {
            practiceLoop.interrupt()
            do {
                try s.rewind(n)
                reel.truncate(after: s.practiceFrame)
                audio.setMuted(true)
                publishVideo()
            } catch { reportError(String(localized: "Couldn’t go back"), error) }
            return
        }
        seekCommand(s.frame >= n ? s.frame - n : 0)
    }

    func togglePause() {
        advanceRemaining = 0
        guard session != nil else { paused.toggle(); return }
        // Paused at the end of the tape: play continues it (resume(); no restart from the beginning).
        if paused { resume() } else { paused = true }
    }

    /// Emulates exactly one frame. Returns false if nothing was emulated (end of take / error).
    /// frameStep: a paused frame advance (rnf_transport_step: replays inside the take, records only
    /// at its end); otherwise live play (records in record mode, branching mid-take).
    @discardableResult
    func stepOnce(_ s: EngineSession, audible: Bool, publish: Bool = true, frameStep: Bool = false) -> Bool {
        let mode = s.mode
        let live = mode == RN_MODE_RECORD || mode == RN_MODE_PRACTICE || mode == RN_MODE_LIVE
        let tSample = HostClock.now()
        lastSample = tSample
        var g = GameInput(nes: nesLayout)
        if live {
            // Practice: rn_frame is frozen, so a separate monotonic clock drives tap latching / turbo.
            let clock = mode == RN_MODE_PRACTICE ? practiceSeq : s.frame
            if mode == RN_MODE_PRACTICE { practiceSeq &+= 1 }
            g = sampleGame(clock)
            // The first frame after the resume countdown: plus the buttons typed ahead during it (once).
            if !frameStep {
                if g.nes { resumeCountdown.apply(p1: &g.p1, p2: &g.p2) } else { resumeCountdown.apply(record: &g.record) }
            }
        }
        let p1 = g.p1, p2 = g.p2
        let eventTime = input.consumeEventTime()
        let ev = live ? pendingEvents : 0
        pendingEvents = 0
        let before = s.frame
        let takeBefore = s.activeTake
        let info: rn_step_info
        do {
            // Live play goes through the retry tracker (undo window, burst collapse).
            if g.nes {
                info = try mode == RN_MODE_LIVE ? s.step(p1: p1, p2: p2, events: ev) : frameStep ? s.transportStep(p1: p1, p2: p2, events: ev)
                                     : retry.step(s, now: HostClock.seconds(tSample), p1: p1, p2: p2, events: ev)
            } else {
                var r = g.record
                withUnsafeMutableBytes(of: &r.bytes) { $0[2] = ev }
                info = try mode == RN_MODE_LIVE ? s.step(record: r) : frameStep ? s.transportStep(record: r)
                                     : retry.step(s, now: HostClock.seconds(tSample), record: r)
            }
        } catch {
            paused = true
            advanceRemaining = 0
            reportError(String(localized: "Couldn’t advance the frame"), error)
            return false
        }
        if mode != RN_MODE_PRACTICE && info.end_of_take != 0 && info.frame == before {
            // Playback reached the end of the tape: paused there (the status label says so).
            endOfTake = true
            paused = true
            advanceRemaining = 0
            statusDirty = true
            return false
        }
        endOfTake = false
        if info.branched != 0 || info.take_id != takeBefore {
            // A retry (branch, or a cut / dropped attempt): the frames up to the cursor are the same.
            structureDirty = true
            thumbnails.rebase(toTake: info.take_id, keepThrough: before)
        }
        let tEmu = HostClock.now()
        if let v = s.video {
            if mode == RN_MODE_PRACTICE { reel.offer(position: s.practiceFrame, v) }
            if publish {
                crtPowerStep = (mode == RN_MODE_PRACTICE ? nil : before, info.events)
                show(v, meta: FrameMeta(frame: info.frame, inputEventTime: eventTime, sampleTime: tSample, emulatedTime: tEmu))
            }
        }
        if audible { pushAudio(s.audio()); latency.recordAudioRatio(audio.ratio) }
        if mode != RN_MODE_PRACTICE && mode != RN_MODE_LIVE { pendingThumbnail = info.frame }
        lastStep = tEmu
        latency.recordStep(sampleToEmulated: tEmu - tSample)
        statusDirty = true
        return true
    }

    private func handleHotkeys(_ e: UInt32, _ s: EngineSession) {
        func on(_ bit: UInt32) -> Bool { e & bit != 0 }
        if on(RN_HK_PAUSE) { togglePause() }
        if on(RN_HK_FRAME_ADVANCE) { stepFrame(1, s) }
        if on(RN_HK_STEP_BACK) { stepFrame(-1, s) }
        if on(RN_HK_SLOW) { slow = slow.toggled; notice(slow == .normal ? String(localized: "Normal Speed") : String(localized: "Slow 1/2")) }
        if on(RN_HK_BOOKMARK) { addBookmark(name: nil) }
        if on(RN_HK_SOFT_RESET) { requestEvent(UInt8(RN_EV_SOFT_RESET)) }
        if on(RN_HK_POWER_CYCLE) { requestEvent(UInt8(RN_EV_POWER_CYCLE)) }
        if on(RN_HK_TOGGLE_MODE) { toggleRecord() }
        if on(RN_HK_SAVE) { save(nil) }
        if on(RN_HK_UNDO_TAKE) { undoRetry() }
    }

    /// The frame's sound to the output; with the CRT model on, the hiss of a power-on is mixed in
    /// (a copy: the session's sound, recordings and exports of the session are untouched).
    private func pushAudio(_ pcm: UnsafeBufferPointer<Int16>) {
        // The CRT model (and its hiss) is the NES picture's: mono sound only.
        if CRTSettingsModel.shared.snapshot.enabled && pcm.count > 0 && audio.channels == 1 {
            hissPCM.removeAll(keepingCapacity: true)
            hissPCM.append(contentsOf: pcm)
            if crtPower.mixHiss(&hissPCM, flashReduced: flashFilter.level != .off) {
                hissPCM.withUnsafeBufferPointer { audio.push($0, frameRate: emulationRate) }
                return
            }
        }
        audio.push(pcm, frameRate: emulationRate)
    }

    /// No signal (frame 0: the machine is not powered yet) with the CRT model on: the snow keeps
    /// moving while nothing is emulated, one new noise field per NES frame (display only). With
    /// flash reduction it is a static grain: repeated only until the tube has settled on it (the
    /// phosphors of the previous picture decay, the AGC reaches its gain), then left alone.
    private func tickNoSignal(_ s: EngineSession) {
        guard crtPower.current == RNF_CRT_RECEPTION_NO_SIGNAL, crtLastFrame == s.frame,
              CRTSettingsModel.shared.snapshot.enabled, let v = s.video else { return }
        if flashFilter.level != .off && noSignalRepeats >= 12 { return }
        noSignalRepeats += 1
        show(v, meta: FrameMeta(frame: s.frame))   // a repeat: crtPower.tick() (display only: no latency sample)
    }

    // MARK: operations (emulation thread)

    func requestEvent(_ ev: UInt8) {
        if session?.mode == RN_MODE_LIVE && ev & UInt8(RN_EV_SOFT_RESET) != 0 {
            notice(String(localized: "Development core: soft reset is unavailable")); return
        }
        guard let s = session else { return }
        if s.mode == RN_MODE_REPLAY {
            notice(String(localized: "Reset is only available in record mode (or while practicing)"))
            return
        }
        pendingEvents |= ev
        if paused { advanceRemaining += 1 } // apply immediately so the user sees it
        let power = ev == UInt8(RN_EV_POWER_CYCLE)
        if s.mode == RN_MODE_LIVE {
            notice(String(localized: "Power cycle (development; not recorded)"))
        } else if s.mode == RN_MODE_PRACTICE {
            notice(power ? String(localized: "Power cycle (practicing: not recorded)") : String(localized: "Soft reset (practicing: not recorded)"))
        } else {
            notice(power ? String(localized: "Recording a power cycle") : String(localized: "Recording a soft reset"))
        }
    }

    func setRecording(_ rec: Bool) {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if s.mode == RN_MODE_PRACTICE { stopPractice() }
        if fastForward { endFastForward(s) }
        do {
            try s.setMode(rec ? RN_MODE_RECORD : RN_MODE_REPLAY)
            endOfTake = false
        } catch { reportError(String(localized: "Couldn’t switch modes"), error) }
        statusDirty = true
    }

    /// The "Record" toggle button (see RecordToggle). In practice it leaves practice first.
    func toggleRecord() {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if s.mode == RN_MODE_PRACTICE { stopPractice(); return }
        if fastForward { endFastForward(s) }
        let plan = RecordToggle.plan(recording: s.mode == RN_MODE_RECORD, frame: s.frame, takeLength: s.takeLength)
        if !plan.record && s.takeLength == 0 { notice(String(localized: "Nothing has been recorded yet")); return }
        setRecording(plan.record)
        if let f = plan.seek { seekCommand(f) }
        advanceRemaining = 0
        paused = !plan.play
        if plan.play { audio.setMuted(true) } // unmuted by the next audible step
        // No notice: the status label shows Playback (docs/design/VTR_UX.md).
    }

    /// "Re-record from Here": record from the current frame (branches if before the take end).
    func rerecordHere() {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if s.mode == RN_MODE_PRACTICE { stopPractice() }
        setRecording(true)
        if s.mode == RN_MODE_RECORD { resume(); slow = .normal }   // live play: the resume countdown first
    }

    func addBookmark(name: String?) {
        guard session?.mode != RN_MODE_LIVE else { notice(String(localized: "Development core: recording and rewind are unavailable")); return }
        guard let s = session else { return }
        if s.mode == RN_MODE_PRACTICE { notice(Self.practiceBlockedText); return }
        let n = name ?? String(localized: "Bookmark \(s.bookmarks().count + 1) (\(Engine.timecode(forFrame: s.frame)))")
        do { try s.addBookmark(name: n); structureDirty = true } catch { reportError(String(localized: "Couldn’t add the bookmark"), error) }
    }

    /// "↶ Undo" (the chip, hk.undo_take, the menu) within 10 s of a retry: back to the continuation
    /// from before it (the attempt is dropped), paused there with the seek bar.
    func undoRetry() {
        guard let s = session, s.mode != RN_MODE_PRACTICE else { return }
        if fastForward { endFastForward(s); uiFastForwardHeld = false }
        let takesBefore = s.takes(), old = s.activeTake
        do {
            try retry.applyUndo(s, now: HostClock.seconds(HostClock.now()))
        } catch let e as RNError where e.status == RN_ERR_NOT_FOUND {
            return   // the window closed meanwhile
        } catch {
            reportError(String(localized: "Couldn’t undo the retry"), error)
            return
        }
        paused = true
        endOfTake = false
        advanceRemaining = 0
        audio.setMuted(true)
        thumbnails.rebase(toTake: s.activeTake, keepThrough: TakeLineage.sharedPrefix(takesBefore, old, s.activeTake))
        publishVideo()
        captureThumbnail(s, frame: s.frame)
        structureDirty = true
        canUndoShown = false
        notice(String(localized: "Back to before the retry"))
    }

    /// The first-run coach lines (nil: never shown, e.g. a scripted run); `shown` = the bits so far.
    func setCoach(shown: UInt32?) { coach = shown.map { CoachTips(shown: $0) } }

    func save(_ done: ((Bool) -> Void)?) {
        guard let s = session else { done.map { f in onMain { f(false) } }; return }
        if s.projectDir.isEmpty {
            onMain { done?(false) }
            notice(String(localized: "This session has no save location yet. Use “Save As…”"))
            return
        }
        do {
            try s.save()
            autosaveFailed = false
            statusDirty = true
            onMain { done?(true) }
        } catch {
            reportError(String(localized: "Couldn’t save (your work is still kept in memory)"), error)
            onMain { done?(false) }
        }
    }

    /// Autosave = engine journal append + fsync. The session is single-threaded, so it runs
    /// on this thread, but only right after a frame was published and only when the next
    /// frame deadline is far enough away; its cost is shown in the latency overlay.
    private func maybeAutosave(_ s: EngineSession, slack: Double) {
        let now = HostClock.now()
        guard autosaveInterval > 0, !s.projectDir.isEmpty,
              autosaveSoon || HostClock.seconds(now - lastAutosave) >= autosaveInterval else { return }
        if slack < 0.008 && !paused { return } // try again next tick
        lastAutosave = now
        autosaveSoon = false
        guard s.hasUnsavedChanges else { return }
        do {
            if tempSession && paused && (lastFullSave == 0 || HostClock.seconds(now - lastFullSave) >= 30) {
                try s.save()
                lastFullSave = now
            } else {
                try s.autosave()
            }
            autosaveFailed = false
        } catch {
            if !autosaveFailed { reportError(String(localized: "Autosave failed (your work is still kept in memory)"), error) }
            autosaveFailed = true
        }
        latency.recordAutosave(ticks: HostClock.now() - now)
    }

    /// Persists now (quit, app in background): a full save for the temporary project, the autosave
    /// journal for a normal project (its last full save stays what "Don’t Save" returns to).
    /// Returns an error message, nil on success.
    func flushForResume(fullSave: Bool) -> String? {
        guard let s = session, !s.projectDir.isEmpty, s.hasUnsavedChanges else { return nil }
        do {
            if fullSave { try s.save(); lastFullSave = HostClock.now() } else { try s.autosave() }
            lastAutosave = HostClock.now()
            autosaveFailed = false
            statusDirty = true
            return nil
        } catch {
            return (error as? LocalizedError)?.errorDescription ?? "\(error)"
        }
    }

    /// After install(): back to the recorded take mode / position, paused.
    func applyResume(_ r: ResumeRecord) {
        guard let s = session else { return }
        do { try SessionResume.apply(r, to: s) } catch { reportError(String(localized: "Couldn’t move to the previous position"), error) }
        paused = true
        audio.setMuted(true)
        endOfTake = false
        markStructureDirty()
        publishVideo()
    }

    // MARK: publishing

    private var lastPublishedTake: UInt64 = .max

    private func publishStatus(force: Bool) {
        guard force || statusDirty || structureDirty else { return }
        if let s = session {
            // Take lengths / new takes change while recording: refresh the lists ~1/s.
            if s.activeTake != lastPublishedTake || tickCount % 60 == 0 { structureDirty = true }
            syncThumbnailTake(s)
            lastPublishedTake = s.activeTake
        }
        var st = EmuStatus()
        if let s = session {
            st.hasSession = true
            st.frame = s.frame
            st.geometry = s.pictureGeometry
            st.fireButtons = fireButtons
            st.takeLength = s.takeLength
            st.live = s.mode == RN_MODE_LIVE
            st.recording = ff.showsRecording(s)
            st.paused = paused
            st.slow = slow
            st.rewinding = rewinding
            st.fastForward = fastForward && ff.active && !ffBlocked
            st.endOfTake = endOfTake
            st.activeTake = s.activeTake
            st.undoDepth = s.undoDepth
            st.unsaved = s.hasUnsavedChanges
            st.projectPath = s.projectDir
            st.romPath = s.romPath
            st.advancePending = advanceRemaining
            st.flashActive = flashActiveShown
            if s.mode == RN_MODE_PRACTICE {
                st.practicing = true
                st.practiceSlot = practiceSlot ?? -1
                st.practiceFrame = s.practiceFrame
                st.practiceLength = practiceSlot != nil ? practiceLength : 0
                st.practiceLooping = practiceLoop.isLooping
                st.practiceLoops = practiceLoop.loops
            }
            st.countdown = countdown   // the practice countdown, or the resume countdown
            st.canUndo = canUndoShown
            st.endOfTape = paused && s.mode != RN_MODE_PRACTICE && s.takeLength > 0 && s.frame >= s.takeLength
        }
        statusDirty = false
        var structure: SessionStructure?
        if structureDirty {
            structureDirty = false
            structure = session.map { SessionStructure(bookmarks: $0.bookmarks(), takes: $0.takes(), practiceSlots: $0.practiceSlots()) }
                ?? SessionStructure()
        }
        if let structure { cachedTakeCount = structure.takes.count }
        st.takeCount = session == nil ? 0 : cachedTakeCount
        onMain { [weak self] in
            guard let self else { return }
            if let structure { self.onStructure?(structure) }
            self.onStatus?(st)
        }
    }
}
