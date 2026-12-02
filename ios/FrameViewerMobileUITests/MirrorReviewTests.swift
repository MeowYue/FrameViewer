import XCTest

final class MirrorReviewTests: XCTestCase {
    @MainActor
    func testMirrorAnnotateAndReturn() throws {
        // tests/ios_mirror_test.py runs this on a dedicated simulator against an isolated exchange.
        let environment = ProcessInfo.processInfo.environment
        guard let origin = environment["FV_TEST_ORIGIN"],
              let rowID = environment["FV_TEST_ID"] else {
            throw XCTSkip("Run the simulator exchange fixture to exercise the complete mirror flow.")
        }
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments += ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
        app.launch()
        app.buttons["connectionSettings"].tap()
        func fill(_ field: XCUIElement, _ value: String) {
            field.tap()
            field.typeKey("a", modifierFlags: .command)
            field.typeText(value)
        }
        fill(app.textFields["serverAddress"], origin)
        let secure = app.secureTextFields["serverToken"]
        secure.tap()
        secure.typeKey("a", modifierFlags: .command)
        secure.typeKey("v", modifierFlags: .command)
        fill(app.textFields["mirrorTarget"], "192.0.2.41")
        app.buttons["saveConnection"].tap()
        let row = app.buttons["review-" + rowID]
        XCTAssertTrue(row.waitForExistence(timeout: 30), app.debugDescription)
        screenshot("Mirror")
        row.tap()

        let currentFrame = app.staticTexts["review.frame"]
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 45), app.debugDescription)
        let next = app.buttons["下一帧"]
        let ready = NSPredicate(format: "enabled == YES")
        XCTAssertEqual(XCTWaiter.wait(for: [XCTNSPredicateExpectation(predicate: ready, object: next)], timeout: 30), .completed)
        let original = currentFrame.label
        next.tap()
        XCTAssertNotEqual(currentFrame.label, original)
        app.buttons["review.tool.画笔"].tap()
        let canvas = app.descendants(matching: .any)["reviewMarkupCanvas"]
        XCTAssertTrue(canvas.waitForExistence(timeout: 5))
        let start = canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.22, dy: 0.37))
        let end = canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.63, dy: 0.67))
        start.press(forDuration: 0.15, thenDragTo: end)
        XCTAssertTrue(app.buttons["撤销本帧最后一条批注"].isEnabled, "A finger drag must persist a stroke.")
        app.buttons["review.tool.文字"].tap()
        canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.23, dy: 0.24)).tap()
        let editor = app.textViews["markupTextEditor"]
        XCTAssertTrue(editor.waitForExistence(timeout: 4))
        editor.tap()
        editor.typeText("Timing note")
        app.buttons["markupTextSave"].tap()
        screenshot("Annotation")
        app.buttons["review.send"].tap()
        let target = app.textFields["returnTarget"]
        XCTAssertTrue(target.waitForExistence(timeout: 8))
        // The isolated sender and the receiver both connect from loopback.
        XCTAssertEqual(target.value as? String, "127.0.0.1")
        fill(app.textFields["returnTitle"], "Mobile QA Return")
        app.buttons["submitReturn"].tap()
        XCTAssertTrue(app.staticTexts["交换服务器已接收审阅包"].waitForExistence(timeout: 60), app.debugDescription)
        screenshot("Receipt")
        app.terminate()
        app.launch()
        app.buttons["已下载"].tap()
        XCTAssertTrue(row.waitForExistence(timeout: 10))
        row.tap()
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 10))
    }

    @MainActor
    private func screenshot(_ name: String) {
        let attachment = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }
}
