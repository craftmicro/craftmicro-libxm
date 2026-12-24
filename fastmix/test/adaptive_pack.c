/* Test for the adaptive music description that pack.sh writes into a
   header. run_adaptive.sh makes adaptive_packed.h from the sections module of
   adaptive.c (6 patterns, pattern n plays tone n) and a description. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <xm.h>
#include <xm_fastmix.h>
#include <xm_flash.h>
#include <xm_adaptive.h>
#include "adaptive_packed.h"

#define RATE 48000
#define BLOCK 480

static int16_t record[RATE * 20];
static uint32_t recorded;
static xm_adaptive_t* a;
static int failures;

static void check(bool ok, const char* what) {
	printf("%s: %s\n", ok ? "ok    " : "FAILED", what);
	if(!ok) failures++;
}

static void run(uint32_t milliseconds) {
	int16_t buf[BLOCK * 2];
	for(uint32_t n = 0; n < milliseconds / 10; ++n) {
		xm_adaptive_generate(a, buf, BLOCK);
		for(uint32_t i = 0; i < BLOCK; ++i) record[recorded++] = buf[i * 2];
	}
}

static float level(float hz, uint32_t at_ms) {
	const uint32_t n = RATE / 10;
	const int16_t* s = record + at_ms * (RATE / 1000) - n;
	double re = 0, im = 0, sum = 0;
	for(uint32_t i = 0; i < n; ++i) {
		const double w = 0.5 - 0.5 * cos(2 * M_PI * i / n);
		re += w * s[i] * cos(2 * M_PI * hz * i / RATE);
		im += w * s[i] * sin(2 * M_PI * hz * i / RATE);
		sum += w;
	}
	return (float)(sqrt(re * re + im * im) * 2 / sum);
}

static bool near(float value, float expected) {
	return fabsf(value - expected) <= 0.03f * expected;
}

int main(void) {
	if(!xm_flash_check(music, music_size)) return 2;
	xm_context_t* ctx = xm_flash_create(aligned_alloc(8, (xm_flash_size(music) + 7) & ~7u), music);
	xm_set_sample_rate(ctx, RATE);
	xm_fastmix_t* mix = xm_fastmix_create(malloc(xm_fastmix_size(ctx)), ctx, 256);
	a = xm_adaptive_create(malloc(xm_adaptive_size(ctx)), ctx, mix);
	xm_adaptive_configure(a, &music_adaptive);

	check(MUSIC_SECTION_COUNT == 4 && MUSIC_MIX_COUNT == 3 && MUSIC_LAYER_COUNT == 1
	      && music_layers[MUSIC_LAYER_TONE] == 1 && music_adaptive.num_channels == 1,
	      "the header has the names and the counts");

	/* Section a (patterns 1 and 2, 500 and 800 Hz), played from flash */
	xm_adaptive_set_section(a, MUSIC_SECTION_A, XM_SYNC_PATTERN, 0);
	run(5000);
	const float full = level(500, 900);
	check(full > 1000 && level(800, 2800) > 1000 && near(level(500, 4700), full)
	      && level(300, 900) < full * 0.01f,
	      "a section of the description loops, played from flash");

	/* A mix */
	check(xm_adaptive_set_mix(a, MUSIC_MIX_HALF, 0, XM_SYNC_NOW), "a mix is accepted");
	run(300);
	check(near(level(500, 5300), full * 128 / 256), "the mix \"half\" halves the layer");
	xm_adaptive_set_mix(a, MUSIC_MIX_OFF, 0, XM_SYNC_NOW);
	run(300);
	check(level(500, 5600) < full * 0.01f, "the mix \"off\" silences it");
	xm_adaptive_set_mix(a, MUSIC_MIX_ON, 0, XM_SYNC_NOW);
	check(!xm_adaptive_set_mix(a, MUSIC_MIX_COUNT, 0, XM_SYNC_NOW), "a mix that does not exist is refused");

	/* Section b has "tempo": 3 in the description: rows of 60 ms. The
	   pattern that plays ends at 5760 ms. */
	xm_adaptive_set_section(a, MUSIC_SECTION_B, XM_SYNC_PATTERN, 0);
	run(3000);
	check(level(1300, 6200) > 1000 && level(1300, 6500) > 1000
	      && level(1700, 7400) > 1000 && level(1300, 8400) > 1000
	      && level(1700, 8400) < 100,
	      "a section's tempo from the description is used");

	/* Section c has "volume": 0.5 and beats of 3 rows */
	xm_adaptive_set_section(a, MUSIC_SECTION_C, XM_SYNC_NOW, 0);
	run(500);
	const float c = level(2100, 9050);
	check(c > 500 && music_sections[MUSIC_SECTION_C].global_volume == 32
	      && music_sections[MUSIC_SECTION_C].rows_per_beat == 3
	      && music_sections[MUSIC_SECTION_INTRO].next == MUSIC_SECTION_A,
	      "a section's volume, metre and next section are in the table");

	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
