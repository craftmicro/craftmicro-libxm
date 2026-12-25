# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A fork of [Artefact2/libxm](https://github.com/Artefact2/libxm), a library that plays XM, MOD and S3M tracker music. The fork adapts it for microcontrollers (tested on Teensy 3.6 and ESP32-S3). It is part of the Craft Micro family but does not depend on the Craft Micro SDK, and must stay usable without it.

Priorities, in order: processor time, then RAM, then flash.

`changes.md` lists what this fork has changed, by date. Add a short entry for every change that is merged.

## Relationship with upstream

- Remotes: `origin` is `craftmicro/craftmicro-libxm`, `upstream` is `Artefact2/libxm`.
- `gh` treats a fork's parent as the default repository. Always pass `--repo craftmicro/craftmicro-libxm` to `gh pr` commands, or a pull request is opened against upstream.
- The fork must stay mergeable with upstream. Upstream's folders are `src/`, `examples/`, `tests/` and `docs/`. Put new code in new files outside them (currently everything is in `fastmix/`). Keep any edit inside an upstream file to a few lines. The only such edit so far is in `src/play.c`: 6 lines in `xm_row()` inside `#if XM_PACKED_PATTERNS`, marked with a `craftmicro-libxm` comment. If a merge from upstream conflicts there, re-apply those lines around upstream's new code.
- Upstream's `.gitignore` ignores every name that starts with `build`. Add such a file with `git add -f` (`fastmix/tools/build.sh` was added this way), and avoid the prefix for new files.
- A fix that is not specific to microcontrollers belongs upstream, as a pull request to `Artefact2/libxm`. Ask the author of this fork before opening one.
- Merge from upstream deliberately, not continuously. After a merge, run the mixer test and rebuild the example: `fastmix/xm_fastmix.c` reads upstream's internal structs (`src/xm_internal.h`), so a renamed field appears as a compile error there.

## Constraints

- Upstream is written in C23. It needs GCC 14 or newer, or a recent Clang. On ESP32 this means PlatformIO platform `espressif32` 9.0.0 or newer; the 6.x platforms use GCC 8.4 and cannot compile it.
- libxm takes all its options as compiler definitions (`XM_RAMPING`, `XM_SAMPLE_TYPE` and so on; the list with defaults is in `src/CMakeLists.txt`). Every file in one build must get the same definitions, because they change struct layouts.
- `xm.h` does not exist in the repository. CMake generates it from `src/xm.h.in`. Builds without CMake generate it themselves (see `fastmix/test/run.sh` and `fastmix/examples/teensy3_dac/gen_xm_h.py`).
- libxm does not allocate memory. The caller asks for the size and supplies the memory.

## fastmix

`fastmix/xm_fastmix.c` is an alternative to upstream's `xm_generate_samples()`. It calls upstream's `xm_tick()` once per tick, then mixes each channel for all the frames up to the next tick, using integer arithmetic only. Upstream's mixer handles one frame at a time in float.

- It requires `XM_RAMPING=0`, because it does its own ramping, and `XM_SAMPLE_TYPE` of `int8_t` or `int16_t`.
- It detects a new note by comparing each channel's sample and position with what it left there after the previous tick. Upstream changes the position only when a note starts.
- With ramping off, its output must match upstream's mixer to within rounding. `fastmix/test/` checks this.
- `xm_fastmix_reset_volume_on_loop()` makes the mixer set the global volume back to the module's initial value when the loop count increases. It is off by default, and must stay off in `fastmix/test/`, where the output is compared with upstream's.
- Not done yet: a fast path for ping-pong loops played backwards (they use the slow per-frame path), support for `xm_seek()` (after `xm_reset_context()` call `xm_fastmix_restart()`), and audio hardware output for boards other than Teensy 3.5/3.6.

## Playing from flash

Upstream's `xm_create_context()` copies the whole module into RAM, and stores patterns unpacked (5 bytes per note position). Most modules then do not fit in a microcontroller's RAM. `fastmix/xm_flash.c` avoids this: `fastmix/tools/pack.sh` runs upstream's loader on the computer and writes the arrays that playback only reads (patterns, sample data, instruments, sample descriptions) to a flash image, and `xm_flash_create()` builds a context whose pointers point into that image.

