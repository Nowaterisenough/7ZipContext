"""Compare or refresh the vendored JX3DPS files. No network or sibling checkout needed to build."""
import argparse
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]
COMPONENT = Path("components/updates")
FILES = [COMPONENT / name for name in (
    "CMakeLists.txt", "archive_download.cpp", "archive_download.h", "github_feed.cpp", "github_feed.h",
    "notes_dialog.cpp", "notes_dialog.h", "release_notes.cpp", "release_notes.h", "update_session.h",
    "tests/update_tests.cpp",
)] + [Path("tools/release/notes_feed.py")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Path to the JX3DPS source tree")
    parser.add_argument("--write", action="store_true", help="Replace only the files listed in FILES")
    args = parser.parse_args()
    changed = []
    for rel in FILES:
        old, new = ROOT / rel, args.source / rel
        if not new.is_file():
            parser.error(f"Missing source file: {new}")
        if not old.exists() or new.read_bytes() != old.read_bytes():
            changed.append(rel)
    if args.write:
        for rel in changed:
            (ROOT / rel).parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(args.source / rel, ROOT / rel)
    print(f"{len(FILES)} files checked, {len(changed)} " + ("copied" if args.write else "different"))
    for rel in changed:
        print(rel)
    return int(bool(changed) and not args.write)


if __name__ == "__main__":
    raise SystemExit(main())
