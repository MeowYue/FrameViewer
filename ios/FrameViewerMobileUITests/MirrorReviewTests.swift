import XCTest

final class MirrorReviewTests: XCTestCase {
    @MainActor
    func testMirrorAnnotateAndReturn() throws {
        // tests/ios_mirror_test.py runs this on a dedicated simulator against an isolated exchange.
        let environment = ProcessInfo.processInfo.environment
        guard let origin = environment["FV_TEST_ORIGIN"], let token = environment["FV_TEST_TOKEN"],
              let rowID = environment["FV_TEST_ID"], let otherID = environment["FV_TEST_OTHER_TARGET_ID"] else {
            throw XCTSkip("Run the simulator exchange fixture to exercise the complete mirror flow.")
        }
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments += ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
        app.launch()
        func fill(_ field: XCUIElement, _ value: String, masked: Bool = false) {
            field.coordinate(withNormalizedOffset: CGVector(dx: 0.98, dy: 0.5)).tap()
            if let old = field.value as? String, old != field.placeholderValue, !old.isEmpty {
                field.typeText(String(repeating: XCUIKeyboardKey.delete.rawValue, count: old.count))
            }
            field.typeText(value)
            if masked {
                XCTAssertEqual((field.value as? String)?.count, value.count, "Expected the masked test token.")
            } else {
                XCTAssertEqual(field.value as? String, value)
            }
        }
        let schema = app.textFields["serverAddress"]
        let secure = app.secureTextFields["serverToken"]
        let mirrorTarget = app.textFields["mirrorTarget"]
        let connect = app.buttons["saveConnection"]
        let title = app.staticTexts["serverReviewListTitle"]
        let currentFrame = app.staticTexts["review.frame"]
        let row = app.buttons["review-" + rowID]
        let older = app.buttons["review-" + (environment["FV_TEST_OLDER"] ?? "")]
        let otherRow = app.buttons["review-" + otherID]
        let rowInfo = app.buttons["reviewInfo-" + rowID]

        XCTAssertTrue(schema.waitForExistence(timeout: 8), "A fresh install must open the connection form.")
        XCTAssertFalse(title.exists)
        try screenshot("Connect")
        fill(schema, origin)
        fill(mirrorTarget, "192.0.2.42")
        fill(secure, "invalid-fixture-token", masked: true)
        connect.tap()
        let connectionError = app.staticTexts["connectionError"]
        XCTAssertTrue(connectionError.waitForExistence(timeout: 12))
        XCTAssertTrue(connectionError.label.contains("令牌"))
        XCTAssertTrue(connect.isHittable)
        XCTAssertFalse(title.exists)
        app.terminate()
        app.launch()
        XCTAssertTrue(schema.waitForExistence(timeout: 8), "Rejected credentials must not become the saved connection.")
        fill(schema, origin)
        fill(mirrorTarget, "192.0.2.42")
        fill(secure, token, masked: true)
        connect.tap()
        XCTAssertTrue(otherRow.waitForExistence(timeout: 20))
        XCTAssertTrue(title.isHittable)
        XCTAssertFalse(currentFrame.exists, "Connecting must stop at the review list.")
        XCTAssertFalse(row.exists)

        // With an empty cache, seeing the row again requires the saved connection and its Keychain token.
        app.terminate()
        app.launch()
        XCTAssertTrue(otherRow.waitForExistence(timeout: 20))
        otherRow.tap()
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 30), "One tap should download and open the review.")
        app.buttons["review.backToList"].tap()
        app.buttons["connectionSettings"].tap()
        fill(mirrorTarget, "192.0.2.41")
        fill(secure, "invalid-fixture-token", masked: true)
        connect.tap()
        XCTAssertTrue(connectionError.waitForExistence(timeout: 12))
        app.buttons["取消"].tap()
        XCTAssertTrue(otherRow.waitForExistence(timeout: 8))
        XCTAssertFalse(row.exists)
        app.buttons["connectionSettings"].tap()
        XCTAssertEqual(mirrorTarget.value as? String, "192.0.2.42")
        XCTAssertEqual((secure.value as? String)?.count, token.count)
        fill(mirrorTarget, "192.0.2.41")
        connect.tap()
        XCTAssertTrue(row.waitForExistence(timeout: 25), app.debugDescription)
        XCTAssertFalse(otherRow.exists, "A cached review from another target must stay out of the new target's list.")
        XCTAssertTrue(title.isHittable)
        XCTAssertFalse(currentFrame.exists)
        if environment["FV_TEST_ARRIVALS"] == "1" {
            row.tap()
            XCTAssertTrue(app.alerts["审阅操作失败"].waitForExistence(timeout: 20))
            XCTAssertTrue(app.staticTexts.containing(NSPredicate(format: "label CONTAINS 'SHA'")).firstMatch.exists)
            app.buttons["知道了"].tap()
            app.buttons["moreReviews"].tap()
            XCTAssertTrue(older.waitForExistence(timeout: 10))
            let updates = app.buttons["有新审阅，轻点查看"]
            XCTAssertTrue(updates.waitForExistence(timeout: 35), "The foreground mirror should check for arrivals.")
            XCTAssertTrue(older.exists, "Loading an arrival must preserve the current page.")
            updates.tap()
            XCTAssertTrue(app.buttons["moreReviews"].waitForExistence(timeout: 8))
            app.buttons["moreReviews"].tap()
        }
        XCTAssertTrue(older.waitForExistence(timeout: 10))
        try screenshot("Mirror")
        rowInfo.tap()
        let epoch = try XCTUnwrap(Double(environment["FV_TEST_SUBMITTED"] ?? ""))
        let style = Date.FormatStyle(date: .abbreviated, time: .shortened, locale: Locale(identifier: "zh_CN"))
        let stamp = Date(timeIntervalSince1970: epoch).formatted(style)
        XCTAssertEqual(app.staticTexts["detailSubmittedAt"].label.filter { !$0.isWhitespace },
                       stamp.filter { !$0.isWhitespace }, "Show the server submission time in the device time zone.")
        app.buttons["reviewInfoDone"].tap()
        row.tap()
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 45), app.debugDescription)
        let inspector = app.buttons["review.inspectorToggle"]
        if inspector.label == "展开检查器" { inspector.tap() }
        app.buttons["review.tool.查看"].tap()
        let next = app.buttons["下一帧"]
        let ready = NSPredicate(format: "enabled == YES")
        XCTAssertEqual(XCTWaiter.wait(for: [XCTNSPredicateExpectation(predicate: ready, object: next)], timeout: 30), .completed)
        let original = currentFrame.label
        let speed = app.buttons["review.globalSpeed"]
        speed.tap()
        app.buttons["2×"].tap()
        speed.tap()
        app.buttons["设置局部倍速…"].tap()
        app.buttons["review.saveSpeed"].tap()
        let band = app.buttons["review.speedBand"]
        let rangeStart = band.coordinate(withNormalizedOffset: CGVector(dx: 0.36, dy: 0.5))
        let rangeEnd = band.coordinate(withNormalizedOffset: CGVector(dx: 0.70, dy: 0.5))
        rangeStart.press(forDuration: 0.1, thenDragTo: rangeEnd)
        let firstField = app.textFields["review.speedFirst"]
        let lastField = app.textFields["review.speedLast"]
        let selectedFirst = try XCTUnwrap(firstField.value as? String)
        let selectedLast = try XCTUnwrap(lastField.value as? String)
        XCTAssertGreaterThan(try XCTUnwrap(Int(selectedLast)), try XCTUnwrap(Int(selectedFirst)))
        func replaceNumber(_ field: XCUIElement, with value: String) {
            field.tap()
            field.typeKey("a", modifierFlags: .command)
            field.typeText(value)
            XCTAssertEqual(field.value as? String, value)
        }
        replaceNumber(firstField, with: "0")
        XCTAssertFalse(app.buttons["review.saveSpeed"].isEnabled, "Overlapping the first speed region must be rejected.")
        replaceNumber(firstField, with: selectedFirst)
        replaceNumber(app.textFields["review.speedFactor"], with: "2.25")
        app.buttons["review.saveSpeed"].tap()
        next.tap()
        let stepped = XCTNSPredicateExpectation(predicate: NSPredicate(format: "label != %@", original), object: currentFrame)
        XCTAssertEqual(XCTWaiter.wait(for: [stepped], timeout: 6), .completed)
        app.buttons["review.tool.画笔"].tap()
        let canvas = app.descendants(matching: .any)["reviewMarkupCanvas"]
        XCTAssertTrue(canvas.waitForExistence(timeout: 5))
        let tools = app.staticTexts["review.tools"]
        XCTAssertTrue(tools.isHittable)
        let sideBySide = canvas.frame.maxX <= tools.frame.minX + 1
        let stacked = canvas.frame.maxY <= tools.frame.minY + 1
        XCTAssertTrue(sideBySide || stacked, "The canvas and tools must occupy separate areas of the unfolded display.")
        let start = canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.22, dy: 0.37))
        let end = canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.63, dy: 0.67))
        let undo = app.buttons["review.undoMarkup"]
        let marks = app.descendants(matching: .any)["review.annotationBand"]
        start.press(forDuration: 0.15, thenDragTo: end)
        XCTAssertTrue(undo.isEnabled, "A finger drag must persist a stroke.")
        XCTAssertTrue(marks.exists, "A marked frame must appear on the timeline.")
        undo.tap()
        XCTAssertFalse(undo.isEnabled, "Undo must remove the most recent addition.")
        XCTAssertFalse(marks.exists, "Removing the last mark must clear its timeline indicator.")
        start.press(forDuration: 0.15, thenDragTo: end)
        let dot = canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.8, dy: 0.25))
        dot.tap()
        app.buttons["review.tool.橡皮擦"].tap()
        start.tap()
        XCTAssertTrue(marks.exists, "Erasing one stroke must leave the other mark in the frame.")
        dot.tap()
        XCTAssertFalse(marks.exists, "Erasing the remaining dot must remove the last mark.")
        XCTAssertTrue(undo.isEnabled, "An empty frame must still allow undoing an erasure.")
        undo.tap()
        XCTAssertTrue(marks.exists, "Undo must restore the dot and its timeline indicator.")
        undo.tap()
        app.buttons["review.tool.文字"].tap()
        canvas.coordinate(withNormalizedOffset: CGVector(dx: 0.23, dy: 0.24)).tap()
        let editor = app.textViews["markupTextEditor"]
        XCTAssertTrue(editor.waitForExistence(timeout: 4))
        editor.tap()
        editor.typeText("Timing note")
        app.buttons["markupTextSave"].tap()
        try screenshot("Annotation")
        let markedFrame = currentFrame.label
        let widthWithInspector = canvas.frame.width
        XCTAssertEqual(inspector.label, "收起检查器")
        inspector.tap()
        XCTAssertEqual(inspector.label, "展开检查器")
        XCTAssertFalse(tools.exists)
        XCTAssertEqual(currentFrame.label, markedFrame)
        if sideBySide {
            XCTAssertGreaterThan(canvas.frame.width, widthWithInspector + 32,
                                 "Hiding the inspector should give the actual video and annotation canvas more width.")
        }
        XCTAssertTrue(app.buttons["播放"].isHittable)
        try screenshot("InspectorCollapsed")
        app.buttons["上一帧"].tap()
        XCTAssertEqual(currentFrame.label, original)
        next.tap()
        XCTAssertEqual(currentFrame.label, markedFrame)
        inspector.tap()
        XCTAssertTrue(tools.isHittable)
        XCTAssertEqual(canvas.frame.width, widthWithInspector, accuracy: 1)
        XCTAssertEqual(currentFrame.label, markedFrame)
        XCTAssertTrue(app.buttons["review.tool.文字"].isSelected)
        XCTAssertTrue(undo.isEnabled)
        app.buttons["review.send"].tap()
        let target = app.textFields["returnTarget"]
        XCTAssertTrue(target.waitForExistence(timeout: 8))
        // The isolated sender and the receiver both connect from loopback.
        XCTAssertEqual(target.value as? String, "127.0.0.1")
        fill(app.textFields["returnTitle"], "Mobile QA Return")
        app.buttons["submitReturn"].tap()
        XCTAssertTrue(app.staticTexts["交换服务器已接收审阅包"].waitForExistence(timeout: 60), app.debugDescription)
        try screenshot("Receipt")
        app.buttons["完成"].tap()
        app.buttons["review.backToList"].tap()
        app.buttons["刷新审阅列表"].tap()
        let offline = XCTNSPredicateExpectation(predicate: NSPredicate(format: "exists == NO"), object: older)
        XCTAssertEqual(XCTWaiter.wait(for: [offline], timeout: 15), .completed)
        XCTAssertTrue(row.exists)
        XCTAssertFalse(otherRow.exists)
        app.terminate()
        app.launch()
        XCTAssertTrue(row.waitForExistence(timeout: 10), "The current target's cached review must survive an offline launch.")
        XCTAssertTrue(title.isHittable)
        XCTAssertFalse(otherRow.exists)
        XCTAssertFalse(older.exists)
        rowInfo.tap()
        XCTAssertTrue(app.staticTexts["Foot contact"].waitForExistence(timeout: 8))
        XCTAssertTrue(app.images["primaryPreview"].waitForExistence(timeout: 15))
        try screenshot("OfflineProject")
        app.buttons["reviewInfoDone"].tap()
        row.tap()
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 10))
        inspector.tap()
        app.terminate()
        app.launch()
        XCTAssertTrue(row.waitForExistence(timeout: 10))
        row.tap()
        XCTAssertTrue(inspector.waitForExistence(timeout: 10))
        XCTAssertEqual(inspector.label, "展开检查器")
        XCTAssertFalse(tools.exists)
        inspector.tap()
        XCTAssertTrue(tools.isHittable)
        app.buttons["review.backToList"].tap()
        let signals = try captureFolder()
        try Data().write(to: signals.appendingPathComponent("resume-exchange"), options: .atomic)
        let listening = XCTNSPredicateExpectation(predicate: NSPredicate { _, _ in
            FileManager.default.fileExists(atPath: signals.appendingPathComponent("exchange-online").path)
        }, object: nil)
        XCTAssertEqual(XCTWaiter.wait(for: [listening], timeout: 10), .completed)
        app.buttons["刷新审阅列表"].tap()
        if environment["FV_TEST_ARRIVALS"] == "1" {
            XCTAssertTrue(app.buttons["moreReviews"].waitForExistence(timeout: 12))
            app.buttons["moreReviews"].tap()
        }
        XCTAssertTrue(older.waitForExistence(timeout: 12), "A recovered server should make its undownloaded reviews visible again.")
        XCTAssertFalse(otherRow.exists)
    }

    @MainActor
    func testUnfoldedPortraitOfSavedReview() throws {
        guard ProcessInfo.processInfo.environment["FV_TEST_PORTRAIT"] == "1",
              let rowID = ProcessInfo.processInfo.environment["FV_TEST_ID"] else {
            throw XCTSkip("Run with --manual-portrait to check the unfolded inner display in both orientations.")
        }
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments += ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
        app.launch()
        let row = app.buttons["review-" + rowID]
        XCTAssertTrue(row.waitForExistence(timeout: 10))
        app.buttons["reviewInfo-" + rowID].tap()
        XCTAssertTrue(app.images["primaryPreview"].waitForExistence(timeout: 15))
        try screenshot("OfflineProject")
        app.buttons["reviewInfoDone"].tap()
        row.tap()
        let frame = app.staticTexts["review.frame"]
        XCTAssertTrue(frame.waitForExistence(timeout: 10))
        let next = app.buttons["下一帧"]
        let before = frame.label
        next.tap()
        let stepped = XCTNSPredicateExpectation(predicate: NSPredicate(format: "label != %@", before), object: frame)
        XCTAssertEqual(XCTWaiter.wait(for: [stepped], timeout: 8), .completed)
        let chosen = frame.label
        app.buttons["review.tool.画笔"].tap()
        let canvas = app.descendants(matching: .any)["reviewMarkupCanvas"]
        let tools = app.staticTexts["review.tools"]
        app.buttons["review.tool.文字"].tap()
        try screenshot("Annotation")
        let signals = try captureFolder()
        try Data(chosen.utf8).write(to: signals.appendingPathComponent("rotate-portrait.signal"), options: .atomic)
        let portrait = XCTNSPredicateExpectation(predicate: NSPredicate { _, _ in
            tools.isHittable && canvas.frame.maxY <= min(tools.frame.minY, next.frame.minY) + 1
        }, object: nil)
        let rotated = XCTWaiter.wait(for: [portrait], timeout: 100)
        try screenshot("PortraitWorkspace")
        XCTAssertEqual(rotated, .completed, "Portrait geometry: canvas \(canvas.frame), tools \(tools.frame), transport \(next.frame)")
        XCTAssertEqual(frame.label, chosen)
        XCTAssertLessThan(next.frame.midX, tools.frame.minX)
        XCTAssertLessThan(canvas.frame.minX, next.frame.midX)
        XCTAssertGreaterThan(canvas.frame.maxX, tools.frame.midX)
        try Data(chosen.utf8).write(to: signals.appendingPathComponent("restore-landscape.signal"), options: .atomic)
        let landscape = XCTNSPredicateExpectation(predicate: NSPredicate { _, _ in
            tools.isHittable && canvas.frame.maxX <= tools.frame.minX + 1
        }, object: nil)
        XCTAssertEqual(XCTWaiter.wait(for: [landscape], timeout: 100), .completed)
        XCTAssertEqual(frame.label, chosen)
        app.buttons["review.tool.文字"].tap()
        try screenshot("Annotation")
    }

    private func captureFolder() throws -> URL {
        let key = try XCTUnwrap(ProcessInfo.processInfo.environment["FV_TEST_CAPTURE"])
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let folder = documents.appendingPathComponent(key, isDirectory: true)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        return folder
    }

    @MainActor
    private func screenshot(_ name: String) throws {
        // XCUIScreen.main still captures the powered-down outer panel while Duo is open.
        let folder = try captureFolder()
        let response = folder.appendingPathComponent(name + ".png")
        defer { try? FileManager.default.removeItem(at: response) }
        try Data().write(to: folder.appendingPathComponent(name + ".capture"), options: .atomic)
        let ready = XCTNSPredicateExpectation(predicate: NSPredicate { _, _ in
            FileManager.default.fileExists(atPath: response.path)
        }, object: nil)
        XCTAssertEqual(XCTWaiter.wait(for: [ready], timeout: 20), .completed)
        let attachment = XCTAttachment(data: try Data(contentsOf: response), uniformTypeIdentifier: "public.png")
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }
}
