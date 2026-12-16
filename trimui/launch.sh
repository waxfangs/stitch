#!/bin/sh
# STITCH on the stock TrimUI system (Brick Pro).
# Everything STITCH writes (finished videos, logs) stays in this folder.
DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR" || exit 1
export LD_LIBRARY_PATH="$DIR/lib:/usr/trimui/lib:/usr/lib:$LD_LIBRARY_PATH"
export HOME="$DIR"
chmod +x ./stitch 2>/dev/null
mkdir -p output
for l in stitch-log launch-log; do [ -f $l.txt ] && mv -f $l.txt $l-last-time.txt; done

# SKIFF, GRAFT or RASTER already know this pad's buttons? Borrow them.
for app in SKIFF GRAFT RASTER; do
    if [ ! -f "$DIR/pad.cfg" ] && [ -f "$DIR/../$app/pad.cfg" ]; then
        cp "$DIR/../$app/pad.cfg" "$DIR/pad.cfg"
    fi
done

{ echo "=== STITCH launch $(date)"; uname -a; grep -E "MemTotal|MemAvailable" /proc/meminfo; df -h /mnt/SDCARD 2>/dev/null; } > launch-log.txt 2>&1
./stitch >> launch-log.txt 2>&1
echo "=== exit $?" >> launch-log.txt
sync
