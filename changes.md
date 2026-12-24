# Changes

Changes made in this fork, newest first. Changes that come from upstream
([Artefact2/libxm](https://github.com/Artefact2/libxm)) are in the git history
and are not listed here, except for the upstream commit each merge brought in.

## 2026-12-24

- Library version 0.4.0.
- Added the first part of adaptive music, `fastmix/xm_adaptive.c`: the
  program sets the volume of any channels of a module while it plays, to
  switch layers of the music on and off. A change takes effect at once or
  when the next row, beat, bar or pattern starts, and can be spread over a
  fade time. Silent channels keep playing, so a layer that is switched on is
  at the right place in the music. For this, `xm_fastmix` gained a volume per
  channel (`xm_fastmix_set_channel_volume()`) and a function that it calls
  before each row (`xm_fastmix_set_row_hook()`). RAM: 12 bytes per channel in
  the mixer, and about 200 bytes plus 12 per channel for the controller.
  Without requests the output is identical to before.
- Added sections to adaptive music: a section is a range of the pattern
  order that loops, or continues with another section. The program asks for
  a section and the song jumps to it at once or at the next row, beat, bar or
  pattern, optionally keeping the row and optionally fading out the notes
  that are sounding (`xm_fastmix_fade_out_notes()`). A section can set the
  tempo, BPM and global volume when it starts, and have its own metre. The
  jump sets the state of libxm's position jump effect, so no upstream file
  is changed.
- `pack.sh` reads a description of a module's adaptive music from a JSON file
  next to the module (`song.xm` and `song.json`) and adds names and tables to
  the header: layers (names for channels), mixes (a volume per layer) and
  sections. `xm_adaptive_configure()` takes the table and
  `xm_adaptive_set_mix()` applies a mix. The tool plays the module on the
  computer to find the tempo, BPM and global volume at the start of each
  section, and warns about notes whose instrument depends on what was played
  before their section (`fastmix/tools/adaptive_build.py`,
  `fastmix/tools/xm_adaptive_scan.c`).
- `XM_TIMING_FUNCTIONS` and `XM_MUTING_FUNCTIONS` are now off by default in
  `fastmix/tools/build.sh`, `fastmix/tools/pio_library.py` and the two
  examples. With either on, every instrument of a module is copied from the
  flash image to RAM (308 bytes each), because those functions write to
  them. A project that needs libxm's functions for muting single channels or
  instruments, or for reading when notes were played, turns them on again
  with `-DXM_TIMING_FUNCTIONS=1 -DXM_MUTING_FUNCTIONS=1` and packs its images
  with `TIMING=1 MUTING=1`. **Flash images made before this change must be
  made again**: `xm_flash_check()` rejects them. Measured on a Teensy 3.6 with
  one piece of music and five effects: music RAM 9,424 to 7,648 bytes.
- The slots of a sound effects player share one loop table. Together with
  the change above, 4 slots need 3,840 bytes on a Teensy 3.6 (before: 6,320),
  about 0.9 kB per slot.
- Library version 0.3.0.
- Added a sound effects player, `fastmix/xm_sfx.c`. It plays effects from a
  second module next to the music, and is independent of the music's context,
  so the music can be replaced while effects play. In the effects module each
  pattern is one effect (pattern 0 is effect 0). The program chooses a number
  of slots when it creates the player; each slot plays one effect at a time.
  When all slots are in use a new effect cuts the one that started first,
  except effects played with `XM_SFX_PRIORITY`. `XM_SFX_SINGLE` makes an
  effect that is played again reuse its own slot. Volume, pan and pitch can be
  set per play and changed while the effect plays. RAM per slot is about
  1.2 kB for a module with one channel.
- Added `fastmix/tools/sfx_pack.sh` and `sfx_build.py`: they make an effects
  module and its flash image from a folder of WAV files, numbered in
  alphabetical order, with an enum of the effect names. An optional
  `sfx.json` in the folder sets volume, pan, pitch, loop (with an optional
  crossfade), envelope, sample rate, trimming, level, default flags and the
  pattern rows of each effect.
- `xm_fastmix` gained what the effects player needs: `xm_fastmix_generate_add()`
  (adds to the output buffer), a gain and a pitch per mixer, one-shot mode
  (the mixer stops at the end of the pattern and lets the notes finish),
  `xm_fastmix_restart()` and `xm_fastmix_cut()`. `xm_flash` gained contexts
  that play one pattern (`xm_flash_create_one_pattern()`), which several
  slots use on one image. Playback of music is unchanged: the mixer and flash
  tests give the same results as before.
- Library version 0.2.0.
- Added `xm_fastmix_reset_volume_on_loop()`. A module that fades out at its
  end by lowering its global volume is quiet or silent from its second pass
  on, because nothing sets the global volume back. With the option on, the
  mixer sets it back to the module's initial value when a new pass starts.
  Off by default.
- The USB audio stream of `fastmix/examples/esp32s3_usb_stream` now carries
  its sample rate (packet `XMP2`), and `fastmix/tools/usb_listen_macos.c`
  plays at that rate. Before, the listener always played at 48000 Hz. It still
  plays the older `XMPK` packets.
- Added half-rate sample storage. `fastmix/tools/pack.sh` takes
  `HALF_RATE=adaptive` or `HALF_RATE=full` and then stores instrument samples
  at half their rate (`fastmix/tools/half_rate.c`); `xm_fastmix.c` plays them.
  `full` converts every sample (images 47% smaller over 35 modules) and
  removes the upper half of each sample's frequency range. `adaptive` converts
  only the samples with little energy there (30% smaller at the default
  threshold of -30 dB). Processor time is unchanged. The default is off.
- Added `fastmix/tools/build.sh`, which the test scripts and `pack.sh` use.
  It was missing from the repository since the first commit of this fork,
  because upstream's `.gitignore` ignores every name that starts with `build`.
- Added `library.json` and `fastmix/tools/pio_library.py`: a PlatformIO
  project can use this repository as a library through `lib_deps`. The script
  gives every libxm option a default that the project's `build_flags` can
  override, and generates `xm.h`. The Craft Micro SDK's audio adapter
  (`extras/adapters/libxm_music.h` in craftmicro-sdk) uses the library this way.
- Flash images now store pattern data packed: an empty position takes one
  bit. The player unpacks one row at a time. The 35 music modules tested are
  15% smaller in total (6% to 74% each). Measured load is unchanged on both
  boards (Teensy 3.6: 6.77% packed and unpacked). There is no unpacked image
  format.
- First edit to an upstream file: 6 lines in `src/play.c`, inside
  `#if XM_PACKED_PATTERNS`, that fetch each row through `xm_packed_row()`.
  Programs that play from flash must define `XM_PACKED_PATTERNS=1`.
- Added `fastmix/examples/esp32s3_usb_stream/`: plays a module from flash on
  an ESP32-S3 and sends the audio over the USB cable, and
  `fastmix/tools/usb_listen_macos.c`, which plays that stream on a Mac. The
  ESP32-S3 has no analogue output and no Bluetooth Classic, so this is the way
  to hear it without extra hardware. A 16-channel module
  (949,169 bytes of RAM with upstream's loader) plays with 36,384 bytes.
- Moved `gen_xm_h.py` to `fastmix/tools/`, because both examples use it.
- Added `fastmix/xm_flash.c`: plays a module from flash. A tool on the
  computer (`fastmix/tools/pack.sh`) converts a module to a flash image; the
  player keeps only the playback state in RAM. A 12-channel module that needs
  598,543 bytes of RAM with upstream's loader plays on a Teensy 3.6 with
  29,536 bytes.
- Added `fastmix/test/run_flash.sh`: checks that a module played from a
  write-protected flash image gives the same output as one loaded normally.
- The Teensy example has a play-from-flash build (`teensy36_flash`).
- Forked from upstream at commit `f39f47c` (19 November 2026).
- Added `fastmix/`: an integer block mixer, `xm_fastmix_generate()`, as an
  alternative to `xm_generate_samples()`. It produces 16-bit stereo output and
  does its own volume ramping. Measured with an 8-channel module at 48 kHz,
  interpolation and ramping on: 6.5% of a Teensy 3.6 (upstream's mixer: 42.3%)
  and 7.1% of an ESP32-S3 (upstream's mixer: 45.5%).
- Added `fastmix/test/`: a test for this computer that compares the new mixer
  with upstream's on every module in `tests/`.
- Added `fastmix/compat/stdbit.h`: stand-in for a C23 header that the Teensy,
  ESP32 and macOS C libraries do not have.
- Added `fastmix/tools/xm_to_h.py`: converts a module file to a C header.
- Added `fastmix/examples/teensy3_dac/`: plays a module on a Teensy 3.5 or 3.6
  through the two DAC pins.
- Added `CLAUDE.md` and this file.
