#!/usr/bin/env python3
"""Makes a sound effects module (.xm) from a folder of WAV files, for xm_sfx.

Usage: sfx_build.py <folder> <output.xm> [<output ids.h> [<name>]]

Every .wav file in the folder becomes one sound effect: one instrument with
one sample, and one pattern that plays it. The files are taken in alphabetical
order of their names (upper and lower case are equal), and the position in
that order is the effect's number: the first file is effect 0. The ids file is
a C header with an enum that names the numbers: for the name "sfx" and a file
"coin.wav" it has SFX_COIN, and SFX_COUNT is the number of effects.

A WAV file can be 8, 16, 24 or 32 bit PCM or 32 bit float, with any number of
channels (they are mixed to one) and any sample rate. A loop stored in the
file (its "smpl" chunk) is used.

An optional file sfx.json in the folder sets properties. All parts are
optional:

    {
      "channels": 1,          channels of the module (see "rows")
      "speed": 6,             ticks per row
      "bpm": 125,             one tick lasts 2.5 / bpm seconds
      "max_rate": 22050,      files with a higher sample rate are converted
                              to this rate, which makes them smaller
      "defaults": { ... },    properties for every effect
      "effects": {
        "coin": { ... }       properties for coin.wav
      }
    }

Properties of an effect:

    "volume": 64            0 to 64
    "pan": 128              0 (left) to 255 (right)
    "pitch": 0              change in semitones, can be a fraction
    "rate": 11025           convert this file to this sample rate
    "start": 0.1            use the file from this time, in seconds
    "end": 2.5              use the file up to this time, in seconds
    "fade_out": 0.3         fade the last part to silence, in seconds
    "normalize": true       raise the level so that the loudest point is at
                            full scale. Quiet files then lose less detail
                            when they are stored as 8-bit samples
    "gain": 1.5             multiply the level (after "normalize")
    "crossfade": 0.5        for a looped sample: blend this many seconds of
                            its end into its start, so that the loop has no
                            step. The sample becomes that much shorter
    "loop": true            loop the whole sample. Or [start, end] in frames
                            of the WAV file. false removes a loop stored in
                            the file. A looped effect plays until it is
                            stopped, or until it fades to silence.
    "ping_pong": true       the loop plays forwards, then backwards
    "envelope": [[0, 64], [10, 0]]   volume envelope: up to 12 points of
                            [tick, volume 0 to 64]
    "sustain": 1            the envelope waits at this point until key-off
    "fadeout": 1024         after key-off (or the end of the envelope) the
                            volume falls by this much of 32768 per tick
    "priority": true        default flags for playing the effect. They are
    "single": true          put in an array in the ids file: <name>_flags
    "rows": [ ... ]         the pattern, instead of one note on the first row

Each entry of "rows" is one row. A row is text, with the channels separated
by "|". A channel has up to four fields separated by spaces, and "." (any
number of them) leaves a field empty:

    note        C-4, C#4, ... or === for key-off. C-4 plays the file at its
                recorded speed
    instrument  the name of a WAV file (without .wav). Empty: this effect's
                own file, if the row has a note
    volume      the volume column as two hexadecimal digits, as in the XM
                format: 10 to 50 set the volume to 0 to 64
    effect      three characters, as a tracker shows them: A04, E93, B00

    "rows": ["C-4", ".", "E-4 . . A04", "=== "]
"""
import json
import math
import os
import re
import struct
import sys

C4_RATE = 8363.0  # the rate at which an XM sample with no tuning plays C-4
MAX_EFFECTS = 128  # instruments in an XM file


def fail(message):
    sys.exit("sfx_build.py: " + message)


