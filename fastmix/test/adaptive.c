/* Test for xm_adaptive. Its argument is the module that run_adaptive.sh
   makes: 4 channels, each holding one looped tone for the whole pattern
   (300, 500, 800 and 1300 Hz), in 4 patterns of 64 rows. A row lasts 120 ms
   and a pattern 7.68 s. The level of a channel in the output is measured as
   the level of its tone. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xm.h>
#include <xm_fastmix.h>
#include <xm_adaptive.h>

#define RATE 48000
#define BLOCK 480 /* 10 ms */
#define ROW_MS 120
#define PATTERN_MS (64 * ROW_MS)

static const float tone[6] = { 300, 500, 800, 1300, 1700, 2100 };
static const char* data;
static long length;
static int failures;
static int16_t* record; /* Left channel */
static uint32_t recorded;
static xm_context_t* ctx;
static xm_fastmix_t* mix;
static xm_adaptive_t* a;

static void check(bool ok, const char* what) {
	printf("%s: %s\n", ok ? "ok    " : "FAILED", what);
	if(!ok) failures++;
}

static void make(void) {
	xm_prescan_data_t* p = malloc(XM_PRESCAN_DATA_SIZE);
	if(!xm_prescan_module(data, (uint32_t)length, p)) exit(2);
	ctx = xm_create_context(malloc(xm_size_for_context(p)), p, data,
	                        (uint32_t)length);
	xm_set_sample_rate(ctx, RATE);
	mix = xm_fastmix_create(malloc(xm_fastmix_size(ctx)), ctx, 256);
	a = xm_adaptive_create(malloc(xm_adaptive_size(ctx)), ctx, mix);
	recorded = 0;
}

static void run(uint32_t milliseconds) {
	int16_t buf[BLOCK * 2];
	for(uint32_t n = 0; n < milliseconds / 10; ++n) {
		xm_adaptive_generate(a, buf, BLOCK);
		for(uint32_t i = 0; i < BLOCK; ++i) record[recorded++] = buf[i * 2];
	}
}

/* Level of the tone of a channel in the 100 ms that end at a time. */
static float level(uint8_t channel, uint32_t at_ms) {
	const uint32_t n = RATE / 10;
	const int16_t* s = record + at_ms * (RATE / 1000) - n;
	/* A Hann window keeps the other tones out of the result. Their
	   frequencies are not exact, because libxm rounds the playback step. */
	double re = 0, im = 0, sum = 0;
	for(uint32_t i = 0; i < n; ++i) {
		const double w = 0.5 - 0.5 * cos(2 * M_PI * i / n);
		const double t = 2 * M_PI * tone[channel] * i / RATE;
		re += w * s[i] * cos(t);
		im += w * s[i] * sin(t);
		sum += w;
	}
	return (float)(sqrt(re * re + im * im) * 2 / sum);
}

static bool near(float value, float expected, float tolerance) {
	return fabsf(value - expected) <= tolerance * expected;
}

/* ----- Sections. The second module has 1 channel and 6 patterns of 16 rows
   (1.92 s). Pattern n plays tone n, started on rows 0 and 8. ----- */

#define KEEP XM_SECTION_KEEP
static const xm_adaptive_section_t table[] = {
	/* 0: an introduction, played once, followed by section 1 */
	{ .first = 0, .last = 0, .next = 1, .global_volume = KEEP },
	/* 1: patterns 1 and 2, looping */
	{ .first = 1, .last = 2, .next = 1, .global_volume = KEEP },
	/* 2: patterns 3 and 4 at twice the speed (3 ticks per row) */
	{ .first = 3, .last = 4, .next = 2, .tempo = 3, .global_volume = KEEP },
	/* 3: pattern 5 at half volume, counted in beats of 3 rows */
	{ .first = 5, .last = 5, .next = 3, .global_volume = 32,
	  .rows_per_beat = 3, .beats_per_bar = 2 },
};

static bool only(uint8_t t, uint32_t at_ms, const float* full) {
	for(uint8_t i = 0; i < 6; ++i) {
		const float l = level(i, at_ms);
		if(i == t ? !near(l, full[i], 0.03f) : l > full[i] * 0.01f) {
			printf("        at %u ms tone %u has level %.0f of %.0f\n",
			       at_ms, i, l, full[i]);
			return false;
		}
	}
	return true;
}

static void make_sections(void) {
	make();
	xm_adaptive_set_sections(a, table, 4);
}

