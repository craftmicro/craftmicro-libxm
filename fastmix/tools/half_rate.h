/* Used by the packing tool on a computer: converts samples of a loaded module
   to half rate, to make its flash image smaller. Not compiled into programs
   for microcontrollers. */
#pragma once

#include <xm.h>

typedef enum {
	XM_HALF_RATE_OFF,
	/* Convert the samples that lose little: see threshold_db */
	XM_HALF_RATE_ADAPTIVE,
	/* Convert every sample */
	XM_HALF_RATE_FULL,
} xm_half_rate_mode_t;

typedef struct {
	uint32_t samples; /* samples that have data */
	uint32_t converted;
	uint32_t frames_before; /* sample data of the module, in frames */
	uint32_t frames_after;
} xm_half_rate_stats_t;

/** Converts samples of a context made by xm_create_context(), in place.
    Afterwards the context can be played with xm_fastmix_generate() and written
    with xm_flash_write(), and with nothing else.

    A sample at half rate cannot hold the upper half of its frequency range.
    In adaptive mode a sample is converted only if the energy in that upper
    half is at most threshold_db relative to the whole sample (for example
    -30: at most 0.1% of the energy), and if it is not a short waveform
    (under 128 frames, or a loop under 128 frames).

    @param stats receives what was done (can be NULL) */
void xm_half_rate(xm_context_t* ctx, xm_half_rate_mode_t mode,
                  double threshold_db, xm_half_rate_stats_t* stats);
