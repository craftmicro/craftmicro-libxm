#!/bin/sh
# Checks adaptive music (xm_adaptive) on this computer. It makes a module of
# 4 channels that each hold one tone, with sfx_build.py, and runs
# fastmix/test/adaptive.c. Options are environment variables: see
# fastmix/tools/build.sh.
set -e
. "$(dirname "$0")/../tools/build.sh"
W=$OUT/adaptive_wav
rm -rf "$W"
mkdir -p "$W"
python3 - "$W" <<'PY'
import json, math, struct, sys, wave
# One looped tone per file: 160 frames at 16000 Hz hold a whole number of
# cycles of any multiple of 100 Hz.
tones = {"a": 300, "b": 500, "c": 800, "d": 1300}
for name, hz in tones.items():
    with wave.open("%s/%s.wav" % (sys.argv[1], name), "wb") as o:
        o.setnchannels(1); o.setsampwidth(2); o.setframerate(16000)
        o.writeframes(b"".join(struct.pack("<h", int(math.sin(2 * math.pi * hz * i / 16000) * 30000))
                               for i in range(160)))
# Every pattern: the four tones start on row 0, one per channel, and are held
# for 64 rows.
rows = ["C-4 a | C-4 b | C-4 c | C-4 d"] + ["."] * 63
json.dump({"channels": 4, "defaults": {"loop": True, "rows": rows}},
          open(sys.argv[1] + "/sfx.json", "w"))
PY
python3 "$ROOT/fastmix/tools/sfx_build.py" "$W" "$OUT/adaptive_test.xm" 2>/dev/null

# A second module, for sections: 1 channel and 6 patterns of 16 rows. Pattern
# n plays tone n, started on rows 0 and 8.
S=$OUT/adaptive_sections_wav
rm -rf "$S"
mkdir -p "$S"
python3 - "$S" <<'PY'
import json, math, struct, sys, wave
effects = {}
for name, hz in zip("abcdef", (300, 500, 800, 1300, 1700, 2100)):
    with wave.open("%s/%s.wav" % (sys.argv[1], name), "wb") as o:
        o.setnchannels(1); o.setsampwidth(2); o.setframerate(16000)
        o.writeframes(b"".join(struct.pack("<h", int(math.sin(2 * math.pi * hz * i / 16000) * 30000))
                               for i in range(160)))
    note = "C-4 " + name
    effects[name] = {"rows": [note] + ["."] * 7 + [note] + ["."] * 7}
json.dump({"channels": 1, "defaults": {"loop": True}, "effects": effects},
          open(sys.argv[1] + "/sfx.json", "w"))
PY
python3 "$ROOT/fastmix/tools/sfx_build.py" "$S" "$OUT/adaptive_sections.xm" 2>/dev/null

xm_build "$OUT/adaptive_test" "$ROOT/fastmix/test/adaptive.c"
"$OUT/adaptive_test" "$OUT/adaptive_test.xm" "$OUT/adaptive_sections.xm"

# The description of adaptive music that pack.sh puts in a header.
cat > "$OUT/adaptive_sections.json" <<'JSON'
{ "beats_per_bar": 2,
  "layers": { "tone": [1] },
  "mixes": { "on": ["tone"], "off": [], "half": { "tone": 0.5 } },
  "sections": { "intro": { "positions": [0, 0], "next": "a" },
                "a": [1, 2],
                "b": { "positions": [3, 4], "tempo": 3 },
                "c": { "positions": [5, 5], "volume": 0.5, "rows_per_beat": 3 } } }
JSON
sh "$ROOT/fastmix/tools/pack.sh" "$OUT/adaptive_sections.xm" "$OUT/adaptive_packed.h" music 2>/dev/null
xm_build "$OUT/adaptive_pack_test" "$ROOT/fastmix/test/adaptive_pack.c"
"$OUT/adaptive_pack_test"

# The values that the tool reads from the music. A third module: 5 patterns of
# 8 rows. Pattern b sets 3 ticks per row on its first row, pattern c ends with
# a jump back to the start, and pattern d sets the global volume to half.
T=$OUT/adaptive_scan_wav
rm -rf "$T"
mkdir -p "$T"
python3 - "$T" <<'PY'
import json, struct, sys, wave
effects = {}
for name, first, last in (("a", "C-4", "."), ("b", "C-4 . . F03", "."), ("c", "C-4", ". . . B00"),
                          ("d", "C-4 . . G20", "."), ("e", "C-4", ".")):
    with wave.open("%s/%s.wav" % (sys.argv[1], name), "wb") as o:
        o.setnchannels(1); o.setsampwidth(2); o.setframerate(16000)
        o.writeframes(struct.pack("<h", 1000) * 160)
    effects[name] = {"rows": [first] + ["."] * 6 + [last]}
json.dump({"channels": 1, "effects": effects}, open(sys.argv[1] + "/sfx.json", "w"))
PY
python3 "$ROOT/fastmix/tools/sfx_build.py" "$T" "$OUT/adaptive_scan.xm" 2>/dev/null
cat > "$OUT/adaptive_scan.json" <<'JSON'
{ "sections": { "a": [0, 0], "b": [1, 1], "c": [2, 2], "d": [3, 3], "e": [4, 4] } }
JSON
sh "$ROOT/fastmix/tools/pack.sh" "$OUT/adaptive_scan.xm" "$OUT/adaptive_scan.h" scan 2>/dev/null
expect() {
	if grep -q -- "$1" "$OUT/adaptive_scan.h"; then echo "ok    : $2"
	else echo "FAILED: $2"; grep "first = " "$OUT/adaptive_scan.h"; exit 1; fi
}
expect "first = 0, .last = 0, .next = 0, .tempo = 6, .bpm = 125, .global_volume = 64" "the first section has the module's tempo and volume"
expect "first = 1, .last = 1, .next = 1, .tempo = 6," "a tempo command on a section's first row is not stored for that section"
expect "first = 2, .last = 2, .next = 2, .tempo = 3, .bpm = 125, .global_volume = 64" "the next section gets the tempo that the command set"
expect "first = 3, .last = 3, .next = 3, .tempo = 3, .bpm = 125, .global_volume = 64" "a section after a jump back to the start is still reached"
expect "first = 4, .last = 4, .next = 4, .tempo = 3, .bpm = 125, .global_volume = 32" "a section gets the global volume set before it"
