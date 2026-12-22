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

    /// The author's iPad (538, 2026-12-22): down pressed a few times took the focus below the screen's last row and
    /// it was nowhere to be seen. As the author goes on: down past the screen, then back up to the top; after each
    /// press the focused card is on screen (inside the window, above the fade at the bottom edge).
    func testTheFocusStaysOnScreenGoingDownAndBackUp() throws {
        let app = XCUIApplication()
        app.launchArguments = ["-resetLibraryForTests", "YES", "-importTestROMs", "80", "-AppleLanguages", "(en)"]
        app.launch()
        XCTAssertTrue(app.descendants(matching: .any).matching(identifier: "gameCard.Game 080.nes").firstMatch.waitForExistence(timeout: 30)
                      || app.descendants(matching: .any).matching(NSPredicate(format: "identifier BEGINSWITH 'gameCard.Game'")).count > 20,
                      "the 80 test games")
        sleep(2)
        let window = app.windows.firstMatch.frame
        func check(_ step: String) {
            usleep(450_000)
            let q = app.descendants(matching: .any).matching(NSPredicate(format: "identifier BEGINSWITH 'gameCard.' AND selected == true"))
            XCTAssertEqual(q.count, 1, "\(step): one card has the focus")
            let f = q.firstMatch.frame
            XCTAssertGreaterThanOrEqual(f.minY, window.minY, "\(step): the focused card is above the screen (\(f))")
            XCTAssertLessThanOrEqual(f.maxY, window.maxY * 0.9, "\(step): the focused card is below the screen or in the fade (\(f))")
            // ... and the grid did not move across: the 16-point margin on both sides stays.
            XCTAssertGreaterThanOrEqual(f.minX, window.minX + 12, "\(step): the grid moved left (\(f))")
            XCTAssertLessThanOrEqual(f.maxX, window.maxX - 12, "\(step): the grid moved right (\(f))")
        }
        for n in 1...14 { app.typeKey(.downArrow, modifierFlags: []); check("down \(n)") }
        for n in 1...3 { app.typeKey(.rightArrow, modifierFlags: []); check("right \(n)") }
        for n in 1...14 { app.typeKey(.upArrow, modifierFlags: []); if n < 14 { check("up \(n)") } }
    }
}
