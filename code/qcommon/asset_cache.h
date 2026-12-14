// Only complete, unpacked PK3 members. Never retain hunk or renderer pointers.
#ifndef FNQL_ASSET_CACHE_H
#define FNQL_ASSET_CACHE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { ASSET_IQM, ASSET_TEXTURE, ASSET_KINDS, ASSET_BUCKETS = 1024 };
typedef struct assetEntry_s {
	struct assetEntry_s *next;
	const void *pak;
	uint32_t pos, crc, bytes;
} assetEntry_t;

typedef struct {
	assetEntry_t *entries[ASSET_BUCKETS];
	size_t limit, used;
	uint32_t count, hits, misses, skipped;
	uint64_t saved;
} assetPool_t;

static unsigned Asset_BudgetMiB( unsigned total, unsigned available, int requested ) {
	unsigned budget = total >= 30000 ? 1024 : total >= 15000 ? 512 :
		total >= 7500 ? 128 : 0;
	if ( requested >= 0 ) budget = (unsigned)requested;
	if ( available < 2048 ) return 0;
	if ( budget > available / 8 ) budget = available / 8;
	return budget > 1024 ? 1024 : budget;
}

static void Asset_Purge( assetPool_t *pool, const void *pak ) {
	unsigned i;
	if ( !pool->count ) return;
	for ( i = 0; i < ASSET_BUCKETS; ++i ) {
		assetEntry_t **link = &pool->entries[i];
		while ( *link ) {
			assetEntry_t *entry = *link;
			if ( !pak || entry->pak == pak ) {
				*link = entry->next;
				pool->used -= sizeof( *entry ) + entry->bytes;
				--pool->count;
				free( entry );
			} else {
				link = &entry->next;
			}
		}
	}
}

// A change in available memory between maps must not invalidate every hit.
static void Asset_Resize( assetPool_t *pool, size_t limit ) {
	unsigned i;
	pool->limit = limit;
	for ( i = 0; pool->used > limit && i < ASSET_BUCKETS; ++i ) {
		while ( pool->used > limit && pool->entries[i] ) {
			assetEntry_t *entry = pool->entries[i];
			pool->entries[i] = entry->next;
			pool->used -= sizeof( *entry ) + entry->bytes;
			--pool->count;
			free( entry );
		}
	}
}

static int Asset_Copy( assetPool_t *pool, const void *pak, uint32_t pos, uint32_t crc,
	void *dst, uint32_t bytes ) {
	const assetEntry_t *entry;
	for ( entry = pool->entries[(pos ^ crc) % ASSET_BUCKETS]; entry; entry = entry->next ) {
		if ( entry->pak == pak && entry->pos == pos && entry->crc == crc && entry->bytes == bytes ) {
			memcpy( dst, entry + 1, bytes );
			++pool->hits;
			pool->saved += bytes;
			return 1;
		}
	}
	++pool->misses;
	return 0;
}

static void Asset_Keep( assetPool_t *pool, const void *pak, uint32_t pos, uint32_t crc,
	const void *src, uint32_t bytes ) {
	const size_t cost = sizeof( assetEntry_t ) + (size_t)bytes;
	assetEntry_t **head = &pool->entries[(pos ^ crc) % ASSET_BUCKETS];
	assetEntry_t *entry;
	// Avoid evicting the entire working set on every sequential level load.
	if ( cost < bytes || pool->used > pool->limit || cost > pool->limit - pool->used ||
		!( entry = (assetEntry_t *)malloc( cost ) ) ) {
		++pool->skipped;
		return;
	}
	entry->pak = pak;
	entry->pos = pos;
	entry->crc = crc;
	entry->bytes = bytes;
	memcpy( entry + 1, src, bytes );
	entry->next = *head;
	*head = entry;
	pool->used += cost;
	++pool->count;
}
#endif
