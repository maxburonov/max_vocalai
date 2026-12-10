#!/bin/bash
# Max Match (local), Mac. Double-click.
#  - in the downloaded folder (Max-Match-Mac): uses bin/maxmatch_job as it is.
#  - in the source tree: builds the job tool once with cmake (the same tools as Max Studio's build).
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE" || exit 1
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
BIN="$HERE/bin/maxmatch_job"
xattr -dr com.apple.quarantine "$HERE" 2>/dev/null; chmod +x "$BIN" 2>/dev/null
if [ ! -x "$BIN" ] || { [ -d engine ] && [ -n "$(find engine/src engine/include engine/tools -newer "$BIN" -type f 2>/dev/null | head -1)" ]; }; then
  if [ ! -d engine ]; then echo "bin/maxmatch_job yo'q: Max-Match-Mac papkasini to'liq oching."; read -r -p "Enter..."; exit 1; fi
  if ! command -v cmake >/dev/null; then echo "cmake topilmadi (brew install cmake)"; read -r -p "Enter..."; exit 1; fi
  echo "== maxmatch_job qurilyapti (birinchi marta 1-3 daqiqa) =="
  cmake -S engine -B engine/build -DCMAKE_BUILD_TYPE=Release >/dev/null || { read -r -p "cmake xato. Enter..."; exit 1; }
  cmake --build engine/build --target maxmatch_job -j4 || { read -r -p "build xato. Enter..."; exit 1; }
  mkdir -p bin && cp "$(find engine/build -name maxmatch_job -type f | head -1)" "$BIN"
fi
export MM_PORT="${MM_PORT:-8765}"
( sleep 2; open "http://127.0.0.1:$MM_PORT/" ) &
echo "== Max Match: http://127.0.0.1:$MM_PORT/   (to'xtatish: Ctrl+C) =="
exec python3 server.py
