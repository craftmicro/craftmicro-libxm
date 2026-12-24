/* Integer block mixer for libxm. Prototype. See xm_fastmix.h.
 *
 * libxm's own mixer produces one output frame at a time: for each frame it
 * visits every channel, and for each channel it checks for the end of the
 * sample, the loop and the ramp. This mixer works the other way round. It
 * asks libxm to process one tick (xm_tick), then for each channel it mixes
 * all the frames up to the next tick. Within those frames it finds the
 * longest run that needs no checks and mixes that run in a loop with no
 * branches.
 *
 * All per-frame arithmetic is integer:
 * - sample position and step are libxm's own fixed-point values
 *   (XM_MICROSTEP_BITS fractional bits);
 * - sample values are brought to 16-bit scale;
 * - volumes are Q16 (65536 = 1.0), kept with VOL_FRAC extra bits while a
 *   ramp is in progress.
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#include <xm_internal.h>
#include "xm_fastmix.h"

#if XM_RAMPING
#error "xm_fastmix does its own ramping: compile libxm with XM_RAMPING=0"
#endif

static_assert(_Generic((xm_sample_point_t){},
                       int8_t: true, int16_t: true, default: false),
              "xm_fastmix needs XM_SAMPLE_TYPE int8_t or int16_t");

/* Sample value at 16-bit scale */
#define S16(x) _Generic((xm_sample_point_t){}, \
		int8_t: ((int32_t)(x) * 256), \
		default: ((int32_t)(x)))

#define BITS XM_MICROSTEP_BITS
#define FRAC_MASK ((1u << BITS) - 1u)

/* A sample whose data is stored at half rate (see xm_fastmix.h). Positions,
   lengths and steps keep their meaning in frames of the original sample, so
   all the position and loop logic below is the same for both kinds. Only the
   place where a value is read differs: the frame at position pos is
   d[pos >> (BITS + 1)], and the stored data has one extra frame at the end,
   so that d[a + 1] can be read for every position inside the sample. */
#define IS_HALF(smp) ((smp)->index >> 31)
#define DATA(ctx, smp) \
	((ctx)->samples_data + ((smp)->index & ~XM_FASTMIX_HALF_RATE))

/* Extra fractional bits of a volume while it is ramping */
#define VOL_FRAC 8

/* Frames mixed per pass. The accumulation buffer is on the stack and takes
   8 bytes per frame. */
#define CHUNK_FRAMES 64

/* One sound source: a sample being played at a position, with a volume. */
struct voice_s {
	const xm_sample_t* smp; /* NULL: voice is silent */
	uint32_t pos; /* In microsteps, same meaning as ch->sample_position */
	uint32_t step; /* In microsteps per frame */
	int32_t vol[2]; /* Current volume, Q16 << VOL_FRAC */
	int32_t dvol[2]; /* Change of vol per frame while ramp_left > 0 */
	int32_t target[2]; /* Volume when the ramp ends, Q16 << VOL_FRAC */
	uint32_t ramp_left; /* Frames left in the ramp */
};
typedef struct voice_s voice_t;

struct channel_s {
	voice_t main; /* The note that libxm is playing on this channel */
	voice_t tail; /* The previous note, fading to silence */
};
typedef struct channel_s channel_t;

struct xm_fastmix_s {
	xm_context_t* ctx;
	uint32_t frames_left; /* Frames to mix before the next xm_tick() */
	uint16_t ramp_frames;
	uint8_t ramp_shift;
	bool reset_volume_on_loop;
	uint8_t last_loop_count;
	char __pad[3];
	channel_t channels[];
};

uint32_t xm_fastmix_size(const xm_context_t* ctx) {
	return (uint32_t)(sizeof(xm_fastmix_t)
	                  + NUM_CHANNELS(&ctx->module) * sizeof(channel_t));
}

xm_fastmix_t* xm_fastmix_create(void* pool, xm_context_t* ctx,
                                uint16_t ramp_frames) {
	xm_fastmix_t* mix = pool;
	__builtin_memset(mix, 0, xm_fastmix_size(ctx));
	mix->ctx = ctx;
	mix->ramp_frames = ramp_frames;
	while(ramp_frames > 1) {
		ramp_frames >>= 1;
		mix->ramp_shift++;
	}
	return mix;
}

