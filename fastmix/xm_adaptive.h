/* Adaptive music for libxm: the game changes the music while it plays.
 *
 * Layers. The channels of a module can be switched on and off, or set to any
 * volume, while the module plays. A module written for this has each layer of
 * its music (drums, bass, a melody for calm scenes, another for battles) in
 * channels of its own. All channels play all the time; the ones that are
 * switched off are silent, so a layer that is switched on is at the right
 * place in the music.
 *
 * Sections. A section is a range of positions of the song's pattern order,
 * for example positions 4 to 7 for the music of a village. The song stays in
 * the section it is in: after the section's last pattern it plays the
 * section's first pattern again, or continues with another section that the
 * section names. The program asks for another section, and the song jumps to
 * its start. Without sections the song plays in its own order.
 *
 * A change takes effect at a sync point that the caller chooses: at once, or
 * when the next row, beat, bar or pattern starts. A change of channel volumes
 * can be spread over a fade time.
 *
 * Use xm_adaptive_generate() in place of xm_fastmix_generate().
 *
 * Threads: xm_adaptive_generate() can run in an interrupt or in another task
 * than the functions that request changes. Those functions only add a request
 * to a queue. Call them from one thread only.
 *
 * Compile with the same XM_* definitions as libxm, see xm_fastmix.h.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#pragma once
#ifndef __has_xm_adaptive_h
#define __has_xm_adaptive_h

#include <stdint.h>
#include <xm.h>
#include "xm_fastmix.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xm_adaptive_s;
typedef struct xm_adaptive_s xm_adaptive_t;

/* When a change takes effect. */
/** At the next tick of the music (20 ms apart at the usual 125 BPM). */
#define XM_SYNC_NOW 0
/** When the next row starts. */
#define XM_SYNC_ROW 1
/** When the next beat starts: a row whose number in its pattern is a multiple
    of the rows per beat. */
#define XM_SYNC_BEAT 2
/** When the next bar starts: a row whose number in its pattern is a multiple
    of the rows per bar. */
#define XM_SYNC_BAR 3
/** When the next pattern starts. */
#define XM_SYNC_PATTERN 4
/* The start of a pattern is also the start of a bar, a beat and a row, and so
   on down the list. */

/** One section of the song. The table of sections is made by the program, or
    by fastmix/tools/pack.sh from a description of the module. */
typedef struct {
	/** First and last position of the section in the pattern order. */
	uint8_t first, last;
	/** The section that follows this one: its index in the table. A
	    section that loops names itself. */
	uint8_t next;
	/** Values set when the section starts (also each time it starts
	    again), so that it sounds the same whatever was played before it.
	    pack.sh stores the values the song has at that place when it is
	    played from its start. tempo is the number of ticks per row.
	    0 in tempo or bpm, or XM_SECTION_KEEP in global_volume: not set. */
	uint8_t tempo, bpm, global_volume;
	/** How the section counts, for XM_SYNC_BEAT and XM_SYNC_BAR.
	    0: as set with xm_adaptive_set_meter(). */
	uint8_t rows_per_beat, beats_per_bar;
} xm_adaptive_section_t;

#define XM_SECTION_KEEP 255

/* Flags for xm_adaptive_set_section() */
/** Start the new section at the row the song is at, not at row 0. For
    sections that are variations of the same music with the same length. If
    the new section's first pattern has fewer rows, it starts at row 0. */
#define XM_SECTION_KEEP_ROW 1
/** Fade out the notes that are sounding when the song jumps. Without it they
    continue, each until another note starts on its channel, as they do in a
    tracker. */
#define XM_SECTION_FADE_NOTES 2

/** The description of a module's adaptive music. fastmix/tools/pack.sh
    writes one into the module's header when the module has a description
    file: see fastmix/tools/adaptive_build.py. */
typedef struct {
	uint8_t rows_per_beat, beats_per_bar;
	/** Number of channels of the module: the length of one mix. */
	uint8_t num_channels;
	uint8_t num_sections;
	uint8_t num_mixes;
	const xm_adaptive_section_t* sections;
	/** num_mixes times num_channels volumes: 0 (silent) to 254, or 255
	    for the channel's own volume. */
	const uint8_t* mixes;
} xm_adaptive_info_t;

/** Only the first 32 channels of a module can be controlled. */
#define XM_ADAPTIVE_MAX_CHANNELS 32

/** Requests that can wait for the next xm_adaptive_generate(). One request
    sets any number of channels to one volume. */
#define XM_ADAPTIVE_QUEUE_LENGTH 16

/** Number of bytes of memory that xm_adaptive_create() needs. */
uint32_t xm_adaptive_size(const xm_context_t* ctx);

