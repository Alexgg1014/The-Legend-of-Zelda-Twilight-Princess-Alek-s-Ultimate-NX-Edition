/* aleks2: force-included (-include) before every libarchive source, which stay as published.
 *
 * 1. Every allocation, liblzma's too, comes out of one fixed budget. An archive that asks for a huge dictionary gets
 *    "out of memory" from libarchive instead of taking the memory the game needs.
 * 2. File names are UTF-8 whatever the C locale is: the console has only "C", where any accent would be lost.
 */
#pragma once
#include <langinfo.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <lzma.h>

#ifdef __cplusplus
extern "C" {
#endif
void* dusk_la_malloc(size_t size);
void* dusk_la_calloc(size_t count, size_t size);
void* dusk_la_realloc(void* p, size_t size);
void dusk_la_free(void* p);
char* dusk_la_strdup(const char* s);
wchar_t* dusk_la_wcsdup(const wchar_t* s);
lzma_ret dusk_la_lzma_raw_decoder(lzma_stream* stream, const lzma_filter* filters);
/* What it allocates is libarchive's to free, so it comes out of the budget too, whatever `unused` says. */
lzma_ret dusk_la_lzma_properties_decode(lzma_filter* filter, const lzma_allocator* unused, const uint8_t* props,
                                        size_t size);

/* The budget in bytes for what is open from now on; the most used since the last call goes to `peak` (may be NULL). */
void dusk_la_set_budget(size_t bytes, size_t* peak);
/* Bytes in use: 0 once every archive is closed. */
size_t dusk_la_in_use(void);
#ifdef __cplusplus
}
#endif

#ifndef DUSK_LA_GUARD_IMPL
#define malloc dusk_la_malloc
#define calloc dusk_la_calloc
#define realloc dusk_la_realloc
#define free dusk_la_free
#undef strdup
#define strdup dusk_la_strdup
#undef wcsdup
#define wcsdup dusk_la_wcsdup
#define lzma_raw_decoder dusk_la_lzma_raw_decoder
#define lzma_properties_decode dusk_la_lzma_properties_decode
#undef nl_langinfo
#define nl_langinfo(item) "UTF-8"
#endif
