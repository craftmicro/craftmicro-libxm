#!/bin/sh
# Converts a module file (.xm, .mod, .s3m) to a flash image in a C header, for
# xm_flash_create().
#
# Usage: pack.sh <module file> <output .h> [symbol name, default "module"]
#
# The image only works in a program compiled with the same libxm options. They
# are set by environment variables: see fastmix/tools/build.sh. Example:
#     SAMPLE_TYPE=int8_t sh pack.sh song.xm module_flash.h
#
# The program must also be compiled with -DXM_PACKED_PATTERNS=1.
#
# HALF_RATE stores instrument samples at half their rate, which makes the
# image smaller and removes the upper half of each converted sample's
# frequency range. The program needs no setting for this.
#     HALF_RATE=off        (default) no sample is converted
#     HALF_RATE=adaptive   converts the samples that have little energy in the
#                          upper half: at most HALF_RATE_DB (default -30) dB
#                          relative to the whole sample
#     HALF_RATE=full       converts every sample
#
# Adaptive music: if a file with the module's name and the ending .json is
# next to the module (song.xm and song.json), or ADAPTIVE=<file.json> is set,
# the header also gets the names and tables of the layers, mixes and sections
# that the file describes: see fastmix/tools/adaptive_build.py.
set -e
. "$(dirname "$0")/build.sh"
[ $# -ge 2 ] || { sed -n '2,26p' "$0"; exit 1; }
xm_build "$OUT/xm_flash_pack" "$ROOT/fastmix/tools/xm_flash_pack.c"
"$OUT/xm_flash_pack" "$1" "$2" "${3:-module}" "${HALF_RATE:-off}" "${HALF_RATE_DB:--30}"
json=${ADAPTIVE:-${1%.*}.json}
if [ -f "$json" ]; then
	xm_build "$OUT/xm_adaptive_scan" "$ROOT/fastmix/tools/xm_adaptive_scan.c"
	python3 "$ROOT/fastmix/tools/adaptive_build.py" "$json" "$1" \
		"$OUT/xm_adaptive_scan" "$OUT/adaptive.txt" "${3:-module}"
	cat "$OUT/adaptive.txt" >> "$2"
elif [ -n "$ADAPTIVE" ]; then
	echo "pack.sh: $ADAPTIVE not found" >&2
	exit 1
fi