void xm_fastmix_reset_volume_on_loop(xm_fastmix_t* mix, bool reset) {
	mix->reset_volume_on_loop = reset;
	mix->last_loop_count = LOOP_COUNT(mix->ctx);
}

/* Bring a position that is past the end of the sample back into the loop.
   Returns false if the sample has no loop and has ended. This is the same
   rule as in libxm's xm_next_of_sample(). For a ping-pong loop, positions
   from length to length+loop_length mean "playing backwards". */
static bool normalise(const xm_sample_t* smp, uint32_t* pos) {
	const uint32_t end = smp->length << BITS;
	if(*pos < end) return true;
	if(smp->loop_length == 0) return false;
	const uint32_t off = (smp->length - smp->loop_length) << BITS;
	const uint32_t span = (smp->loop_length << BITS)
		* (PING_PONG(smp) ? 2u : 1u);
	*pos = off + (*pos - off) % span;
	return true;
}

/* Value of the sample at a position, at 16-bit scale. Handles every case
   (end of sample, loop wrap, ping-pong). Slow: used only for the few frames
   that the fast loops cannot do. pos must be normalised. */
static int32_t fetch(const xm_context_t* ctx, const xm_sample_t* smp,
                     uint32_t pos) {
	const xm_sample_point_t* d = DATA(ctx, smp);
	if(IS_HALF(smp)) {
		if(pos >= smp->length << BITS) {
			/* Ping-pong loop playing backwards: the same value as
			   playing forwards at the mirrored position. */
			const uint32_t back = (smp->length * 2 - 1 - (pos >> BITS))
				<< BITS;
			pos = back > (pos & FRAC_MASK)
				? back - (pos & FRAC_MASK) : 0;
		}
		const uint32_t i = pos >> (BITS + 1);
		const int32_t u = S16(d[i]);
		#if XM_LINEAR_INTERPOLATION
		return u + (((S16(d[i + 1]) - u)
		             * (int32_t)((pos >> 1) & FRAC_MASK)) >> BITS);
		#else
		return u;
		#endif
	}
	uint32_t a = pos >> BITS;
	uint32_t b;
	if(smp->loop_length == 0) {
		b = (a + 1 < smp->length) ? (a + 1) : a;
	} else if(!PING_PONG(smp)) {
		b = (a + 1 == smp->length)
			? smp->length - smp->loop_length : (a + 1);
	} else if(a < smp->length) {
		b = (a + 1 == smp->length) ? a : (a + 1);
	} else {
		a = smp->length * 2 - 1 - a;
		b = (a == smp->length - smp->loop_length) ? a : (a - 1);
	}
	const int32_t u = S16(d[a]);
	#if XM_LINEAR_INTERPOLATION
	const int32_t v = S16(d[b]);
	return u + (((v - u) * (int32_t)(pos & FRAC_MASK)) >> BITS);
	#else
	(void)b;
	return u;
	#endif
}

/* Move a voice forward without producing sound. */
static void advance(voice_t* v, uint32_t n) {
	if(v->smp == NULL) return;
	const xm_sample_t* smp = v->smp;
	uint64_t pos = (uint64_t)v->pos + (uint64_t)v->step * n;
	const uint64_t end = (uint64_t)smp->length << BITS;
	if(pos >= end) {
		if(smp->loop_length == 0) {
			v->pos = (uint32_t)end;
			return;
		}
		const uint64_t off =
			(uint64_t)(smp->length - smp->loop_length) << BITS;
		const uint64_t span = ((uint64_t)smp->loop_length << BITS)
			* (PING_PONG(smp) ? 2u : 1u);
		pos = off + (pos - off) % span;
	}
	v->pos = (uint32_t)pos;
}

/* Add n frames of a voice to acc (left, right, left, right...).
   Returns false when the voice has ended. */