/** Create the controller of a mixer.
 *
 * @param pool memory of at least xm_adaptive_size(ctx) bytes, aligned as
 * malloc() aligns it. The caller owns it and frees it.
 * @param ctx the context that the mixer plays
 * @param mix a mixer made by xm_fastmix_create() for ctx. The controller
 * sets its row hook. If the mixer is created again (for example for another
 * sample rate), create the controller again too.
 */
xm_adaptive_t* xm_adaptive_create(void* pool, xm_context_t* ctx,
                                  xm_fastmix_t* mix);

/** Tell the controller how the music counts, for XM_SYNC_BEAT and
 * XM_SYNC_BAR. A module file does not store this. The default is 4 rows per
 * beat and 4 beats per bar, so a bar is 16 rows. Call it before playing, or
 * from the thread that calls xm_adaptive_generate().
 */
void xm_adaptive_set_meter(xm_adaptive_t* a, uint8_t rows_per_beat,
                           uint8_t beats_per_bar);

/** Set the volume of some channels.
 *
 * @param channels one bit per channel: bit 0 is the first channel
 * @param volume 0 (silent) to 256 (the channel's own volume)
 * @param fade_ms time in milliseconds over which the volume moves to the new
 * value, starting at the sync point. 0: no fade (the change is still spread
 * over the mixer's ramp length, to avoid a click)
 * @param sync XM_SYNC_NOW, XM_SYNC_ROW, XM_SYNC_BEAT, XM_SYNC_BAR or
 * XM_SYNC_PATTERN. A request that is waiting for its sync point is replaced,
 * for the channels it shares, by a newer request for those channels.
 * @return false if the queue is full: the request is lost
 */
bool xm_adaptive_set_channels(xm_adaptive_t* a, uint32_t channels,
                              uint16_t volume, uint32_t fade_ms,
                              uint8_t sync);

/** @return the volume of a channel now, 0 to 256. While a fade is in
 * progress it is between the old and the new value. A change that is waiting
 * for its sync point or in the queue is not included.
 * @param channel 0 is the first channel */
uint16_t xm_adaptive_get_channel_volume(const xm_adaptive_t* a,
                                        uint8_t channel);

/** Give the controller the sections of the song. Call it before playing.
 *
 * With sections, the song's own end means nothing, so this turns off libxm's
 * loop limit (xm_set_max_loop_count) and the mixer's
 * xm_fastmix_reset_volume_on_loop(): a section's global_volume does that
 * job. Until the first xm_adaptive_set_section() the song plays in its own
 * order.
 *
 * Needs libxm compiled with the position jump effect (Bxx), which is the
 * default.
 *
 * @param sections a table that stays valid while the controller is used
 * @param count number of sections, at most 255
 */
void xm_adaptive_set_sections(xm_adaptive_t* a,
                              const xm_adaptive_section_t* sections,
                              uint8_t count);

/** Go to a section.
 *
 * @param section index in the table
 * @param sync when the song jumps: XM_SYNC_NOW (within one tick, wherever
 * the song is), XM_SYNC_ROW, XM_SYNC_BEAT, XM_SYNC_BAR or XM_SYNC_PATTERN
 * (when the pattern that is playing ends)
 * @param flags 0, or XM_SECTION_KEEP_ROW and XM_SECTION_FADE_NOTES combined
 * with |
 * @return false if the section does not exist or the queue is full
 *
 * A request for the section that is already playing starts it again. A newer
 * request replaces one that is waiting for its sync point. Changes of channel
 * volumes that wait for XM_SYNC_PATTERN take effect at the jump.
 */
bool xm_adaptive_set_section(xm_adaptive_t* a, uint8_t section, uint8_t sync,
                             uint8_t flags);

/** @return the section that is playing, or -1 if none was requested yet. A
 * request that is waiting for its sync point is not included. */
int16_t xm_adaptive_get_section(const xm_adaptive_t* a);

/** Use a description: xm_adaptive_set_meter(), xm_adaptive_set_sections()
 * if it has sections, and the mixes for xm_adaptive_set_mix(). Call it before
 * playing. The description must stay valid while the controller is used. */
void xm_adaptive_configure(xm_adaptive_t* a, const xm_adaptive_info_t* info);

/** Set every channel to the volume it has in a mix of the description. The
 * parameters are those of xm_adaptive_set_channels(). A mix uses one request
 * of the queue for each different volume in it.
 * @return false if the mix does not exist, or the queue has not enough room:
 * then nothing is changed */
bool xm_adaptive_set_mix(xm_adaptive_t* a, uint8_t mix, uint32_t fade_ms,
                         uint8_t sync);

/** Generate audio: xm_fastmix_generate() with the requested changes. */
void xm_adaptive_generate(xm_adaptive_t* a, int16_t* output,
                          uint32_t numframes);

#ifdef __cplusplus
}
#endif

#endif
