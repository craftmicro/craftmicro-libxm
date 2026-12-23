/* Compares xm_fastmix_generate() with libxm's xm_generate_samples() on one
 * module. Both are run without ramping, so the only expected differences are
 * rounding (integer against float arithmetic).
 *
 * The reference runs in a child process. libxm keeps the state of its random
 * waveform in one static variable shared by all contexts, so two contexts in
 * one process would not get the same random numbers.
 *
 * Usage: compare <module file> [seconds, default 120]
 * Exit status 0 if the largest difference is within the tolerance. */

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <unistd.h>
#include <xm.h>
#include "../xm_fastmix.h"

#define RATE 48000
#define BLOCK 441 /* Deliberately not a divisor of the tick length */

static xm_context_t* load(const char* data, uint32_t len) {
	xm_prescan_data_t* p = malloc(XM_PRESCAN_DATA_SIZE);
	if(!xm_prescan_module(data, len, p)) return NULL;
	xm_context_t* ctx = xm_create_context(malloc(xm_size_for_context(p)),
	                                      p, data, len);
	free(p);
	xm_set_sample_rate(ctx, RATE);
	return ctx;
}

int main(int argc, char** argv) {
	if(argc < 2) {
		fprintf(stderr, "usage: %s <module> [seconds]\n", argv[0]);
		return 2;
	}
	const int seconds = argc > 2 ? atoi(argv[2]) : 120;

	FILE* f = fopen(argv[1], "rb");
	if(!f) { perror(argv[1]); return 2; }
	fseek(f, 0, SEEK_END);
	const long len = ftell(f);
	rewind(f);
	char* data = malloc((size_t)len);
	if(fread(data, 1, (size_t)len, f) != (size_t)len) return 2;
	fclose(f);

	static float a[BLOCK * 2];
	static int16_t b[BLOCK * 2];

	int fd[2];
	if(pipe(fd)) { perror("pipe"); return 2; }
	const pid_t child = fork();
	if(child == 0) {
		close(fd[0]);
		xm_context_t* ref = load(data, (uint32_t)len);
		if(!ref) _exit(2);
		for(long done = 0; done < (long)seconds * RATE; done += BLOCK) {
			xm_generate_samples(ref, a, BLOCK);
			if(write(fd[1], a, sizeof(a)) != (ssize_t)sizeof(a)) _exit(2);
		}
		_exit(0);
	}
	close(fd[1]);

	xm_context_t* ctx = load(data, (uint32_t)len);
	if(!ctx) { printf("%-40s could not load\n", argv[1]); return 2; }
	xm_fastmix_t* mix = xm_fastmix_create(malloc(xm_fastmix_size(ctx)),
	                                      ctx, 0);

	double max_diff = 0, sum_sq = 0, peak = 0;
	long count = 0, first_bad = -1;
	const int tolerance = 2 + xm_get_number_of_channels(ctx);

	for(long done = 0; done < (long)seconds * RATE; done += BLOCK) {
		for(size_t got = 0; got < sizeof(a); ) {
			const ssize_t r = read(fd[0], (char*)a + got, sizeof(a) - got);
			if(r <= 0) { fprintf(stderr, "reference stopped\n"); return 2; }
			got += (size_t)r;
		}
		xm_fastmix_generate(mix, b, BLOCK);
		for(int i = 0; i < BLOCK * 2; i++) {
			double want = (double)a[i] * 32768.0;
			if(want > 32767) want = 32767;
			if(want < -32768) want = -32768;
			const double d = fabs(want - b[i]);
			if(d > max_diff) max_diff = d;
			if(d > tolerance && first_bad < 0) first_bad = done + i / 2;
			if(fabs(want) > peak) peak = fabs(want);
			sum_sq += d * d;
			count++;
		}
	}

	printf("%-40s ch=%2d peak=%6.0f max_diff=%7.2f rms_diff=%5.3f %s",
	       argv[1], xm_get_number_of_channels(ctx), peak, max_diff,
	       sqrt(sum_sq / (double)count),
	       max_diff <= tolerance ? "ok" : "DIFFERENT");
	if(first_bad >= 0) printf(" (first at frame %ld)", first_bad);
	printf("\n");
	return max_diff <= tolerance ? 0 : 1;
}
