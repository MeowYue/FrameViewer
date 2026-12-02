import XCTest

final class MirrorReviewTests: XCTestCase {
    @MainActor
    func testMirrorAnnotateAndReturn() throws {
        // tests/ios_mirror_test.py runs this on a dedicated simulator against an isolated exchange.
        let environment = ProcessInfo.processInfo.environment
        guard let origin = environment["FV_TEST_ORIGIN"], let token = environment["FV_TEST_TOKEN"],
              let rowID = environment["FV_TEST_ID"] else {
            throw XCTSkip("Run the simulator exchange fixture to exercise the complete mirror flow.")
        }
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launchArguments += ["-AppleLanguages", "(zh-Hans)", "-AppleLocale", "zh_CN"]
        app.launch()
        app.buttons["connectionSettings"].tap()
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
        fill(app.textFields["serverAddress"], origin)
        let secure = app.secureTextFields["serverToken"]
        fill(secure, token, masked: true)
        fill(app.textFields["mirrorTarget"], "192.0.2.41")
        app.buttons["saveConnection"].tap()
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
        for owner in [app, springboard] {
            let later = owner.buttons.matching(NSPredicate(format: "label IN %@", ["以后", "稍后", "Not Now"])).firstMatch
            if later.waitForExistence(timeout: 2) { later.tap(); break }
        }
        let row = app.buttons["review-" + rowID]
        XCTAssertTrue(row.waitForExistence(timeout: 30), app.debugDescription)
        let openReview = app.buttons["openReview"]
        if environment["FV_TEST_ARRIVALS"] == "1" {
            row.tap()
            openReview.tap()
            XCTAssertTrue(app.alerts["审阅操作失败"].waitForExistence(timeout: 20))
            XCTAssertTrue(app.staticTexts.containing(NSPredicate(format: "label CONTAINS 'SHA'")).firstMatch.exists)
            app.buttons["知道了"].tap()
            app.buttons["moreReviews"].tap()
            let older = app.buttons["review-" + (environment["FV_TEST_OLDER"] ?? "")]
            XCTAssertTrue(older.waitForExistence(timeout: 10))
            let updates = app.buttons["有新审阅，轻点查看"]
            XCTAssertTrue(updates.waitForExistence(timeout: 35), "The foreground mirror should check for arrivals.")
            XCTAssertTrue(older.exists, "Loading an arrival must preserve the current page.")
            updates.tap()
            XCTAssertTrue(app.buttons["moreReviews"].waitForExistence(timeout: 8))
            app.buttons["moreReviews"].tap()
        }
        row.tap()
        XCTAssertTrue(openReview.waitForExistence(timeout: 6))
        let sidebarHeading = app.staticTexts["duoLibrarySidebar"]
        XCTAssertTrue(sidebarHeading.exists && sidebarHeading.isHittable, "Unfold iPhone Duo. The shelf and selected detail must be visible together.")
        XCTAssertGreaterThan(openReview.frame.midX, row.frame.maxX)
        let epoch = try XCTUnwrap(Double(environment["FV_TEST_SUBMITTED"] ?? ""))
        let style = Date.FormatStyle(date: .abbreviated, time: .shortened, locale: Locale(identifier: "zh_CN"))
        let stamp = Date(timeIntervalSince1970: epoch).formatted(style)
        XCTAssertEqual(app.staticTexts["detailSubmittedAt"].label.filter { !$0.isWhitespace },
                       stamp.filter { !$0.isWhitespace }, "Show the server submission time in the device time zone.")
        try screenshot("Mirror")
        openReview.tap()

        let currentFrame = app.staticTexts["review.frame"]
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 45), app.debugDescription)
        let inspector = app.buttons["review.inspectorToggle"]
        if inspector.label == "展开检查器" { inspector.tap() }
        app.buttons["review.tool.查看"].tap()
        let next = app.buttons["下一帧"]
        let ready = NSPredicate(format: "enabled == YES")
        XCTAssertEqual(XCTWaiter.wait(for: [XCTNSPredicateExpectation(predicate: ready, object: next)], timeout: 30), .completed)
        let original = currentFrame.label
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
        start.press(forDuration: 0.15, thenDragTo: end)
        XCTAssertTrue(app.buttons["撤销本帧最后一条批注"].isEnabled, "A finger drag must persist a stroke.")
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
        next.tap()
        XCTAssertNotEqual(currentFrame.label, markedFrame)
        app.buttons["上一帧"].tap()
        XCTAssertEqual(currentFrame.label, markedFrame)
        inspector.tap()
        XCTAssertTrue(tools.isHittable)
        XCTAssertEqual(canvas.frame.width, widthWithInspector, accuracy: 1)
        XCTAssertEqual(currentFrame.label, markedFrame)
        XCTAssertTrue(app.buttons["review.tool.文字"].isSelected)
        XCTAssertTrue(app.buttons["撤销本帧最后一条批注"].isEnabled)
        app.buttons["review.send"].tap()
        let target = app.textFields["returnTarget"]
        XCTAssertTrue(target.waitForExistence(timeout: 8))
        // The isolated sender and the receiver both connect from loopback.
        XCTAssertEqual(target.value as? String, "127.0.0.1")
        fill(app.textFields["returnTitle"], "Mobile QA Return")
        app.buttons["submitReturn"].tap()
        XCTAssertTrue(app.staticTexts["交换服务器已接收审阅包"].waitForExistence(timeout: 60), app.debugDescription)
        try screenshot("Receipt")
        app.terminate()
        app.launch()
        app.buttons["savedShelf"].tap()
        XCTAssertTrue(row.waitForExistence(timeout: 10))
        row.tap()
        XCTAssertEqual(openReview.label, "打开审阅")
        XCTAssertTrue(app.staticTexts["Foot contact"].waitForExistence(timeout: 8))
        XCTAssertTrue(app.images["primaryPreview"].waitForExistence(timeout: 15))
        try screenshot("OfflineProject")
        openReview.tap()
        XCTAssertTrue(currentFrame.waitForExistence(timeout: 10))
        inspector.tap()
        app.terminate()
        app.launch()
        app.buttons["savedShelf"].tap()
        row.tap()
        openReview.tap()
        XCTAssertTrue(inspector.waitForExistence(timeout: 10))
        XCTAssertEqual(inspector.label, "展开检查器")
        XCTAssertFalse(tools.exists)
        inspector.tap()
        XCTAssertTrue(tools.isHittable)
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
        app.buttons["savedShelf"].tap()
        let row = app.buttons["review-" + rowID]
        XCTAssertTrue(row.waitForExistence(timeout: 10))
        row.tap()
        XCTAssertTrue(app.images["primaryPreview"].waitForExistence(timeout: 15))
        try screenshot("OfflineProject")
        app.buttons["openReview"].tap()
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
