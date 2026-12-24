# Shared by the scripts in fastmix/: compiles libxm, the fastmix files and one
# program for this computer. Needs a C23 compiler as "cc". Source this file,
# then call:   xm_build <output program> <source file>
#
# Environment variables set the libxm options (defaults in brackets):
#   SAMPLE_TYPE [int16_t]   INTERPOLATION [1]   TIMING [0]   MUTING [0]
# TIMING and MUTING compile libxm's functions that report when notes were
# played and that mute single channels and instruments. They cost RAM: the
# instruments must then be copied from the flash image to RAM.
# A flash image is only usable by a program built with the same SAMPLE_TYPE,
# TIMING and MUTING.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${TMPDIR:-/tmp}/xm_fastmix_test
xm_build() {
	mkdir -p "$OUT"
	sed "s/@XM_SAMPLE_TYPE@/${SAMPLE_TYPE:-int16_t}/" "$ROOT/src/xm.h.in" > "$OUT/xm.h"
	# -D_Float32=float: Apple's Clang does not have that C23 type.
	cc -std=c23 -O2 -DNDEBUG -w -D_Float32=float \
		-DXM_VERBOSE=0 -DXM_LIBXM_DELTA_SAMPLES=0 -DXM_STRINGS=0 \
		-DXM_TIMING_FUNCTIONS=${TIMING:-0} -DXM_MUTING_FUNCTIONS=${MUTING:-0} \
		-DXM_MICROSTEP_BITS=12 -DXM_PACKED_PATTERNS=1 \
		-DXM_PANNING_TYPE=8 -DXM_LOOPING_TYPE=2 -DXM_DISABLED_EFFECTS=0ULL \
		-DXM_DISABLED_VOLUME_EFFECTS=0ULL -DXM_DISABLED_FEATURES=0ULL \
		-DXM_SAMPLE_RATE=0 -DXM_RAMPING=0 \
		-DXM_LINEAR_INTERPOLATION=${INTERPOLATION:-1} \
		-I"$OUT" -I"$ROOT/src" -I"$ROOT/fastmix" -I"$ROOT/fastmix/compat" \
		-I"$ROOT/fastmix/tools" \
		"$ROOT"/src/xm.c "$ROOT"/src/load.c "$ROOT"/src/play.c "$ROOT"/src/analyze.c \
		"$ROOT"/fastmix/xm_fastmix.c "$ROOT"/fastmix/xm_flash.c "$ROOT"/fastmix/xm_sfx.c "$ROOT"/fastmix/xm_adaptive.c \
		"$ROOT"/fastmix/tools/half_rate.c "$2" \
		-lm -o "$1"
}
