/* Play a module from read-only memory. See xm_flash.h. */

#include <xm_internal.h>
#include "xm_flash.h"

#if XM_LIBXM_DELTA_SAMPLES
#error "xm_flash needs XM_LIBXM_DELTA_SAMPLES=0: sample data is read in place"
#endif

/* The player writes latest_trigger and muted into instruments, and
   latest_trigger into samples. Those arrays stay in RAM when the functions
   that write them are compiled in. */
#if HAS_INSTRUMENTS
#define INSTRUMENTS_IN_RAM (XM_TIMING_FUNCTIONS || XM_MUTING_FUNCTIONS)
#else
#define INSTRUMENTS_IN_RAM 0
#endif
#define SAMPLES_IN_RAM XM_TIMING_FUNCTIONS

#define IMAGE_VERSION 1

/* All offsets are in bytes from the start of the image. Every section starts
   on a multiple of 4 bytes. */
typedef struct {
	char magic[4]; /* "XMFI" */
	uint16_t version;
	uint16_t header_size;
	uint32_t image_size;
	uint32_t config; /* see config_hash() */
	uint16_t sizeof_module;
	uint16_t sizeof_instrument;
	uint16_t sizeof_sample;
	uint8_t sizeof_pattern;
	uint8_t sizeof_slot;
	uint8_t sizeof_point;
	uint8_t pad[3];
	uint32_t module;
	uint32_t patterns;
	uint32_t slots;
	uint32_t instruments;
	uint32_t samples;
	uint32_t samples_data;
} image_header_t;

#if HAS_INSTRUMENTS
#define SIZEOF_INSTRUMENT sizeof(xm_instrument_t)
#else
#define SIZEOF_INSTRUMENT 0
#endif

/* A number that changes when a compiler definition that affects the stored
   data changes. Struct sizes are checked separately. */
static uint32_t config_hash(void) {
	const uint64_t v[] = {
		XM_DISABLED_EFFECTS, XM_DISABLED_VOLUME_EFFECTS,
		XM_DISABLED_FEATURES, XM_PANNING_TYPE, XM_LOOPING_TYPE,
		XM_MICROSTEP_BITS, XM_TIMING_FUNCTIONS, XM_MUTING_FUNCTIONS,
		XM_STRINGS,
	};
	uint32_t h = 2166136261u;
	for(uint32_t i = 0; i < sizeof(v) / sizeof(v[0]); ++i) {
		for(uint32_t b = 0; b < 64; b += 8) {
			h = (h ^ (uint8_t)(v[i] >> b)) * 16777619u;
		}
	}
	return h;
}

static uint32_t align(uint32_t n, uint32_t to) {
	return (n + to - 1) & ~(to - 1);
}

/* The module struct ends with padding whose length depends on the pointer
   size, so its size on the computer and on the microcontroller can differ by
   that padding. Only the shared part is copied. */
static uint32_t module_copy_size(const image_header_t* h) {
	return h->sizeof_module < sizeof(xm_module_t)
		? h->sizeof_module : (uint32_t)sizeof(xm_module_t);
}

bool xm_flash_check(const void* image, uint32_t length) {
	const image_header_t* h = image;
	if(((uintptr_t)image & 3) || length < sizeof(image_header_t)) return false;
	if(__builtin_memcmp(h->magic, "XMFI", 4)) return false;
	if(h->version != IMAGE_VERSION
	   || h->header_size != sizeof(image_header_t)
	   || h->image_size > length
	   || h->config != config_hash()
	   || h->sizeof_instrument != SIZEOF_INSTRUMENT
	   || h->sizeof_sample != sizeof(xm_sample_t)
	   || h->sizeof_pattern != sizeof(xm_pattern_t)
	   || h->sizeof_slot != sizeof(xm_pattern_slot_t)
	   || h->sizeof_point != sizeof(xm_sample_point_t)) {
		return false;
	}
	uint32_t a = h->sizeof_module, b = sizeof(xm_module_t);
	if((a > b ? a - b : b - a) >= 8) return false;

	/* Every section must be inside the image. */
	xm_module_t m;
	if(h->module > h->image_size
	   || h->image_size - h->module < h->sizeof_module) {
		return false;
	}
	__builtin_memset(&m, 0, sizeof(m));
	__builtin_memcpy(&m, (const char*)image + h->module,
	                 module_copy_size(h));
	const uint64_t ends[] = {
		(uint64_t)h->patterns + sizeof(xm_pattern_t) * m.num_patterns,
		(uint64_t)h->slots + sizeof(xm_pattern_slot_t)
			* (uint64_t)m.num_rows * NUM_CHANNELS(&m),
		(uint64_t)h->instruments
			+ SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(&m),
		(uint64_t)h->samples + sizeof(xm_sample_t) * m.num_samples,
		(uint64_t)h->samples_data + sizeof(xm_sample_point_t)
			* (uint64_t)m.samples_data_length,
	};
	for(uint32_t i = 0; i < sizeof(ends) / sizeof(ends[0]); ++i) {
		if(ends[i] > h->image_size) return false;
	}
	return true;
}

/* Offsets of each part inside the RAM pool. */
typedef struct {
	uint32_t channels, instruments, samples, row_loop_count, total;
} ram_layout_t;

