#!/bin/sh
# Builds libxm and xm_fastmix for this computer and compares the two mixers
# on every module given as an argument (default: upstream's test modules).
# Options are environment variables: see fastmix/tools/build.sh.
set -e
. "$(dirname "$0")/../tools/build.sh"
xm_build "$OUT/compare" "$ROOT/fastmix/test/compare.c"
[ $# -eq 0 ] && set -- "$ROOT"/tests/*.xm "$ROOT"/tests/*.mod "$ROOT"/tests/*.s3m "$ROOT"/examples/xmprocdemo/mus.xm
status=0
for m in "$@"; do "$OUT/compare" "$m" ${SECONDS_TO_TEST:-120} || status=1; done
exit $status
