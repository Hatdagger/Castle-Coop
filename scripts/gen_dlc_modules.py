#!/usr/bin/env python3
"""Write a [[modules]] entry for every DLC code DLL into hod_manifest.toml.

scripts/setup_assets.sh unpacks each DLC package to assets/dlc/<package id>/.
Codegen needs the DLLs inside the game root, so file_path points there. The
game itself loads them from the content drive it mounts for the package
(for example "dlc1:\\dll\\enemy\\DLL_FCbat.dll"). ReXGlue drops the drive
name when it matches a loaded XEX to a recompiled module, so guest_path is
the path inside the package.

Run from anywhere: python3 scripts/gen_dlc_modules.py
The entries go between the BEGIN/END DLC markers and are replaced each run.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "hod_manifest.toml"
DLC = ROOT / "assets" / "dlc"
BEGIN = "# BEGIN DLC MODULES (scripts/gen_dlc_modules.py)"
END = "# END DLC MODULES"


def main() -> int:
    if not DLC.is_dir():
        print(f"{DLC} not found; run scripts/setup_assets.sh first", file=sys.stderr)
        return 1
    dlls = sorted(p for p in DLC.rglob("*") if p.suffix.lower() == ".dll")
    seen = {}
    blocks = [BEGIN]
    for dll in dlls:
        pkg = dll.relative_to(DLC).parts[0]
        guest = dll.relative_to(DLC / pkg).as_posix()
        key = guest.lower()
        if key in seen:
            print(f"duplicate guest path {guest} in {pkg} and {seen[key]}", file=sys.stderr)
            return 1
        seen[key] = pkg
        out = "generated/dlc_" + re.sub(r"[ .]", "_", dll.stem.lower())
        blocks.append(
            "\n[[modules]]\n"
            f'guest_path = "{guest}"\n'
            f'file_path = "{dll.relative_to(ROOT).as_posix()}"\n'
            f'out_directory_path = "{out}"\n'
            "includes = []"
        )
    blocks.append("\n" + END)
    section = "\n".join(blocks)

    text = MANIFEST.read_text()
    if BEGIN in text:
        text = re.sub(re.escape(BEGIN) + r".*?" + re.escape(END), lambda _: section, text, flags=re.S)
    else:
        text = text.rstrip("\n") + "\n\n" + section + "\n"
    MANIFEST.write_text(text)
    print(f"wrote {len(dlls)} DLC modules to {MANIFEST.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
