/* Sound effects player for libxm.
 *
 * Plays sound effects from a module, next to (and independent of) a module
 * that plays music. The effects module is a normal XM file in which every
 * pattern is one sound effect: pattern 0 is effect 0, pattern 1 is effect 1,
 * and so on. The pattern order of the file is not used. A pattern normally
 * has one note on its first row, but it can use everything a pattern can:
 * several rows, several channels, effect commands, instruments with
 * envelopes. fastmix/tools/sfx_pack.sh makes such a module from a folder of
 * WAV files. The module is played from a flash image (see xm_flash.h).
 *
 * A number of slots is chosen when the player is created. Each slot plays one
 * effect at a time, so the number of slots is the number of effects that can
 * sound together. Each slot has its own playback state in RAM; all slots read
 * the same image.
 *
 * When does an effect end? When its pattern has ended and all its notes are
 * silent or their samples have ended. Notes continue after the last row, with
 * their envelopes and fade-out, so a pattern of one row is enough for a
 * sample of any length. An effect whose sample loops and never fades, or
 * whose pattern jumps back to its own start (B00) plays until it is stopped
 * or its slot is taken.
 *
 * Which slot plays a new effect?
 *   1. With XM_SFX_SINGLE: the slot that already plays the same effect, if
 *      there is one.
 *   2. A slot that plays nothing.
 *   3. The slot whose effect started first, among those started without
 *      XM_SFX_PRIORITY.
 *   4. If the new effect has XM_SFX_PRIORITY: the slot whose effect started
 *      first. Otherwise the new effect is not played.
 * The effect that was in the slot fades out over the ramp length.
 *
 * Threads: xm_sfx_mix() can run in an interrupt or in another task than the
 * functions that play and stop effects. Those functions only add a request to
 * a queue, which xm_sfx_mix() reads. Call the functions that play and stop
 * from one thread only.
 *
 * Compile with the same XM_* definitions as libxm, see xm_fastmix.h.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#pragma once
#ifndef __has_xm_sfx_h
#define __has_xm_sfx_h

#include <stdint.h>
#include <xm.h>

#ifdef __cplusplus
extern "C" {
#endif

struct xm_sfx_s;
typedef struct xm_sfx_s xm_sfx_t;

/** The effect is not cut to make room for another one, unless every slot
    plays an effect with this flag and the new one has it too. */
#define XM_SFX_PRIORITY 1
/** If the same effect is already playing, it is cut and the new one takes
    its slot. An effect played many times in quick succession then uses one
    slot. */
#define XM_SFX_SINGLE 2

/** Requests (play, stop) that can wait for the next xm_sfx_mix(). */
#define XM_SFX_QUEUE_LENGTH 16

/** Number of bytes of memory that xm_sfx_create() needs.
 * @param image a flash image that passed xm_flash_check()
 * @param slots number of effects that can sound together, 1 to 64 */
uint32_t xm_sfx_size(const void* image, uint8_t slots);

/** Create a sound effects player.
 *
 * @param pool memory of at least xm_sfx_size(image, slots) bytes, aligned to
 * 8 bytes. The caller owns it and frees it.
 * @param image a flash image that passed xm_flash_check(). It must stay
 * valid and unchanged for as long as the player is used.
 * @param slots number of effects that can sound together, 1 to 64
 * @param sample_rate output rate in frames per second
 * @param ramp_frames number of output frames over which a volume change or
 * the end of a cut effect is spread, to avoid clicks. Must be 0 (no ramping)
 * or a power of two up to 4096.
 */
xm_sfx_t* xm_sfx_create(void* pool, const void* image, uint8_t slots,
                        uint16_t sample_rate, uint16_t ramp_frames);

/** @return the number of effects in the image (its number of patterns). */
uint16_t xm_sfx_count(const xm_sfx_t* sfx);

/** Play an effect at full volume, with its own panning and pitch.
 *
 * @param effect 0 to xm_sfx_count() - 1
 * @param flags 0, or XM_SFX_PRIORITY and XM_SFX_SINGLE combined with |
 * @return a number that identifies this playing of the effect, for
 * xm_sfx_stop() and xm_sfx_is_playing(). 0 if the effect does not exist or
 * the queue is full. A number is also returned when no slot will be found
 * (rule 4 above): that is only known when xm_sfx_mix() runs.
 */
uint32_t xm_sfx_play(xm_sfx_t* sfx, uint16_t effect, uint8_t flags);

/** Play an effect with a volume, a position and a pitch change.
 *
 * @param volume 0 (silent) to 256 (the effect's own volume)
 * @param pan -128 (left only) to 0 (as the effect is) to 127 (right only).
 * It lowers the volume of the opposite side.
 * @param pitch change in 1/100 of a semitone: 1200 is one octave higher,
 * -1200 one octave lower. This also changes how long the samples last.
 */
uint32_t xm_sfx_play_ex(xm_sfx_t* sfx, uint16_t effect, uint8_t flags,
                        uint16_t volume, int8_t pan, int16_t pitch);

/** Stop one playing of an effect. It fades out over the ramp length. Does
    nothing if it has already ended. */
void xm_sfx_stop(xm_sfx_t* sfx, uint32_t id);

/** Change the pitch of an effect that is playing, for example the sound of
 * an engine. The new pitch replaces the one the effect was played with.
 * It takes effect at the next xm_sfx_mix(). Does nothing if the effect has
 * ended.
 * @param pitch change in 1/100 of a semitone relative to the effect's own
 * pitch, as for xm_sfx_play_ex() */
void xm_sfx_set_pitch(xm_sfx_t* sfx, uint32_t id, int16_t pitch);

/** Change the volume and position of an effect that is playing. The change
 * is spread over the ramp length, at the effect's next tick (ticks are 20 ms
 * apart at the usual 125 BPM).
 * @param volume and pan as for xm_sfx_play_ex() */
void xm_sfx_set_volume_pan(xm_sfx_t* sfx, uint32_t id, uint16_t volume,
                           int8_t pan);

/** Stop every effect. */
void xm_sfx_stop_all(xm_sfx_t* sfx);

/** @return true if this playing of an effect has not ended yet (it is
    sounding, or waiting in the queue). */
bool xm_sfx_is_playing(const xm_sfx_t* sfx, uint32_t id);

/** @return the number of slots that are playing an effect. */
uint8_t xm_sfx_active(const xm_sfx_t* sfx);

/** Set the volume of all effects, including those that are playing.
 * @param volume 0 (silent) to 256 (full, the default) */
void xm_sfx_set_volume(xm_sfx_t* sfx, uint16_t volume);

/** Add the audio of the playing effects to output, with clipping.
 *
 * @param output 2*numframes values (left, right, left, right...) that
 * already hold audio, for example music from xm_fastmix_generate(), or
 * zeroes
 * @param numframes number of stereo frames
 */
void xm_sfx_mix(xm_sfx_t* sfx, int16_t* output, uint32_t numframes);

#ifdef __cplusplus
}
#endif

#endif
