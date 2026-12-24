/* Adaptive music for libxm. See xm_adaptive.h.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#include <stddef.h>
#include <xm_internal.h>
#include "xm_adaptive.h"

static_assert((XM_ADAPTIVE_QUEUE_LENGTH & (XM_ADAPTIVE_QUEUE_LENGTH - 1)) == 0,
              "XM_ADAPTIVE_QUEUE_LENGTH must be a power of two");

#define REQUEST_CHANNELS 0
#define REQUEST_SECTION 1

typedef struct {
	uint32_t channels;
	uint32_t fade_ms;
	uint16_t volume; /* REQUEST_SECTION: the section */
	uint8_t sync;
	uint8_t type : 1;
	uint8_t flags : 7;
} request_t;

#define NO_SECTION 255

/* A change of one channel that waits for its sync point. */
typedef struct {
	uint32_t fade_ms;
	uint16_t volume;
	uint8_t sync; /* XM_SYNC_NOW: nothing waits */
} waiting_t;

struct xm_adaptive_s {
	xm_context_t* ctx;
	xm_fastmix_t* mix;
	uint8_t rows_per_beat;
	uint8_t rows_per_bar;
	uint8_t num_channels; /* Channels that can be controlled */
	uint8_t default_rows_per_beat; /* As set with xm_adaptive_set_meter() */
	uint8_t default_beats_per_bar;
	const xm_adaptive_section_t* sections;
	const xm_adaptive_info_t* info;
	uint8_t num_sections;
	/* Written by xm_adaptive_generate() and read by
	   xm_adaptive_get_section(), which can run at the same time */
	volatile uint8_t section; /* NO_SECTION: the song's own order */
	uint8_t wanted; /* Section that waits for its sync point */
	uint8_t wanted_sync;
	uint8_t wanted_flags;
	/* The queue has one writer (xm_adaptive_set_channels) and one reader
	   (xm_adaptive_generate). The writer only changes head and the
	   reader only changes tail. */
	volatile uint8_t head;
	volatile uint8_t tail;
	request_t queue[XM_ADAPTIVE_QUEUE_LENGTH];
	waiting_t waiting[];
};

static uint8_t controlled_channels(const xm_context_t* ctx) {
	const uint8_t n = NUM_CHANNELS(&ctx->module);
	return n > XM_ADAPTIVE_MAX_CHANNELS ? XM_ADAPTIVE_MAX_CHANNELS : n;
}

uint32_t xm_adaptive_size(const xm_context_t* ctx) {
	return (uint32_t)(sizeof(xm_adaptive_t)
	                  + controlled_channels(ctx) * sizeof(waiting_t));
}

/* ----- Everything from here to xm_adaptive_create() runs inside
   xm_adaptive_generate() ----- */

static void apply(xm_adaptive_t* a, uint8_t channel, uint16_t volume,
                  uint32_t fade_ms) {
	const uint32_t frames = (uint32_t)
		(((uint64_t)fade_ms * CURRENT_SAMPLE_RATE(a->ctx)) / 1000);
	xm_fastmix_set_channel_volume(a->mix, channel, (uint32_t)volume << 8,
	                              frames);
}

static void use_meter(xm_adaptive_t* a, uint8_t rows_per_beat,
                      uint8_t beats_per_bar) {
	const uint32_t bar = (uint32_t)rows_per_beat * beats_per_bar;
	a->rows_per_beat = rows_per_beat;
	/* A pattern has at most 256 rows, and the start of a pattern is a bar
	   too, so a longer bar means "the next pattern". */
	a->rows_per_bar = bar > 255 ? 255 : (uint8_t)bar;
}

/* The strictest sync point that the start of a row satisfies. */
static uint8_t sync_reached(const xm_adaptive_t* a, uint8_t row,
                            bool new_pattern) {
	if(new_pattern) return XM_SYNC_PATTERN;
	if(row % a->rows_per_bar == 0) return XM_SYNC_BAR;
	if(row % a->rows_per_beat == 0) return XM_SYNC_BEAT;
	return XM_SYNC_ROW;
}

#if HAS_POSITION_JUMP
/* Make libxm play a section from its first pattern, starting with the row
   that is about to be played. This sets the state that the position jump
   effect (Bxx) sets; xm_row() acts on it before it reads the row. */
