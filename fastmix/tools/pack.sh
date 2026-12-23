#!/bin/sh
# Converts a module file (.xm, .mod, .s3m) to a flash image in a C header, for
# xm_flash_create().
#
# Usage: pack.sh <module file> <output .h> [symbol name, default "module"]
#
# The image only works in a program compiled with the same libxm options. They
# are set by environment variables: see fastmix/tools/build.sh. Example:
#     SAMPLE_TYPE=int8_t TIMING=0 MUTING=0 sh pack.sh song.xm module_flash.h
#
# The program must also be compiled with -DXM_PACKED_PATTERNS=1.
set -e
. "$(dirname "$0")/build.sh"
[ $# -ge 2 ] || { sed -n '2,12p' "$0"; exit 1; }
xm_build "$OUT/xm_flash_pack" "$ROOT/fastmix/tools/xm_flash_pack.c"
"$OUT/xm_flash_pack" "$1" "$2" "${3:-module}"
