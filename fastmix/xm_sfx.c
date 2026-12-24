/* Sound effects player for libxm. See xm_sfx.h.
 *
 * Each slot is a libxm context that plays one pattern
 * (xm_flash_create_one_pattern) and a mixer in one-shot mode (xm_fastmix.h).
 * Starting an effect in a slot is: choose the pattern, reset the context,
 * restart the mixer.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#include <math.h>
#include <stddef.h>
#include "xm_sfx.h"
#include "xm_fastmix.h"
#include "xm_flash.h"

static_assert((XM_SFX_QUEUE_LENGTH & (XM_SFX_QUEUE_LENGTH - 1)) == 0,
              "XM_SFX_QUEUE_LENGTH must be a power of two");

#define REQUEST_PLAY 0
#define REQUEST_STOP 1
#define REQUEST_STOP_ALL 2
#define REQUEST_SET_PITCH 3
#define REQUEST_SET_VOLUME 4

typedef struct {
	uint32_t id;
	uint32_t pitch; /* For xm_fastmix_set_pitch() */
	uint16_t effect;
	uint16_t gain[2]; /* Left and right, 0 to 256 */
	uint8_t type;
	uint8_t flags;
} request_t;

typedef struct {
	xm_context_t* ctx;
	xm_fastmix_t* mix;
	/* id is written by xm_sfx_mix() and read by xm_sfx_is_playing(),
	   which can run at the same time. 0: the slot plays nothing. */
	volatile uint32_t id;
	uint16_t effect;
	uint16_t gain[2];
	uint8_t flags;
} slot_t;

struct xm_sfx_s {
	uint32_t next_id;
	uint16_t count;
	uint16_t sample_rate;
	volatile uint16_t volume;
	uint16_t applied_volume;
	uint8_t num_slots;
	/* The queue has one writer (the functions that play and stop) and one
	   reader (xm_sfx_mix). The writer only changes head and the reader
	   only changes tail. */
	volatile uint8_t head;
	volatile uint8_t tail;
	request_t queue[XM_SFX_QUEUE_LENGTH];
	slot_t slots[];
};

static uint32_t align8(uint32_t n) {
	return (n + 7u) & ~7u;
}

static uint32_t ctx_bytes(const void* image) {
	return align8(xm_flash_size_one_pattern(image));
}

static uint32_t mix_bytes(const void* image) {
	return align8(xm_fastmix_size_for_channels(xm_flash_num_channels(image)));
}

uint32_t xm_sfx_size(const void* image, uint8_t slots) {
	return align8((uint32_t)(sizeof(xm_sfx_t) + slots * sizeof(slot_t)))
		+ align8(xm_flash_shared_size(image))
		+ slots * (ctx_bytes(image) + mix_bytes(image));
}

xm_sfx_t* xm_sfx_create(void* pool, const void* image, uint8_t slots,
                        uint16_t sample_rate, uint16_t ramp_frames) {
	xm_sfx_t* sfx = pool;
	__builtin_memset(sfx, 0, sizeof(xm_sfx_t) + slots * sizeof(slot_t));
	sfx->num_slots = slots;
	sfx->sample_rate = sample_rate;
	sfx->volume = sfx->applied_volume = 256;
	sfx->next_id = 1;
	/* A pattern number must fit the one entry of the pattern order. */
	sfx->count = xm_flash_num_patterns(image);
	if(sfx->count > 256) sfx->count = 256;

	char* at = (char*)pool
		+ align8((uint32_t)(sizeof(xm_sfx_t) + slots * sizeof(slot_t)));
	char* shared = at;
	at += align8(xm_flash_shared_size(image));
	for(uint8_t i = 0; i < slots; ++i) {
		slot_t* s = sfx->slots + i;
		s->ctx = xm_flash_create_one_pattern(at, image, shared);
		at += ctx_bytes(image);
		xm_set_sample_rate(s->ctx, sample_rate);
		s->mix = xm_fastmix_create(at, s->ctx, ramp_frames);
		at += mix_bytes(image);
		xm_fastmix_set_one_shot(s->mix, true);
		/* Nothing to play yet */
		xm_fastmix_cut(s->mix);
	}
	return sfx;
}