static ram_layout_t ram_layout(const xm_module_t* m) {
	ram_layout_t l;
	uint32_t n = align(sizeof(xm_context_t), 8);
	l.channels = n;
	n = align(n + sizeof(xm_channel_context_t) * NUM_CHANNELS(m), 8);
	l.instruments = n;
	#if INSTRUMENTS_IN_RAM
	n = align(n + SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(m), 8);
	#endif
	l.samples = n;
	#if SAMPLES_IN_RAM
	n = align(n + sizeof(xm_sample_t) * m->num_samples, 8);
	#endif
	l.row_loop_count = n;
	#if XM_LOOPING_TYPE == 2
	n = align(n + MAX_ROWS_PER_PATTERN * m->length, 8);
	#endif
	l.total = n;
	return l;
}

static void read_module(const void* image, xm_module_t* m) {
	const image_header_t* h = image;
	__builtin_memset(m, 0, sizeof(*m));
	__builtin_memcpy(m, (const char*)image + h->module, module_copy_size(h));
}

uint32_t xm_flash_size(const void* image) {
	xm_module_t m;
	read_module(image, &m);
	return ram_layout(&m).total;
}

xm_context_t* xm_flash_create(char* pool, const void* image) {
	const image_header_t* h = image;
	/* The context's pointers are not const, because xm_create_context()
	   fills the arrays. Playback only reads through them. */
	char* base = (char*)(uintptr_t)image;

	xm_module_t m;
	read_module(image, &m);
	ram_layout_t l = ram_layout(&m);
	__builtin_memset(pool, 0, l.total);

	xm_context_t* ctx = (xm_context_t*)pool;
	ctx->module = m;
	ctx->channels = (xm_channel_context_t*)(pool + l.channels);
	ctx->patterns = (xm_pattern_t*)(base + h->patterns);
	ctx->pattern_slots = (xm_pattern_slot_t*)(base + h->slots);
	ctx->samples_data = (xm_sample_point_t*)(base + h->samples_data);

	#if HAS_INSTRUMENTS
	#if INSTRUMENTS_IN_RAM
	ctx->instruments = (xm_instrument_t*)(pool + l.instruments);
	__builtin_memcpy(ctx->instruments, base + h->instruments,
	                 SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(&m));
	#else
	ctx->instruments = (xm_instrument_t*)(base + h->instruments);
	#endif
	#endif

	#if SAMPLES_IN_RAM
	ctx->samples = (xm_sample_t*)(pool + l.samples);
	__builtin_memcpy(ctx->samples, base + h->samples,
	                 sizeof(xm_sample_t) * m.num_samples);
	#else
	ctx->samples = (xm_sample_t*)(base + h->samples);
	#endif

	#if XM_LOOPING_TYPE == 2
	ctx->row_loop_count = (uint8_t*)(pool + l.row_loop_count);
	#endif

	xm_reset_context(ctx);
	return ctx;
}

static image_header_t image_layout(const xm_context_t* ctx) {
	const xm_module_t* m = &ctx->module;
	image_header_t h;
	__builtin_memset(&h, 0, sizeof(h));
	__builtin_memcpy(h.magic, "XMFI", 4);
	h.version = IMAGE_VERSION;
	h.header_size = sizeof(image_header_t);
	h.config = config_hash();
	h.sizeof_module = sizeof(xm_module_t);
	h.sizeof_instrument = SIZEOF_INSTRUMENT;
	h.sizeof_sample = sizeof(xm_sample_t);
	h.sizeof_pattern = sizeof(xm_pattern_t);
	h.sizeof_slot = sizeof(xm_pattern_slot_t);
	h.sizeof_point = sizeof(xm_sample_point_t);

	uint32_t n = align(sizeof(image_header_t), 4);
	h.module = n;
	n = align(n + sizeof(xm_module_t), 4);
	h.patterns = n;
	n = align(n + sizeof(xm_pattern_t) * m->num_patterns, 4);
	h.instruments = n;
	n = align(n + SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(m), 4);
	h.samples = n;
	n = align(n + sizeof(xm_sample_t) * m->num_samples, 4);
	h.slots = n;
	n = align(n + sizeof(xm_pattern_slot_t) * m->num_rows
	          * NUM_CHANNELS(m), 4);
	h.samples_data = n;
	n = align(n + sizeof(xm_sample_point_t) * m->samples_data_length, 4);
	h.image_size = n;
	return h;
}

uint32_t xm_flash_image_size(const xm_context_t* ctx) {
	return image_layout(ctx).image_size;
}

void xm_flash_write(const xm_context_t* ctx, char* out) {
	const xm_module_t* m = &ctx->module;
	image_header_t h = image_layout(ctx);
	__builtin_memset(out, 0, h.image_size);
	__builtin_memcpy(out, &h, sizeof(h));
	__builtin_memcpy(out + h.module, m, sizeof(xm_module_t));
	__builtin_memcpy(out + h.patterns, ctx->patterns,
	                 sizeof(xm_pattern_t) * m->num_patterns);
	#if HAS_INSTRUMENTS
	__builtin_memcpy(out + h.instruments, ctx->instruments,
	                 SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(m));
	#endif
	__builtin_memcpy(out + h.samples, ctx->samples,
	                 sizeof(xm_sample_t) * m->num_samples);
	__builtin_memcpy(out + h.slots, ctx->pattern_slots,
	                 sizeof(xm_pattern_slot_t) * m->num_rows
	                 * NUM_CHANNELS(m));
	__builtin_memcpy(out + h.samples_data, ctx->samples_data,
	                 sizeof(xm_sample_point_t) * m->samples_data_length);
}