Pattern data is packed in the image: a row is a bit per channel (empty or not), then for each channel that is not empty a byte saying which bytes of the slot are not zero, then those bytes. `xm_packed_row()` in `xm_flash.c` unpacks the current row into a buffer in RAM, and the context's `pattern_slots` points at that buffer. Rows have no index: the next row starts where the previous one ended, and after a jump the rows of the pattern are skipped from its start. Packing was measured to cost no processor time (Teensy 3.6: 6.77% with and without), so there is no unpacked image format.

- The image is a copy of upstream's internal structs. It is valid only in a program compiled with the same `XM_*` definitions as the tool that made it; `xm_flash_check()` compares struct sizes and a hash of the definitions. `fastmix/tools/build.sh` holds the definitions used on the computer. Keep them equal to the example's `platformio.ini`.
- Every file of libxm and `xm_flash.c` must be compiled with `XM_PACKED_PATTERNS=1` to play from flash. `play.c` then calls `xm_packed_row()` for each row. That function recognises a context made by `xm_create_context()` (no marker before its slots) and returns its unpacked row, so such a program plays normally loaded modules too.
- Upstream's own saved format (`xm_dump_context()`) cannot be used from flash: `xm_restore_context()` writes pointers into the data.
- Instruments are copied to RAM if `XM_TIMING_FUNCTIONS` or `XM_MUTING_FUNCTIONS` is on, and sample descriptions if `XM_TIMING_FUNCTIONS` is on, because those functions write to them. Both options are off by default in this fork's build scripts and library defaults for that reason (308 bytes of RAM per instrument); the tests must pass with them on too. With `XM_LOOPING_TYPE=2`, 256 bytes of RAM per entry of the pattern order table are also needed; this is usually the largest part of the remaining RAM.
- Any new upstream code that writes to patterns, sample data, instruments or samples during playback breaks this. `fastmix/test/run_flash.sh` detects it: the image is in write-protected memory during the test.
- `xm_print_pattern()` (debugging, `XM_VERBOSE` only) reads pattern data directly and does not work on a context made by `xm_flash_create()`.
- Sample data can be stored at half rate to make the image smaller: `HALF_RATE=adaptive` or `HALF_RATE=full` given to `pack.sh` (`fastmix/tools/half_rate.c`, which runs on the computer only). A converted sample is low-pass filtered, every second frame is kept, and bit 31 of its `index` is set (`XM_FASTMIX_HALF_RATE`). Its length, loop and playback step keep their meaning in original frames, so libxm's code is unchanged; only `xm_fastmix.c` reads the data differently. The converted sample loses the upper half of its frequency range. `adaptive` converts only samples with little energy there (`HALF_RATE_DB`, default -30 dB) and never short waveforms. The program needs no setting, and the processor time is the same. Upstream's `xm_generate_samples()` cannot play such an image.
- Not done yet: loading an image from a file or SD card.

## Sound effects

`fastmix/xm_sfx.c` plays sound effects from a second flash image, independent of the music's context. In the effects module each pattern is one effect, and the pattern order is not used. `fastmix/tools/sfx_pack.sh` makes the image from a folder of WAV files (`sfx_build.py` writes the `.xm`, then the normal pack tool runs); a module made in a tracker is packed with `pack.sh`.

