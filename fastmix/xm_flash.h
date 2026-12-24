/* Play a module from read-only memory (flash).
 *
 * xm_create_context() copies the whole module into RAM: sample data, pattern
 * data, instruments and the playback state. On a microcontroller the RAM is
 * much smaller than the flash, so most modules do not fit.
 *
 * This file splits the two. A "flash image" holds everything that playback
 * only reads. It is made on a computer (see fastmix/tools/pack.sh) and
 * compiled into the program as a const array. xm_flash_create() then builds a
 * context in RAM that holds only the playback state and points at the image.
 *
 * Pattern data is packed in the image: empty positions take one bit. The
 * player unpacks one row at a time. For this, every file of libxm and this
 * file must be compiled with XM_PACKED_PATTERNS=1. A program compiled that way
 * still plays modules loaded with xm_create_context().
 *
 * The image is also a copy of libxm's internal structs, so it depends on the XM_*
 * compiler definitions. The tool that makes the image and the program that
 * plays it must be compiled with the same definitions. xm_flash_check()
 * detects a mismatch.
 *
 * What stays in RAM:
 *  - the context and the state of each channel;
 *  - one unpacked pattern row;
 *  - with XM_LOOPING_TYPE=2, 256 bytes per entry of the pattern order table;
 *  - the instruments, if XM_TIMING_FUNCTIONS or XM_MUTING_FUNCTIONS is on
 *    (both are off by default in this fork's build scripts),
 *    and the sample descriptions, if XM_TIMING_FUNCTIONS is on, because those
 *    functions write to them.
 *
 * A context made by xm_flash_create() works with every libxm function except
 * those that write module data: xm_dump_context(), and writing through the
 * pointer returned by xm_get_sample_waveform().
 */
#pragma once

#include <xm.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Checks that an image is complete and was made with the same compiler
    definitions as this program.
    @param image start of the image, aligned to 4 bytes
    @param length number of bytes available at image
    @return true if the image can be used */
bool xm_flash_check(const void* image, uint32_t length);

/** @return the number of bytes of RAM xm_flash_create() needs for this image.
    The image must have passed xm_flash_check(). */
uint32_t xm_flash_size(const void* image);

/** Creates a context that plays from an image.
    @param pool xm_flash_size(image) bytes of RAM, aligned to 8 bytes
    @param image an image that passed xm_flash_check(). It must stay valid and
           unchanged for as long as the context is used.
    @return the context, which is at the start of pool */
xm_context_t* xm_flash_create(char* pool, const void* image);

/** Like xm_flash_size() and xm_flash_create(), for a context that plays one
    pattern of the image instead of the song: its pattern order has a single
    entry, chosen with xm_flash_set_pattern(). Such a context needs less RAM
    than a normal one. xm_sfx.c uses one per sound effect that can play at
    the same time.

    Several such contexts of one image share two things, to save RAM:
    - the loop table (256 bytes with XM_LOOPING_TYPE=2). Because of this,
      xm_get_loop_count() and xm_set_max_loop_count() must not be used on
      such a context;
    - the instruments and samples that must be in RAM (they are in RAM only
      with XM_TIMING_FUNCTIONS or XM_MUTING_FUNCTIONS; the functions those
      options add then give the same answer for every context that shares).
    @param shared memory of xm_flash_shared_size(image) bytes, aligned to 8
           bytes, the same for every context that shares. Not NULL, also when
           that size is 0 */
uint32_t xm_flash_size_one_pattern(const void* image);
uint32_t xm_flash_shared_size(const void* image);
xm_context_t* xm_flash_create_one_pattern(char* pool, const void* image,
                                          void* shared);

/** Chooses the pattern that a context made by xm_flash_create_one_pattern()
    plays. Call xm_reset_context() afterwards.
    @param pattern 0 to xm_flash_num_patterns(image) - 1, and at most 255 */
void xm_flash_set_pattern(xm_context_t* ctx, uint16_t pattern);

/** @return the number of patterns in an image. */
uint16_t xm_flash_num_patterns(const void* image);

/** @return the number of channels of the module in an image. */
uint8_t xm_flash_num_channels(const void* image);

/** @return the size in bytes of the image xm_flash_write() makes from a
    context that was made by xm_create_context(). */
uint32_t xm_flash_image_size(const xm_context_t* ctx);

/** Writes the image of a context that was made by xm_create_context(). This
    is used by the tool on the computer.
    @param out xm_flash_image_size(ctx) bytes */
void xm_flash_write(const xm_context_t* ctx, char* out);

#ifdef __cplusplus
}
#endif
