#!/usr/bin/env bash
# Build and run the pager UI simulator. usage: build.sh <lvgl checkout> <output dir>
set -euo pipefail
LVGL=${1:?path to an LVGL 9.5 checkout}
OUT=${2:?output directory}
HERE=$(cd "$(dirname "$0")" && pwd)
UI="${HERE}/../../src/graphics/pagerui"
CFLAGS=(-O1 -w -DHAS_PAGER_UI=1 -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE "-I${UI}" "-I${LVGL}")
JOBS=$(nproc)
mkdir -p "${OUT}/obj"

if [[ ! -f ${OUT}/liblvgl.a ]]; then
	find "${LVGL}/src" -name '*.c' -print0 >"${OUT}/sources.list"
	running=0
	while IFS= read -r -d '' src; do
		rel=${src#"${LVGL}"/}
		gcc "${CFLAGS[@]}" -c "${src}" -o "${OUT}/obj/${rel//\//_}.o" &
		running=$((running + 1))
		if ((running % JOBS == 0)); then
			wait
		fi
	done <"${OUT}/sources.list"
	wait
	ar rcs "${OUT}/liblvgl.a" "${OUT}"/obj/*.o
fi

fonts=()
for src in "${UI}"/fonts/*.c; do
	obj="${OUT}/$(basename "${src}").o"
	gcc "${CFLAGS[@]}" -c "${src}" -o "${obj}"
	fonts+=("${obj}")
done

g++ -std=c++20 -g -O1 -Wall -Wextra -fsanitize=address,undefined "${CFLAGS[@]}" -Wall \
	"${UI}/PagerUi.cpp" "${UI}/Rain.cpp" "${HERE}/sim.cpp" "${fonts[@]}" "${OUT}/liblvgl.a" -lm -o "${OUT}/sim"
"${OUT}/sim" "${OUT}"
