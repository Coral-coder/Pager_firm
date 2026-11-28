#!/usr/bin/env bash
# Build and run the pager UI simulator. usage: build.sh <lvgl checkout> <output dir>
set -euo pipefail
LVGL=${1:?path to an LVGL 9.5 checkout}
OUT=${2:?output directory}
HERE=$(cd "$(dirname "$0")" && pwd)
UI="$HERE/../../src/graphics/pagerui"
mkdir -p "$OUT/obj"
CFLAGS="-O1 -w -DHAS_PAGER_UI=1 -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE -I$UI -I$LVGL"
if [[ ! -f "$OUT/liblvgl.a" ]]; then
	find "$LVGL/src" -name '*.c' | xargs -P "$(nproc)" -I{} sh -c \
		'gcc $0 -c "$1" -o "$2/obj/$(echo "$1" | md5sum | cut -c1-16).o"' "$CFLAGS" {} "$OUT"
	ar rcs "$OUT/liblvgl.a" "$OUT"/obj/*.o
fi
for f in "$UI"/fonts/*.c; do gcc $CFLAGS -c "$f" -o "$OUT/$(basename "$f").o"; done
g++ -std=c++20 -g -O1 -Wall -Wextra -fsanitize=address,undefined $CFLAGS -Wall \
	"$UI"/PagerUi.cpp "$UI"/Rain.cpp "$HERE/sim.cpp" "$OUT"/pagerui_font_*.o "$OUT/liblvgl.a" -lm -o "$OUT/sim"
"$OUT/sim" "$OUT"
