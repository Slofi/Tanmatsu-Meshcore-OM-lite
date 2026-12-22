#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S552-N: check the Tanmatsu application.bin against the launcher's AppFS mapping ceiling.

The app is installed into the launcher's AppFS partition and started by the badge.team launcher, which maps
at most 50 x 64 KB = 3200 KB of an AppFS app ("appfsBlMmap", docs/PLAN.md section 6.3). ESP-IDF's own
app_check_size cannot express this: it only checks the build's smallest app partition (the Tanmatsu build
uses partition_tables/esp32p4-16mb-sizecheck.csv so that check no longer fails at the launcher's 2048 KB
OTA slot). This script is the real check, run by the Makefile after `idf.py build`.

The two output forms are:
  application.bin N KB of 3200 KB (P %)
  application.bin N KB is over the launcher's 3200 KB AppFS limit   (stderr, exit 1)

--limit-bytes is only for the armed proof: it lowers the comparison threshold while the report keeps describing
the launcher's real 3200 KB ceiling.
"""

from __future__ import annotations

import argparse
import os
import sys

# 50 x 64 KiB = 3200 KiB = 3,276,800 bytes.
LAUNCHER_LIMIT_KB = 3200
LAUNCHER_LIMIT_BYTES = LAUNCHER_LIMIT_KB * 1024


def main() -> int:
    parser = argparse.ArgumentParser(description="Check application.bin against the launcher AppFS limit")
    parser.add_argument("binary", help="path to build application.bin")
    parser.add_argument(
        "--limit-bytes",
        type=int,
        default=LAUNCHER_LIMIT_BYTES,
        help="comparison ceiling in bytes; only lowered for the armed proof (default: %(default)s)",
    )
    args = parser.parse_args()

    if args.limit_bytes <= 0:
        print("application.bin size check: --limit-bytes must be positive", file=sys.stderr)
        return 1
    try:
        size = os.path.getsize(args.binary)
    except OSError as exc:
        print(f"application.bin size check: cannot stat {args.binary}: {exc}", file=sys.stderr)
        return 1

    name = os.path.basename(args.binary)
    # Whole KB as this project reports it (2,072,672 B = 2024 KB); the exact byte count decides pass/fail.
    size_kb = size // 1024
    percent = round(size * 100 / LAUNCHER_LIMIT_BYTES)
    print(f"{name} {size_kb} KB of {LAUNCHER_LIMIT_KB} KB ({percent} %)", flush=True)

    if size > args.limit_bytes:
        msg = f"{name} {size_kb} KB is over the launcher's {LAUNCHER_LIMIT_KB} KB AppFS limit"
        if args.limit_bytes != LAUNCHER_LIMIT_BYTES:
            msg += f" (armed check threshold: {args.limit_bytes} B)"
        print(msg, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