static void enter_section(xm_adaptive_t* a, uint8_t section, uint8_t row) {
	xm_context_t* ctx = a->ctx;
	const xm_adaptive_section_t* s = a->sections + section;
	uint8_t first = s->first;
	if(first >= ctx->module.length) first = 0;
	const xm_pattern_t* pat = ctx->patterns + ctx->module.pattern_table[first];
	ctx->position_jump = true;
	ctx->jump_dest = first;
	ctx->jump_row = row < pat->num_rows ? row : 0;
	#if HAS_EFFECT(EFFECT_PATTERN_BREAK)
	ctx->pattern_break = false;
	#endif

	#if HAS_EFFECT(EFFECT_SET_TEMPO)
	if(s->tempo) ctx->current_tempo = s->tempo;
	#endif
	#if HAS_EFFECT(EFFECT_SET_BPM)
	if(s->bpm) ctx->current_bpm = s->bpm;
	#endif
	#if HAS_GLOBAL_VOLUME
	if(s->global_volume != XM_SECTION_KEEP) {
		ctx->global_volume = s->global_volume > MAX_VOLUME
			? MAX_VOLUME : s->global_volume;
	}
	#endif
	use_meter(a, s->rows_per_beat ? s->rows_per_beat
	             : a->default_rows_per_beat,
	          s->beats_per_bar ? s->beats_per_bar
	             : a->default_beats_per_bar);
	a->section = section;
}

/* The position of the pattern order that xm_row() is about to play. */
static uint16_t next_position(const xm_context_t* ctx) {
	if(POSITION_JUMP(ctx)) return ctx->jump_dest;
	uint16_t position = ctx->current_table_index;
	if(PATTERN_BREAK(ctx)) position++;
	return position;
}
#endif

/* Called by the mixer when a row is about to be played. */
static void on_row(void* user, uint8_t row, bool new_pattern) {
	xm_adaptive_t* a = user;

	#if HAS_POSITION_JUMP
	if(a->wanted != NO_SECTION
	   && a->wanted_sync <= sync_reached(a, row, new_pattern)) {
		/* The jump that was asked for */
		enter_section(a, a->wanted,
		              (a->wanted_flags & XM_SECTION_KEEP_ROW) ? row : 0);
		if(a->wanted_flags & XM_SECTION_FADE_NOTES) {
			xm_fastmix_fade_out_notes(a->mix);
		}
		a->wanted = NO_SECTION;
		row = a->ctx->jump_row;
		new_pattern = true;
	} else if(a->section != NO_SECTION && new_pattern
	          && !POSITION_JUMP(a->ctx)) {
		/* The song is about to leave the section at its end (or to go
		   somewhere else by a pattern break): continue with the
		   section that follows, which is usually the same one. A
		   position jump written in the music is obeyed. */
		const xm_adaptive_section_t* s = a->sections + a->section;
		const uint16_t position = next_position(a->ctx);
		if(position > s->last || position < s->first
		   || position >= a->ctx->module.length) {
			const uint8_t next = s->next < a->num_sections
				? s->next : a->section;
			#if HAS_JUMP_ROW
			/* Keep the row that a pattern break names */
			row = PATTERN_BREAK(a->ctx) ? a->ctx->jump_row : 0;
			#endif
			enter_section(a, next, row);
			row = a->ctx->jump_row;
		}
	}
	#endif

	const uint8_t reached = sync_reached(a, row, new_pattern);

	for(uint8_t i = 0; i < a->num_channels; ++i) {
		waiting_t* w = a->waiting + i;
		if(w->sync == XM_SYNC_NOW || w->sync > reached) continue;
		apply(a, i, w->volume, w->fade_ms);
		w->sync = XM_SYNC_NOW;
	}
}

static void handle(xm_adaptive_t* a, const request_t* r) {
	if(r->type == REQUEST_SECTION) {
		a->wanted = (uint8_t)r->volume;
		a->wanted_flags = r->flags;
		a->wanted_sync = r->sync;
		if(r->sync == XM_SYNC_NOW) {
			/* A jump is made where a row starts. End the row that
			   is playing: the next tick then starts one. */
			a->wanted_sync = XM_SYNC_ROW;
			a->ctx->current_tick = CURRENT_TEMPO(a->ctx);
			#if HAS_EFFECT(EFFECT_DELAY_PATTERN)
			a->ctx->extra_rows = 0;
			#endif
		}
		return;
	}
	for(uint8_t i = 0; i < a->num_channels; ++i) {
		if(!(r->channels & (1u << i))) continue;
		waiting_t* w = a->waiting + i;
		if(r->sync == XM_SYNC_NOW) {
			/* It also replaces a change that was waiting */
			w->sync = XM_SYNC_NOW;
			apply(a, i, r->volume, r->fade_ms);
		} else {
			w->volume = r->volume;
			w->fade_ms = r->fade_ms;
			w->sync = r->sync;
		}
	}
}

void xm_adaptive_generate(xm_adaptive_t* a, int16_t* output,
                          uint32_t numframes) {
	const uint8_t head = a->head;
	uint8_t tail = a->tail;
	while(tail != head) {
		handle(a, a->queue + tail);
		tail = (uint8_t)((tail + 1) & (XM_ADAPTIVE_QUEUE_LENGTH - 1));
		a->tail = tail;
	}
	xm_fastmix_generate(a->mix, output, numframes);
}

/* ----- Called by the program ----- */