static bool mix_voice(const xm_context_t* ctx, voice_t* v,
                      int32_t* restrict acc, uint32_t n) {
	const xm_sample_t* smp = v->smp;
	const xm_sample_point_t* restrict d = DATA(ctx, smp);
	uint32_t pos = v->pos;
	const uint32_t step = v->step;
	const uint32_t half = IS_HALF(smp);
	const uint32_t shift = BITS + half;

	/* Positions below this can read d[a] and d[a+1] with no checks. A
	   half-rate sample has an extra frame, so that is every position. */
	const uint32_t limit = half ? smp->length << BITS
		: (smp->length > 1 ? (smp->length - 1) << BITS : 0);

	while(n) {
		if(!normalise(smp, &pos)) {
			v->pos = pos;
			return false;
		}

		/* How many frames can the fast loops do from here? */
		uint32_t run = 0;
		if(pos < limit) {
			run = step ? (limit - pos + step - 1) / step : n;
			if(run > n) run = n;
		}

		if(run == 0) {
			/* One frame the slow way */
			const int32_t s = fetch(ctx, smp, pos);
			acc[0] += (s * (v->vol[0] >> VOL_FRAC)) >> 16;
			acc[1] += (s * (v->vol[1] >> VOL_FRAC)) >> 16;
			acc += 2;
			pos += step;
			n--;
			if(v->ramp_left) {
				v->vol[0] += v->dvol[0];
				v->vol[1] += v->dvol[1];
				if(--v->ramp_left == 0) {
					v->vol[0] = v->target[0];
					v->vol[1] = v->target[1];
				}
			}
			continue;
		}

		if(v->ramp_left) {
			/* Volume changes on every frame */
			if(run > v->ramp_left) run = v->ramp_left;
			int32_t vl = v->vol[0], vr = v->vol[1];
			const int32_t dl = v->dvol[0], dr = v->dvol[1];
			for(uint32_t i = 0; i < run; i++) {
				const uint32_t a = pos >> shift;
				int32_t s = S16(d[a]);
				#if XM_LINEAR_INTERPOLATION
				s += ((S16(d[a + 1]) - s)
				      * (int32_t)((pos >> half) & FRAC_MASK)) >> BITS;
				#endif
				acc[0] += (s * (vl >> VOL_FRAC)) >> 16;
				acc[1] += (s * (vr >> VOL_FRAC)) >> 16;
				acc += 2;
				pos += step;
				vl += dl;
				vr += dr;
			}
			v->ramp_left -= run;
			if(v->ramp_left == 0) {
				vl = v->target[0];
				vr = v->target[1];
			}
			v->vol[0] = vl;
			v->vol[1] = vr;
		} else {
			/* Constant volume: the common case */
			const int32_t vl = v->vol[0] >> VOL_FRAC;
			const int32_t vr = v->vol[1] >> VOL_FRAC;
			for(uint32_t i = 0; i < run; i++) {
				const uint32_t a = pos >> shift;
				int32_t s = S16(d[a]);
				#if XM_LINEAR_INTERPOLATION
				s += ((S16(d[a + 1]) - s)
				      * (int32_t)((pos >> half) & FRAC_MASK)) >> BITS;
				#endif
				acc[0] += (s * vl) >> 16;
				acc[1] += (s * vr) >> 16;
				acc += 2;
				pos += step;
			}
		}
		n -= run;
	}

	v->pos = pos;
	return true;
}

static bool voice_is_silent(const voice_t* v) {
	return v->smp == NULL
		|| (v->ramp_left == 0 && v->vol[0] == 0 && v->vol[1] == 0);
}

/* Start a ramp from the current volume to the target. */
static void start_ramp(const xm_fastmix_t* mix, voice_t* v) {
	if(mix->ramp_frames == 0
	   || (v->vol[0] == v->target[0] && v->vol[1] == v->target[1])) {
		v->vol[0] = v->target[0];
		v->vol[1] = v->target[1];
		v->ramp_left = 0;
		return;
	}
	v->dvol[0] = (v->target[0] - v->vol[0]) >> mix->ramp_shift;
	v->dvol[1] = (v->target[1] - v->vol[1]) >> mix->ramp_shift;
	v->ramp_left = mix->ramp_frames;
}

