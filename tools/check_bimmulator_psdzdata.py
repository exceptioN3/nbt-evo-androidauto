#!/usr/bin/env python3
"""Preflight check: does a PSdZData tree satisfy bimmulator's pinned NBTevo X20511I set?

bimmulator (agent00jackson/bimmulator) boots only one verified firmware revision and
refuses everything else by SHA-256. This script applies the same three pins locally,
so a candidate extraction can be checked before `nix run .#idrive6 -- --prepare-only`.

It reads, never writes, and ships no BMW data.

Usage:
    python3 tools/check_bimmulator_psdzdata.py /path/to/psdzdata
    NBTEVO_PSDZDATA=/path/to/psdzdata python3 tools/check_bimmulator_psdzdata.py
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import sys
from pathlib import Path

# Copied from bimmulator tools/idrive6-launch.py (PACKAGES) + RELEASE.
RELEASE = "x20511i-007_030_001-v1"
PACKAGES = {
    "swfl_00002719.bin.007_030_001": "270957bf46bbdb21262c20068cd9c53e329c5ab6ff60a9e397aaea9a8f47cd31",
    "swfl_0000271a.bin.007_030_001": "c313315a499b2c0d49b90e541e74295cb45aebd46b6552a72afbe1dcdc06188d",
    "swfl_00002720.bin.007_030_001": "a9222a2432f5318f06aec563321832a3ba41fde60a4692cbb0cf34317b2f37e1",
}
# swfl_<id>.<class>.<version> -> id, so we can point at a same-id / other-version file.
NAME_RE = re.compile(r"^(swfl_[0-9a-f]{8})\.[^.]*\.(\d{3}_\d{3}_\d{3})$", re.IGNORECASE)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(4 * 1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("psdzdata", nargs="?", default=os.environ.get("NBTEVO_PSDZDATA"),
                        help="root of an extracted PSdZData tree (contains swe/swfl)")
    args = parser.parse_args()
    if not args.psdzdata:
        parser.error("give a PSdZData path or set NBTEVO_PSDZDATA")

    root = Path(args.psdzdata).expanduser() / "swe" / "swfl"
    print(f"bimmulator release : {RELEASE}")
    print(f"package directory  : {root}")
    if not root.is_dir():
        print(f"error: {root} is not a directory (expected <psdzdata>/swe/swfl)", file=sys.stderr)
        return 2

    present = {path.name.lower(): path for path in root.iterdir() if path.is_file()}
    ok = True
    for name, expected in PACKAGES.items():
        path = present.get(name.lower())
        if path is None:
            ok = False
            print(f"MISSING  {name}")
            sgbm = NAME_RE.match(name).group(1)
            others = sorted(n for n in present if n.startswith(sgbm.lower() + "."))
            if others:
                for other in others:
                    print(f"         found same id, other version: {present[other].name}")
            continue
        actual = sha256(path)
        if actual == expected:
            print(f"OK       {name}")
        else:
            ok = False
            print(f"MISMATCH {name}")
            print(f"         expected {expected}")
            print(f"         actual   {actual}")

    if ok:
        print("result: all three packages match; point psdzdata at this tree and run --prepare-only.")
        return 0
    print("result: not the pinned X20511I set. bimmulator will reject this extraction.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