uint16_t xm_sfx_count(const xm_sfx_t* sfx) {
	return sfx->count;
}

/* Called by the functions that play and stop. */
static bool push(xm_sfx_t* sfx, const request_t* r) {
	const uint8_t head = sfx->head;
	const uint8_t next = (uint8_t)((head + 1) & (XM_SFX_QUEUE_LENGTH - 1));
	if(next == sfx->tail) return false; /* Full */
	sfx->queue[head] = *r;
	sfx->head = next; /* The request is complete before the reader sees it */
	return true;
}

static void set_gain(request_t* r, uint16_t volume, int8_t pan) {
	if(volume > 256) volume = 256;
	r->gain[0] = r->gain[1] = volume;
	if(pan < 0) r->gain[1] = (uint16_t)((volume * (128 + pan)) >> 7);
	if(pan > 0) r->gain[0] = (uint16_t)((volume * (127 - pan)) / 127);
}

static uint32_t pitch_ratio(int16_t pitch) {
	if(pitch == 0) return 65536;
	return (uint32_t)(65536.f * powf(2.f, (float)pitch / 1200.f));
}

uint32_t xm_sfx_play_ex(xm_sfx_t* sfx, uint16_t effect, uint8_t flags,
                        uint16_t volume, int8_t pan, int16_t pitch) {
	if(effect >= sfx->count) return 0;
	request_t r = {
		.id = sfx->next_id, .effect = effect, .type = REQUEST_PLAY,
		.flags = flags, .pitch = pitch_ratio(pitch),
	};
	set_gain(&r, volume, pan);
	if(!push(sfx, &r)) return 0;
	if(++sfx->next_id == 0) sfx->next_id = 1;
	return r.id;
}

uint32_t xm_sfx_play(xm_sfx_t* sfx, uint16_t effect, uint8_t flags) {
	return xm_sfx_play_ex(sfx, effect, flags, 256, 0, 0);
}

void xm_sfx_stop(xm_sfx_t* sfx, uint32_t id) {
	if(id == 0) return;
	request_t r = { .id = id, .type = REQUEST_STOP };
	push(sfx, &r);
}

void xm_sfx_set_pitch(xm_sfx_t* sfx, uint32_t id, int16_t pitch) {
	if(id == 0) return;
	request_t r = { .id = id, .type = REQUEST_SET_PITCH,
	                .pitch = pitch_ratio(pitch) };
	push(sfx, &r);
}

void xm_sfx_set_volume_pan(xm_sfx_t* sfx, uint32_t id, uint16_t volume,
                           int8_t pan) {
	if(id == 0) return;
	request_t r = { .id = id, .type = REQUEST_SET_VOLUME };
	set_gain(&r, volume, pan);
	push(sfx, &r);
}

void xm_sfx_stop_all(xm_sfx_t* sfx) {
	request_t r = { .type = REQUEST_STOP_ALL };
	push(sfx, &r);
}

bool xm_sfx_is_playing(const xm_sfx_t* sfx, uint32_t id) {
	if(id == 0) return false;
	/* The queue is read before the slots: a request moves from the queue
	   to a slot, so reading in that order cannot miss it. */
	for(uint8_t i = sfx->tail; i != sfx->head;
	    i = (uint8_t)((i + 1) & (XM_SFX_QUEUE_LENGTH - 1))) {
		if(sfx->queue[i].type == REQUEST_PLAY && sfx->queue[i].id == id) {
			return true;
		}
	}
	for(uint8_t i = 0; i < sfx->num_slots; ++i) {
		if(sfx->slots[i].id == id) return true;
	}
	return false;
}

uint8_t xm_sfx_active(const xm_sfx_t* sfx) {
	uint8_t n = 0;
	for(uint8_t i = 0; i < sfx->num_slots; ++i) {
		if(sfx->slots[i].id) n++;
	}
	return n;
}

void xm_sfx_set_volume(xm_sfx_t* sfx, uint16_t volume) {
	sfx->volume = volume > 256 ? 256 : volume;
}

