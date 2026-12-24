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
	/* Volume of the channel, on top of the module's own volumes: see
	   xm_fastmix_set_channel_volume(). 65536 = unchanged */
	uint32_t volume;
	uint32_t volume_target;
	uint32_t volume_fade_left; /* Frames until volume reaches its target */
	/* The note on this channel was faded out by
	   xm_fastmix_fade_out_notes(). It stays silent until libxm starts
	   another note here. */
	bool faded_out;
};
typedef struct channel_s channel_t;

struct xm_fastmix_s {
	xm_context_t* ctx;
	uint32_t frames_left; /* Frames to mix before the next xm_tick() */
	uint16_t ramp_frames;
	uint8_t ramp_shift;
	bool reset_volume_on_loop;
	uint8_t last_loop_count;
	bool one_shot;
	uint8_t state; /* One-shot mode: see STATE_... */
	char __pad;
	uint16_t gain[2]; /* Left and right, 256 = unchanged */
	uint32_t pitch; /* Multiplies every step, 65536 = unchanged */
	xm_fastmix_row_hook_t row_hook;
	void* row_hook_user;
	channel_t channels[];
};

/* One-shot mode */
#define STATE_PLAYING 0 /* Rows of the pattern are being played */
#define STATE_HELD 1 /* The pattern has ended; its notes are still sounding */
#define STATE_FINISHED 2 /* Nothing left to mix */
#define STATE_CUT 3 /* Stopped; the notes are fading out, then finished */

uint32_t xm_fastmix_size_for_channels(uint8_t num_channels) {
	return (uint32_t)(sizeof(xm_fastmix_t)
	                  + num_channels * sizeof(channel_t));
}

uint32_t xm_fastmix_size(const xm_context_t* ctx) {
	return xm_fastmix_size_for_channels(NUM_CHANNELS(&ctx->module));
}

