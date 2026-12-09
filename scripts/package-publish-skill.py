"""Package the independently installable Codex skill. Use --sync-client after editing the standalone CLI."""
import argparse
from pathlib import Path
import shutil
import zipfile

NAME = "frameviewer-publish-review"
ROOT = Path(__file__).resolve().parents[1]
SKILL = ROOT / "skills" / NAME
FILES = ("SKILL.md", "scripts/frameviewer_review.py")


def build(output, sync=False):
    # Both public paths are standalone downloads, including on Windows where
    # ordinary Git checkouts cannot safely assume symlink support.
    canonical = ROOT / "tools/frameviewer_review.py"
    bundled = SKILL / "scripts/frameviewer_review.py"
    if sync:
        shutil.copyfile(canonical, bundled)
    if bundled.read_bytes() != canonical.read_bytes():
        raise SystemExit("Skill CLI is stale. Run scripts/package-publish-skill.py --sync-client and commit both files.")
    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for filename in FILES:
            archive.write(SKILL / filename, f"{NAME}/{filename}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, nargs="?", default=Path("dist") / (NAME + ".zip"))
    parser.add_argument("--sync-client", action="store_true",
                        help="Copy the current tools/frameviewer_review.py into the skill before packaging")
    args = parser.parse_args()
    build(args.output, args.sync_client)