def read_wav(path):
    """Returns (list of floats -1..1, sample rate, loop or None)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        fail(path + ": not a WAV file")
    fmt = None
    frames = None
    loop = None
    at = 12
    while at + 8 <= len(data):
        tag = data[at:at + 4]
        size = struct.unpack_from("<I", data, at + 4)[0]
        body = data[at + 8:at + 8 + size]
        if tag == b"fmt ":
            kind, channels, rate, _, _, bits = struct.unpack_from("<HHIIHH", body)
            if kind == 0xFFFE and len(body) >= 26:  # extensible: real format follows
                kind = struct.unpack_from("<H", body, 24)[0]
            fmt = (kind, channels, rate, bits)
        elif tag == b"data":
            frames = body
        elif tag == b"smpl" and len(body) >= 60:
            if struct.unpack_from("<I", body, 28)[0] > 0:
                loop_type, start, end = struct.unpack_from("<III", body, 40)
                loop = (start, end + 1, loop_type == 1)
        at += 8 + size + (size & 1)
    if fmt is None or frames is None:
        fail(path + ": no audio data")
    kind, channels, rate, bits = fmt
    width = bits // 8
    count = len(frames) // (width * channels)
    if kind == 3 and bits == 32:
        values = struct.unpack_from("<%df" % (count * channels), frames)
    elif kind == 1 and bits == 8:
        values = [(b - 128) / 128.0 for b in frames[:count * channels]]
    elif kind == 1 and bits == 16:
        values = [v / 32768.0 for v in
                  struct.unpack_from("<%dh" % (count * channels), frames)]
    elif kind == 1 and bits == 24:
        values = [int.from_bytes(frames[i:i + 3], "little", signed=True) / 8388608.0
                  for i in range(0, count * channels * 3, 3)]
    elif kind == 1 and bits == 32:
        values = [v / 2147483648.0 for v in
                  struct.unpack_from("<%di" % (count * channels), frames)]
    else:
        fail("%s: unsupported WAV format (type %d, %d bits)" % (path, kind, bits))
    if channels > 1:
        values = [sum(values[i:i + channels]) / channels
                  for i in range(0, count * channels, channels)]
    return list(values), rate, loop


def resample(values, rate, new_rate):
    """Windowed-sinc conversion to a lower or higher sample rate."""
    if not values or rate == new_rate:
        return values
    ratio = new_rate / rate
    cutoff = min(1.0, ratio) * 0.95  # relative to the input's half rate
    half = int(math.ceil(12 / cutoff))
    count = max(1, int(round(len(values) * ratio)))
    out = []
    for i in range(count):
        centre = i / ratio
        first = int(math.floor(centre)) - half + 1
        total = 0.0
        weight = 0.0
        for j in range(first, first + 2 * half):
            x = j - centre
            w = 0.5 + 0.5 * math.cos(math.pi * x / half) if abs(x) < half else 0.0
            t = math.pi * x * cutoff
            w *= 1.0 if abs(t) < 1e-9 else math.sin(t) / t
            weight += w
            if 0 <= j < len(values):
                total += values[j] * w
        out.append(total / weight if weight else 0.0)
    return out


NOTES = {"C-": 0, "C#": 1, "D-": 2, "D#": 3, "E-": 4, "F-": 5, "F#": 6,
         "G-": 7, "G#": 8, "A-": 9, "A#": 10, "B-": 11}
EFFECT_DIGITS = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"


def parse_row(text, channels, own, instruments, where):
    """Returns the packed bytes of one row."""
    cells = [c.split() for c in text.split("|")]
    if len(cells) > channels:
        fail('%s: row "%s" has more channels than the module (%d). Set '
             '"channels" in sfx.json' % (where, text, channels))
    out = bytearray()
    for c in range(channels):
        fields = cells[c] if c < len(cells) else []
        fields = [None if re.fullmatch(r"\.+", f) else f for f in fields]
        fields += [None] * (4 - len(fields))
        if len(fields) > 4:
            fail('%s: row "%s": too many fields' % (where, text))
        note = instrument = volume = fx = param = 0
        if fields[0]:
            n = fields[0].upper()
            if n in ("===", "OFF"):
                note = 97
            elif len(n) == 3 and n[:2] in NOTES and n[2].isdigit():
                note = 1 + NOTES[n[:2]] + 12 * int(n[2])
            else:
                fail('%s: row "%s": "%s" is not a note' % (where, text, fields[0]))
        if fields[1]:
            if fields[1].lower() not in instruments:
                fail('%s: row "%s": there is no file %s.wav'
                     % (where, text, fields[1]))
            instrument = instruments[fields[1].lower()]
        elif 0 < note < 97:
            instrument = own
        if fields[2]:
            if not re.fullmatch(r"[0-9A-Fa-f]{2}", fields[2]):
                fail('%s: row "%s": volume "%s" is not two hexadecimal digits'
                     % (where, text, fields[2]))
            volume = int(fields[2], 16)
        if fields[3]:
            e = fields[3].upper()
            if not (len(e) == 3 and e[0] in EFFECT_DIGITS
                    and re.fullmatch(r"[0-9A-F]{2}", e[1:])):
                fail('%s: row "%s": "%s" is not an effect' % (where, text, fields[3]))
            fx = EFFECT_DIGITS.index(e[0])
            param = int(e[1:], 16)
        flags = 0x80
        cell = bytearray()
        for bit, value in ((1, note), (2, instrument), (4, volume),
                           (8, fx), (16, param)):
            if value:
                flags |= bit
                cell.append(value)
        out.append(flags)
        out += cell
    return bytes(out)


def identifier(text):
    text = re.sub(r"[^A-Za-z0-9]+", "_", text).strip("_").upper()
    return text if text and not text[0].isdigit() else "_" + text


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    folder, out_xm = sys.argv[1], sys.argv[2]
    out_ids = sys.argv[3] if len(sys.argv) > 3 else None
    name = sys.argv[4] if len(sys.argv) > 4 else "sfx"

    settings = {}
    settings_path = os.path.join(folder, "sfx.json")
    if os.path.exists(settings_path):
        with open(settings_path) as f:
            try:
                settings = json.load(f)
            except ValueError as e:
                fail("%s: %s" % (settings_path, e))
    channels = int(settings.get("channels", 1))
    if not 1 <= channels <= 32:
        fail('"channels" must be 1 to 32')

    files = sorted((f for f in os.listdir(folder)
                    if f.lower().endswith(".wav") and not f.startswith(".")),
                   key=lambda f: (f.lower(), f))
    if not files:
        fail(folder + ": no .wav files")
    if len(files) > MAX_EFFECTS:
        fail("%d files: an XM file holds at most %d instruments"
             % (len(files), MAX_EFFECTS))
    names = [os.path.splitext(f)[0] for f in files]
    instruments = {n.lower(): i + 1 for i, n in enumerate(names)}
    if len(instruments) != len(names):
        fail("two files have the same name apart from upper and lower case")
    for key in settings.get("effects", {}):
        if key.lower() not in instruments:
            fail('sfx.json: "effects" names "%s", but there is no %s.wav'
                 % (key, key))
    per_effect = {k.lower(): v for k, v in settings.get("effects", {}).items()}

    patterns = []
    instrument_blocks = []
    flags_list = []
    report = []
    for index, (file, effect) in enumerate(zip(files, names)):
        p = dict(settings.get("defaults", {}))
        p.update(per_effect.get(effect.lower(), {}))
        where = file
        values, rate, loop = read_wav(os.path.join(folder, file))

        first = int(float(p.get("start", 0)) * rate)
        last = int(float(p["end"]) * rate) if "end" in p else len(values)
        if first > 0 or last < len(values):
            values = values[first:last]
            if loop:
                loop = (loop[0] - first, loop[1] - first, loop[2])
        fade = min(len(values), int(float(p.get("fade_out", 0)) * rate))
        for i in range(fade):
            values[len(values) - fade + i] *= 1 - (i + 1) / fade
        peak = max((abs(v) for v in values), default=0)
        if p.get("normalize") and peak > 0:
            values = [v / peak for v in values]
        if "gain" in p:
            values = [v * float(p["gain"]) for v in values]

        new_rate = p.get("rate")
        if new_rate is None and settings.get("max_rate") \
           and rate > settings["max_rate"]:
            new_rate = settings["max_rate"]
        if "loop" in p:
            if p["loop"] is True:
                loop = (0, len(values), False)
            elif not p["loop"]:
                loop = None
            else:
                loop = (int(p["loop"][0]), int(p["loop"][1]), False)
        if loop and "ping_pong" in p:
            loop = (loop[0], loop[1], bool(p["ping_pong"]))
        if new_rate and new_rate != rate:
            before = len(values)
            values = resample(values, rate, new_rate)
            if loop:
                scale = len(values) / before
                loop = (int(round(loop[0] * scale)),
                        int(round(loop[1] * scale)), loop[2])
            rate = new_rate
        if loop:
            start = max(0, min(loop[0], len(values)))
            end = max(start, min(loop[1], len(values)))
            loop = (start, end, loop[2]) if end > start else None
            # libxm ignores what follows a loop
            if loop:
                values = values[:end]
            n = int(float(p.get("crossfade", 0)) * rate) if loop else 0
            if n:
                start, end = loop[0], loop[1]
                if start < n or end - start < 2 * n:
                    # The blend uses the audio before the loop's start
                    if start != 0 or end < 3 * n:
                        fail(where + ": the loop is too short for this crossfade")
                    # A loop of the whole sample: drop its first part and
                    # blend that part into the end instead.
                    head = values[:n]
                    values = values[n:]
                    end -= n
                else:
                    head = values[start - n:start]
                for i in range(n):
                    t = (i + 1) / (n + 1)
                    j = end - n + i
                    values[j] = values[j] * (1 - t) + head[i] * t
                loop = (start, end, loop[2])

        # Tuning: the note C-4 must play the sample at its own rate.
        semitones = 12 * math.log2(rate / C4_RATE) + float(p.get("pitch", 0))
        relative = int(math.floor(semitones + 0.5))
        finetune = int(round((semitones - relative) * 128))
        if finetune > 127:
            relative += 1
            finetune -= 256
        if not -96 <= relative <= 95:
            fail("%s: sample rate %d with this pitch cannot be tuned" % (where, rate))

        # Sample data: 16 bit, stored as differences.
        pcm = [max(-32768, min(32767, int(round(v * 32767)))) for v in values]
        deltas = bytearray()
        previous = 0
        for v in pcm:
            deltas += struct.pack("<h", ((v - previous + 32768) & 0xFFFF) - 32768)
            previous = v

        envelope = p.get("envelope") or []
        if len(envelope) > 12:
            fail(where + ": an envelope has at most 12 points")
        env_bytes = bytearray()
        for point in envelope:
            env_bytes += struct.pack("<HH", int(point[0]), int(point[1]))
        env_bytes += bytes(48 - len(env_bytes))
        env_type = 0
        sustain = 0
        if envelope:
            env_type |= 1
            if "sustain" in p:
                env_type |= 2
                sustain = int(p["sustain"])

        block = bytearray()
        block += struct.pack("<I", 263)
        block += effect.encode("ascii", "replace")[:22].ljust(22, b"\0")
        block += struct.pack("<BH", 0, 1)
        block += struct.pack("<I", 40)
        block += bytes(96)  # every note uses sample 0
        block += env_bytes
        block += bytes(48)  # panning envelope
        block += struct.pack("<BBBBBBBBBBBBBB", len(envelope), 0, sustain, 0, 0,
                             0, 0, 0, env_type, 0, 0, 0, 0, 0)
        block += struct.pack("<H", int(p.get("fadeout", 0)))
        block += bytes(263 - len(block))
        sample_type = 0x10  # 16 bit
        if loop:
            sample_type |= 2 if loop[2] else 1
        block += struct.pack("<III", len(deltas),
                             loop[0] * 2 if loop else 0,
                             (loop[1] - loop[0]) * 2 if loop else 0)
        block += struct.pack("<BbBBbB", int(p.get("volume", 64)), finetune,
                             sample_type, int(p.get("pan", 128)), relative, 0)
        block += effect.encode("ascii", "replace")[:22].ljust(22, b"\0")
        block += deltas
        instrument_blocks.append(bytes(block))

        rows = p.get("rows") or ["C-4"]
        if len(rows) > 256:
            fail(where + ": a pattern has at most 256 rows")
        packed = b"".join(parse_row(r, channels, index + 1, instruments, where)
                          for r in rows)
        patterns.append(struct.pack("<IBHH", 9, 0, len(rows), len(packed)) + packed)

        flags_list.append((1 if p.get("priority") else 0)
                          | (2 if p.get("single") else 0))
        report.append("%3d  %-24s %6d Hz %8d frames %6.2f s%s"
                      % (index, effect, rate, len(pcm),
                         len(pcm) / rate if rate else 0,
                         "  loop" if loop else ""))

    header = bytearray()
    header += b"Extended Module: "
    header += name.encode("ascii", "replace")[:20].ljust(20, b" ")
    header += b"\x1a"
    header += b"sfx_build.py".ljust(20, b" ")
    header += struct.pack("<H", 0x0104)
    header += struct.pack("<IHHHHHHHH", 276, len(files), 0, channels,
                          len(files), len(files), 1,
                          int(settings.get("speed", 6)),
                          int(settings.get("bpm", 125)))
    header += bytes(range(len(files))).ljust(256, b"\0")
    with open(out_xm, "wb") as f:
        f.write(header)
        for block in patterns:
            f.write(block)
        for block in instrument_blocks:
            f.write(block)

    if out_ids:
        prefix = identifier(name)
        ids = [identifier(n) for n in names]
        if len(set(ids)) != len(ids):
            fail("two files give the same identifier: rename one of them")
        lines = ["", "// Sound effects, in the order of the file names. "
                 "Made by fastmix/tools/sfx_build.py.", "enum {"]
        lines += ["\t%s_%s = %d," % (prefix, n, i) for i, n in enumerate(ids)]
        lines += ["\t%s_COUNT = %d" % (prefix, len(ids)), "};"]
        if any(flags_list):
            lines += ["// Default flags of each effect, from sfx.json: "
                      "1 is XM_SFX_PRIORITY, 2 is XM_SFX_SINGLE.",
                      "static const uint8_t %s_flags[%d] = { %s };"
                      % (name, len(ids), ", ".join(str(v) for v in flags_list))]
        with open(out_ids, "w") as f:
            f.write("\n".join(lines) + "\n")

    print("\n".join(report), file=sys.stderr)


if __name__ == "__main__":
    main()
