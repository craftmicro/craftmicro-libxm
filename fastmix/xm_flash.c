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

#if !defined(XM_PACKED_PATTERNS) || !XM_PACKED_PATTERNS
#error "xm_flash needs XM_PACKED_PATTERNS=1 for every file of libxm: play.c then calls xm_packed_row()"
#endif

#define IMAGE_VERSION 2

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
	uint32_t slots; /* packed, see "Packed patterns" */
	uint32_t slots_size; /* bytes in the slots section */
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
		(uint64_t)h->slots + h->slots_size,
		(uint64_t)h->instruments
			+ SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(&m),
		(uint64_t)h->samples + sizeof(xm_sample_t) * m.num_samples,
		(uint64_t)h->samples_data + sizeof(xm_sample_point_t)
			* (uint64_t)m.samples_data_length,
	};
	for(uint32_t i = 0; i < sizeof(ends) / sizeof(ends[0]); ++i) {
		if(ends[i] > h->image_size) return false;
	}
	return h->slots_size >= 4u * m.num_patterns;
}

/* ----- Packed patterns -----

   In a context made by xm_create_context(), every position of every pattern
   takes sizeof(xm_pattern_slot_t) bytes per channel, and most positions are
   empty. The slots section of an image is packed instead:

     uint32_t offset[num_patterns]   from the start of the section to the
                                     first row of each pattern
     rows, one after the other. One row is:
       (num_channels + 7) / 8 bytes: bit c is set if channel c is not empty
       for each channel that is not empty:
         1 byte: bit i is set if byte i of the slot is not zero
         the bytes of the slot that are not zero

   The player needs one row at a time. xm_packed_row() unpacks that row into
   a buffer in RAM, where the context's pattern_slots pointer points. Rows are
   normally played in order, so the next row starts where the previous one
   ended. After a jump, the rows of the pattern are skipped from its start. */

#define PACKED_MAGIC 0x584D5052u /* "XMPR" */

/* In the RAM pool, directly before the row buffer. */
typedef struct {
	uint32_t magic;
	xm_context_t* ctx; /* the context this belongs to */
	const uint8_t* section; /* start of the slots section */
	const uint8_t* next; /* start of the row after the one in the buffer */
	uint16_t pattern; /* what the buffer holds. 0xFFFF: nothing */
	uint16_t row;
} packed_state_t;

static_assert(sizeof(xm_pattern_slot_t) <= 8);

static const uint8_t* packed_skip_row(const uint8_t* p, uint8_t num_channels) {
	const uint8_t* mask = p;
	p += (num_channels + 7) / 8;
	for(uint8_t c = 0; c < num_channels; ++c) {
		if(mask[c >> 3] & (1 << (c & 7))) {
			p += 1 + __builtin_popcount(*p);
		}
	}
	return p;
}

static const uint8_t* packed_read_row(const uint8_t* p, uint8_t num_channels,
                                      xm_pattern_slot_t* out) {
	__builtin_memset(out, 0, sizeof(xm_pattern_slot_t) * num_channels);
	const uint8_t* mask = p;
	p += (num_channels + 7) / 8;
	for(uint8_t c = 0; c < num_channels; ++c) {
		if(!(mask[c >> 3] & (1 << (c & 7)))) continue;
		uint8_t fields = *p++;
		uint8_t* slot = (uint8_t*)(out + c);
		for(uint8_t i = 0; i < sizeof(xm_pattern_slot_t); ++i) {
			if(fields & (1 << i)) slot[i] = *p++;
		}
	}
	return p;
}

/* Called by xm_row() in play.c for every row. Returns the slots of the
   current row of the given pattern. */
xm_pattern_slot_t* xm_packed_row(xm_context_t* ctx, const xm_pattern_t* pat) {
	/* Was this context made by xm_flash_create()? Then a packed_state_t that
	   names this context is directly before the row buffer. In any other
	   context the bytes before the slots are sample data or other parts
	   of the module, which cannot hold this context's address there. */
	packed_state_t st;
	char* at = (char*)ctx->pattern_slots - sizeof(packed_state_t);
	__builtin_memcpy(&st, at, sizeof(st));
	if(st.magic != PACKED_MAGIC || st.ctx != ctx) {
		return ctx->pattern_slots + NUM_CHANNELS(&ctx->module)
			* (pat->rows_index + ctx->current_row);
	}

	uint16_t pattern = (uint16_t)(pat - ctx->patterns);
	uint16_t row = ctx->current_row;
	if(pattern == st.pattern && row == st.row) return ctx->pattern_slots;

	uint8_t n = NUM_CHANNELS(&ctx->module);
	const uint8_t* p = st.next;
	if(pattern != st.pattern || row != st.row + 1) {
		/* Not the row after the previous one: find it from the start
		   of the pattern. */
		uint32_t offset;
		__builtin_memcpy(&offset, st.section + 4u * pattern, 4);
		p = st.section + offset;
		for(uint16_t i = 0; i < row; ++i) p = packed_skip_row(p, n);
	}
	st.next = packed_read_row(p, n, ctx->pattern_slots);
	st.pattern = pattern;
	st.row = row;
	__builtin_memcpy(at, &st, sizeof(st));
	return ctx->pattern_slots;
}

