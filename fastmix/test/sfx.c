/* Test for xm_sfx. Its argument is the module that run_sfx.sh makes with
   sfx_build.py from WAV files it generates:
     0 beep       440 Hz sine, 1 s, at 22050 Hz
     1 coin       0.3 s
     2 explosion  noise, 1.5 s
     3 hum        looped
     4 jingle     a pattern of 7 rows
   The module is put in a write-protected flash image, as in flash.c.
   An optional second argument is a file that receives the audio of the last
   check as 16-bit stereo at 48000 Hz, without a header. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <xm.h>
#include <xm_fastmix.h>
#include <xm_flash.h>
#include <xm_sfx.h>

#define RATE 48000
#define BLOCK 480 /* 10 ms */

enum { BEEP, COIN, EXPLOSION, HUM, JINGLE };

static const char* image;
static int failures;
static int16_t buf[BLOCK * 2];
static int16_t* record; /* Left channel of everything run() produced */
static uint32_t recorded;

static void check(bool ok, const char* what) {
	printf("%s: %s\n", ok ? "ok    " : "FAILED", what);
	if(!ok) failures++;
}

static xm_sfx_t* make(uint8_t slots) {
	recorded = 0;
	return xm_sfx_create(aligned_alloc(8, xm_sfx_size(image, slots)), image,
	                     slots, RATE, 256);
}

/* Mix for a time, into silence. */
static void run(xm_sfx_t* sfx, uint32_t milliseconds) {
	for(uint32_t n = 0; n < milliseconds / 10; ++n) {
		memset(buf, 0, sizeof(buf));
		xm_sfx_mix(sfx, buf, BLOCK);
		for(uint32_t i = 0; i < BLOCK; ++i) {
			record[recorded++] = buf[i * 2];
		}
	}
}

/* Frequency of the recorded audio between two times, from the number of
   times it rises through zero. */
static float frequency(uint32_t from_ms, uint32_t to_ms) {
	uint32_t count = 0;
	for(uint32_t i = from_ms * (RATE / 1000) + 1; i < to_ms * (RATE / 1000); ++i) {
		if(record[i - 1] < 0 && record[i] >= 0) count++;
	}
	return (float)count * 1000.f / (float)(to_ms - from_ms);
}

static int32_t peak(uint32_t from_ms, uint32_t to_ms) {
	int32_t p = 0;
	for(uint32_t i = from_ms * (RATE / 1000); i < to_ms * (RATE / 1000); ++i) {
		if(abs(record[i]) > p) p = abs(record[i]);
	}
	return p;
}

static bool near(float value, float expected, float tolerance) {
	return value > expected * (1.f - tolerance)
		&& value < expected * (1.f + tolerance);
}

