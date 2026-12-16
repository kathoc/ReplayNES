// The controller diagram's D-pad focus on iPhone / Mac (ControllerDiagramLayout.focusNext over the shared
// rnf_diagram_focus_next; the rule itself is tested in tests/test_frontend_input.cpp). 2026-12-16, the user
// with an 8BitDo FlipPad on an iPhone: the cursor on Settings › Controls › Controller went all over the place
// (L2 → right was the left stick's top, Start → up was X). No AppKit: runs in the iPhone tests too.
// SPDX-License-Identifier: GPL-2.0-or-later
import XCTest

final class DiagramFocusTests: XCTestCase {
    private func move(_ els: [DiagramElement], _ from: String, _ dx: Int32, _ dy: Int32) -> String? {
        guard let i = els.firstIndex(where: { $0.element == from }) else { XCTFail("no \(from)"); return nil }
        return ControllerDiagramLayout.focusNext(els, from: i, dx: dx, dy: dy).map { els[$0].element }
    }

    func testTheFlipPadsPictureMovesTheWayThePadPoints() {
        let els = ControllerDiagramLayout(family: .nintendo).elements
        XCTAssertEqual(move(els, "leftTrigger", 1, 0), "rightTrigger")
        XCTAssertEqual(move(els, "rightTrigger", -1, 0), "leftTrigger")
        XCTAssertEqual(move(els, "menu", -1, 0), "options")
        XCTAssertEqual(move(els, "options", 1, 0), "menu")
        XCTAssertEqual(move(els, "face.west", 1, 0), "face.east")
        XCTAssertEqual(move(els, "dpad.up", 0, 1), "dpad.down")
        XCTAssertNil(move(els, "leftTrigger", -1, 0))           // nothing there: the focus stays
        XCTAssertNotEqual(move(els, "menu", 0, -1), "face.north")
        // A stick entered from outside lands on its click (as on the desktop).
        XCTAssertEqual(move(els, "leftShoulder", 0, 1), "leftThumb")
    }

    func testEveryMoveIsWithin45DegreesAndEveryButtonCanBeReached() {
        let dirs: [(Int32, Int32)] = [(0, -1), (0, 1), (-1, 0), (1, 0)]
        for family in [ControllerFamily.nintendo, .xbox, .playStation, .generic, .steamDeck] {
            let els = ControllerDiagramLayout(family: family).elements
            for i in els.indices {
                for (dx, dy) in dirs {
                    guard let j = ControllerDiagramLayout.focusNext(els, from: i, dx: dx, dy: dy) else { continue }
                    let vx = els[j].center.x - els[i].center.x, vy = els[j].center.y - els[i].center.y
                    let along = vx * CGFloat(dx) + vy * CGFloat(dy)
                    let across = abs(vx * CGFloat(dy)) + abs(vy * CGFloat(dx))
                    // A stick's click is reached through its hub: measure to the arrow the rule took instead.
                    if els[j].kind == .stickClick, els[i].group == nil { continue }
                    XCTAssertGreaterThan(along, 1, "\(family) \(els[i].element) (\(dx),\(dy)) → \(els[j].element)")
                    XCTAssertLessThanOrEqual(across, along, "\(family) \(els[i].element) (\(dx),\(dy)) → \(els[j].element)")
                }
            }
            for start in els.indices {
                var seen: Set<Int> = [start], todo = [start]
                while let c = todo.popLast() {
                    for (dx, dy) in dirs {
                        if let j = ControllerDiagramLayout.focusNext(els, from: c, dx: dx, dy: dy), seen.insert(j).inserted { todo.append(j) }
                    }
                }
                XCTAssertEqual(seen.count, els.count, "\(family) from \(els[start].element)")
            }
        }
    }
}
