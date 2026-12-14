// The CPU mirror represents one GPU slice per in-flight slot (GLX and Vulkan).
// Long-lived data grows from the front. Each frame draws transient attributes
// from the back so a changing pose cannot flush all of the stationary meshes.
#ifndef TR_VERTEX_CACHE_H
#define TR_VERTEX_CACHE_H

#include <stdint.h>
#include <string.h>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#ifndef TR_VERTEX_CACHE_BYTES
#define TR_VERTEX_CACHE_BYTES (24u * 1024u * 1024u)
#endif
#ifndef TR_VERTEX_CACHE_ENTRIES
#define TR_VERTEX_CACHE_ENTRIES 8192u
#endif
#ifndef TR_VERTEX_CACHE_MIN
#define TR_VERTEX_CACHE_MIN 1024u
#endif
#define TR_VERTEX_CACHE_PROMOTE 8u

typedef struct {
	uint32_t hash, size, offset, frame, hits;
} tr_vertex_range_t;

typedef struct {
	tr_vertex_range_t ranges[TR_VERTEX_CACHE_ENTRIES];
	uint32_t frame, used, uploaded, transient, reused, repeated;
	uint32_t blocked, blockedBytes, fallback;
} tr_vertex_cache_t;

// Keep both the cached host mirror and the device allocation within the
// existing per-buffer heap guard. Small devices retain the old fallback.
static inline uint32_t tr_vertex_budget_mib( uint64_t heapMiB, unsigned slots, unsigned requested )
{
	const uint64_t limit = slots ? heapMiB / 64 / slots : 0;
	// On the 8 GiB USB4 setup, 48 MiB stopped rejected promotions but
	// worsened CSM p95 in both run orders. Keep the smaller default there.
	unsigned target = requested ? requested : (heapMiB > 8192 ? 48 : 24);
	if ( target > 96 ) target = 96;
	if ( target > limit ) target = (unsigned)limit & ~7u;
	return target < 24 ? 24 : target;
}

// Keep the full-width range check even when packing eight indices at once.
// SSE2 signed packing preserves every bit after sign-extending the low halves.
static uint32_t tr_pack_indices( uint16_t *dst, const uint32_t *src, int count )
{
	uint32_t high = 0;
	int i = 0;
#if defined(__SSE2__) || defined(_M_X64)
	__m128i mask = _mm_setzero_si128();
	for ( ; i + 8 <= count; i += 8 ) {
		const __m128i a = _mm_loadu_si128( (const __m128i *)( src + i ) );
		const __m128i b = _mm_loadu_si128( (const __m128i *)( src + i + 4 ) );
		const __m128i lo = _mm_srai_epi32( _mm_slli_epi32( a, 16 ), 16 );
		const __m128i hi = _mm_srai_epi32( _mm_slli_epi32( b, 16 ), 16 );
		mask = _mm_or_si128( mask, _mm_or_si128( a, b ) );
		_mm_storeu_si128( (__m128i *)( dst + i ), _mm_packs_epi32( lo, hi ) );
	}
	mask = _mm_or_si128( mask, _mm_srli_si128( mask, 8 ) );
	mask = _mm_or_si128( mask, _mm_srli_si128( mask, 4 ) );
	high = (uint32_t)_mm_cvtsi128_si32( mask );
#endif
	for ( ; i < count; ++i ) {
		high |= src[i];
		dst[i] = (uint16_t)src[i];
	}
	return high;
}

// Only after the slot fence. Interrupted recordings never commit a new
// permanent suffix, so the next successful upload will include it too.
static void tr_vertex_cache_begin( tr_vertex_cache_t *cache )
{
	if ( ++cache->frame == 0 ) {
		memset( cache, 0, sizeof( *cache ) );
		cache->frame = 1;
	}
	cache->transient = cache->reused = cache->repeated = 0;
	cache->blocked = cache->blockedBytes = cache->fallback = 0;
}

