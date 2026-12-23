/* Stand-in for C23 <stdbit.h>, for C libraries that do not have it yet
   (newlib on Teensy and ESP32, and macOS). libxm uses one function from it.
   Add this folder to the include path only when the real header is missing,
   or leave it there: it uses the real header when there is one. */
#pragma once
#if __has_include_next(<stdbit.h>)
#include_next <stdbit.h>
#else
#define stdc_count_ones(x) \
	((unsigned)__builtin_popcountll((unsigned long long)(x)))
#endif
