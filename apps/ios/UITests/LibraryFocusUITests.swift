// The library with a controller / arrow keys (simulator, iPad): the D-pad and the arrow keys move the app's own
// focus over the game cards and never put the search field in focus or open the keyboard (2026-12-20: on the iPad
// a D-pad up focused the search field, opened the keyboard and the D-pad moved nothing after it).
// SPDX-License-Identifier: GPL-2.0-or-later
import XCTest

final class LibraryFocusUITests: XCTestCase {
    override func setUpWithError() throws { continueAfterFailure = false }

    /// The game card the app's own focus is on (LibraryFocus: the card's selected trait).
    private func focusedCard(_ app: XCUIApplication) -> String? {
        let q = app.descendants(matching: .any).matching(NSPredicate(format: "identifier BEGINSWITH 'gameCard.' AND selected == true"))
        return q.count == 1 ? q.firstMatch.identifier : nil
    }

    private func searchFocused(_ app: XCUIApplication) -> Bool {
        let field = app.descendants(matching: .any).matching(identifier: "librarySearch").firstMatch
        return field.exists && ((field.value(forKey: "hasKeyboardFocus") as? Bool) ?? false)
    }

    func testArrowKeysDoNotFocusTheSearchField() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-resetLibraryForTests", "YES", "-importTestBatch", "YES", "-AppleLanguages", "(en)"]
        app.launch()
        XCTAssertTrue(app.descendants(matching: .any).matching(identifier: "librarySearch").firstMatch.waitForExistence(timeout: 20), "the library's search field")
        sleep(2)
        for key in [XCUIKeyboardKey.upArrow, .upArrow, .downArrow, .rightArrow, .leftArrow, .upArrow] {
            app.typeKey(key, modifierFlags: [])
            usleep(300_000)
            XCTAssertFalse(searchFocused(app), "\(key.rawValue): the search field took the focus")
            XCTAssertEqual(app.keyboards.count, 0, "\(key.rawValue): the keyboard opened")
        }
        // ... and they are the app's navigation: the focus is on a card and moves right.
        app.typeKey(.downArrow, modifierFlags: [])
        usleep(300_000)
        let before = focusedCard(app)
        XCTAssertNotNil(before, "the arrows put the app's focus on a card")
        // Right then left: one of them moves it, wherever it was (the first or the last card).
        var seen: Set<String?> = [before]
        for key in [XCUIKeyboardKey.rightArrow, .leftArrow] {
            app.typeKey(key, modifierFlags: [])
            usleep(300_000)
            seen.insert(focusedCard(app))
        }
        XCTAssertGreaterThan(seen.count, 1, "the arrows move the app's focus")
    }

    /// The check itself: a tap on the search field gives it the focus (else the checks above prove nothing).
    func testTheFocusCheckSeesATappedSearchField() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-resetLibraryForTests", "YES", "-importTestBatch", "YES", "-AppleLanguages", "(en)"]
        app.launch()
        let field = app.descendants(matching: .any).matching(identifier: "librarySearch").firstMatch
        XCTAssertTrue(field.waitForExistence(timeout: 20))
        field.tap()
        sleep(1)
        XCTAssertTrue(searchFocused(app), "a tapped search field has the focus")
        // Typing there keeps its own arrows (the app's arrow commands step aside for a text field).
        field.typeText("Al")
        app.typeKey(.leftArrow, modifierFlags: [])
        usleep(300_000)
        XCTAssertTrue(searchFocused(app), "the left arrow in the search field stays there")
    }

    /// GameController's on-screen controller (-virtualController): a game controller as the app sees a real one.
    /// Its D-pad (the lower left; up at 14 % / 79 % of the iPad's screen) pressed up, down, right, left.
    func testTheControllersDPadDoesNotFocusTheSearchField() throws {
        // The on-screen controller's D-pad is placed for the iPad's screen here (the iPhone's lies elsewhere).
        try XCTSkipUnless(UIDevice.current.userInterfaceIdiom == .pad, "the iPad's on-screen controller")
        let app = XCUIApplication()
        app.launchArguments = ["-resetLibraryForTests", "YES", "-importTestBatch", "YES", "-virtualController", "YES",
                               "-AppleLanguages", "(en)"]
        app.launch()
        XCTAssertTrue(app.descendants(matching: .any).matching(identifier: "librarySearch").firstMatch.waitForExistence(timeout: 20), "the library's search field")
        sleep(3)
        let win = app.windows.firstMatch
        let up = win.coordinate(withNormalizedOffset: CGVector(dx: 0.140, dy: 0.791))
        let down = win.coordinate(withNormalizedOffset: CGVector(dx: 0.140, dy: 0.853))
        let left = win.coordinate(withNormalizedOffset: CGVector(dx: 0.100, dy: 0.822))
        let right = win.coordinate(withNormalizedOffset: CGVector(dx: 0.180, dy: 0.822))
        for (name, c) in [("up", up), ("up", up), ("down", down), ("right", right), ("left", left), ("up", up)] {
            c.press(forDuration: 0.15)
            usleep(400_000)
            XCTAssertFalse(searchFocused(app), "D-pad \(name): the search field took the focus")
            XCTAssertEqual(app.keyboards.count, 0, "D-pad \(name): the keyboard opened")
        }
        // ... and the D-pad reached the app: its focus is on a card and moves right.
        down.press(forDuration: 0.15)
        usleep(400_000)
        let before = focusedCard(app)
        XCTAssertNotNil(before, "the D-pad put the app's focus on a card")
        // Right then left: one of them moves it, wherever it was (the first or the last card).
        var seen: Set<String?> = [before]
        for c in [right, left] {
            c.press(forDuration: 0.15)
            usleep(400_000)
            seen.insert(focusedCard(app))
        }
        XCTAssertGreaterThan(seen.count, 1, "the D-pad moves the app's focus")
    }
}
