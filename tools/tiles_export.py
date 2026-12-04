#!/usr/bin/env python3
# Vendored from the pocket-mesh project's tools/tiles_export.py, unchanged.
# pocket-mesh is MIT-licensed, the same licence as this repo.
# SPDX-License-Identifier: MIT
"""tiles_export — take a raster MBTiles and write it in a form the device can read.

Two output modes
----------------
1. **tree** (default): `<out>/<z>/<x>/<y>.<ext>`. Easy to inspect, but 76k small files are slow to
   write on FAT32 (~11 files/s measured) and waste a 4 KB cluster each.
2. **pack** (`--pack`): `<out>/tiles.pack` (concatenated tile bytes, sorted z,x,y) plus
   `<out>/tiles.idx` (fixed 24-byte records: z u8, 3 pad, x u32, y u32, offset u64, length u32,
   little-endian). One sequential write, one file the firmware seeks in. **A pack must stay under
   4 GiB** (FAT32 file cap): z9-15 Slovenia is 945 MB; z9-17 would need two packs.

Both modes:
  * An MBTiles is a SQLite file with **TMS** row order, so y is flipped to XYZ on the way out.
  * The real format is sniffed from the tile bytes, not trusted from the metadata (the Slovenija
    ESRI Topo pack declares `png` and stores JPEGs — measured 2026-11-09).
  * Tile bytes are copied unchanged unless `--downsample N` is given and a tile is larger than N.
  * `manifest.json` and `attribution.txt` are written; the map screen must show the attribution.
  * `--max-tiles` exists for smoke tests; production runs leave it off.

Usage
  tiles_export.py SRC.mbtiles OUT [--min-zoom 9] [--max-zoom 15] [--downsample 256]
                  [--max-tiles N] [--pack] [--overwrite] [--dry-run]

Exit codes: 0 ok, 1 verification/write failure, 2 usage/input error.
"""

from __future__ import annotations

import argparse
import json
import sqlite3
import struct
import sys
from pathlib import Path

CHUNK_LOG = 5000
INDEX_RECORD = struct.Struct("<B3xIIQI")   # 24 B: z, x, y, offset, length


def metadata_of(db: sqlite3.Connection) -> dict[str, str]:
    return {str(k): str(v) for k, v in db.execute("select name, value from metadata")}


def extension_for(fmt: str) -> str:
    fmt = (fmt or "png").lower()
    return "jpg" if fmt in ("jpg", "jpeg") else fmt


def detect_format(db: sqlite3.Connection, lo: int, hi: int) -> str | None:
    """What the tiles really are, from the first tile's magic bytes.

    The metadata's ``format`` is not reliable: the Slovenija ESRI Topo pack declares ``png`` and
    stores JPEGs (measured 2026-11-09). The extension has to follow the bytes, because the device
    picks its decoder by extension.
    """
    row = db.execute(
        "select tile_data from tiles where zoom_level between ? and ? limit 1", (lo, hi)
    ).fetchone()
    if not row:
        return None
    data = bytes(row[0][:12])
    if data.startswith(b"\xff\xd8"):
        return "jpg"
    if data.startswith(b"\x89PNG\r\n\x1a\n"):
        return "png"
    if data.startswith(b"RIFF") and data[8:12] == b"WEBP":
        return "webp"
    return None


def read_pack_tile(out: Path, z: int, x: int, y: int) -> bytes | None:
    """Binary-search the index and return one tile. This is the reader contract for the firmware."""
    idx = (out / "tiles.idx").read_bytes()
    lo, hi = 0, len(idx) // INDEX_RECORD.size - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        rz, rx, ry, off, length = INDEX_RECORD.unpack_from(idx, mid * INDEX_RECORD.size)
        key, target = (rz, rx, ry), (z, x, y)
        if key == target:
            with (out / "tiles.pack").open("rb") as fh:
                fh.seek(off)
                return fh.read(length)
        if key < target:
            lo = mid + 1
        else:
            hi = mid - 1
    return None


def counts_by_zoom(db: sqlite3.Connection, lo: int, hi: int) -> dict[int, tuple[int, int]]:
    rows = db.execute(
        "select zoom_level, count(*), coalesce(sum(length(tile_data)), 0) from tiles"
        " where zoom_level between ? and ? group by zoom_level order by zoom_level",
        (lo, hi),
    )
    return {int(z): (int(n), int(b)) for z, n, b in rows}


