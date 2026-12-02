"""Build the portable exchange server and Python review kit using the standard library."""
import argparse
from pathlib import Path
import tempfile
import zipfile


FILES = (
    "exchange/README.md", "exchange/server.py", "exchange/storage.py", "exchange/protocol.py",
    "exchange/status.html", "exchange/status.css", "exchange/status.js",
    "docs/review-package.md", "docs/review-package.schema.json", "tools/frameviewer_review.py",
)


def build(output):
    root = Path(__file__).resolve().parents[1]
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        assembled = Path(folder) / "exchange.zip"
        with zipfile.ZipFile(assembled, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            for name in FILES:
                archive.write(root / name, arcname=name)
        assembled.replace(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?", default=Path("dist/FrameViewer-exchange.zip"))
    build(parser.parse_args().output)
