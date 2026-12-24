/* Used by adaptive_build.py, on the computer only. It plays a module from
 * its start, through the pattern order from the first position to the last
 * (jumps backwards written in the music are not followed), and prints for
 * each position asked for the tempo, BPM and global volume that the song has
 * when that position starts. It also prints warnings about notes that depend
 * on what was played before the section they are in.
 *
 * Usage: xm_adaptive_scan <module> [<first>-<last> ...]
 * Output, one line per item:
 *     module <channels> <length of the pattern order>
 *     section <index> <tempo> <bpm> <global volume>     (0 0 255: not reached)
 *     warning <text>
 *
 * This program is free software. It comes without any warranty, to the
 * extent permitted by applicable law. You can redistribute it and/or
 * modify it under the terms of the Do What The Fuck You Want To Public
 * License, Version 2, as published by Sam Hocevar. See
 * http://sam.zoy.org/wtfpl/COPYING for more details. */

#include <stdio.h>
#include <stdlib.h>
#include <xm_internal.h>
#include <xm_fastmix.h>

#define MAX_SECTIONS 255

typedef struct { int first, last, tempo, bpm, volume; bool found; } section_t;
static section_t sections[MAX_SECTIONS];
static int num_sections;
static xm_context_t* ctx;
static bool ended;

static void on_row(void* user, uint8_t row, bool new_pattern) {
	(void)user; (void)row;
	if(!new_pattern) return;
	uint16_t position = ctx->current_table_index;
	if(POSITION_JUMP(ctx)) {
		if(ctx->jump_dest < ctx->current_table_index) {
			/* A jump backwards: continue with the next position */
			ctx->jump_dest = (uint8_t)(ctx->current_table_index + 1);
			ctx->jump_row = 0;
			if(ctx->current_table_index + 1 >= ctx->module.length) {
				ended = true;
				ctx->jump_dest = 0;
			}
		}
		position = ctx->jump_dest;
	} else if(PATTERN_BREAK(ctx)) {
		position++;
	}
	if(position >= ctx->module.length) ended = true;
	if(ended) return;
	for(int i = 0; i < num_sections; ++i) {
		section_t* s = sections + i;
		if(s->found || s->first != position) continue;
		s->found = true;
		s->tempo = CURRENT_TEMPO(ctx);
		s->bpm = CURRENT_BPM(ctx);
		s->volume = ctx->global_volume;
	}
}

/* A note with no instrument number plays the instrument that the channel
   used last. The first such note of a section depends on what was played
   before the section. */
static void check_instruments(int index) {
	const section_t* s = sections + index;
	const uint8_t channels = NUM_CHANNELS(&ctx->module);
	for(uint8_t c = 0; c < channels; ++c) {
		bool done = false;
		for(int p = s->first; p <= s->last && !done; ++p) {
			const uint8_t number = ctx->module.pattern_table[p];
			const xm_pattern_t* pat = ctx->patterns + number;
			for(uint16_t r = 0; r < pat->num_rows && !done; ++r) {
				const xm_pattern_slot_t* slot = ctx->pattern_slots
					+ (pat->rows_index + r) * channels + c;
				if(slot->instrument) { done = true; break; }
				if(slot->note == 0 || slot->note > MAX_NOTE) continue;
				/* A tone portamento only changes the pitch */
				if(slot->effect_type == 3 || slot->effect_type == 5) continue;
				printf("warning section %d: the note in pattern %u "
				       "(position %d), row %u, channel %u has no "
				       "instrument number, so its instrument depends "
				       "on what was played before the section\n",
				       index, number, p, r, c + 1);
				done = true;
			}
		}
	}
}

int main(int argc, char** argv) {
	if(argc < 2) return 1;
	FILE* f = fopen(argv[1], "rb");
	if(!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END);
	long length = ftell(f);
	rewind(f);
	char* data = malloc((size_t)length);
	if(fread(data, 1, (size_t)length, f) != (size_t)length) return 1;
	fclose(f);
	xm_prescan_data_t* p = malloc(XM_PRESCAN_DATA_SIZE);
	if(!xm_prescan_module(data, (uint32_t)length, p)) {
		fprintf(stderr, "%s: not a module libxm can load\n", argv[1]);
		return 1;
	}
	ctx = xm_create_context(malloc(xm_size_for_context(p)), p, data,
	                        (uint32_t)length);
	printf("module %u %u\n", NUM_CHANNELS(&ctx->module), ctx->module.length);

	for(int i = 2; i < argc && num_sections < MAX_SECTIONS; ++i) {
		section_t* s = sections + num_sections;
		if(sscanf(argv[i], "%d-%d", &s->first, &s->last) != 2) return 1;
		if(s->first < 0 || s->last < s->first
		   || s->last >= ctx->module.length) {
			fprintf(stderr, "positions %s are not in the song\n", argv[i]);
			return 1;
		}
		num_sections++;
	}

	/* Play at a low rate: only libxm's state matters. At most 4 hours of
	   music, in case the song never reaches its end. */
	xm_set_sample_rate(ctx, 8000);
	xm_set_max_loop_count(ctx, 0);
	xm_fastmix_t* mix = xm_fastmix_create(malloc(xm_fastmix_size(ctx)), ctx, 0);
	xm_fastmix_set_row_hook(mix, on_row, NULL);
	static int16_t buffer[2 * 4000];
	for(uint32_t n = 0; n < 4 * 3600 * 2 && !ended; ++n) {
		xm_fastmix_generate(mix, buffer, 4000);
	}

	for(int i = 0; i < num_sections; ++i) {
		const section_t* s = sections + i;
		if(s->found) {
			printf("section %d %d %d %d\n", i, s->tempo, s->bpm, s->volume);
		} else {
			printf("section %d 0 0 255\n", i);
			printf("warning section %d: position %d was not reached when "
			       "the song was played from its start, so the tempo "
			       "and volume of the section are not set when it "
			       "starts\n", i, s->first);
		}
		check_instruments(i);
	}
	return 0;
}
