#!/usr/bin/env bash
# Build Slender Online mod (x86): mod DLL + GUI launcher (with manifest + version resource).
# Toolchain: llvm-mingw clang (i686-w64-mingw32), same as half-life/rainbow-six-vegas-2.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
ROOTW="$(cygpath -m "$ROOT")"
LLVM="${SLENDER_LLVM:-$ROOT/../../_tools/llvm-mingw}"
CXX="$LLVM/bin/i686-w64-mingw32-clang++.exe"
WINDRES="$LLVM/bin/i686-w64-mingw32-windres.exe"
OUT="${1:-$ROOT/../work/build}"
OUTW="$(cygpath -m "$OUT")"
VERSION="$(tr -d ' \r\n' < "$ROOT/VERSION")"
LABEL="${SLENDER_LABEL:-$VERSION}"
mkdir -p "$OUT"
DEFS=(-DMOD_VERSION="\"$LABEL\"" -DUNICODE -D_UNICODE)
echo "Building Slender mod $LABEL -> $OUT"
S="$ROOTW/src"
"$CXX" -O2 -g -std=c++17 -shared -static -Wall -Wno-unused-function "${DEFS[@]}" \
  "$S/hook/dllmain.cpp" "$S/hook/d3d9.cpp" "$S/hook/state_hooks.cpp" "$S/hook/vfs.cpp" \
  "$S/hook/iat.cpp" "$S/common/log.cpp" \
  -o "$OUTW/slender_mod.dll" -luser32 -lgdi32 -ladvapi32 -lshell32 -lole32 -luuid -lwinmm -lbcrypt

# version resource (FileVersion/ProductVersion = VERSION) + PerMonitorV2 manifest
VERC="$(echo "$VERSION" | awk -F. '{printf "%d,%d,%d,0", $1, $2, $3}')"
sed -e "s/@VER@/$VERSION/g" -e "s/@VERC@/$VERC/g" "$ROOT/src/launcher/launcher.rc.in" > "$OUT/launcher.rc"
cp "$ROOT/src/launcher/launcher.manifest" "$OUT/launcher.manifest"
( cd "$OUT" && "$WINDRES" -i launcher.rc -o launcher.res )

"$CXX" -O2 -g -std=c++17 -mwindows -static -Wall -Wno-unused-function "${DEFS[@]}" \
  "$S/launcher/launcher.cpp" "$S/launcher/update.cpp" "$S/common/log.cpp" "$OUTW/launcher.res" \
  -o "$OUTW/slender_launcher.exe" -luser32 -lgdi32 -ladvapi32 -lshell32 -lole32 -luuid -lwinhttp -lbcrypt -lwinmm
ls -la "$OUT/slender_mod.dll" "$OUT/slender_launcher.exe"
