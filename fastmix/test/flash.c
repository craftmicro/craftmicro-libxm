/* Test for xm_flash. Plays a module with xm_fastmix and prints a hash of the
   output. Mode "ram" loads the module normally. Mode "flash" makes a flash
   image, puts it in memory that the processor refuses to write to, frees the
   normally loaded module, and plays from the image. run_flash.sh compares
   the hashes of the two modes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <xm.h>
#include <xm_fastmix.h>
#include <xm_flash.h>
#include <half_rate.h>

#define RATE 48000
#define BLOCK 441

int main(int argc, char** argv) {
	if(argc < 4) return 2;
	bool flash = !strcmp(argv[1], "flash");
	uint32_t seconds = (uint32_t)atoi(argv[3]);

	FILE* f = fopen(argv[2], "rb");
	if(!f) return 2;
	fseek(f, 0, SEEK_END);
	long length = ftell(f);
	rewind(f);
	char* data = malloc((size_t)length);
	if(fread(data, 1, (size_t)length, f) != (size_t)length) return 2;
	fclose(f);

	xm_prescan_data_t* p = malloc(XM_PRESCAN_DATA_SIZE);
	if(!xm_prescan_module(data, (uint32_t)length, p)) return 2;
	uint32_t ram = xm_size_for_context(p);
	char* pool = malloc(ram);
	xm_context_t* ctx = xm_create_context(pool, p, data, (uint32_t)length);
	uint32_t image_size = 0;
	/* Optional 4th argument: convert samples to half rate first, in both
	   modes (off, adaptive or full). */
	if(argc > 4 && strcmp(argv[4], "off")) {
		xm_half_rate(ctx, !strcmp(argv[4], "full") ? XM_HALF_RATE_FULL
		             : XM_HALF_RATE_ADAPTIVE, -30, NULL);
	}

	if(flash) {
		uint32_t size = xm_flash_image_size(ctx);
		size_t mapped = (size + 16383) & ~(size_t)16383;
		char* image = mmap(NULL, mapped, PROT_READ | PROT_WRITE,
		                   MAP_PRIVATE | MAP_ANON, -1, 0);
		if(image == MAP_FAILED) return 2;
		xm_flash_write(ctx, image);
		/* Any write to the image from here on stops the program. */
		if(mprotect(image, mapped, PROT_READ)) return 2;
		/* Overwrite and free the normal context, so that the test fails
		   if anything still reads it. */
		memset(pool, 0x55, ram);
		free(pool);
		memset(data, 0x55, (size_t)length);
		free(data);
		if(!xm_flash_check(image, size)) { printf("check failed"); return 1; }
		if(xm_flash_check(image, size - 1)) { printf("short image accepted"); return 1; }
		ram = xm_flash_size(image);
		image_size = size;
		ctx = xm_flash_create(malloc(ram), image);
	}

	xm_set_sample_rate(ctx, RATE);
	xm_fastmix_t* mix = xm_fastmix_create(malloc(xm_fastmix_size(ctx)), ctx, 256);
	int16_t buf[BLOCK * 2];
	uint64_t h = 14695981039346656037ULL;
	for(uint32_t n = 0; n < seconds * RATE / BLOCK; ++n) {
		xm_fastmix_generate(mix, buf, BLOCK);
		for(uint32_t i = 0; i < sizeof(buf); ++i) {
			h = (h ^ ((uint8_t*)buf)[i]) * 1099511628211ULL;
		}
	}
	/* Exercise the functions that write to instruments and samples. */
	xm_mute_instrument(ctx, 1, true);
	xm_reset_context(ctx);
	printf("%016llx RAM %u image %u\n", (unsigned long long)h, ram, image_size);
	return 0;
}
