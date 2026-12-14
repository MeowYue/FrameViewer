"""Reject external SDK references or unresolved private libraries before release."""
import subprocess
import sys
from pathlib import Path

contents = Path(sys.argv[1]).resolve() / "Contents"
frameworks = contents / "Frameworks"
executable = contents / "MacOS"
helper = contents / "Helpers/FrameViewerUpdater"
binaries = [executable / "FrameViewer", helper, *(contents / "PlugIns").rglob("*.dylib")]
binaries.extend(path for path in frameworks.glob("*.dylib") if not path.is_symlink())
binaries.extend(path / path.stem for path in frameworks.glob("*.framework"))
for binary in binaries:
    description = subprocess.check_output(["otool", "-L", str(binary)], text=True)
    for line in description.splitlines():
        if not line.startswith("\t"):
            continue
        dep = line.strip().split(" (compatibility version")[0]
        if dep.startswith(("/System/Library/", "/usr/lib/")):
            continue
        if binary == helper:
            sys.exit(f"The updater must run outside the bundle but depends on {dep}")
        for marker, folder in (("@rpath/", frameworks), ("@loader_path/", binary.resolve().parent),
                               ("@executable_path/", executable)):
            if dep.startswith(marker):
                target = (folder / dep[len(marker):]).resolve()
                if contents in target.parents and target.is_file():
                    break
        else:
            sys.exit(f"{binary.name} has an unresolved dependency: {dep}")
