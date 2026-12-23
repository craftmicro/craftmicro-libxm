#!/bin/sh
# Checks the play-from-flash loader on this computer. For every module given
# as an argument (default: upstream's test modules) it plays the module twice,
# once loaded normally and once from a flash image held in read-only memory,
# and compares the outputs. They must be identical.
# Options are environment variables: see fastmix/tools/build.sh. HALF_RATE=full
# or HALF_RATE=adaptive converts samples to half rate before both plays.
set -e
. "$(dirname "$0")/../tools/build.sh"
xm_build "$OUT/flash_test" "$ROOT/fastmix/test/flash.c"
[ $# -eq 0 ] && set -- "$ROOT"/tests/*.xm "$ROOT"/tests/*.mod "$ROOT"/tests/*.s3m "$ROOT"/examples/xmprocdemo/mus.xm
status=0
for m in "$@"; do
	a=$("$OUT/flash_test" ram "$m" ${SECONDS_TO_TEST:-120} ${HALF_RATE:-off}) || { echo "$m: FAILED (normal load)"; status=1; continue; }
	b=$("$OUT/flash_test" flash "$m" ${SECONDS_TO_TEST:-120} ${HALF_RATE:-off}) || { echo "$m: FAILED (flash image) $b"; status=1; continue; }
	if [ "${a%% *}" = "${b%% *}" ]; then echo "$(basename "$m"): normal ${a#* } | flash ${b#* } ok"
	else echo "$(basename "$m"): DIFFERENT"; status=1; fi
done
exit $status