/* ----- Everything below runs in xm_sfx_mix() ----- */

static void apply_gain(const xm_sfx_t* sfx, slot_t* s) {
	xm_fastmix_set_gain(s->mix,
	                    (uint16_t)((s->gain[0] * sfx->applied_volume) >> 8),
	                    (uint16_t)((s->gain[1] * sfx->applied_volume) >> 8));
}

/* Ids increase with time (they wrap after 2^32 effects), so the slot with
   the lowest id started first. The subtraction makes the comparison right
   across the wrap. */
static bool older(const xm_sfx_t* sfx, uint32_t a, uint32_t b) {
	return (uint32_t)(sfx->next_id - a) > (uint32_t)(sfx->next_id - b);
}

static slot_t* choose_slot(xm_sfx_t* sfx, const request_t* r) {
	slot_t* free_slot = NULL;
	slot_t* oldest = NULL; /* Among slots without priority */
	slot_t* oldest_priority = NULL;
	slot_t* same = NULL; /* Newest slot that plays the same effect */
	for(uint8_t i = 0; i < sfx->num_slots; ++i) {
		slot_t* s = sfx->slots + i;
		if(s->id == 0) {
			if(!free_slot) free_slot = s;
			continue;
		}
		if(s->effect == r->effect
		   && (!same || older(sfx, same->id, s->id))) {
			same = s;
		}
		slot_t** o = (s->flags & XM_SFX_PRIORITY)
			? &oldest_priority : &oldest;
		if(!*o || older(sfx, s->id, (*o)->id)) *o = s;
	}
	if((r->flags & XM_SFX_SINGLE) && same) return same;
	if(free_slot) return free_slot;
	if(oldest) return oldest;
	return (r->flags & XM_SFX_PRIORITY) ? oldest_priority : NULL;
}

static void handle(xm_sfx_t* sfx, const request_t* r) {
	if(r->type == REQUEST_PLAY) {
		slot_t* s = choose_slot(sfx, r);
		if(!s) return;
		s->id = r->id;
		s->effect = r->effect;
		s->flags = r->flags;
		s->gain[0] = r->gain[0];
		s->gain[1] = r->gain[1];
		xm_flash_set_pattern(s->ctx, r->effect);
		xm_reset_context(s->ctx);
		xm_set_sample_rate(s->ctx, sfx->sample_rate);
		apply_gain(sfx, s);
		xm_fastmix_set_pitch(s->mix, r->pitch);
		/* What the slot was playing fades out */
		xm_fastmix_restart(s->mix);
		return;
	}
	for(uint8_t i = 0; i < sfx->num_slots; ++i) {
		slot_t* s = sfx->slots + i;
		if(s->id == 0) continue;
		if(r->type == REQUEST_STOP_ALL) {
			xm_fastmix_cut(s->mix);
		} else if(s->id != r->id) {
			continue;
		} else if(r->type == REQUEST_STOP) {
			xm_fastmix_cut(s->mix);
		} else if(r->type == REQUEST_SET_PITCH) {
			xm_fastmix_set_pitch(s->mix, r->pitch);
		} else {
			s->gain[0] = r->gain[0];
			s->gain[1] = r->gain[1];
			apply_gain(sfx, s);
		}
	}
}

void xm_sfx_mix(xm_sfx_t* sfx, int16_t* output, uint32_t numframes) {
	const uint8_t head = sfx->head;
	uint8_t tail = sfx->tail;
	while(tail != head) {
		handle(sfx, sfx->queue + tail);
		tail = (uint8_t)((tail + 1) & (XM_SFX_QUEUE_LENGTH - 1));
		sfx->tail = tail;
	}

	const uint16_t volume = sfx->volume;
	const bool volume_changed = volume != sfx->applied_volume;
	sfx->applied_volume = volume;

	for(uint8_t i = 0; i < sfx->num_slots; ++i) {
		slot_t* s = sfx->slots + i;
		if(xm_fastmix_finished(s->mix)) {
			s->id = 0;
			continue;
		}
		if(volume_changed) apply_gain(sfx, s);
		xm_fastmix_generate_add(s->mix, output, numframes);
	}
}
