#!/usr/bin/env python3
"""Give every recompiled module its own function table range in hod_manifest.toml.

ReXGlue puts a module's function table (guest address -> host function, twice the code size)
right after the module's image by default. Harmony of Despair's code DLLs sit back to back at fixed
addresses (dllAlucard ends where dllSoma starts), and default.xex's table covers 0x82980000 to
0x83700000, so the default tables overlap the DLLs and loading a character fails with "XEX image
range ... is in use". This script packs all tables into 0x8C000000-0x8FFFFFFF, which no module
of the game uses.

Table sizes come from the codegen output, so run it after a first codegen:
  python3 scripts/gen_dlc_modules.py        # if you have DLC
  rexglue codegen hod_manifest.toml
  python3 scripts/assign_function_tables.py
  rexglue codegen hod_manifest.toml         # again, with the new bases
Rerun it after gen_dlc_modules.py, which rewrites the DLC entries.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MANIFEST = ROOT / "hod_manifest.toml"
REGION_START = 0x8C000000
REGION_END = 0x90000000
THUNK_RESERVE = 0x10000


def table_size(out_dir: str) -> int:
    pch = ROOT / out_dir / "hod_pch.h"
    if not pch.is_file():
        sys.exit(f"{pch} not found: run rexglue codegen first")
    m = re.search(r"#define REX_CODE_SIZE (0x[0-9A-Fa-f]+)", pch.read_text())
    if not m:
        sys.exit(f"REX_CODE_SIZE missing in {pch}")
    size = (int(m.group(1), 16) + THUNK_RESERVE) * 2
    return (size + 0xFFFF) & ~0xFFFF


def main() -> int:
    lines = MANIFEST.read_text().splitlines()
    out = []
    block = None  # header of the [entrypoint] or [[modules]] block we are in
    base = REGION_START
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("["):
            block = stripped if stripped in ("[entrypoint]", "[[modules]]") else None
        if block and stripped.startswith("function_table_base"):
            continue  # replaced below
        out.append(line)
        if block and stripped.startswith("out_directory_path"):
            out_dir = stripped.split("=", 1)[1].strip().strip('"')
            size = table_size(out_dir)
            if base + size > REGION_END:
                sys.exit("function tables do not fit in 0x8C000000-0x8FFFFFFF")
            out.append(f"function_table_base = 0x{base:08X}")
            base += size
    MANIFEST.write_text("\n".join(out) + "\n")
    print(f"assigned function tables 0x{REGION_START:08X}-0x{base:08X}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
