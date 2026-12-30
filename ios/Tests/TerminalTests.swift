// SPDX-License-Identifier: GPL-2.0-only
import XCTest

final class TerminalTests: XCTestCase {
    func testConversation() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launch()
        let setup = app.buttons["Set up a provider"]
        XCTAssertTrue(setup.waitForExistence(timeout: 12))
        capture("welcome")
        setup.tap()
        let url = app.textFields["Base URL"]
        XCTAssertTrue(url.waitForExistence(timeout: 10))
        let base = "http://127.0.0.1:28463/v1"
        url.typeText(base)
        XCTAssertEqual(url.value as? String, base)
        let model = app.textFields["Model ID"]
        model.tap()
        model.typeText("host-model")
        app.buttons["Save"].tap()
        XCTAssertTrue(app.staticTexts["Check the HTTPS base URL, model ID and API key."].exists)
        XCTAssertEqual(model.value as? String, "host-model")
        capture("setup")
        let key = app.secureTextFields["API key"]
        key.tap()
        key.typeText("irc-ui-secret")
        app.buttons["Save"].tap()
        let create = app.buttons["New session"]
        wait(create, "enabled == true")
        create.tap()
        app.textFields["name"].typeText("Notes")
        app.buttons["Create"].tap()
        let tablet = app.frame.width >= 800
        let tab = app.buttons[tablet ? "window-1" : "tab-1"]
        let picker = app.buttons[tablet ? "window-2" : "tab-2"]
        wait(tab, "label == 'Notes'")
        wait(app.buttons["Edit"], "enabled == true")
        app.buttons["Edit"].tap()
        let screen = app.descendants(matching: .any)["terminal"]
        app.buttons["Edit"].tap()
        for name in ["Keyboard", "Esc", "Ctrl", "Edit", "Enter"] {
            let key = app.buttons[name]
            XCTAssertTrue(key.isHittable && app.frame.contains(key.frame), name)
            XCTAssertGreaterThanOrEqual(key.frame.width, 44)
            XCTAssertGreaterThanOrEqual(key.frame.height, 44)
        }
        app.buttons["Keyboard"].tap()
        app.buttons["Esc"].tap()
        app.buttons["Command"].tap()
        screen.typeText("xhel")
        wait(screen, "value CONTAINS ':xhel'")
        let keys = app.scrollViews["shortcut-scroll"]
        if !app.buttons["Delete"].isHittable { keys.swipeLeft() }
        app.buttons["Home"].tap()
        app.buttons["Delete"].tap()
        app.buttons["End"].tap()
        screen.typeText("p")
        wait(screen, "value CONTAINS ':help'")
        for name in ["Esc", "Ctrl", "Page up", "Page down", "Shift Tab"] {
            XCTAssertTrue(app.buttons[name].exists, name)
        }
        capture("vim")
        app.buttons["Ctrl"].tap()
        screen.typeText("u")
        screen.typeText("test")
        wait(screen, "value CONTAINS ':test'")
        app.buttons["Esc"].tap()
        wait(screen, "NOT (value CONTAINS ':test')")
        app.buttons["Edit"].tap()
        screen.typeText("hello from iOS")
        app.buttons["Enter"].tap()
        wait(screen, "value CONTAINS 'mobile-reply'")
        capture("conversation")
        let position = tab.frame
        app.buttons["Keyboard"].tap()
        wait(screen, "value CONTAINS 'mobile-reply'")
        XCTAssertEqual(tab.frame, position)
        XCTAssertFalse((screen.value as? String ?? "").contains("CoreSimulator"))
        app.buttons["Ctrl"].tap()
        if tablet {
            XCTAssertGreaterThanOrEqual(tab.frame.height, 44)
            XCTAssertLessThanOrEqual(tab.frame.maxX, screen.frame.minX)
        } else {
            XCTAssertFalse(app.buttons["Hide sidebar"].exists)
            app.buttons["Switch session"].tap()
        }
        app.buttons["All sessions"].tap()
        XCTAssertTrue(picker.waitForExistence(timeout: 10))
        XCTAssertFalse(app.buttons["Ctrl"].isSelected)
        XCTAssertFalse(app.buttons["Edit"].isEnabled)
        tab.tap()
        wait(screen, "value CONTAINS 'mobile-reply'")
        capture("tabs")
        if tablet {
            wait(screen, "value CONTAINS 'New session'")
            app.buttons["Expand pane"].tap()
            wait(screen, "NOT (value CONTAINS 'New session')")
            wait(screen, "value CONTAINS 'mobile-reply'")
            capture("expanded")
            let width = screen.frame.width
            app.buttons["Hide sidebar"].tap()
            XCTAssertTrue(app.buttons["tab-2"].waitForExistence(timeout: 5))
            XCTAssertGreaterThan(screen.frame.width, width)
            app.buttons["tab-2"].tap()
            wait(screen, "value CONTAINS 'New session'")
            app.buttons["Show sidebar"].tap()
            XCTAssertTrue(picker.waitForExistence(timeout: 5))
            XCTAssertFalse(app.buttons["Edit"].isEnabled)
            app.buttons["Show splits"].tap()
            wait(screen, "value CONTAINS 'mobile-reply' AND value CONTAINS 'New session'")
            capture("restored-split")
        } else { picker.tap() }
        app.buttons["Menu"].tap()
        app.buttons["Close tab"].tap()
        wait(screen, "value CONTAINS 'mobile-reply'")
        app.buttons["Menu"].tap()
        app.buttons["Save & stop"].tap()
        app.alerts.buttons["Save & stop"].tap()
        XCTAssertTrue(app.buttons["Start terminal"].waitForExistence(timeout: 12))
        app.terminate()
        app.launch()
        wait(screen, "value CONTAINS 'mobile-reply'")
        app.buttons["Menu"].tap()
        app.buttons["Resume session"].tap()
        wait(tab, "label == 'Notes'")
        wait(app.buttons["Edit"], "enabled == true")
        app.buttons["Edit"].tap()
        let resumed = screen.value as? String ?? ""
        XCTAssertFalse(resumed.contains("CoreSimulator") || resumed.contains("--resume"))
        screen.typeText("second prompt")
        app.buttons["Enter"].tap()
        wait(screen, "value CONTAINS 'Row '")
        let previous = tab.frame
        app.buttons["Keyboard"].tap()
        capture("resizing")
        let complete = NSPredicate(format: "value CONTAINS 'Stream complete.'")
        let check = XCTNSPredicateExpectation(predicate: complete, object: screen)
        if XCTWaiter.wait(for: [check], timeout: 15) != .completed {
            capture("unfinished")
            XCTFail("Incomplete stream: \(screen.value as? String ?? "unavailable")")
        }
        XCTAssertEqual(tab.frame, previous)
        let value = screen.value as? String ?? ""
        for row in 40...44 { XCTAssertTrue(value.contains("Row \(row). Stable response.")) }
        capture("stream")
        if app.frame.width >= 600 {
            XCUIDevice.shared.orientation = .landscapeLeft
            defer { XCUIDevice.shared.orientation = .portrait }
            wait(screen, "value CONTAINS 'Stream complete.'")
            XCTAssertGreaterThan(app.frame.width, app.frame.height)
            XCTAssertTrue(tab.isHittable && app.buttons["Hide sidebar"].isHittable)
            XCTAssertLessThanOrEqual(tab.frame.maxX, screen.frame.minX)
            capture("landscape")
        }
    }

    private func capture(_ name: String) {
        let picture = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        picture.name = name
        picture.lifetime = .keepAlways
        add(picture)
    }

    private func wait(_ element: XCUIElement, _ predicate: String) {
        let check = XCTNSPredicateExpectation(predicate: NSPredicate(format: predicate), object: element)
        XCTAssertEqual(XCTWaiter.wait(for: [check], timeout: 15), .completed, XCUIApplication().debugDescription)
    }
}