int main(int argc, char** argv) {
	if(argc < 2) return 2;
	FILE* f = fopen(argv[1], "rb");
	if(!f) return 2;
	fseek(f, 0, SEEK_END);
	long length = ftell(f);
	rewind(f);
	char* data = malloc((size_t)length);
	if(fread(data, 1, (size_t)length, f) != (size_t)length) return 2;
	fclose(f);
	xm_prescan_data_t* p = malloc(XM_PRESCAN_DATA_SIZE);
	if(!xm_prescan_module(data, (uint32_t)length, p)) return 2;
	xm_context_t* ctx = xm_create_context(malloc(xm_size_for_context(p)), p,
	                                      data, (uint32_t)length);
	uint32_t size = xm_flash_image_size(ctx);
	size_t mapped = (size + 16383) & ~(size_t)16383;
	char* writable = mmap(NULL, mapped, PROT_READ | PROT_WRITE,
	                      MAP_PRIVATE | MAP_ANON, -1, 0);
	if(writable == MAP_FAILED) return 2;
	xm_flash_write(ctx, writable);
	if(mprotect(writable, mapped, PROT_READ)) return 2;
	image = writable;
	if(!xm_flash_check(image, size)) return 2;
	record = malloc(sizeof(int16_t) * RATE * 60);

	/* ----- One effect, its pitch, its length and its end ----- */
	xm_sfx_t* sfx = make(4);
	check(xm_sfx_count(sfx) == 5, "the image has 5 effects");
	printf("        RAM: %u bytes for 4 slots, %u for 8\n",
	       xm_sfx_size(image, 4), xm_sfx_size(image, 8));
	run(sfx, 100);
	check(peak(0, 100) == 0 && xm_sfx_active(sfx) == 0,
	      "silent when nothing was played");
	recorded = 0;
	uint32_t id = xm_sfx_play(sfx, BEEP, 0);
	check(id != 0 && xm_sfx_is_playing(sfx, id), "play returns an id");
	run(sfx, 900);
	check(near(frequency(100, 900), 440, 0.01f),
	      "a WAV file plays at its recorded pitch (440 Hz)");
	check(xm_sfx_is_playing(sfx, id) && xm_sfx_active(sfx) == 1,
	      "still playing after 0.9 s of a 1 s sample");
	const int32_t full = peak(100, 900);
	run(sfx, 300);
	check(!xm_sfx_is_playing(sfx, id) && xm_sfx_active(sfx) == 0,
	      "ended after the sample's end, though its pattern has one row");
	check(peak(1050, 1200) == 0, "silent after the end");

	/* ----- Volume, pan and pitch per play ----- */
	sfx = make(4);
	xm_sfx_play_ex(sfx, BEEP, 0, 128, 0, 1200);
	run(sfx, 400);
	check(near(frequency(100, 400), 880, 0.01f), "pitch +1200 doubles the frequency");
	check(near((float)peak(100, 400), (float)full / 2, 0.03f), "volume 128 halves the level");
	run(sfx, 200);
	check(xm_sfx_active(sfx) == 0, "at double pitch the effect lasts half as long");
	sfx = make(4);
	xm_sfx_play_ex(sfx, BEEP, 0, 256, 127, 0);
	run(sfx, 200);
	int32_t right = 0;
	for(uint32_t i = 0; i < BLOCK; ++i) if(abs(buf[i * 2 + 1]) > right) right = abs(buf[i * 2 + 1]);
	check(peak(100, 200) == 0 && near((float)right, (float)full, 0.03f),
	      "pan 127 plays on the right only");
	xm_sfx_set_volume(sfx, 64);
	run(sfx, 200);
	right = 0;
	for(uint32_t i = 0; i < BLOCK; ++i) if(abs(buf[i * 2 + 1]) > right) right = abs(buf[i * 2 + 1]);
	check(near((float)right, (float)full / 4, 0.03f),
	      "the volume of all effects changes a playing effect");

	/* ----- Mixing adds to what the buffer holds ----- */
	sfx = make(1);
	for(uint32_t i = 0; i < BLOCK * 2; ++i) buf[i] = 1000;
	xm_sfx_mix(sfx, buf, BLOCK);
	check(buf[0] == 1000 && buf[BLOCK * 2 - 1] == 1000, "an idle player leaves the buffer unchanged");
	xm_sfx_play(sfx, EXPLOSION, 0);
	bool clipped_ok = true, changed = false;
	for(uint32_t n = 0; n < 20; ++n) {
		for(uint32_t i = 0; i < BLOCK * 2; ++i) buf[i] = 32000;
		xm_sfx_mix(sfx, buf, BLOCK);
		for(uint32_t i = 0; i < BLOCK * 2; ++i) {
			if(buf[i] != 32000) changed = true;
			if(buf[i] < 20000) clipped_ok = false; /* wrapped around */
		}
	}
	check(changed && clipped_ok, "effects are added to the buffer, with clipping");

	/* ----- Slots: the oldest effect is cut ----- */
	sfx = make(2);
	uint32_t a = xm_sfx_play(sfx, EXPLOSION, 0);
	run(sfx, 50);
	uint32_t b = xm_sfx_play(sfx, BEEP, 0);
	run(sfx, 50);
	uint32_t c = xm_sfx_play(sfx, COIN, 0);
	run(sfx, 50);
	check(!xm_sfx_is_playing(sfx, a) && xm_sfx_is_playing(sfx, b)
	      && xm_sfx_is_playing(sfx, c) && xm_sfx_active(sfx) == 2,
	      "with 2 slots, a third effect cuts the oldest");

	/* ----- Priority ----- */
	sfx = make(2);
	a = xm_sfx_play(sfx, EXPLOSION, XM_SFX_PRIORITY);
	run(sfx, 50);
	b = xm_sfx_play(sfx, BEEP, 0);
	run(sfx, 50);
	c = xm_sfx_play(sfx, COIN, 0);
	run(sfx, 50);
	check(xm_sfx_is_playing(sfx, a) && !xm_sfx_is_playing(sfx, b)
	      && xm_sfx_is_playing(sfx, c),
	      "a priority effect is not cut while another slot has no priority");
	b = xm_sfx_play(sfx, BEEP, XM_SFX_PRIORITY);
	run(sfx, 50);
	c = xm_sfx_play(sfx, COIN, 0);
	run(sfx, 50);
	check(xm_sfx_is_playing(sfx, a) && xm_sfx_is_playing(sfx, b)
	      && !xm_sfx_is_playing(sfx, c),
	      "when every slot has priority, an effect without it is not played");
	c = xm_sfx_play(sfx, COIN, XM_SFX_PRIORITY);
	run(sfx, 50);
	check(!xm_sfx_is_playing(sfx, a) && xm_sfx_is_playing(sfx, b)
	      && xm_sfx_is_playing(sfx, c),
	      "when every slot has priority, a priority effect cuts the oldest");

	/* ----- Single ----- */
	sfx = make(4);
	for(uint32_t i = 0; i < 6; ++i) {
		id = xm_sfx_play(sfx, COIN, XM_SFX_SINGLE);
		run(sfx, 60);
	}
	check(xm_sfx_active(sfx) == 1 && xm_sfx_is_playing(sfx, id),
	      "an effect played 6 times with XM_SFX_SINGLE uses one slot");
	for(uint32_t i = 0; i < 6; ++i) {
		xm_sfx_play(sfx, COIN, 0);
		run(sfx, 20);
	}
	check(xm_sfx_active(sfx) == 4, "without it, it uses every slot");
	/* Many requests between two mixes: the queue fills and play returns 0 */
	uint32_t accepted = 0;
	for(uint32_t i = 0; i < 40; ++i) accepted += xm_sfx_play(sfx, COIN, 0) != 0;
	check(accepted == XM_SFX_QUEUE_LENGTH - 1, "a full queue refuses requests");
	run(sfx, 20);
	check(xm_sfx_play(sfx, COIN, 0) != 0, "and accepts them again after a mix");
	check(xm_sfx_play(sfx, 5, 0) == 0, "an effect number that does not exist is refused");

	/* ----- A looped effect, and stopping ----- */
	sfx = make(2);
	id = xm_sfx_play(sfx, HUM, 0);
	run(sfx, 5000);
	check(xm_sfx_is_playing(sfx, id) && peak(4900, 5000) > 1000,
	      "a looped effect still sounds after 5 s");
	check(near(frequency(1000, 5000), 110, 0.01f), "its loop has no gap (110 Hz)");
	xm_sfx_stop(sfx, id);
	run(sfx, 30);
	check(!xm_sfx_is_playing(sfx, id) && xm_sfx_active(sfx) == 0,
	      "stop ends it within the ramp length");
	xm_sfx_play(sfx, HUM, 0);
	xm_sfx_play(sfx, EXPLOSION, XM_SFX_PRIORITY);
	run(sfx, 100);
	xm_sfx_stop_all(sfx);
	run(sfx, 30);
	check(xm_sfx_active(sfx) == 0, "stop all ends every effect");
	/* A cut must not make a step in the output: the largest change between
	   two frames around the stop stays small. */
	sfx = make(1);
	id = xm_sfx_play(sfx, HUM, 0);
	run(sfx, 500);
	xm_sfx_stop(sfx, id);
	run(sfx, 100);
	int32_t step = 0;
	for(uint32_t i = 490 * 48; i < 600 * 48; ++i) {
		if(abs(record[i] - record[i - 1]) > step) step = abs(record[i] - record[i - 1]);
	}
	check(step < peak(100, 400) / 8, "a stopped effect fades without a click");

	/* ----- Changing an effect that is playing ----- */
	sfx = make(2);
	id = xm_sfx_play(sfx, HUM, 0);
	run(sfx, 500);
	xm_sfx_set_pitch(sfx, id, 1200);
	run(sfx, 500);
	xm_sfx_set_pitch(sfx, id, -1200);
	run(sfx, 500);
	check(near(frequency(100, 500), 110, 0.01f)
	      && near(frequency(520, 1000), 220, 0.01f)
	      && near(frequency(1020, 1500), 55, 0.02f),
	      "the pitch of a playing effect can be changed, both ways");
	const int32_t hum = peak(100, 500);
	xm_sfx_set_volume_pan(sfx, id, 64, 0);
	run(sfx, 500);
	check(near((float)peak(1700, 2000), (float)hum / 4, 0.03f),
	      "the volume of a playing effect can be changed");
	/* An effect played at volume 0 is not ended: it can be made audible */
	sfx = make(2);
	id = xm_sfx_play_ex(sfx, HUM, 0, 0, 0, 0);
	run(sfx, 500);
	check(xm_sfx_is_playing(sfx, id) && peak(0, 500) == 0,
	      "an effect played at volume 0 is silent and still playing");
	xm_sfx_set_volume_pan(sfx, id, 256, 0);
	run(sfx, 500);
	check(near((float)peak(700, 1000), (float)hum, 0.03f),
	      "and is heard when its volume is raised");
	id = xm_sfx_play_ex(sfx, BEEP, 0, 0, 0, 0);
	run(sfx, 1300);
	check(!xm_sfx_is_playing(sfx, id),
	      "an effect at volume 0 that does not loop ends when its sample ends");
	id = xm_sfx_play(sfx, HUM, 0);
	run(sfx, 100);
	xm_sfx_set_pitch(sfx, 12345, 100);
	xm_sfx_set_volume_pan(sfx, 12345, 0, 0);
	run(sfx, 100);
	check(xm_sfx_is_playing(sfx, id) && peak(recorded / 48 - 100, recorded / 48) > 0,
	      "a change for an id that is not playing does nothing");

	/* ----- A pattern with several rows ----- */
	sfx = make(2);
	id = xm_sfx_play(sfx, JINGLE, 0);
	run(sfx, 700);
	/* Rows are 120 ms. Notes C-4, E-4, G-4, C-5 on rows 0, 2, 4, 6 */
	check(near(frequency(20, 220), 523.25f, 0.02f)
	      && near(frequency(260, 460), 659.26f, 0.02f)
	      && near(frequency(500, 700), 783.99f, 0.02f),
	      "a pattern with several rows plays its notes in time");
	check(xm_sfx_is_playing(sfx, id), "and is still playing in its last row");
	run(sfx, 2000);
	check(!xm_sfx_is_playing(sfx, id), "and ends after its last note");
	/* The same effect twice, overlapping, in two slots */
	sfx = make(2);
	a = xm_sfx_play(sfx, JINGLE, 0);
	run(sfx, 300);
	b = xm_sfx_play(sfx, JINGLE, 0);
	run(sfx, 100);
	check(xm_sfx_is_playing(sfx, a) && xm_sfx_is_playing(sfx, b),
	      "two slots play the same pattern at different positions");

	if(argc > 2) {
		sfx = make(8);
		f = fopen(argv[2], "wb");
		const uint8_t order[] = { COIN, COIN, COIN, EXPLOSION, JINGLE, BEEP, HUM };
		for(uint32_t n = 0; n < 400; ++n) {
			if(n % 40 == 0 && n / 40 < sizeof(order)) {
				xm_sfx_play(sfx, order[n / 40], 0);
			}
			if(n == 380) xm_sfx_stop_all(sfx);
			memset(buf, 0, sizeof(buf));
			xm_sfx_mix(sfx, buf, BLOCK);
			fwrite(buf, 1, sizeof(buf), f);
		}
		fclose(f);
	}

	printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures != 0;
}
