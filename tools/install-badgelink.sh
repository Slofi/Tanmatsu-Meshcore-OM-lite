#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Install an OM Lite image on the Tanmatsu over BadgeLink, and start it ONLY after the image read back from the
# device matches the file byte for byte. (S525, Claude, on Filip's "go for both".)
#
# Why the retry: in S525 the BadgeLink DOWNLOAD came back short twice (v90: 1,716,224 of 1,793,360 B; v94 try 1:
# 1,040,384 of 1,812,064 B) while the upload was fine (v94 try 2 matched in full, v90 booted). A short readback
# is therefore re-read, not re-uploaded; the app is never started on a readback that does not match.
#
# Usage: tools/install-badgelink.sh <image.bin> <version>
#   The device must be in BadgeLink mode. BADGELINK (default ~/dev/badgelink/badgelink.sh) and TRIES (default 3)
#   can be set in the environment. Exit codes: 0 installed + started, 1 usage, 2 upload failed, 3 no matching
#   readback after TRIES reads (the app is NOT started), 4 start failed.
set -u

img="${1:-}"
ver="${2:-}"
bl="${BADGELINK:-$HOME/dev/badgelink/badgelink.sh}"
tries="${TRIES:-3}"

if [ -z "$img" ] || [ -z "$ver" ] || [ ! -f "$img" ]; then
    echo "usage: $0 <image.bin> <version>   (device in BadgeLink mode)" >&2
    exit 1
fi
case "$ver" in *[!0-9]*) echo "version must be a number, got '$ver'" >&2; exit 1 ;; esac

size=$(stat -c %s "$img")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo "image   $img"
echo "size    $size B, sha256 $(sha256sum "$img" | cut -c1-16)..."
echo "upload  om-lite \"OM Lite\" version $ver"
if ! "$bl" appfs upload om-lite "OM Lite" "$ver" "$img" > "$work/upload.log" 2>&1 \
   || ! grep -q "Done!" "$work/upload.log"; then
    echo "UPLOAD FAILED; last lines:" >&2
    tail -c 400 "$work/upload.log" | tr '\r' '\n' | tail -5 >&2
    exit 2
fi

ok=0
for t in $(seq 1 "$tries"); do
    rm -f "$work/rb.bin"
    "$bl" appfs download om-lite "$work/rb.bin" > "$work/dl.log" 2>&1
    got=$(stat -c %s "$work/rb.bin" 2>/dev/null || echo 0)
    # The AppFS slot may be padded past the image: compare the image's own length, but only when at least that
    # much came back (a short read must never pass as a prefix match).
    if [ "$got" -ge "$size" ] && head -c "$size" "$work/rb.bin" | cmp -s - "$img"; then
        echo "readback try $t: $got B, IDENTICAL"
        ok=1
        break
    fi
    echo "readback try $t: $got B, not a full match, reading again"
done

if [ "$ok" -ne 1 ]; then
    echo "NO MATCHING READBACK after $tries reads: the app was NOT started. The device stays in BadgeLink mode." >&2
    exit 3
fi

"$bl" appfs list 2>&1 | grep om-lite
if ! "$bl" start om-lite > "$work/start.log" 2>&1; then
    echo "START FAILED; last lines:" >&2
    tail -5 "$work/start.log" >&2
    exit 4
fi
echo "started $(date '+%F %H:%M:%S')"
exit 0
