#!/bin/sh
# Builds libxm and xm_fastmix for this computer and compares the two mixers
# on every module given as an argument (default: upstream's test modules).
# Needs a C23 compiler as "cc". Run from any folder.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${TMPDIR:-/tmp}/xm_fastmix_test
SAMPLE_TYPE=${SAMPLE_TYPE:-int16_t}
INTERPOLATION=${INTERPOLATION:-1}
mkdir -p "$OUT"
sed "s/@XM_SAMPLE_TYPE@/$SAMPLE_TYPE/" "$ROOT/src/xm.h.in" > "$OUT/xm.h"
cc -std=c23 -O2 -DNDEBUG -w -D_Float32=float \
	-DXM_VERBOSE=0 -DXM_LIBXM_DELTA_SAMPLES=0 -DXM_STRINGS=0 \
	-DXM_TIMING_FUNCTIONS=1 -DXM_MUTING_FUNCTIONS=1 -DXM_MICROSTEP_BITS=12 \
	-DXM_PANNING_TYPE=8 -DXM_LOOPING_TYPE=2 -DXM_DISABLED_EFFECTS=0ULL \
	-DXM_DISABLED_VOLUME_EFFECTS=0ULL -DXM_DISABLED_FEATURES=0ULL \
	-DXM_SAMPLE_RATE=0 -DXM_RAMPING=0 \
	-DXM_LINEAR_INTERPOLATION=$INTERPOLATION \
	-I"$OUT" -I"$ROOT/src" -I"$ROOT/fastmix/compat" \
	"$ROOT"/src/xm.c "$ROOT"/src/load.c "$ROOT"/src/play.c "$ROOT"/src/analyze.c \
	"$ROOT"/fastmix/xm_fastmix.c "$ROOT"/fastmix/test/compare.c \
	-lm -o "$OUT/compare"
[ $# -eq 0 ] && set -- "$ROOT"/tests/*.xm "$ROOT"/tests/*.mod "$ROOT"/tests/*.s3m "$ROOT"/examples/xmprocdemo/mus.xm
status=0
for m in "$@"; do "$OUT/compare" "$m" ${SECONDS_TO_TEST:-120} || status=1; done
exit $status
