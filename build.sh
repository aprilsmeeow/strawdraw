#!/usr/bin/env bash
# Builds StrawDrawLayers.exe and StrawDrawAuto.exe (static x64 Windows GUI apps).
#   ./build.sh            build both
#   ./build.sh --test     build both, then build and run the Linux tests
#   ./build.sh --test --write-samples   also rewrite the sample previews
set -euo pipefail
cd "$(dirname "$0")"

CXX="${CXX:-x86_64-w64-mingw32-g++}"
WINDRES="${WINDRES:-x86_64-w64-mingw32-windres}"
HOST_CXX="${HOST_CXX:-g++}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# Bundled libwebp decoder (static). Rebuilt when missing.
WEBP_WIN=vendor/libwebp/lib/libwebpdec-win64.a
WEBP_LINUX=vendor/libwebp/lib/libwebpdec-linux.a
build_webp() {  # $1 compiler, $2 output
  [[ -f "$2" ]] && return
  mkdir -p vendor/libwebp/lib
  local files f
  files=$(cd vendor/libwebp && { ls src/dec/*.c src/utils/*.c; ls src/dsp/*.c | grep -v -E 'enc|cost|ssim|neon|mips|msa|sse41'; })
  local objs=()
  for f in $files; do
    "$1" -O2 -c -Ivendor/libwebp "vendor/libwebp/$f" -o "$tmp/$(echo "$f" | tr / _).o"
    objs+=("$tmp/$(echo "$f" | tr / _).o")
  done
  "${AR:-ar}" rcs "$2" "${objs[@]}"
}
build_webp "${WEBP_CC:-x86_64-w64-mingw32-gcc}" "$WEBP_WIN"
build_webp "${HOST_CC:-gcc}" "$WEBP_LINUX"

printf '#define SD_NAME "StrawDraw Layers"\n#define SD_FILE "StrawDrawLayers.exe"\n' > "$tmp/nameLayers.h" 
{ cat "$tmp/nameLayers.h"; cat src/straw_draw.rc; } > "$tmp/straw_drawLayers.rc"
"$WINDRES" -i "$tmp/straw_drawLayers.rc" -O coff -o "$tmp/straw_drawLayers-res.o" -Isrc
printf '#define SD_NAME "StrawDraw Auto"\n#define SD_FILE "StrawDrawAuto.exe"\n' > "$tmp/nameAuto.h" 
{ cat "$tmp/nameAuto.h"; cat src/straw_draw.rc; } > "$tmp/straw_drawAuto.rc"
"$WINDRES" -i "$tmp/straw_drawAuto.rc" -O coff -o "$tmp/straw_drawAuto-res.o" -Isrc
"$CXX" -std=c++17 -static -O2 -Wall -Wextra -Wno-unused-function \
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 \
  -Ivendor src/core.cpp src/layers.cpp src/image_loader.cpp src/layers_main.cpp "$tmp/straw_drawLayers-res.o" "$WEBP_WIN" \
  -s -mwindows -o StrawDrawLayers.exe \
  -ldwmapi -luxtheme -ladvapi32 -luser32 -lgdi32 -lcomdlg32 -lcomctl32 -lwinmm -lole32 -lshell32 -lwindowscodecs

"$CXX" -std=c++17 -static -O2 -Wall -Wextra -Wno-unused-function \
  -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 \
  -Ivendor src/core.cpp src/layers.cpp src/image_loader.cpp src/auto_main.cpp src/uia_auto.cpp "$tmp/straw_drawAuto-res.o" "$WEBP_WIN" \
  -s -mwindows -o StrawDrawAuto.exe \
  -ldwmapi -luxtheme -ladvapi32 -luser32 -lgdi32 -lcomdlg32 -lcomctl32 -lwinmm -lole32 -loleaut32 -lshell32 -lwindowscodecs -luuid

echo "Built $(pwd)/StrawDrawLayers.exe"
echo "Built $(pwd)/StrawDrawAuto.exe"

if [[ "${1:-}" == "--test" ]]; then
  "$HOST_CXX" -std=c++17 -O2 -Wall -Wextra -Wno-unused-function \
    -Ivendor src/core.cpp src/image_loader.cpp tests/test_core.cpp "$WEBP_LINUX" -o "$tmp/test_core"
  "$HOST_CXX" -std=c++17 -O2 -Wall -Wextra -Wno-unused-function \
    -Ivendor src/core.cpp src/layers.cpp src/image_loader.cpp tests/test_layers.cpp "$WEBP_LINUX" -o "$tmp/test_layers"
  if [[ "${2:-}" == "--write-samples" ]]; then
    "$tmp/test_core" samples samples
  else
    "$tmp/test_core" samples "$tmp"
  fi
  "$tmp/test_layers" samples "$tmp"
  "$HOST_CXX" -std=c++17 -O2 -Wall -Wextra tests/test_auto.cpp -o "$tmp/test_auto"
  "$tmp/test_auto"
fi
