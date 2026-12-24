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

#ifdef __cplusplus
}
#endif

#endif