def export(
    src: Path,
    out: Path,
    *,
    min_zoom: int,
    max_zoom: int,
    downsample: int | None,
    max_tiles: int | None,
    overwrite: bool,
    dry_run: bool,
    pack: bool = False,
) -> dict:
    if not src.is_file():
        raise ValueError(f"source not found: {src}")
    db = sqlite3.connect(f"file:{src}?mode=ro", uri=True)
    try:
        meta = metadata_of(db)
        declared = extension_for(meta.get("format", "png"))
        sniffed = detect_format(db, min_zoom, max_zoom)
        fmt = sniffed or declared
        if sniffed and sniffed != declared:
            print(f"  note: metadata says {declared}, tiles are {sniffed}; writing {fmt}", flush=True)
        per_zoom = counts_by_zoom(db, min_zoom, max_zoom)
        if not per_zoom:
            raise ValueError(f"no tiles in z{min_zoom}-{max_zoom} in {src.name}")

        total_plan = sum(n for n, _ in per_zoom.values())
        if max_tiles is not None:
            total_plan = min(total_plan, max_tiles)
        if not dry_run:
            out.mkdir(parents=True, exist_ok=True)
            if pack and (out / "tiles.pack").exists() and not overwrite:
                raise ValueError(f"{out / 'tiles.pack'} exists; pass --overwrite")

        written = 0
        written_bytes = 0
        per_zoom_written: dict[int, int] = {}
        pack_fh = idx_fh = None
        if pack and not dry_run:
            pack_fh = (out / "tiles.pack").open("wb")
            idx_fh = (out / "tiles.idx").open("wb")
        try:
            cur = db.execute(
                "select zoom_level, tile_column, tile_row, tile_data from tiles"
                " where zoom_level between ? and ?"
                # y = max - tms_row, so DESCENDING tms_row is ASCENDING XYZ y: the index must be
                # sorted by (z, x, y) for the firmware's binary search. (A pack written in TMS
                # order looks sorted by row and is NOT sorted by y — caught by the test.)
                " order by zoom_level, tile_column, tile_row desc",
                (min_zoom, max_zoom),
            )
            for z, x, tms_y, data in cur:
                if max_tiles is not None and written >= max_tiles:
                    break
                y = (1 << z) - 1 - tms_y          # TMS -> XYZ
                if dry_run:
                    written += 1
                    written_bytes += len(data)
                    per_zoom_written[z] = per_zoom_written.get(z, 0) + 1
                    continue
                payload = data
                if downsample is not None:
                    payload = _maybe_downsample(data, f".{fmt}", downsample)
                if pack:
                    idx_fh.write(INDEX_RECORD.pack(z, x, y, written_bytes, len(payload)))
                    pack_fh.write(payload)
                else:
                    tile = out / str(z) / str(x) / f"{y}.{fmt}"
                    if not overwrite and tile.exists():
                        written += 1
                        written_bytes += len(data)
                        per_zoom_written[z] = per_zoom_written.get(z, 0) + 1
                        continue
                    tile.parent.mkdir(parents=True, exist_ok=True)
                    tile.write_bytes(payload)
                written += 1
                written_bytes += len(payload)
                per_zoom_written[z] = per_zoom_written.get(z, 0) + 1
                if written % CHUNK_LOG == 0:
                    print(f"  {written}/{total_plan} tiles, {written_bytes / 1024 / 1024:.0f} MB",
                          flush=True)
        finally:
            if pack_fh is not None:
                pack_fh.close()
                idx_fh.close()

        manifest = {
            "source": src.name,
            "format": fmt,
            "format_declared": declared,
            "min_zoom": min_zoom,
            "max_zoom": max_zoom,
            "tiles": written,
            "bytes": written_bytes,
            "per_zoom": {str(z): {"tiles": n, "bytes": b} for z, (n, b) in per_zoom.items()},
            "per_zoom_written": {str(z): n for z, n in per_zoom_written.items()},
            "bounds": meta.get("bounds"),
            "attribution": meta.get("attribution") or meta.get("description") or "",
            "partial": max_tiles is not None and written < sum(n for n, _ in per_zoom.values()),
            "downsample": downsample,
        }
        if pack:
            manifest["pack"] = "tiles.pack"
            manifest["index"] = "tiles.idx"
            manifest["index_record_bytes"] = INDEX_RECORD.size
        if not dry_run:
            (out / "attribution.txt").write_text(
                (manifest["attribution"] or "Unknown source; attribution missing") + "\n",
                encoding="utf-8",
            )
            (out / "manifest.json").write_text(
                json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8"
            )
            # The firmware has no JSON parser; this is the same contract as key=value lines.
            (out / "meta.txt").write_text(
                "\n".join([
                    f"format={fmt}",
                    f"min_zoom={min_zoom}",
                    f"max_zoom={max_zoom}",
                    f"tiles={written}",
                    f"bytes={written_bytes}",
                    f"attribution={manifest['attribution'] or 'unknown'}",
                ]) + "\n",
                encoding="utf-8",
            )
        return manifest
    finally:
        db.close()


def _maybe_downsample(data: bytes, suffix: str, target: int | None) -> bytes:
    if target is None:
        return data
    from io import BytesIO

    from PIL import Image

    with Image.open(BytesIO(data)) as img:
        if max(img.size) <= target:
            return data
        img = img.convert("RGB")
        img.thumbnail((target, target), Image.LANCZOS)
        buf = BytesIO()
        if suffix.lower() in (".jpg", ".jpeg"):
            img.save(buf, format="JPEG", quality=88, optimize=True)
        else:
            img.save(buf, format="PNG", optimize=True)
        return buf.getvalue()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("src", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--min-zoom", type=int, default=9)
    ap.add_argument("--max-zoom", type=int, default=15)
    ap.add_argument("--downsample", type=int, default=None, metavar="PX")
    ap.add_argument("--max-tiles", type=int, default=None)
    ap.add_argument("--pack", action="store_true")
    ap.add_argument("--overwrite", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args(argv)
    if args.min_zoom < 0 or args.max_zoom > 24 or args.min_zoom > args.max_zoom:
        print("tiles_export: bad zoom range", file=sys.stderr)
        return 2
    try:
        m = export(
            args.src, args.out,
            min_zoom=args.min_zoom, max_zoom=args.max_zoom,
            downsample=args.downsample, max_tiles=args.max_tiles,
            overwrite=args.overwrite, dry_run=args.dry_run, pack=args.pack,
        )
    except (ValueError, OSError) as exc:
        print(f"tiles_export: {exc}", file=sys.stderr)
        return 2
    print(f"  ready: {m['tiles']} tiles, {m['bytes'] / 1024 / 1024:.0f} MB, fmt {m['format']},"
          f" z{m['min_zoom']}-{m['max_zoom']}" + (" (partial)" if m["partial"] else "")
          + (" [pack]" if args.pack else ""))
    for z in sorted(m["per_zoom_written"], key=int):
        print(f"    z{z}: {m['per_zoom_written'][z]} tiles, {m['per_zoom'][z]['bytes'] / 1024 / 1024:.0f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