xm_adaptive_t* xm_adaptive_create(void* pool, xm_context_t* ctx,
                                  xm_fastmix_t* mix) {
	xm_adaptive_t* a = pool;
	__builtin_memset(a, 0, xm_adaptive_size(ctx));
	a->ctx = ctx;
	a->mix = mix;
	a->num_channels = controlled_channels(ctx);
	a->default_rows_per_beat = 4;
	a->default_beats_per_bar = 4;
	use_meter(a, 4, 4);
	a->section = NO_SECTION;
	a->wanted = NO_SECTION;
	xm_fastmix_set_row_hook(mix, on_row, a);
	return a;
}

void xm_adaptive_set_meter(xm_adaptive_t* a, uint8_t rows_per_beat,
                           uint8_t beats_per_bar) {
	if(rows_per_beat == 0) rows_per_beat = 1;
	if(beats_per_bar == 0) beats_per_bar = 1;
	a->default_rows_per_beat = rows_per_beat;
	a->default_beats_per_bar = beats_per_bar;
	use_meter(a, rows_per_beat, beats_per_bar);
}

void xm_adaptive_set_sections(xm_adaptive_t* a,
                              const xm_adaptive_section_t* sections,
                              uint8_t count) {
	#if HAS_POSITION_JUMP
	a->sections = sections;
	a->num_sections = count;
	xm_set_max_loop_count(a->ctx, 0);
	xm_fastmix_reset_volume_on_loop(a->mix, false);
	#else
	(void)a; (void)sections; (void)count;
	#endif
}

void xm_adaptive_configure(xm_adaptive_t* a, const xm_adaptive_info_t* info) {
	a->info = info;
	xm_adaptive_set_meter(a, info->rows_per_beat, info->beats_per_bar);
	if(info->num_sections) {
		xm_adaptive_set_sections(a, info->sections, info->num_sections);
	}
}

static bool push(xm_adaptive_t* a, const request_t* r) {
	const uint8_t head = a->head;
	const uint8_t next =
		(uint8_t)((head + 1) & (XM_ADAPTIVE_QUEUE_LENGTH - 1));
	if(next == a->tail) return false;
	a->queue[head] = *r;
	a->head = next; /* The request is complete before the reader sees it */
	return true;
}

bool xm_adaptive_set_section(xm_adaptive_t* a, uint8_t section, uint8_t sync,
                             uint8_t flags) {
	if(section >= a->num_sections) return false;
	const request_t r = {
		.type = REQUEST_SECTION, .volume = section, .flags = flags & 127,
		.sync = sync > XM_SYNC_PATTERN ? XM_SYNC_PATTERN : sync,
	};
	return push(a, &r);
}

int16_t xm_adaptive_get_section(const xm_adaptive_t* a) {
	const uint8_t section = a->section;
	return section == NO_SECTION ? -1 : section;
}

bool xm_adaptive_set_channels(xm_adaptive_t* a, uint32_t channels,
                              uint16_t volume, uint32_t fade_ms,
                              uint8_t sync) {
	const request_t r = {
		.type = REQUEST_CHANNELS, .channels = channels, .fade_ms = fade_ms,
		.volume = volume > 256 ? 256 : volume,
		.sync = sync > XM_SYNC_PATTERN ? XM_SYNC_PATTERN : sync,
	};
	return push(a, &r);
}

bool xm_adaptive_set_mix(xm_adaptive_t* a, uint8_t mix, uint32_t fade_ms,
                         uint8_t sync) {
	const xm_adaptive_info_t* info = a->info;
	if(info == NULL || mix >= info->num_mixes) return false;
	const uint8_t* volumes = info->mixes + (uint32_t)mix * info->num_channels;
	uint8_t n = info->num_channels;
	if(n > a->num_channels) n = a->num_channels;

	/* One request for each different volume: the channels that have it */
	uint32_t masks[XM_ADAPTIVE_QUEUE_LENGTH];
	uint8_t values[XM_ADAPTIVE_QUEUE_LENGTH];
	uint8_t count = 0;
	for(uint8_t i = 0; i < n; ++i) {
		uint8_t j = 0;
		while(j < count && values[j] != volumes[i]) j++;
		if(j == count) {
			if(count == XM_ADAPTIVE_QUEUE_LENGTH) return false;
			values[count] = volumes[i];
			masks[count++] = 0;
		}
		masks[j] |= 1u << i;
	}
	const uint8_t used = (uint8_t)((a->head - a->tail)
	                               & (XM_ADAPTIVE_QUEUE_LENGTH - 1));
	if(count > XM_ADAPTIVE_QUEUE_LENGTH - 1 - used) return false;
	for(uint8_t j = 0; j < count; ++j) {
		xm_adaptive_set_channels(a, masks[j],
		                         values[j] == 255 ? 256 : values[j],
		                         fade_ms, sync);
	}
	return true;
}

uint16_t xm_adaptive_get_channel_volume(const xm_adaptive_t* a,
                                        uint8_t channel) {
	return (uint16_t)(xm_fastmix_get_channel_volume(a->mix, channel) >> 8);
}