/* Called after each xm_tick(): read what libxm decided for each channel. */
static void after_tick(xm_fastmix_t* mix) {
	xm_context_t* ctx = mix->ctx;
	const bool finished = MAX_LOOP_COUNT(&ctx->module) > 0
		&& LOOP_COUNT(ctx) >= MAX_LOOP_COUNT(&ctx->module);

	for(uint8_t i = 0; i < NUM_CHANNELS(&ctx->module); ++i) {
		xm_channel_context_t* ch = ctx->channels + i;
		channel_t* c = mix->channels + i;
		voice_t* v = &c->main;

		const xm_sample_t* smp =
			SAMPLE_OFFSET_INVALID(ch) ? NULL : ch->sample;

		/* libxm only changes the position when it starts a note. If
		   the position or the sample is not what this mixer left
		   there, a note has started. */
		bool changed = false;
		if(smp != v->smp || ch->sample_position != v->pos) {
			if(mix->ramp_frames && !voice_is_silent(v)) {
				/* Let the old note fade out in the tail */
				c->tail = *v;
				c->tail.target[0] = c->tail.target[1] = 0;
				start_ramp(mix, &c->tail);
			}
			v->smp = smp;
			v->pos = ch->sample_position;
			/* The new note fades in from silence */
			v->vol[0] = v->vol[1] = 0;
			v->ramp_left = 0;
			changed = true;
		}
		v->step = ch->step;

		const bool muted = finished || CHANNEL_MUTED(ch)
			|| (INSTRUMENT(ch) != NULL
			    && INSTRUMENT_MUTED(INSTRUMENT(ch)));
		for(uint8_t j = 0; j < 2; ++j) {
			const int32_t target = muted ? 0 : (int32_t)
				(ch->actual_volume[j] * AMPLIFICATION
				 * (float)(65536 << VOL_FRAC));
			if(target != v->target[j]) {
				v->target[j] = target;
				changed = true;
			}
		}
		/* A ramp that is already running towards the same target is
		   left alone. */
		if(changed) {
			start_ramp(mix, v);
		}
	}
}

/* Mix n frames of every channel into acc. No tick happens in these frames. */
static void mix_block(xm_fastmix_t* mix, int32_t* acc, uint32_t n) {
	xm_context_t* ctx = mix->ctx;
	for(uint8_t i = 0; i < NUM_CHANNELS(&ctx->module); ++i) {
		channel_t* c = mix->channels + i;

		if(c->tail.smp != NULL) {
			if(c->tail.ramp_left == 0
			   || !mix_voice(ctx, &c->tail, acc,
			                 n < c->tail.ramp_left
			                 ? n : c->tail.ramp_left)
			   || c->tail.ramp_left == 0) {
				c->tail.smp = NULL;
			}
		}

		voice_t* v = &c->main;
		if(v->smp == NULL) continue;
		if(voice_is_silent(v)) {
			advance(v, n);
		} else if(!mix_voice(ctx, v, acc, n)) {
			/* Sample ended. Keep the position at the end, which
			   is where libxm's own mixer leaves it. */
			v->pos = v->smp->length << BITS;
		}
		ctx->channels[i].sample_position = v->pos;
	}
}

void xm_fastmix_generate(xm_fastmix_t* mix, int16_t* output,
                         uint32_t numframes) {
	xm_context_t* ctx = mix->ctx;
	int32_t acc[CHUNK_FRAMES * 2];

	#if XM_TIMING_FUNCTIONS
	ctx->generated_samples += numframes;
	#endif

	while(numframes) {
		if(mix->frames_left == 0) {
			/* Same timing as libxm's xm_sample(): each frame costs
			   TICK_SUBSAMPLES, and a tick happens on the frame
			   that cannot pay for itself. */
			ctx->remaining_samples_in_tick -= TICK_SUBSAMPLES;
			xm_tick(ctx);
			mix->frames_left = 1
				+ ctx->remaining_samples_in_tick / TICK_SUBSAMPLES;
			ctx->remaining_samples_in_tick %= TICK_SUBSAMPLES;
			if(mix->reset_volume_on_loop) {
				/* The loop count is the number of earlier visits
				   to the current row. It increases when the song
				   starts a new pass. */
				const uint8_t count = LOOP_COUNT(ctx);
				if(count > mix->last_loop_count) {
					#if HAS_GLOBAL_VOLUME
					ctx->global_volume =
						DEFAULT_GLOBAL_VOLUME(&ctx->module);
					#endif
				}
				mix->last_loop_count = count;
			}
			after_tick(mix);
		}

		uint32_t n = numframes;
		if(n > mix->frames_left) n = mix->frames_left;
		if(n > CHUNK_FRAMES) n = CHUNK_FRAMES;

		__builtin_memset(acc, 0, n * 2 * sizeof(int32_t));
		mix_block(mix, acc, n);

		for(uint32_t i = 0; i < n * 2; ++i) {
			int32_t s = acc[i];
			if(s > INT16_MAX) s = INT16_MAX;
			else if(s < INT16_MIN) s = INT16_MIN;
			output[i] = (int16_t)s;
		}

		output += n * 2;
		numframes -= n;
		mix->frames_left -= n;
	}
}