- Each slot is a context made by `xm_flash_create_one_pattern()` (pattern order of length 1, so its loop table is 256 bytes) plus an `xm_fastmix` mixer in one-shot mode. Starting an effect is: set the pattern, `xm_reset_context()`, `xm_set_sample_rate()` (the reset clears the rate), `xm_fastmix_restart()`.
- One-shot mode decides that the pattern has ended by repeating the condition at the top of upstream's `xm_tick()` (`next_tick_starts_row()` in `xm_fastmix.c`) and then reading `current_row`, `position_jump` and `pattern_break`. After the end it keeps the last row going by setting `extra_rows` before each tick, as the pattern delay effect (EEx) does, so envelopes and fade-out continue. If upstream changes `xm_tick()` or `xm_row()`, check this code; `fastmix/test/run_sfx.sh` covers it.
- The slots of one player share one loop table (256 bytes; nothing reads its counts, because a slot's context has no maximum loop count) and one RAM copy of the instruments and samples (needed only with `XM_TIMING_FUNCTIONS` or `XM_MUTING_FUNCTIONS`). Without sharing, every slot would hold its own.
- The functions that play, stop and change effects only add a request to a queue with one writer and one reader; `xm_sfx_mix()` handles the requests. This is what makes them safe to call while the mix runs in an interrupt or another task.
- Music and effects are compiled with one set of `XM_*` options, so they have the same sample width.
- Not done yet: a way to play an effects module with more than 256 patterns, and reducing the RAM per slot further (about 0.9 kB; upstream's context struct holds a 256-byte pattern order table and a 256-byte default channel panning table that an effect does not need).

## Adaptive music

`fastmix/xm_adaptive.c` lets a program change music while it plays. Done so far: volumes per channel ("layers"), applied at a sync point (now, next row, beat, bar or pattern) with an optional fade, and sections (ranges of the pattern order that loop or continue with another section, with jumps between them at a sync point). `pack.sh` reads a description (JSON, next to the module with the same name, or `ADAPTIVE=<file>`) and adds names and tables to the header; the format is documented at the top of `fastmix/tools/adaptive_build.py`. The Craft Micro SDK's `XmMusic` uses all of it. Changing to another module with a fade-out is in the SDK's adapter (`XmSfx::changeMusic`), not in this library.

- The mixer holds the mechanism and the controller holds the policy. `xm_fastmix.c` has a volume per channel, moved towards its target once per tick by the share of the fade that the tick covers, and a row hook that it calls before `xm_tick()` whenever that tick will start a row. The hook is told the row and whether a new pattern starts; it works this out from `current_row`, `position_jump`, `pattern_break`, `jump_row` and `jump_dest`, so check it if upstream changes `xm_row()`. The hook is also where section jumps are made (`enter_section()` in `xm_adaptive.c`): it sets `position_jump`, `jump_dest` and `jump_row`, which `xm_row()` acts on before it reads the row, as it does for the Bxx effect. This needs the position jump effect compiled in.
- A section loops because the hook sees that the next row would be outside the section and jumps to the start of the section named in `next`. A position jump written in the music is obeyed and can leave the section.
- "Now" for a section is done by setting `current_tick` to the tempo, so that the next tick starts a row, and jumping at that row.
- With sections, rows are played many times on purpose, so `xm_adaptive_set_sections()` turns off libxm's loop limit and the mixer's reset of the volume on a loop. A section's `global_volume` replaces the reset. In a section table `global_volume` 0 is silence; "do not set" is `XM_SECTION_KEEP`.
- `adaptive_build.py` runs `xm_adaptive_scan.c` (computer only), which plays the module through its pattern order with the mixer's row hook and records tempo, BPM and global volume when each section's first position starts. It turns a jump backwards into "next position", so that sections after a loop written in the music are reached. Its warning about notes without an instrument number has no automated test, because `sfx_build.py`, which makes the test modules, always writes an instrument number.
- The text added to the header uses designated initialisers in the order of the structs, and defines `restrict` around its include of `xm_adaptive.h`, so that it compiles as C++. If a struct in `xm_adaptive.h` changes order, change `adaptive_build.py` too.
- A mix in the header is one byte per channel (255 = the channel's own volume, which is also what volume 1 gives). `xm_adaptive_set_mix()` uses one queue entry per different volume in the mix, and refuses the whole mix if they do not all fit.
- `xm_adaptive.c` has the request queue (one writer, one reader, as in `xm_sfx.c`) and, per channel, the change that waits for its sync point. Use `xm_adaptive_generate()` in place of `xm_fastmix_generate()`.
- Only the first 32 channels can be controlled (one bit each in a request).
- A module file does not say how many rows a beat or a bar has. The program sets it (`xm_adaptive_set_meter()`, default 4 rows per beat and 4 beats per bar). Bars are counted from the start of each pattern.
- libxm's loader adds random dither when it converts 16-bit samples to 8 bits, with a state that persists between loads, so two loads of one file give slightly different sample data. A test that compares two outputs exactly must take both from one loaded context (`fastmix/test/adaptive.c` does).

## Commands

Compare the mixer with upstream's on this computer (needs a C23 compiler as `cc`):

```bash
sh fastmix/test/run.sh                       # all modules in tests/
sh fastmix/test/run.sh path/to/file.xm       # one module
SAMPLE_TYPE=int8_t INTERPOLATION=0 sh fastmix/test/run.sh   # other configurations
```

Check the play-from-flash loader (same arguments and options):

```bash
sh fastmix/test/run_flash.sh
TIMING=1 MUTING=1 sh fastmix/test/run_flash.sh   # instruments and samples are copied to RAM
```

Check the sound effects player and `sfx_build.py` (it generates its own WAV files; an optional argument is a file that receives example audio as 16-bit stereo at 48000 Hz without a header):

```bash
sh fastmix/test/run_sfx.sh
```

Check adaptive music, including the description that `pack.sh` reads (it generates its own modules):

```bash
sh fastmix/test/run_adaptive.sh
```

Make an effects image from a folder of WAV files:

```bash
SAMPLE_TYPE=int8_t sh fastmix/tools/sfx_pack.sh path/to/folder sfx.h sfx
```

The scripts pass `-D_Float32=float` because Apple's Clang does not have that C23 type.

Build and upload the Teensy example (the module to play is not in the repository):

```bash
cd fastmix/examples/teensy3_dac
python3 ../../tools/xm_to_h.py path/to/file.xm module.h
pio run -e teensy36 -t upload
```

Or play the module from flash (the options given to `pack.sh` must match the example's `build_flags`):

```bash
SAMPLE_TYPE=int8_t sh ../../tools/pack.sh path/to/file.xm module_flash.h module_flash
pio run -e teensy36_flash -t upload
```

Build the ESP32-S3 example, which sends its audio over USB, and listen to it on a Mac:

```bash
cd fastmix/examples/esp32s3_usb_stream
SAMPLE_TYPE=int8_t sh ../../tools/pack.sh path/to/file.xm module_flash.h module_flash
pio run -t upload
cc -O2 ../../tools/usb_listen_macos.c -framework AudioToolbox -o /tmp/usb_listen
/tmp/usb_listen /dev/cu.usbmodem11101        # prints load, RAM and buffer state once per second
```

Each packet of the stream carries its sample rate (packet `XMP2`), and the listener plays at that rate. The Craft Micro SDK's `ESP32_USB_stream_audio.h` sends the same packets: change the format in both places together.

The ESP32-S3 has no analogue output pins and no Bluetooth Classic, so it cannot send audio to ordinary Bluetooth speakers (A2DP). Real audio output on it needs an I2S board or a PDM pin.

The Teensy example prints a status line to serial once per second: position, the share of processor time spent generating audio, and the number of buffer underruns.

Upstream's own build and tests use CMake (`cmake -Bbuild -Ssrc`, and `tests/CMakeLists.txt` with CTest). CMake is not installed on the author's computer.

## Use as a PlatformIO library

`library.json` makes the repository a PlatformIO library: it compiles libxm and the files in `fastmix/`, and runs `fastmix/tools/pio_library.py`. That script defines every `XM_*` option that the project's `build_flags` do not define (its defaults are equal to those in `fastmix/tools/build.sh`, so that an image from `pack.sh` with default settings matches), and generates `xm.h` into the project's build folder. A project overrides an option with a normal `-DXM_...` in `build_flags`. When an option is added or a default changes, change it in `pio_library.py`, `build.sh` and the two examples' `platformio.ini` together.

The Craft Micro SDK uses the library this way: `craftmicro-sdk/extras/adapters/audio/libxm_music.h` wraps `xm_flash` and `xm_fastmix` in an audio source class. The test project is `sdk-testing/017-audio-xm`. This repository must not depend on the SDK.

## Code style

Follow upstream's style in C files: tabs for indentation, opening brace on the same line, `*` attached to the type, no space between a keyword and its parenthesis (`if(x)`).