static void sections(const char* path) {
	FILE* f = fopen(path, "rb");
	if(!f) exit(2);
	fseek(f, 0, SEEK_END);
	length = ftell(f);
	rewind(f);
	char* d = malloc((size_t)length);
	if(fread(d, 1, (size_t)length, f) != (size_t)length) exit(2);
	fclose(f);
	data = d;

	/* The song's own order */
	make_sections();
	run(11500);
	float full[6], half[6];
	for(uint8_t i = 0; i < 6; ++i) {
		full[i] = level(i, 1920 * i + 900);
		half[i] = full[i] / 2;
	}
	bool ok = true;
	for(uint8_t i = 0; i < 6; ++i) ok = ok && full[i] > 1000 && only(i, 1920 * i + 900, full);
	check(ok && xm_adaptive_get_section(a) == -1,
	      "before a section is requested the song plays in its own order");
	check(!xm_adaptive_set_section(a, 4, XM_SYNC_NOW, 0), "a section that does not exist is refused");

	/* A section loops */
	make_sections();
	xm_set_max_loop_count(ctx, 1);
	xm_adaptive_set_sections(a, table, 4);
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(12000);
	check(only(1, 900, full) && only(2, 2800, full) && only(1, 4700, full)
	      && only(2, 6600, full) && only(1, 8500, full) && only(2, 10400, full)
	      && xm_adaptive_get_section(a) == 1,
	      "a section requested before playing starts the song, and loops");

	/* A section that names another one */
	make_sections();
	xm_adaptive_set_section(a, 0, XM_SYNC_PATTERN, 0);
	run(1000);
	const bool in_intro = xm_adaptive_get_section(a) == 0;
	run(7000);
	check(in_intro && only(0, 900, full) && only(1, 2800, full) && only(2, 4700, full)
	      && only(1, 6600, full) && xm_adaptive_get_section(a) == 1,
	      "a section played once continues with the section it names");

	/* At the end of the pattern, with a tempo: rows of 60 ms from 1920 */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 2, XM_SYNC_PATTERN, 0);
	run(1000);
	const bool waiting = xm_adaptive_get_section(a) == 1;
	run(4000);
	check(waiting && only(1, 1900, full) && only(3, 2350, full) && only(3, 2850, full)
	      && only(4, 3350, full) && only(3, 4300, full) && only(4, 5250, full),
	      "next pattern: the jump is at the pattern's end; the section's tempo is set");

	/* At the next bar: with 8 rows per bar, row 8 at 960 ms */
	make_sections();
	xm_adaptive_set_meter(a, 4, 2);
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 3, XM_SYNC_BAR, 0);
	run(4000);
	check(only(1, 950, full) && only(5, 1300, half) && only(5, 3500, half),
	      "next bar: the jump is at row 8; the section's volume is set; it loops");

	/* The section's own metre: beats of 3 rows. Pattern 5 starts again
	   at 2880 ms. A request in its row 13 (4500 ms) takes effect at row
	   15 (4680 ms); with beats of 4 rows it would be 4800 ms. */
	xm_adaptive_set_channels(a, 1, 0, 0, XM_SYNC_BEAT);
	run(1000);
	check(only(5, 4680, half) && level(5, 4800) < half[5] * 0.02f,
	      "a section's own metre is used for sync points");

	/* At once */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 3, XM_SYNC_NOW, 0);
	run(1000);
	check(only(1, 500, full) && only(5, 650, half) && xm_adaptive_get_section(a) == 3,
	      "now: the new section sounds within 50 ms");

	/* Keeping the row: a request in row 4 with "next row" jumps at row 5
	   (600 ms) to row 5 of pattern 5, whose next note is on row 8
	   (960 ms). Until then the old note continues. */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 3, XM_SYNC_ROW, XM_SECTION_KEEP_ROW);
	run(2500);
	check(only(1, 950, half) && only(5, 1100, half) && only(5, 1900, half)
	      && only(5, 2100, half),
	      "keep row: the new section starts at the row the song is at");

	/* The same with the notes faded out */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 3, XM_SYNC_ROW,
	                        XM_SECTION_KEEP_ROW | XM_SECTION_FADE_NOTES);
	run(1500);
	check(only(1, 600, full) && only(6, 800, full) && only(6, 950, full)
	      && only(5, 1100, half),
	      "fade notes: the old section's notes are silent after the jump");

	/* A newer request replaces one that is waiting */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 2, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_section(a, 3, XM_SYNC_PATTERN, 0);
	run(2000);
	check(only(5, 2800, half), "a newer request replaces the one that was waiting");

	/* Layers that wait for the next pattern change at a jump */
	make_sections();
	xm_adaptive_set_section(a, 1, XM_SYNC_PATTERN, 0);
	run(500);
	xm_adaptive_set_channels(a, 1, 128, 0, XM_SYNC_PATTERN);
	xm_adaptive_set_section(a, 2, XM_SYNC_BEAT, 0); /* row 8: 960 ms */
	run(1000);
	check(only(1, 950, full) && only(3, 1150, half),
	      "a channel change that waits for the next pattern is applied at a jump");
}

