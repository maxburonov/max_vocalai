#!/bin/bash
# Max Match (local), Mac. Double-click.
#  - in the downloaded folder (Max-Match-Mac): uses bin/maxmatch_job as it is.
#  - in the source tree: builds the job tool once with cmake (the same tools as Max Studio's build).
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE" || exit 1
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
BIN="$HERE/bin/maxmatch_job"
EDIT="$HERE/bin/maxmatch_edit"
DYN="$HERE/bin/maxmatch_dyn"
DBL="$HERE/bin/maxmatch_double"
xattr -dr com.apple.quarantine "$HERE" 2>/dev/null; chmod +x "$BIN" "$EDIT" "$DYN" "$DBL" 2>/dev/null
need=0; [ -x "$BIN" ] || need=1; [ -x "$EDIT" ] || need=1; [ -x "$DYN" ] || need=1; [ -x "$DBL" ] || need=1
if [ -d engine ] && [ -n "$(find engine/src engine/include engine/tools -newer "$BIN" -type f 2>/dev/null | head -1)" ]; then need=1; fi
if [ "$need" = 1 ]; then
  if [ ! -d engine ]; then echo "bin/ yo'q: Max-Match-Mac papkasini to'liq oching."; read -r -p "Enter..."; exit 1; fi
  if ! command -v cmake >/dev/null; then echo "cmake topilmadi (brew install cmake)"; read -r -p "Enter..."; exit 1; fi
  echo "== maxmatch_job, edit, dyn, double qurilyapti (birinchi marta 1-3 daqiqa) =="
  cmake -S engine -B engine/build -DCMAKE_BUILD_TYPE=Release >/dev/null || { read -r -p "cmake xato. Enter..."; exit 1; }
  cmake --build engine/build --target maxmatch_job maxmatch_edit maxmatch_dyn maxmatch_double -j4 || { read -r -p "build xato. Enter..."; exit 1; }
  mkdir -p bin && cp "$(find engine/build -name maxmatch_job -type f | head -1)" "$BIN" && cp "$(find engine/build -name maxmatch_edit -type f | head -1)" "$EDIT" && cp "$(find engine/build -name maxmatch_dyn -type f | head -1)" "$DYN" && cp "$(find engine/build -name maxmatch_double -type f | head -1)" "$DBL"
fi
# RMVPE (user 2026-12-12: "RMVPE tabiiy ancha"): with rmvpe.onnx in this folder the voices are heard by RMVPE; its Python
# package (rmvpe-onnx, MIT; numpy, onnxruntime MIT, librosa ISC, scipy BSD) is installed once. Without it: the engine's own tracker.
# (2026-12-14: "pip install --user" is refused by Homebrew's Python (PEP 668), so RMVPE was silently off on the Mac.
# Now its own environment in the home folder - not on T9: exFAT keeps no symlinks.)
VENV="$HOME/.maxmatch-venv"
if [ -f "$HERE/rmvpe.onnx" ]; then
  if ! "$VENV/bin/python3" -c "import rmvpe_onnx" 2>/dev/null; then
    echo "== RMVPE o'rnatilyapti (bir marta, 1-3 daqiqa) =="
    python3 -m venv "$VENV" && "$VENV/bin/python3" -m pip install --quiet --upgrade pip && "$VENV/bin/python3" -m pip install --quiet rmvpe-onnx \
      || echo "!! RMVPE o'rnatilmadi (internetni tekshiring): dvijok o'z tracker'i bilan ishlaydi"
  fi
  "$VENV/bin/python3" -c "import rmvpe_onnx" 2>/dev/null && export MM_RMVPE_PY="$VENV/bin/python3"
fi
# (2026-12-14 09:09: Max Release also listens on 8765 - the browser opened Max Release. Max Match's own port is 8790,
# and if that one is taken too, the next free one)
if [ -z "$MM_PORT" ]; then
  MM_PORT=8790
  while lsof -nP -iTCP:"$MM_PORT" -sTCP:LISTEN >/dev/null 2>&1; do MM_PORT=$((MM_PORT+1)); done
fi
export MM_PORT
( sleep 2; open "http://127.0.0.1:$MM_PORT/" ) &
echo "== Max Match: http://127.0.0.1:$MM_PORT/   (to'xtatish: Ctrl+C) =="
exec python3 server.py
