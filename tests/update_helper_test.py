"""Run the packaged-file handoff on fake apps in disposable directories."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


WINDOWS = os.name == "nt"
HELPER = Path(sys.argv[1]).resolve()
FIXTURE = Path(sys.argv[2]).resolve()
MANIFEST = "FrameViewer-files.txt"
VERSION = "FrameViewer-version.txt"
EXE = "FrameViewer.exe" if WINDOWS else "FrameViewer"


def binaries(root):
    return root if WINDOWS else root / "Contents/MacOS"


def install(root, version):
    files = binaries(root)
    files.mkdir(parents=True)
    shutil.copy2(FIXTURE, files / EXE)
    (files / VERSION).write_text(version + "\n", encoding="utf-8")
    if WINDOWS:
        shutil.copy2(HELPER, files / "FrameViewerUpdater.exe")
        (files / "licenses").mkdir()
        variable_file = f"licenses/{version}说明.txt"
        (files / variable_file).write_text(version, encoding="utf-8")
        content = [EXE, "FrameViewerUpdater.exe", MANIFEST, VERSION, variable_file]
        (files / MANIFEST).write_text("\n".join(content) + "\n", encoding="utf-8")
    else:
        (root / "Contents/Info.plist").write_text("<plist/>", encoding="utf-8")
        (files / "alias").symlink_to(VERSION)


class UpdateHelper(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="FrameViewer 更新 ")
        self.addCleanup(temp.cleanup)
        self.parent = Path(temp.name)
        self.target = self.parent / ("便携 版" if WINDOWS else "本机 版.app")
        self.stage = self.parent / ".frameviewer-update-abc123"
        self.incoming = self.stage / "payload"
        if not WINDOWS:
            self.incoming /= "FrameViewer.app"
        install(self.target, "old")
        install(self.incoming, "new")
        self.personal = self.target / "我的工程.frameview"
        self.personal.write_bytes(b"private")
        self.helper = self.stage / HELPER.name
        shutil.copy2(HELPER, self.helper)

    def tearDown(self):
        self.assertEqual(self.personal.read_bytes(), b"private")

    def start(self, pid=None):
        if pid is None:
            with subprocess.Popen([sys.executable, "-c", "input()"], stdin=subprocess.PIPE) as old:
                updater = self.start(old.pid)
                old.communicate(b"end\n", timeout=10)
                return updater
        return subprocess.Popen([self.helper, "--wait-pid", str(pid), "--target", self.target],
                                cwd=self.stage)

    def check_launch(self, expected):
        app = binaries(self.target)
        self.assertEqual((app / VERSION).read_text().strip(), expected)
        record = app / "launch-record.txt"
        deadline = time.monotonic() + 5
        while not record.exists() and time.monotonic() < deadline:
            time.sleep(.05)
        time.sleep(.1)  # Allow Windows to close the fixture process image.
        self.assertEqual(record.read_text().strip(), expected)
        if WINDOWS:
            for name in (app / MANIFEST).read_text(encoding="utf-8").splitlines():
                self.assertTrue((app / name).is_file(), name)
            self.assertEqual((app / f"licenses/{expected}说明.txt").read_text(), expected)
        else:
            self.assertTrue((app / "alias").is_symlink())
        self.assertEqual((self.stage / "installed").exists(), expected == "new")
        self.assertEqual((self.stage / "update-error.txt").exists(), expected != "new")

    def test_wait_swap_and_restart(self):
        with subprocess.Popen([sys.executable, "-c", "input()"], stdin=subprocess.PIPE) as old:
            updater = self.start(old.pid)
            time.sleep(.35)
            self.assertIsNone(updater.poll())
            self.assertEqual((binaries(self.target) / VERSION).read_text().strip(), "old")
            old.communicate(b"done\n", timeout=10)
        self.assertEqual(updater.wait(timeout=12), 0)
        self.check_launch("new")
        self.assertFalse((self.stage / "backup").exists())
        self.assertFalse((self.stage / "payload").exists())
        self.assertFalse((self.target / "licenses/old说明.txt").exists())

    def test_rollback_on_immediate_exit(self):
        (binaries(self.incoming) / VERSION).write_text("broken\n")
        self.assertEqual(self.start().wait(timeout=10), 1)
        self.check_launch("old")

    def test_invalid_payload(self):
        (binaries(self.incoming) / EXE).unlink()
        self.assertEqual(self.start().wait(timeout=10), 1)
        self.check_launch("old")

    def test_non_sibling_target(self):
        invalid = self.parent / "unrelated"
        invalid.mkdir()
        install(invalid / self.target.name, "old")
        code = subprocess.run([self.helper, "--wait-pid", str(os.getpid()), "--target", invalid / self.target.name],
                              timeout=4).returncode
        self.assertEqual(code, 2)

    @unittest.skipUnless(WINDOWS, "Windows portable manifests")
    def test_unmanaged_file_collision(self):
        conflict = self.target / "licenses/new说明.txt"
        conflict.write_bytes(b"personal")
        self.assertEqual(self.start().wait(timeout=10), 1)
        self.check_launch("old")
        self.assertEqual(conflict.read_bytes(), b"personal")

    @unittest.skipUnless(WINDOWS, "Windows file sharing")
    def test_locked_file_restores_partial_backup(self):
        with (self.target / "licenses/old说明.txt").open("rb"):
            self.assertEqual(self.start().wait(timeout=10), 1)
        self.check_launch("old")

    @unittest.skipUnless(WINDOWS, "Windows portable manifests")
    def test_manifest_traversal(self):
        outside = self.parent / "outside"
        outside.write_bytes(b"unrelated")
        with (self.target / MANIFEST).open("a", encoding="utf-8") as f:
            f.write("../outside\n")
        self.assertEqual(self.start().wait(timeout=10), 1)
        self.assertEqual(outside.read_bytes(), b"unrelated")
        self.check_launch("old")

    @unittest.skipIf(WINDOWS, "macOS application bundles")
    def test_symlinked_candidate(self):
        outside = self.parent / "unrelated.app"
        self.incoming.rename(outside)
        self.incoming.symlink_to(outside, target_is_directory=True)
        self.assertEqual(self.start().wait(timeout=10), 1)
        self.check_launch("old")
        self.assertEqual((binaries(outside) / VERSION).read_text().strip(), "new")


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1])
