"""Run with python3 tests/ios_timeline_test.py on macOS with Xcode and Mac Catalyst."""
from pathlib import Path
import platform
import subprocess
import tempfile


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    sdk = Path(subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip())
    support = sdk / "System/iOSSupport"
    with tempfile.TemporaryDirectory(prefix="frameviewer-av-timeline-") as folder:
        work = Path(folder)
        test = work / "timeline-test"
        subprocess.run(["xcrun", "--sdk", "macosx", "swiftc", "-sdk", sdk,
                        "-target", platform.machine() + "-apple-ios17.0-macabi",
                        "-F", support / "System/Library/Frameworks",
                        "-I", support / "usr/include", "-L", support / "usr/lib",
                        root / "ios/FrameViewerMobile/ReviewPackage.swift",
                        root / "ios/FrameViewerMobile/ReviewTimeline.swift",
                        root / "tests/ios_timeline_harness.swift", "-o", test], check=True, timeout=180)
        subprocess.run([test, work], check=True, timeout=65)