static uint32_t tr_vertex_cache_store_sized( tr_vertex_cache_t *cache, unsigned char *mirror,
	const void *src, uint32_t bytes, uint32_t capacity )
{
	const unsigned char *data = (const unsigned char *)src;
	const uint32_t padded = ( bytes + 31u ) & ~31u;
	tr_vertex_range_t *candidate = NULL;
	uint32_t hash = bytes, hits = 1, i;

	if ( bytes < TR_VERTEX_CACHE_MIN || bytes > capacity || ( bytes & 3 ) ) {
		return ~0u;
	}
	// The sampled words predict which streams are worth keeping. Only
	// comparison of the entire final attribute stream authorizes a draw.
	for ( i = 0; i < 12; ++i ) {
		uint32_t word;
		memcpy( &word, data + ( ( bytes - 4 ) * i / 11 & ~3u ), sizeof( word ) );
		hash = ( hash ^ word ) * 16777619u;
	}
	hash ^= hash >> 16;
	for ( i = 0; i < 8; ++i ) {
		tr_vertex_range_t *entry = &cache->ranges[( hash + i ) & ( TR_VERTEX_CACHE_ENTRIES - 1 )];
		if ( !entry->size ) {
			if ( !candidate ) {
				candidate = entry;
			}
			break;
		}
		if ( !entry->frame || entry->frame == cache->frame ) {
			if ( entry->hash == hash && entry->size == bytes &&
				!memcmp( mirror + entry->offset, data, bytes ) ) {
				if ( entry->offset < cache->uploaded ) {
					cache->reused += bytes;
				} else {
					cache->repeated += bytes;
				}
				return entry->offset;
			}
		} else if ( entry->hash == hash && entry->size == bytes && entry->frame + 1 == cache->frame ) {
			// A prior transient range may already have been overwritten. Use
			// its history for admission only and always copy the new bytes.
			candidate = entry;
			hits = entry->hits + 1;
		} else if ( hits == 1 && ( !candidate || entry->frame < candidate->frame ) ) {
			candidate = entry;
		}
	}
	if ( !candidate || padded > capacity - cache->used - cache->transient ) {
		++cache->fallback;
		return ~0u;
	}
	candidate->hash = hash;
	candidate->size = bytes;
	candidate->frame = cache->frame;
	candidate->hits = hits;
	if ( hits >= TR_VERTEX_CACHE_PROMOTE && cache->used + padded <= capacity / 2 ) {
		candidate->frame = 0; // permanent until map release
		candidate->offset = cache->used;
		cache->used += padded;
	} else {
		if ( hits >= TR_VERTEX_CACHE_PROMOTE ) {
			++cache->blocked;
			cache->blockedBytes += bytes;
		}
		cache->transient += padded;
		candidate->offset = capacity - cache->transient;
	}
	memcpy( mirror + candidate->offset, data, bytes );
	return candidate->offset;
}

static inline uint32_t tr_vertex_cache_store( tr_vertex_cache_t *cache, unsigned char *mirror,
	const void *src, uint32_t bytes )
{
	return tr_vertex_cache_store_sized( cache, mirror, src, bytes, TR_VERTEX_CACHE_BYTES );
}

#ifdef TR_VERTEX_CACHE_AUDIT
#include <stdlib.h>
// Only for r_speeds 7. Snapshot the transient suffix after its slot fence,
// never access mapped memory from a previous device or a different slot.
typedef struct {
	tr_vertex_range_t ranges[TR_VERTEX_CACHE_ENTRIES];
	uint32_t frame, base, allocated;
	unsigned char *tail;
} tr_vertex_audit_t;

static void tr_vertex_audit_clear( tr_vertex_audit_t *audit ) {
	free( audit->tail );
	audit->tail = NULL;
	audit->frame = audit->allocated = 0;
}

static uint32_t tr_vertex_audit_reupload( tr_vertex_audit_t *audit, const tr_vertex_cache_t *cache,
	const unsigned char *mirror, uint32_t capacity ) {
	uint32_t same = 0, i, j;
	if ( audit->frame && audit->frame + 1 == cache->frame ) {
		for ( i = 0; i < TR_VERTEX_CACHE_ENTRIES; ++i ) {
			const tr_vertex_range_t *entry = &cache->ranges[i];
			if ( entry->frame != cache->frame || !entry->size ) continue;
			for ( j = 0; j < 8; ++j ) {
				const tr_vertex_range_t *old = &audit->ranges[( entry->hash + j ) & ( TR_VERTEX_CACHE_ENTRIES - 1 )];
				if ( old->frame == audit->frame && old->hash == entry->hash && old->size == entry->size &&
					!memcmp( audit->tail + ( old->offset - audit->base ), mirror + entry->offset, entry->size ) ) {
					same += entry->size;
					break;
				}
			}
		}
	}
	if ( !cache->transient ) {
		audit->frame = 0;
		return same;
	}
	if ( cache->transient > audit->allocated ) {
		unsigned char *tail = (unsigned char *)realloc( audit->tail, cache->transient );
		if ( !tail ) {
			tr_vertex_audit_clear( audit );
			return same;
		}
		audit->tail = tail;
		audit->allocated = cache->transient;
	}
	audit->base = capacity - cache->transient;
	audit->frame = cache->frame;
	memcpy( audit->tail, mirror + audit->base, cache->transient );
	memcpy( audit->ranges, cache->ranges, sizeof( audit->ranges ) );
	return same;
}
#endif
#endif