int main(int argc, char** argv) {
	if(argc < 2) return 2;
	FILE* f = fopen(argv[1], "rb");
	if(!f) return 2;
	fseek(f, 0, SEEK_END);
	length = ftell(f);
	rewind(f);
	char* d = malloc((size_t)length);
	if(fread(d, 1, (size_t)length, f) != (size_t)length) return 2;
	fclose(f);
	data = d;
	record = malloc(sizeof(int16_t) * RATE * 40);

	/* ----- No requests: the output is the mixer's, unchanged ----- */
	/* Both outputs come from one loaded context: libxm's loader adds
	   random dither when it converts samples to 8 bits, so two loads of
	   the same file differ slightly. */
	make();
	int16_t* plain = malloc(sizeof(int16_t) * RATE * 2);
	{
		int16_t buf[BLOCK * 2];
		xm_fastmix_set_row_hook(mix, NULL, NULL);
		for(uint32_t n = 0; n < 200; ++n) {
			xm_fastmix_generate(mix, buf, BLOCK);
			for(uint32_t i = 0; i < BLOCK; ++i) plain[n * BLOCK + i] = buf[i * 2];
		}
		xm_reset_context(ctx);
		xm_set_sample_rate(ctx, RATE);
		mix = xm_fastmix_create(mix, ctx, 256);
		a = xm_adaptive_create(a, ctx, mix);
	}
	run(2000);
	check(!memcmp(plain, record, sizeof(int16_t) * RATE * 2),
	      "without requests the output equals the mixer's own");
	float full[4];
	for(uint8_t c = 0; c < 4; ++c) full[c] = level(c, 1000);
	check(full[0] > 1000 && full[1] > 1000 && full[2] > 1000 && full[3] > 1000,
	      "all four channels sound");

	/* ----- At once ----- */
	make();
	run(1000);
	check(xm_adaptive_set_channels(a, 0b0110, 0, 0, XM_SYNC_NOW), "a request is accepted");
	run(200);
	check(near(level(0, 1200), full[0], 0.02f) && near(level(3, 1200), full[3], 0.02f)
	      && level(1, 1200) < full[1] * 0.01f && level(2, 1200) < full[2] * 0.01f,
	      "channels 2 and 3 are silent within 100 ms, 1 and 4 unchanged");
	check(xm_adaptive_get_channel_volume(a, 1) == 0
	      && xm_adaptive_get_channel_volume(a, 0) == 256, "the volumes can be read");
	int32_t step = 0;
	for(uint32_t i = 990 * 48; i < 1100 * 48; ++i) {
		if(abs(record[i] - record[i - 1]) > step) step = abs(record[i] - record[i - 1]);
	}
	int32_t usual = 0;
	for(uint32_t i = 500 * 48; i < 900 * 48; ++i) {
		if(abs(record[i] - record[i - 1]) > usual) usual = abs(record[i] - record[i - 1]);
	}
	check(step <= usual, "switching off makes no click");
	xm_adaptive_set_channels(a, 0b0010, 256, 0, XM_SYNC_NOW);
	run(300);
	check(near(level(1, 1500), full[1], 0.02f) && level(2, 1500) < full[2] * 0.01f,
	      "a channel that was silent sounds again when switched on");
	xm_adaptive_set_channels(a, 0b1000, 128, 0, XM_SYNC_NOW);
	run(300);
	check(near(level(3, 1800), full[3] / 2, 0.02f), "volume 128 halves a channel");

	/* A change before the first audio is never heard */
	make();
	xm_adaptive_set_channels(a, 0b0001, 0, 0, XM_SYNC_NOW);
	run(300);
	check(level(0, 100) < full[0] * 0.01f && level(0, 300) < full[0] * 0.01f
	      && near(level(1, 300), full[1], 0.02f),
	      "a channel switched off before playing is silent from the start");

	/* ----- Fade ----- */
	make();
	run(1000);
	xm_adaptive_set_channels(a, 0b0001, 0, 2000, XM_SYNC_NOW);
	run(2500);
	/* level() measures the 100 ms before a time, so its centre is 50 ms
	   earlier */
	check(near(level(0, 1550), full[0] * 0.75f, 0.04f)
	      && near(level(0, 2050), full[0] * 0.50f, 0.04f)
	      && near(level(0, 2550), full[0] * 0.25f, 0.06f),
	      "a 2 s fade out is a straight line: 75%, 50%, 25%");
	check(level(0, 3200) < full[0] * 0.01f && near(level(1, 3200), full[1], 0.02f),
	      "and ends silent, with the other channels unchanged");
	xm_adaptive_set_channels(a, 0b0001, 256, 1000, XM_SYNC_NOW);
	run(500);
	xm_adaptive_set_channels(a, 0b0001, 0, 1000, XM_SYNC_NOW);
	run(600);
	check(near(level(0, 4000), full[0] * 0.5f, 0.12f)
	      && near(level(0, 4550), full[0] * 0.25f, 0.15f),
	      "a fade can be reversed half way, from the volume reached");

	/* ----- Sync points. Rows start every 120 ms; row 0 at 0 ms ----- */
	make();
	run(1000); /* in row 8 */
	xm_adaptive_set_channels(a, 0b0001, 0, 0, XM_SYNC_ROW);     /* row 9: 1080 ms */
	xm_adaptive_set_channels(a, 0b0010, 0, 0, XM_SYNC_BEAT);    /* row 12: 1440 ms */
	xm_adaptive_set_channels(a, 0b0100, 0, 0, XM_SYNC_BAR);     /* row 16: 1920 ms */
	xm_adaptive_set_channels(a, 0b1000, 0, 0, XM_SYNC_PATTERN); /* 7680 ms */
	run(7000);
	check(near(level(0, 1080), full[0], 0.02f) && level(0, 1200) < full[0] * 0.01f,
	      "next row: the change happens at the start of row 9");
	check(near(level(1, 1440), full[1], 0.02f) && level(1, 1560) < full[1] * 0.01f,
	      "next beat: at the start of row 12");
	check(near(level(2, 1920), full[2], 0.02f) && level(2, 2040) < full[2] * 0.01f,
	      "next bar: at the start of row 16");
	check(near(level(3, 7680), full[3], 0.02f) && level(3, 7800) < full[3] * 0.01f,
	      "next pattern: at the start of the next pattern");

	/* Another metre: 3 rows per beat, 3 beats per bar */
	make();
	xm_adaptive_set_meter(a, 3, 3);
	run(1000); /* in row 8 */
	xm_adaptive_set_channels(a, 0b0001, 0, 0, XM_SYNC_BEAT); /* row 9: 1080 ms */
	run(200);
	xm_adaptive_set_channels(a, 0b0010, 0, 0, XM_SYNC_BAR);  /* row 18: 2160 ms */
	run(1300);
	check(near(level(0, 1080), full[0], 0.02f) && level(0, 1200) < full[0] * 0.01f
	      && near(level(1, 2160), full[1], 0.02f) && level(1, 2280) < full[1] * 0.01f,
	      "with 3 rows per beat and 3 beats per bar: beat at row 9, bar at row 18");

	/* A fade that starts at a sync point */
	make();
	run(1000);
	xm_adaptive_set_channels(a, 0b0001, 0, 1000, XM_SYNC_BAR); /* 1920 to 2920 ms */
	run(2500);
	check(near(level(0, 1920), full[0], 0.02f)
	      && near(level(0, 2470), full[0] * 0.5f, 0.05f)
	      && level(0, 3100) < full[0] * 0.01f,
	      "a fade can start at a sync point");

	/* A newer request replaces one that is waiting */
	make();
	run(1000);
	xm_adaptive_set_channels(a, 0b0011, 0, 0, XM_SYNC_PATTERN);
	run(100);
	xm_adaptive_set_channels(a, 0b0001, 256, 0, XM_SYNC_NOW);
	run(7000);
	check(near(level(0, 7900), full[0], 0.02f) && level(1, 7900) < full[1] * 0.01f,
	      "a newer request for a channel replaces the one that was waiting");

	/* The queue */
	make();
	uint32_t accepted = 0;
	for(uint32_t i = 0; i < 40; ++i) {
		accepted += xm_adaptive_set_channels(a, 1, 256, 0, XM_SYNC_NOW);
	}
	check(accepted == XM_ADAPTIVE_QUEUE_LENGTH - 1, "a full queue refuses requests");
	run(10);
	check(xm_adaptive_set_channels(a, 1, 256, 0, XM_SYNC_NOW), "and accepts them again after audio was generated");
	xm_adaptive_set_channels(a, 0xFFFFFFF0u, 0, 0, XM_SYNC_NOW);
	run(200);
	check(near(level(0, 200), full[0], 0.02f), "bits of channels that do not exist are ignored");

	printf("        RAM: mixer %u bytes, controller %u bytes, for 4 channels\n",
	       xm_fastmix_size(ctx), xm_adaptive_size(ctx));
	if(argc > 2) sections(argv[2]);
	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