/* Writes the packed slots section of ctx to out, or only measures it if out
   is NULL. Returns its size in bytes. */
static uint32_t packed_write(const xm_context_t* ctx, uint8_t* out) {
	const xm_module_t* m = &ctx->module;
	uint8_t n = NUM_CHANNELS(m);
	uint32_t at = 4u * m->num_patterns;
	for(uint16_t i = 0; i < m->num_patterns; ++i) {
		const xm_pattern_t* pat = ctx->patterns + i;
		if(out) __builtin_memcpy(out + 4u * i, &at, 4);
		const uint8_t* slot = (const uint8_t*)
			(ctx->pattern_slots + (uint32_t)pat->rows_index * n);
		for(uint16_t r = 0; r < pat->num_rows; ++r) {
			uint32_t mask_at = at;
			at += (n + 7u) / 8;
			if(out) __builtin_memset(out + mask_at, 0, (n + 7u) / 8);
			for(uint8_t c = 0; c < n;
			    ++c, slot += sizeof(xm_pattern_slot_t)) {
				uint8_t fields = 0;
				uint32_t fields_at = at;
				for(uint8_t b = 0; b < sizeof(xm_pattern_slot_t); ++b) {
					if(!slot[b]) continue;
					if(!fields) ++at;
					fields |= (uint8_t)(1 << b);
					if(out) out[at] = slot[b];
					++at;
				}
				if(fields && out) {
					out[fields_at] = fields;
					out[mask_at + (c >> 3)] |= (uint8_t)(1 << (c & 7));
				}
			}
		}
	}
	return at;
}

/* Offsets of each part inside the RAM pool. */
typedef struct {
	uint32_t channels, instruments, samples, row_loop_count, packed_state,
	         total;
} ram_layout_t;

/* Offsets of the arrays that several contexts of one image can share (see
   xm_flash_shared_size). */
typedef struct {
	uint32_t instruments, samples, row_loop_count, total;
} shared_layout_t;

static shared_layout_t shared_layout(const xm_module_t* m) {
	shared_layout_t l;
	uint32_t n = 0;
	l.instruments = n;
	#if INSTRUMENTS_IN_RAM
	n = align(n + SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(m), 8);
	#endif
	l.samples = n;
	#if SAMPLES_IN_RAM
	n = align(n + sizeof(xm_sample_t) * m->num_samples, 8);
	#endif
	/* The loop table of a context that plays one pattern. Contexts that
	   share it count each other's rows, so xm_get_loop_count() means
	   nothing for them. Playback does not depend on the counts as long
	   as no maximum loop count is set, and one_pattern() sets none. */
	l.row_loop_count = n;
	#if XM_LOOPING_TYPE == 2
	n += MAX_ROWS_PER_PATTERN;
	#endif
	l.total = n;
	(void)m;
	return l;
}

/* own_arrays: the instruments and samples that must be in RAM are in this
   context's pool. Otherwise they are shared, outside the pool. */
static ram_layout_t ram_layout(const xm_module_t* m, bool own_arrays) {
	ram_layout_t l;
	uint32_t n = align(sizeof(xm_context_t), 8);
	l.channels = n;
	n = align(n + sizeof(xm_channel_context_t) * NUM_CHANNELS(m), 8);
	l.instruments = n + shared_layout(m).instruments;
	l.samples = n + shared_layout(m).samples;
	if(own_arrays) n += shared_layout(m).total;
	l.row_loop_count = n;
	#if XM_LOOPING_TYPE == 2
	if(own_arrays) n = align(n + MAX_ROWS_PER_PATTERN * m->length, 8);
	#endif
	l.packed_state = n;
	n = align(n + sizeof(packed_state_t)
	          + sizeof(xm_pattern_slot_t) * NUM_CHANNELS(m), 8);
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
	return ram_layout(&m, true).total;
}

