// Command-line entry point for ios_package_test.py. Link the production iOS
// package reader/writer directly so no simulator, app profile or device is used.
import Foundation

private enum CheckError: Error {
    case unexpectedSuccess, invalidFixture, unknownCommand
}

private func expectRejection(_ operation: () throws -> Void) throws {
    do { try operation() } catch { return }
    throw CheckError.unexpectedSuccess
}

private func expectCancellation(_ operation: () throws -> Void) throws {
    withUnsafeCurrentTask { $0?.cancel() }
    do { try operation() } catch is CancellationError { return }
    throw CheckError.unexpectedSuccess
}

@main
struct PackageHarness {
    static func main() async {
        do { try run() } catch {
            FileHandle.standardError.write(Data("Package harness failed: \(error)\n".utf8))
            exit(1)
        }
    }

    private static func run() throws {
        let args = CommandLine.arguments
        guard args.count >= 3 else { throw CheckError.unknownCommand }
        let path = URL(fileURLWithPath: args[2])
        let destination = args.count == 4 ? URL(fileURLWithPath: args[3]) : nil
        switch (args[1], destination) {
        case ("open-and-edit", let directory?):
            let project = try ReviewPackage.open(archive: path, into: directory)
            guard var marks = project.scene.annotations,
                  let original = marks.frames.first(where: { $0.frame == 7 }),
                  original.strokes.count == 1, original.texts?.count == 1 else { throw CheckError.invalidFixture }
            marks.edit(frame: 7) { frame in
                frame.strokes[0].width = 5.5
                frame.texts?[0].text = "提前一帧\n↗"
            }
            marks.edit(frame: 18) { frame in
                frame.strokes.append(PencilStroke(color: "#ff00ff00", width: 2, points: [17, 8, 20, 15]))
                frame.texts = [PencilText(index: 1, x: 20, y: 13, color: "#ffffffff",
                                          font_size: 24, text: "右手落下 🐈")]
            }
            var speed = project.scene.playbackSpeed
            speed.global = 1.75
            speed.ranges[0].rate = 0.375
            speed.ranges.append(ReviewSpeedRange(first: 21, last: 21, rate: 2.5))
            let marked = try project.saving(speed: speed).saving(marks)
            speed.ranges[0] = ReviewSpeedRange(first: -3, last: 20, rate: 0.375)
            _ = try marked.saving(speed: speed)
        case ("reopen-and-write", let archive?):
            try ReviewPackage.write(project: ReviewPackage.load(from: path), to: archive)
        case ("reject-open", let directory?):
            try expectRejection { _ = try ReviewPackage.open(archive: path, into: directory) }
        case ("reject-load", nil):
            try expectRejection { _ = try ReviewPackage.load(from: path) }
        case ("cancel-open", let directory?):
            try expectCancellation { _ = try ReviewPackage.open(archive: path, into: directory) }
        case ("cancel-write", let archive?):
            let project = try ReviewPackage.load(from: path)
            try expectCancellation { try ReviewPackage.write(project: project, to: archive) }
        default:
            throw CheckError.unknownCommand
        }
    }
}
