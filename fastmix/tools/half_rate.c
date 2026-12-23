/* Converts samples to half rate. See half_rate.h and xm_fastmix.h. */

#include <math.h>
#include <stdlib.h>
#include <xm_internal.h>
#include <xm_fastmix.h>
#include "half_rate.h"

/* Low-pass filter that keeps the lower half of the frequency range: a
   windowed sinc with its cut-off at a quarter of the sample rate. */
#define TAPS 31
#define MID (TAPS / 2)
static double filter[TAPS];

static void make_filter(void) {
	double sum = 0;
	for(int j = 0; j < TAPS; ++j) {
		int m = j - MID;
		double sinc = m ? sin(M_PI * m / 2) / (M_PI * m) : 0.5;
		filter[j] = sinc * (0.54 + 0.46 * cos(M_PI * m / MID));
		sum += filter[j];
	}
	for(int j = 0; j < TAPS; ++j) filter[j] /= sum;
}

/* The value of a sample at any frame number, as it is heard: past the end, a
   loop repeats (forwards, or forwards and backwards for a ping-pong loop),
   and a sample without a loop holds its last value. */
static double value_at(const xm_sample_t* s, const xm_sample_point_t* x,
                       long t) {
	const long n = (long)s->length, loop = (long)s->loop_length;
	if(t < 0) t = 0;
	if(t >= n) {
		if(loop == 0) {
			t = n - 1;
		} else if(!PING_PONG(s)) {
			t = (n - loop) + (t - (n - loop)) % loop;
		} else {
			t = (t - (n - loop)) % (2 * loop);
			t = t < loop ? (n - loop) + t : n - 1 - (t - loop);
		}
	}
	return (double)x[t];
}

static double low_passed(const xm_sample_t* s, const xm_sample_point_t* x,
                         long t) {
	double a = 0;
	for(int j = 0; j < TAPS; ++j) {
		a += filter[j] * value_at(s, x, t + MID - j);
	}
	return a;
}

/* Energy above a quarter of the sample rate, relative to all energy, in dB. */
static double upper_half_db(const xm_sample_t* s, const xm_sample_point_t* x) {
	double mean = 0, all = 0, high = 0;
	for(uint32_t t = 0; t < s->length; ++t) mean += (double)x[t];
	mean /= s->length;
	for(uint32_t t = 0; t < s->length; ++t) {
		const double v = (double)x[t] - mean;
		const double h = (double)x[t] - low_passed(s, x, (long)t);
		all += v * v;
		high += h * h;
	}
	if(all <= 0) return -200; /* silence */
	if(high <= 0) return -200;
	return 10 * log10(high / all);
}

void xm_half_rate(xm_context_t* ctx, xm_half_rate_mode_t mode,
                  double threshold_db, xm_half_rate_stats_t* stats) {
	xm_half_rate_stats_t st = {0};
	st.frames_before = ctx->module.samples_data_length;
	make_filter();

	/* The new data is never longer than the old. It is built in a
	   separate array, because converted samples read frames of the old
	   data that are after the place they are written to. */
	xm_sample_point_t* out =
		malloc(sizeof(xm_sample_point_t) * (st.frames_before + 1));
	uint32_t at = 0;
	const double top = _Generic((xm_sample_point_t){},
	                            int8_t: 127.0, default: 32767.0);

	for(uint16_t i = 0; i < ctx->module.num_samples; ++i) {
		xm_sample_t* s = ctx->samples + i;
		if(s->length == 0) {
			s->index = at;
			continue;
		}
		const xm_sample_point_t* x = ctx->samples_data + s->index;
		st.samples++;

		bool convert = mode == XM_HALF_RATE_FULL && s->length >= 4;
		if(mode == XM_HALF_RATE_ADAPTIVE) {
			convert = s->length >= 128
				&& (s->loop_length == 0 || s->loop_length >= 128)
				&& upper_half_db(s, x) <= threshold_db;
		}

		if(!convert) {
			for(uint32_t t = 0; t < s->length; ++t) out[at + t] = x[t];
			s->index = at;
			at += s->length;
			continue;
		}

		/* Frame k of the new data is the low-passed value at old
		   frame 2k. One more frame than the sample needs is stored,
		   so that the mixer can always read the frame after the one
		   it is playing. */
		const uint32_t frames = (s->length + 1) / 2 + 1;
		for(uint32_t k = 0; k < frames; ++k) {
			double v = low_passed(s, x, 2 * (long)k);
			if(v > top) v = top;
			if(v < -top - 1) v = -top - 1;
			out[at + k] = (xm_sample_point_t)lrint(v);
		}
		s->index = at | XM_FASTMIX_HALF_RATE;
		at += frames;
		st.converted++;
	}

	__builtin_memcpy(ctx->samples_data, out,
	                 sizeof(xm_sample_point_t) * at);
	free(out);
	ctx->module.samples_data_length = at;
	st.frames_after = at;
	if(stats) *stats = st;
}