xm_fastmix_t* xm_fastmix_create(void* pool, xm_context_t* ctx,
                                uint16_t ramp_frames) {
	xm_fastmix_t* mix = pool;
	__builtin_memset(mix, 0, xm_fastmix_size(ctx));
	mix->ctx = ctx;
	mix->ramp_frames = ramp_frames;
	mix->gain[0] = mix->gain[1] = 256;
	mix->pitch = 65536;
	for(uint8_t i = 0; i < NUM_CHANNELS(&ctx->module); ++i) {
		mix->channels[i].volume = mix->channels[i].volume_target = 65536;
	}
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
			c->faded_out = false;
		}
		v->step = mix->pitch == 65536 ? ch->step : (uint32_t)
			(((uint64_t)ch->step * mix->pitch) >> 16);

		const bool muted = finished || c->faded_out || CHANNEL_MUTED(ch)
			|| (INSTRUMENT(ch) != NULL
			    && INSTRUMENT_MUTED(INSTRUMENT(ch)));
		for(uint8_t j = 0; j < 2; ++j) {
			int32_t target = muted ? 0 : (int32_t)
				(ch->actual_volume[j] * AMPLIFICATION
				 * (float)(65536 << VOL_FRAC));
			if(mix->gain[j] != 256) {
				/* target is at most 2^22, gain at most 256 */
				target = (target * mix->gain[j]) >> 8;
			}
			if(c->volume != 65536) {
				target = (int32_t)(((int64_t)target * c->volume) >> 16);
			}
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

/* One-shot mode: would the next xm_tick() start a row? This is the same
   condition as at the top of xm_tick(). */
static bool next_tick_starts_row(const xm_context_t* ctx) {
	#if HAS_EFFECT(EFFECT_DELAY_PATTERN)
	uint8_t tick = ctx->current_tick;
	uint8_t done = ctx->extra_rows_done;
	if(tick >= CURRENT_TEMPO(ctx)) {
		tick = 0;
		done++;
	}
	return tick == 0 && (!ctx->extra_rows || done > ctx->extra_rows);
	#else
	return ctx->current_tick == 0
		|| ctx->current_tick >= CURRENT_TEMPO(ctx);
	#endif
}

/* One-shot mode: is any note of the context still producing sound? */
static bool anything_sounds(const xm_fastmix_t* mix) {
	for(uint8_t i = 0; i < NUM_CHANNELS(&mix->ctx->module); ++i) {
		const channel_t* c = mix->channels + i;
		if(c->tail.smp != NULL) return true;
		const voice_t* v = &c->main;
		if(v->smp == NULL) continue;
		if(v->smp->loop_length == 0
		   && v->pos >= v->smp->length << BITS) continue;
		/* A note is over when the module's own volume for it is zero
		   (a fade-out, an envelope, a cut) and its ramp has ended. A
		   note that is silent only because of the gain set with
		   xm_fastmix_set_gain() is not over: the gain can be raised. */
		const xm_channel_context_t* ch = mix->ctx->channels + i;
		if(ch->actual_volume[0] == 0.f && ch->actual_volume[1] == 0.f
		   && voice_is_silent(v)) continue;
		return true;
	}
	return false;
}

/* Process one tick of the song. */
static void tick(xm_fastmix_t* mix) {
	xm_context_t* ctx = mix->ctx;

	if(mix->one_shot && mix->state == STATE_HELD) {
		#if HAS_EFFECT(EFFECT_DELAY_PATTERN)
		/* The pattern has ended. Keep the last row going, the way the
		   pattern delay effect (EEx) does: envelopes, fade-out and
		   the row's own effects continue, and no new row starts. */
		ctx->extra_rows = UINT8_MAX;
		ctx->extra_rows_done = 1;
		#else
		/* Without that effect compiled in, the notes continue as
		   they are, with no further ticks. */
		mix->frames_left = UINT32_MAX;
		if(!anything_sounds(mix)) mix->state = STATE_FINISHED;
		return;
		#endif
	}

	const bool row_starts = (mix->one_shot || mix->row_hook)
		&& mix->state == STATE_PLAYING && next_tick_starts_row(ctx);
	if(row_starts && mix->row_hook) {
		/* Which row will xm_row() play? After a jump or a pattern
		   break it is the row those name, in another pattern. */
		uint8_t next = ctx->current_row;
		bool new_pattern = next == 0;
		#if HAS_JUMP_ROW
		if(POSITION_JUMP(ctx) || PATTERN_BREAK(ctx)) {
			next = ctx->jump_row;
			new_pattern = PATTERN_BREAK(ctx);
			#if HAS_POSITION_JUMP
			/* A pattern loop (E6x) jumps inside the same pattern */
			if(POSITION_JUMP(ctx)) {
				new_pattern = next == 0
					|| ctx->jump_dest != ctx->current_table_index;
			}
			#endif
		}
		#endif
		mix->row_hook(mix->row_hook_user, next, new_pattern);
	}
	const bool starts_row = mix->one_shot && row_starts;
	const uint8_t row = ctx->current_row;

	/* Same timing as libxm's xm_sample(): each frame costs
	   TICK_SUBSAMPLES, and a tick happens on the frame that cannot pay
	   for itself. */
	ctx->remaining_samples_in_tick -= TICK_SUBSAMPLES;
	xm_tick(ctx);
	mix->frames_left = 1
		+ ctx->remaining_samples_in_tick / TICK_SUBSAMPLES;
	ctx->remaining_samples_in_tick %= TICK_SUBSAMPLES;

	if(starts_row) {
		/* The row that was just started is the pattern's last one if
		   nothing will jump from it and it is the last in the
		   pattern, or if it breaks to the next pattern (Dxx).
		   xm_row() moves current_row to the next row, or back to an
		   earlier one when the pattern has ended. */
		if(!POSITION_JUMP(ctx)
		   && (PATTERN_BREAK(ctx) || ctx->current_row <= row)) {
			mix->state = STATE_HELD;
		}
	}

	if(mix->reset_volume_on_loop) {
		/* The loop count is the number of earlier visits to the
		   current row. It increases when the song starts a new
		   pass. */
		const uint8_t count = LOOP_COUNT(ctx);
		if(count > mix->last_loop_count) {
			#if HAS_GLOBAL_VOLUME
			ctx->global_volume = DEFAULT_GLOBAL_VOLUME(&ctx->module);
			#endif
		}
		mix->last_loop_count = count;
	}

	/* Channel volumes that are fading move towards their targets by the
	   share of the fade that this tick covers. */
	for(uint8_t i = 0; i < NUM_CHANNELS(&ctx->module); ++i) {
		channel_t* c = mix->channels + i;
		if(c->volume == c->volume_target) continue;
		if(c->volume_fade_left <= mix->frames_left) {
			c->volume = c->volume_target;
			c->volume_fade_left = 0;
			continue;
		}
		const int64_t distance =
			(int64_t)c->volume_target - (int64_t)c->volume;
		c->volume = (uint32_t)((int64_t)c->volume
			+ distance * mix->frames_left / c->volume_fade_left);
		c->volume_fade_left -= mix->frames_left;
	}
	after_tick(mix);

	if(mix->state == STATE_HELD && !anything_sounds(mix)) {
		mix->state = STATE_FINISHED;
	}
}

static void generate(xm_fastmix_t* mix, int16_t* output, uint32_t numframes,
                     bool add) {
	xm_context_t* ctx = mix->ctx;
	int32_t acc[CHUNK_FRAMES * 2];

	#if XM_TIMING_FUNCTIONS
	ctx->generated_samples += numframes;
	#endif

	while(numframes) {
		if(mix->state == STATE_FINISHED) {
			if(!add) {
				__builtin_memset(output, 0,
				                 numframes * 2 * sizeof(int16_t));
			}
			return;
		}
		if(mix->frames_left == 0) {
			if(mix->state == STATE_CUT) {
				mix->state = STATE_FINISHED;
			} else {
				tick(mix);
			}
			continue;
		}

		uint32_t n = numframes;
		if(n > mix->frames_left) n = mix->frames_left;
		if(n > CHUNK_FRAMES) n = CHUNK_FRAMES;

		if(add) {
			for(uint32_t i = 0; i < n * 2; ++i) acc[i] = output[i];
		} else {
			__builtin_memset(acc, 0, n * 2 * sizeof(int32_t));
		}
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

void xm_fastmix_generate(xm_fastmix_t* mix, int16_t* output,
                         uint32_t numframes) {
	generate(mix, output, numframes, false);
}

void xm_fastmix_generate_add(xm_fastmix_t* mix, int16_t* output,
                             uint32_t numframes) {
	generate(mix, output, numframes, true);
}

void xm_fastmix_set_gain(xm_fastmix_t* mix, uint16_t left, uint16_t right) {
	mix->gain[0] = left > 256 ? 256 : left;
	mix->gain[1] = right > 256 ? 256 : right;
}

void xm_fastmix_set_pitch(xm_fastmix_t* mix, uint32_t pitch) {
	mix->pitch = pitch;
	/* Notes that are sounding change now, not at the next tick. */
	for(uint8_t i = 0; i < NUM_CHANNELS(&mix->ctx->module); ++i) {
		mix->channels[i].main.step = (uint32_t)
			(((uint64_t)mix->ctx->channels[i].step * pitch) >> 16);
	}
}

void xm_fastmix_set_channel_volume(xm_fastmix_t* mix, uint8_t channel,
                                   uint32_t volume, uint32_t fade_frames) {
	if(channel >= NUM_CHANNELS(&mix->ctx->module)) return;
	channel_t* c = mix->channels + channel;
	c->volume_target = volume > 65536 ? 65536 : volume;
	c->volume_fade_left = fade_frames;
	if(fade_frames == 0) c->volume = c->volume_target;
}

uint32_t xm_fastmix_get_channel_volume(const xm_fastmix_t* mix,
                                       uint8_t channel) {
	if(channel >= NUM_CHANNELS(&mix->ctx->module)) return 0;
	return mix->channels[channel].volume;
}

void xm_fastmix_fade_out_notes(xm_fastmix_t* mix) {
	for(uint8_t i = 0; i < NUM_CHANNELS(&mix->ctx->module); ++i) {
		mix->channels[i].faded_out = true;
	}
}

void xm_fastmix_set_row_hook(xm_fastmix_t* mix, xm_fastmix_row_hook_t hook,
                             void* user) {
	mix->row_hook = hook;
	mix->row_hook_user = user;
}

void xm_fastmix_set_one_shot(xm_fastmix_t* mix, bool one_shot) {
	mix->one_shot = one_shot;
	mix->state = STATE_PLAYING;
}

bool xm_fastmix_finished(const xm_fastmix_t* mix) {
	return mix->state == STATE_FINISHED;
}

/* Every sounding note becomes a tail that fades to silence. */
static void notes_to_tails(xm_fastmix_t* mix) {
	for(uint8_t i = 0; i < NUM_CHANNELS(&mix->ctx->module); ++i) {
		channel_t* c = mix->channels + i;
		voice_t* v = &c->main;
		const bool ended = v->smp != NULL && v->smp->loop_length == 0
			&& v->pos >= v->smp->length << BITS;
		if(mix->ramp_frames && !voice_is_silent(v) && !ended) {
			c->tail = *v;
			c->tail.target[0] = c->tail.target[1] = 0;
			start_ramp(mix, &c->tail);
		}
		__builtin_memset(v, 0, sizeof(*v));
	}
}

void xm_fastmix_restart(xm_fastmix_t* mix) {
	notes_to_tails(mix);
	mix->frames_left = 0;
	mix->state = STATE_PLAYING;
	mix->last_loop_count = 0;
}

void xm_fastmix_cut(xm_fastmix_t* mix) {
	notes_to_tails(mix);
	/* No more ticks. The tails are mixed until their ramps end. */
	mix->state = STATE_CUT;
	mix->frames_left = mix->ramp_frames;
}
