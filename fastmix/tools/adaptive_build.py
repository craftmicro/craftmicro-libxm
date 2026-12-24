#!/usr/bin/env python3
"""Reads the description of a module's adaptive music (a JSON file) and writes
the C text that pack.sh adds to the module's header: names for the layers,
mixes and sections, and the tables that xm_adaptive_configure() takes.

Usage: adaptive_build.py <description.json> <module file> <scan program>
                         <output text file> <name>

The description (every part is optional):

    {
      "rows_per_beat": 4,
      "beats_per_bar": 4,
      "layers":   { "bass": [1], "drums": [4, 7], "brass": [5, 6] },
      "mixes":    { "calm":   ["bass"],
                    "battle": { "bass": 1, "drums": 1, "brass": 0.5 } },
      "sections": { "intro":   { "positions": [0, 1], "next": "village" },
                    "village": [2, 5],
                    "waltz":   { "positions": [6, 9], "beats_per_bar": 3 } }
    }

layers    A layer is a name for some channels. Channels are numbered from 1,
          as a tracker shows them.
mixes     A mix says how loud each layer is: a list of the layers that are
          on, or a volume from 0 to 1 per layer. Layers that a mix does not
          name are off. Channels that are in no layer are not changed by any
          mix. If a channel is in several layers, the loudest one counts.
sections  A section is a range of the song's pattern order: the first and the
          last position, numbered from 0. "next" names the section that
          follows it; without it the section repeats. A section can have its
          own rows_per_beat and beats_per_bar, and can set "tempo" (ticks per
          row), "bpm" and "volume" (0 to 1), which are otherwise the values
          the song has at that place when it is played from its start.

With the name "music" the output defines MUSIC_LAYER_<NAME>, MUSIC_MIX_<NAME>
and MUSIC_SECTION_<NAME> (numbered in the order of the description),
music_layers[] (the channels of each layer, bit 0 = channel 1) and
music_adaptive (an xm_adaptive_info_t).
"""

import json
import re
import subprocess
import sys


def fail(text):
    sys.exit("adaptive_build.py: " + text)


def identifier(text):
    return re.sub(r"[^A-Za-z0-9]+", "_", text).strip("_").upper()