/* A context that plays one pattern has a pattern order of length 1. Its loop
   table is then MAX_ROWS_PER_PATTERN bytes, whatever the module's length. */
static void one_pattern(xm_module_t* m) {
	m->length = 1;
	m->pattern_table[0] = 0;
	#if XM_LOOPING_TYPE != 1
	m->restart_position = 0;
	#endif
	#if XM_LOOPING_TYPE == 2
	m->max_loop_count = 0;
	#endif
}

uint32_t xm_flash_size_one_pattern(const void* image) {
	xm_module_t m;
	read_module(image, &m);
	one_pattern(&m);
	return ram_layout(&m, false).total;
}

uint32_t xm_flash_shared_size(const void* image) {
	xm_module_t m;
	read_module(image, &m);
	return shared_layout(&m).total;
}

static xm_context_t* create(char* pool, const void* image, char* shared);

xm_context_t* xm_flash_create(char* pool, const void* image) {
	return create(pool, image, NULL);
}

xm_context_t* xm_flash_create_one_pattern(char* pool, const void* image,
                                          void* shared) {
	return create(pool, image, shared);
}

uint16_t xm_flash_num_patterns(const void* image) {
	xm_module_t m;
	read_module(image, &m);
	return m.num_patterns;
}

uint8_t xm_flash_num_channels(const void* image) {
	xm_module_t m;
	read_module(image, &m);
	return NUM_CHANNELS(&m);
}

void xm_flash_set_pattern(xm_context_t* ctx, uint16_t pattern) {
	ctx->module.pattern_table[0] = (uint8_t)pattern;
}

/* shared: NULL for a normal context. Otherwise the context plays one pattern
   and its instruments and samples that must be in RAM are at shared. */
static xm_context_t* create(char* pool, const void* image, char* shared) {
	const bool one = shared != NULL;
	const image_header_t* h = image;
	/* The context's pointers are not const, because xm_create_context()
	   fills the arrays. Playback only reads through them. */
	char* base = (char*)(uintptr_t)image;

	xm_module_t m;
	read_module(image, &m);
	if(one) one_pattern(&m);
	ram_layout_t l = ram_layout(&m, !one);
	__builtin_memset(pool, 0, l.total);
	[[maybe_unused]] char* arrays = pool;
	if(one) {
		/* Every context of the image copies the same data there. */
		arrays = shared;
		l.instruments = shared_layout(&m).instruments;
		l.samples = shared_layout(&m).samples;
	}

	xm_context_t* ctx = (xm_context_t*)pool;
	ctx->module = m;
	ctx->channels = (xm_channel_context_t*)(pool + l.channels);
	ctx->patterns = (xm_pattern_t*)(base + h->patterns);
	/* pattern_slots points at a buffer for one unpacked row. */
	packed_state_t st = {
		.magic = PACKED_MAGIC, .ctx = ctx,
		.section = (const uint8_t*)image + h->slots,
		.pattern = 0xFFFF,
	};
	__builtin_memcpy(pool + l.packed_state, &st, sizeof(st));
	ctx->pattern_slots = (xm_pattern_slot_t*)
		(pool + l.packed_state + sizeof(st));
	ctx->samples_data = (xm_sample_point_t*)(base + h->samples_data);

	#if HAS_INSTRUMENTS
	#if INSTRUMENTS_IN_RAM
	ctx->instruments = (xm_instrument_t*)(arrays + l.instruments);
	__builtin_memcpy(ctx->instruments, base + h->instruments,
	                 SIZEOF_INSTRUMENT * NUM_INSTRUMENTS(&m));
	#else
	ctx->instruments = (xm_instrument_t*)(base + h->instruments);
	#endif
	#endif

	#if SAMPLES_IN_RAM
	ctx->samples = (xm_sample_t*)(arrays + l.samples);
	__builtin_memcpy(ctx->samples, base + h->samples,
	                 sizeof(xm_sample_t) * m.num_samples);
	#else
	ctx->samples = (xm_sample_t*)(base + h->samples);
	#endif

	#if XM_LOOPING_TYPE == 2
	ctx->row_loop_count = one
		? (uint8_t*)(shared + shared_layout(&m).row_loop_count)
		: (uint8_t*)(pool + l.row_loop_count);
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
	h.slots_size = packed_write(ctx, NULL);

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
	n = align(n + h.slots_size, 4);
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
	packed_write(ctx, (uint8_t*)out + h.slots);
	__builtin_memcpy(out + h.samples_data, ctx->samples_data,
	                 sizeof(xm_sample_point_t) * m->samples_data_length);
}
