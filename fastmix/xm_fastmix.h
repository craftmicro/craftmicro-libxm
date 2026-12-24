/* Integer block mixer for libxm. Prototype.
 *
 * This is an alternative to xm_generate_samples(). It produces 16-bit signed
 * stereo output and uses no floating point per output frame.
 *
 * It must be compiled with the same XM_* definitions as libxm itself, and
 * with XM_RAMPING=0, because it does its own volume ramping. XM_SAMPLE_TYPE
 * must be int8_t or int16_t.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#pragma once
#ifndef __has_xm_fastmix_h
#define __has_xm_fastmix_h

#include <stdint.h>
#include <xm.h>

/* Marks a sample whose data is stored at half rate: this bit is set in the
   sample's index (its position in the context's sample data), which has it
   free. fastmix/tools/pack.sh sets it when asked to. The data of such a sample
   has (length + 1) / 2 + 1 frames, where length is the sample's length in
   original frames; frame k holds the value at original frame 2 * k.
   Only xm_fastmix_generate() plays such samples. libxm's own
   xm_generate_samples() and xm_get_sample_waveform() do not understand them. */
#define XM_FASTMIX_HALF_RATE 0x80000000u

#ifdef __cplusplus
extern "C" {
#endif

struct xm_fastmix_s;
typedef struct xm_fastmix_s xm_fastmix_t;

/** Number of bytes of memory that xm_fastmix_create() needs for a context. */
uint32_t xm_fastmix_size(const xm_context_t* ctx);

/** The same, for a context whose module has this number of channels. */
uint32_t xm_fastmix_size_for_channels(uint8_t num_channels);

/** Create a mixer for a context.
 *
 * @param pool memory of at least xm_fastmix_size(ctx) bytes, aligned as
 * malloc() aligns it. The caller owns it and frees it.
 * @param ctx a context that has not generated any samples yet, or that has
 * just been reset with xm_reset_context(). Do not call xm_generate_samples()
 * on a context that is used with a mixer.
 * @param ramp_frames number of output frames over which a volume change or
 * the end of a cut note is spread, to avoid clicks. Must be 0 (no ramping)
 * or a power of two up to 4096.
 */
xm_fastmix_t* xm_fastmix_create(void* pool, xm_context_t* ctx,
                                uint16_t ramp_frames);

/** Choose what happens to the song's global volume when the song starts
 * again after its end (when xm_get_loop_count() increases).
 *
 * A module can lower its global volume to fade out at its end, and nothing
 * sets it back, so such a module is quiet or silent from its second pass on.
 * With reset on, the global volume is set back to the module's initial value
 * when a new pass starts. The first tick of the new pass still has the old
 * volume. Off by default, which is what libxm's own mixer does.
 *
 * Needs XM_LOOPING_TYPE=2 (the default). xm_fastmix_create() turns it off.
 */
void xm_fastmix_reset_volume_on_loop(xm_fastmix_t* mix, bool reset);

/** Generate audio.
 *
 * @param output receives 2*numframes values: left, right, left, right...
 * @param numframes number of stereo frames to generate
 */
void xm_fastmix_generate(xm_fastmix_t* mix, int16_t* output,
                         uint32_t numframes);

/** Like xm_fastmix_generate(), but adds the audio to what output already
 * holds (with clipping) instead of replacing it. This is how a second player,
 * for example sound effects (see xm_sfx.h), is mixed with music.
 */
void xm_fastmix_generate_add(xm_fastmix_t* mix, int16_t* output,
                             uint32_t numframes);

/** Set a volume for the left and the right output, on top of all volumes of
 * the module. 256 is unchanged (the default and the maximum), 0 is silent.
 * It takes effect at the next tick, with the usual ramp.
 */
void xm_fastmix_set_gain(xm_fastmix_t* mix, uint16_t left, uint16_t right);

/** Multiply the playback rate of every note. 65536 is unchanged (the
 * default); 131072 is one octave higher. It takes effect at once.
 */
void xm_fastmix_set_pitch(xm_fastmix_t* mix, uint32_t pitch);

/** Set the volume of one channel of the module, on top of all volumes of the
 * module. Adaptive music uses it to switch layers of the music on and off
 * (see xm_adaptive.h). A channel at volume 0 keeps playing silently, so it is
 * at the right place in the music when its volume is raised, and it costs
 * almost no processor time while it is silent.
 *
 * Call it from the same thread as xm_fastmix_generate(), or while that
 * function is not running. xm_adaptive.h has functions that are safe to call
 * from another thread.
 *
 * @param channel 0 is the first channel
 * @param volume 0 (silent) to 65536 (unchanged, the default)
 * @param fade_frames number of output frames over which the volume moves to
 * the new value, in a straight line. 0: at the next tick, spread over the
 * ramp length
 */
void xm_fastmix_set_channel_volume(xm_fastmix_t* mix, uint8_t channel,
                                   uint32_t volume, uint32_t fade_frames);

/** @return the volume of a channel now, which is between the old and the new
 * value while a fade is in progress. */
uint32_t xm_fastmix_get_channel_volume(const xm_fastmix_t* mix,
                                       uint8_t channel);

/** Fade out every note that is sounding, over the ramp length, starting at
 * the next tick. libxm keeps playing those notes; they are silent until
 * another note starts on their channel. Adaptive music uses it when the song
 * jumps to another place, so that notes of the old place do not continue.
 * Call it from the same thread as xm_fastmix_generate().
 */
void xm_fastmix_fade_out_notes(xm_fastmix_t* mix);

/** A function that the mixer calls each time a row of a pattern is about to
 * be played, before libxm reads the row. It runs inside
 * xm_fastmix_generate().
 * @param row the number of the row in its pattern
 * @param new_pattern true if the row is the first one played of a pattern:
 * the song moved to its next position or jumped to another one
 */
typedef void (*xm_fastmix_row_hook_t)(void* user, uint8_t row,
                                      bool new_pattern);

/** Set the row hook, or NULL for none (the default). */
void xm_fastmix_set_row_hook(xm_fastmix_t* mix, xm_fastmix_row_hook_t hook,
                             void* user);

/** One-shot mode plays one pattern once, for a sound effect. xm_sfx.c uses it.
 *
 * In this mode the mixer stops starting rows when the pattern that is playing
 * ends: after its last row, or after a row with a pattern break (Dxx). The
 * notes that are sounding continue, with their envelopes, fade-out and the
 * last row's effects, until all of them are silent or their samples have
 * ended. Then the mixer is finished and produces nothing. A position jump
 * (Bxx) or a pattern loop (E6x) is followed, so a pattern that jumps to its
 * own start never ends, and a looped sample that never fades never ends.
 */
void xm_fastmix_set_one_shot(xm_fastmix_t* mix, bool one_shot);

/** One-shot mode: true when nothing is left to play. */
bool xm_fastmix_finished(const xm_fastmix_t* mix);

/** Start again after the context was reset with xm_reset_context(). The
 * notes that are sounding fade out over the ramp length while the new
 * playback starts. Unlike xm_fastmix_create(), it keeps the settings.
 */
void xm_fastmix_restart(xm_fastmix_t* mix);

/** Stop: the notes that are sounding fade out over the ramp length, then the
 * mixer is finished (see xm_fastmix_finished) until xm_fastmix_restart().
 */
void xm_fastmix_cut(xm_fastmix_t* mix);

#ifdef __cplusplus
}
#endif

#endif
