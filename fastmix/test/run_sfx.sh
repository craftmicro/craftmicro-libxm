#!/bin/sh
# Checks the sound effects player (xm_sfx) and the script that makes an
# effects module from WAV files, on this computer. It generates five WAV
# files, converts them with sfx_build.py and runs fastmix/test/sfx.c.
# Options are environment variables: see fastmix/tools/build.sh.
# An optional argument is a file that receives example audio (16-bit stereo,
# 48000 Hz, no header).
set -e
. "$(dirname "$0")/../tools/build.sh"
W=$OUT/sfx_wav
rm -rf "$W"
mkdir -p "$W"
python3 - "$W" <<'PY'
import math, random, struct, sys, wave
def write(name, rate, values):
    with wave.open(sys.argv[1] + "/" + name, "wb") as o:
        o.setnchannels(1); o.setsampwidth(2); o.setframerate(rate)
        o.writeframes(b"".join(struct.pack("<h", int(v * 32000)) for v in values))
write("beep.wav", 22050, [math.sin(2 * math.pi * 440 * i / 22050) * 0.8 for i in range(22050)])
write("coin.wav", 44100, [math.sin(2 * math.pi * (988 if i < 3500 else 1319) * i / 44100)
                           * math.exp(-i / 5000) * 0.8 for i in range(13230)])
random.seed(1)
write("explosion.wav", 16000, [random.uniform(-1, 1) * math.exp(-i / 6000) for i in range(24000)])
write("hum.wav", 11000, [math.sin(2 * math.pi * i / 100) * 0.5 for i in range(2200)])
# Upper case: the order of the files ignores case
write("Jingle.wav", 22050, [math.sin(2 * math.pi * 523.25 * i / 22050)
                             * math.exp(-i / 4000) * 0.8 for i in range(8000)])
PY
cat > "$W/sfx.json" <<'JSON'
{
  "max_rate": 22050,
  "effects": {
    "hum": { "loop": true },
    "coin": { "single": true },
    "explosion": { "priority": true, "volume": 56 },
    "jingle": { "rows": ["C-4", ".", "E-4", ".", "G-4", ".", "C-5 . . A02"] }
  }
}
JSON
python3 "$ROOT/fastmix/tools/sfx_build.py" "$W" "$OUT/sfx_test.xm" "$OUT/sfx_test.ids" sfx 2>/dev/null
xm_build "$OUT/sfx_test" "$ROOT/fastmix/test/sfx.c"
"$OUT/sfx_test" "$OUT/sfx_test.xm" "$@"
