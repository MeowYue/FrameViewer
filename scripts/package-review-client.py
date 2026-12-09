"""Assemble the standalone Python review client, quick start and package specification."""
import argparse
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile

ROOT = Path(__file__).resolve().parents[1]


def build(output):
    output.parent.mkdir(parents=True, exist_ok=True)
    with ZipFile(output, "w", compression=ZIP_DEFLATED) as archive:
        archive.write(ROOT / "packaging/review-client/README.md", "README.md")
        for name in ("tools/frameviewer_review.py", "docs/review-package.md", "docs/review-package.schema.json"):
            archive.write(ROOT / name, name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?", default=Path("dist/FrameViewer-review-client-python.zip"))
    build(parser.parse_args().output)
