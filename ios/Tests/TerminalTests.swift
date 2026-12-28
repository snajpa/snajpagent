// SPDX-License-Identifier: GPL-2.0-only
import XCTest

final class TerminalTests: XCTestCase {
    func testConversation() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launch()
        let setup = app.buttons["Set up a provider"]
        XCTAssertTrue(setup.waitForExistence(timeout: 12))
        setup.tap()
        let url = app.textFields["Base URL"]
        url.tap()
        url.typeText(String(repeating: XCUIKeyboardKey.delete.rawValue, count: 40))
        url.typeText("http://127.0.0.1:28463/v1")
        let model = app.textFields["Model ID"]
        model.tap()
        model.typeText("host-model")
        let key = app.secureTextFields["API key"]
        key.tap()
        key.typeText("irc-ui-secret")
        app.buttons["Save"].tap()
        let create = app.buttons["New session"]
        wait(create, "enabled == true")
        create.tap()
        app.textFields["name"].typeText("Notes")
        app.buttons["Create"].tap()
        wait(app.buttons["tab-1"], "label == 'Notes'")
        app.buttons["i"].tap()
        let screen = app.descendants(matching: .any)["terminal"]
        screen.typeText("hello from iOS")
        app.buttons["Enter"].tap()
        wait(screen, "value CONTAINS 'mobile-reply'")
        let picture = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        picture.lifetime = .keepAlways
        add(picture)
        app.buttons["Menu"].tap()
        app.buttons["Save & stop"].tap()
        app.alerts.buttons["Save & stop"].tap()
        XCTAssertTrue(app.buttons["Start terminal"].waitForExistence(timeout: 12))
        app.terminate()
        app.launch()
        wait(screen, "value CONTAINS 'mobile-reply'")
        app.buttons["Menu"].tap()
        app.buttons["Resume session"].tap()
        wait(app.buttons["tab-1"], "label == 'Notes'")
        app.buttons["i"].tap()
        screen.typeText("second prompt")
        app.buttons["Enter"].tap()
        wait(screen, "value CONTAINS 'resumed-reply'")
    }

    private func wait(_ element: XCUIElement, _ predicate: String) {
        let check = XCTNSPredicateExpectation(predicate: NSPredicate(format: predicate), object: element)
        XCTAssertEqual(XCTWaiter.wait(for: [check], timeout: 15), .completed, XCUIApplication().debugDescription)
    }
}