def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    json_path, module, scan, out_path, name = sys.argv[1:]
    with open(json_path) as f:
        try:
            d = json.load(f)
        except ValueError as e:
            fail("%s: %s" % (json_path, e))

    known = {"rows_per_beat", "beats_per_bar", "layers", "mixes", "sections"}
    for key in d:
        if key not in known:
            fail('unknown property "%s"' % key)
    rows_per_beat = int(d.get("rows_per_beat", 4))
    beats_per_bar = int(d.get("beats_per_bar", 4))
    if not 1 <= rows_per_beat <= 255 or not 1 <= beats_per_bar <= 255:
        fail("rows_per_beat and beats_per_bar must be 1 to 255")
    layers = d.get("layers", {})
    mixes = d.get("mixes", {})
    sections = d.get("sections", {})
    if len(sections) > 255 or len(mixes) > 255:
        fail("at most 255 sections and 255 mixes")
    for group, what in ((layers, "layer"), (mixes, "mix"), (sections, "section")):
        ids = [identifier(n) for n in group]
        for n in group:
            if not identifier(n):
                fail('the %s name "%s" has no letters or digits' % (what, n))
        if len(set(ids)) != len(ids):
            fail("two %s names are equal after conversion to upper case" % what)

    # Sections: positions
    section_list = []
    for n, s in sections.items():
        if isinstance(s, list):
            s = {"positions": s}
        for key in s:
            if key not in ("positions", "next", "rows_per_beat", "beats_per_bar",
                           "tempo", "bpm", "volume"):
                fail('section "%s": unknown property "%s"' % (n, key))
        p = s.get("positions")
        if (not isinstance(p, list) or len(p) != 2
                or not all(isinstance(x, int) for x in p) or not 0 <= p[0] <= p[1]):
            fail('section "%s": "positions" must be [first, last]' % n)
        if "next" in s and s["next"] not in sections:
            fail('section "%s": the next section "%s" does not exist' % (n, s["next"]))
        section_list.append((n, s))

    # The module: channel count, and the values at the start of each section
    result = subprocess.run(
        [scan, module] + ["%d-%d" % tuple(s["positions"]) for _, s in section_list],
        capture_output=True, text=True)
    if result.returncode:
        fail(result.stderr.strip() or "could not read the module")
    channels = 0
    scanned = {}
    for line in result.stdout.splitlines():
        word = line.split()
        if word[0] == "module":
            channels = int(word[1])
        elif word[0] == "section":
            scanned[int(word[1])] = [int(x) for x in word[2:5]]
        elif word[0] == "warning":
            index = int(word[2].rstrip(":"))
            print('warning: section "%s":%s' % (section_list[index][0],
                                                line.split(":", 1)[1]), file=sys.stderr)

    # Layers: one bit per channel
    masks = []
    for n, chans in layers.items():
        if not isinstance(chans, list) or not chans:
            fail('layer "%s" must be a list of channel numbers' % n)
        mask = 0
        for c in chans:
            if not isinstance(c, int) or not 1 <= c <= channels:
                fail('layer "%s": the module has channels 1 to %d, not %s'
                     % (n, channels, c))
            if c > 32:
                fail('layer "%s": only channels 1 to 32 can be controlled' % n)
            mask |= 1 << (c - 1)
        masks.append(mask)
    in_a_layer = 0
    for mask in masks:
        in_a_layer |= mask

    # Mixes: a volume per channel. 255 = the channel's own volume.
    names = list(layers)
    mix_rows = []
    for n, m in mixes.items():
        if isinstance(m, list):
            m = {layer: 1 for layer in m}
        if not isinstance(m, dict):
            fail('mix "%s" must be a list of layers or a volume per layer' % n)
        row = [255] * channels
        for c in range(min(channels, 32)):
            if in_a_layer >> c & 1:
                row[c] = 0
        for layer, volume in m.items():
            if layer not in layers:
                fail('mix "%s": the layer "%s" does not exist' % (n, layer))
            if isinstance(volume, bool):
                volume = 1 if volume else 0
            if not isinstance(volume, (int, float)) or not 0 <= volume <= 1:
                fail('mix "%s": the volume of "%s" must be 0 to 1' % (n, layer))
            value = int(round(volume * 255))
            for c in range(channels):
                if masks[names.index(layer)] >> c & 1:
                    row[c] = max(row[c], value)
        mix_rows.append(row)

    upper = identifier(name)
    out = ["", "// Adaptive music: see fastmix/xm_adaptive.h. Made by "
               "fastmix/tools/adaptive_build.py.",
           "// libxm's headers use \"restrict\", which is not a C++ keyword",
           "#ifdef __cplusplus", "#define restrict __restrict", "#endif",
           "#include <xm_adaptive.h>",
           "#ifdef __cplusplus", "#undef restrict", "#endif", ""]

    def enum(kind, group):
        if not group:
            return
        out.append("enum {")
        for i, n in enumerate(group):
            out.append("\t%s_%s_%s = %d," % (upper, kind, identifier(n), i))
        out.append("\t%s_%s_COUNT = %d" % (upper, kind, len(group)))
        out.append("};")
        out.append("")

    enum("LAYER", layers)
    if layers:
        out.append("// The channels of each layer: bit 0 is channel 1")
        out.append("static const uint32_t %s_layers[] = { %s };"
                   % (name, ", ".join("0x%X" % m for m in masks)))
        out.append("")
    enum("MIX", mixes)
    if mixes:
        out.append("// The volume of each channel in each mix: 0 to 254, "
                   "or 255 for the channel's own volume")
        out.append("static const uint8_t %s_mixes[] = {" % name)
        for (n, _), row in zip(mixes.items(), mix_rows):
            out.append("\t%s, // %s" % (", ".join(str(v) for v in row), n))
        out.append("};")
        out.append("")
    enum("SECTION", sections)
    if sections:
        order = list(sections)
        out.append("static const xm_adaptive_section_t %s_sections[] = {" % name)
        for i, (n, s) in enumerate(section_list):
            tempo, bpm, volume = scanned.get(i, [0, 0, 255])
            if "tempo" in s:
                tempo = int(s["tempo"])
            if "bpm" in s:
                bpm = int(s["bpm"])
            if "volume" in s:
                if not 0 <= s["volume"] <= 1:
                    fail('section "%s": "volume" must be 0 to 1' % n)
                volume = int(round(s["volume"] * 64))
            if not 0 <= tempo <= 255 or not 0 <= bpm <= 255:
                fail('section "%s": tempo and bpm must be 0 to 255' % n)
            rpb = int(s.get("rows_per_beat", rows_per_beat))
            bpb = int(s.get("beats_per_bar", beats_per_bar))
            if not 1 <= rpb <= 255 or not 1 <= bpb <= 255:
                fail('section "%s": rows_per_beat and beats_per_bar must be '
                     '1 to 255' % n)
            out.append("\t{ .first = %d, .last = %d, .next = %d, .tempo = %d, "
                       ".bpm = %d, .global_volume = %d, .rows_per_beat = %d, "
                       ".beats_per_bar = %d }, // %s"
                       % (s["positions"][0], s["positions"][1],
                          order.index(s.get("next", n)), tempo, bpm, volume,
                          rpb, bpb, n))
        out.append("};")
        out.append("")
    out.append("static const xm_adaptive_info_t %s_adaptive = {" % name)
    out.append("\t.rows_per_beat = %d, .beats_per_bar = %d, .num_channels = %d,"
               % (rows_per_beat, beats_per_bar, channels))
    # In the order of the struct, which C++ requires
    out.append("\t.num_sections = %d, .num_mixes = %d,"
               % (len(sections), len(mixes)))
    out.append("\t.sections = %s, .mixes = %s,"
               % (name + "_sections" if sections else "0",
                  name + "_mixes" if mixes else "0"))
    out.append("};")
    with open(out_path, "w") as f:
        f.write("\n".join(out) + "\n")
    print("adaptive music: %d layers, %d mixes, %d sections"
          % (len(layers), len(mixes), len(sections)), file=sys.stderr)


main()
