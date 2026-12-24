#!/bin/sh
# Converts a folder of WAV files to a sound effects flash image in a C header,
# for xm_sfx_create(). The header also has an enum that names the effects.
#
# Usage: sfx_pack.sh <folder> <output .h> [name, default "sfx"]
#
# Every .wav file is one effect, numbered in alphabetical order of the file
# names. An optional sfx.json in the folder sets properties: see
# fastmix/tools/sfx_build.py. With the name "sfx" the header defines:
#     sfx, sfx_size        the image and its size in bytes
#     SFX_<FILE NAME>      the number of each effect, and SFX_COUNT
#     sfx_flags[]          default flags per effect, if sfx.json sets any
#
# The options are the same as for pack.sh (SAMPLE_TYPE, TIMING, MUTING,
# HALF_RATE, HALF_RATE_DB), and the same rule applies: the program must be
# compiled with the same libxm options. A program that plays music and
# effects uses one set of options for both images.
#
# XM_OUT=<file.xm> also keeps the module, which a tracker program can open.
# A module made or changed in a tracker is converted with pack.sh instead:
# pattern 0 is effect 0, pattern 1 is effect 1, and so on.
set -e
. "$(dirname "$0")/build.sh"
[ $# -ge 2 ] || { sed -n '2,22p' "$0"; exit 1; }
name=${3:-sfx}
mkdir -p "$OUT"
xm=${XM_OUT:-$OUT/$name.xm}
python3 "$ROOT/fastmix/tools/sfx_build.py" "$1" "$xm" "$OUT/$name.ids" "$name"
xm_build "$OUT/xm_flash_pack" "$ROOT/fastmix/tools/xm_flash_pack.c"
"$OUT/xm_flash_pack" "$xm" "$2" "$name" "${HALF_RATE:-off}" "${HALF_RATE_DB:--30}"
cat "$OUT/$name.ids" >> "$2"
