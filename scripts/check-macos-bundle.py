"""Reject external SDK references or unresolved private libraries before release."""
import subprocess
import sys
from pathlib import Path

contents = Path(sys.argv[1]).resolve() / "Contents"
frameworks = contents / "Frameworks"
executable = contents / "MacOS"
binaries = [executable / "FrameViewer", executable / "FrameViewerMcp", *(contents / "PlugIns").rglob("*.dylib")]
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
        for marker, folder in (("@rpath/", frameworks), ("@loader_path/", binary.resolve().parent),
                               ("@executable_path/", executable)):
            if dep.startswith(marker):
                target = (folder / dep[len(marker):]).resolve()
                if contents in target.parents and target.is_file():
                    break
        else:
            sys.exit(f"{binary.name} has an unresolved dependency: {dep}")
