// Standalone test of the unpacked PK3 cache. No client or game assets required.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Inject a deterministic allocation failure without exhausting the host.
static int failAllocation;
static unsigned liveAllocations;
static void *test_malloc( size_t bytes ) {
	void *p;
	if ( failAllocation ) return NULL;
	p = malloc( bytes );
	assert( p );
	++liveAllocations;
	return p;
}

static void test_free( void *p ) {
	assert( p && liveAllocations );
	--liveAllocations;
	free( p );
}

#define malloc test_malloc
#define free test_free
#include "../code/qcommon/asset_cache.h"
#undef free
#undef malloc

static int pakA, pakB;

static void test_budget( void ) {
	assert( Asset_BudgetMiB( 0, 0, -1 ) == 0 );
	assert( Asset_BudgetMiB( 7499, 6000, -1 ) == 0 );
	assert( Asset_BudgetMiB( 7500, 6000, -1 ) == 128 );
	assert( Asset_BudgetMiB( 14999, 8192, -1 ) == 128 );
	assert( Asset_BudgetMiB( 15000, 8192, -1 ) == 512 );
	assert( Asset_BudgetMiB( 29999, 8192, -1 ) == 512 );
	assert( Asset_BudgetMiB( 30000, 8192, -1 ) == 1024 );
	assert( Asset_BudgetMiB( 64000, 2047, 1024 ) == 0 );
	assert( Asset_BudgetMiB( 64000, 2048, -1 ) == 256 );
	assert( Asset_BudgetMiB( 64000, 4095, 800 ) == 511 );
	assert( Asset_BudgetMiB( 64000, 32000, 0 ) == 0 );
	assert( Asset_BudgetMiB( 64000, 32000, 37 ) == 37 );
	assert( Asset_BudgetMiB( 64000, 32000, 4096 ) == 1024 );
}

static void test_admission( void ) {
	assetPool_t pool = { 0 };
	const unsigned char bytes[4096] = { 1, 2, 3 };
	unsigned char dst[sizeof( bytes )];
	const size_t cost = sizeof( assetEntry_t ) + sizeof( bytes );

	Asset_Keep( &pool, &pakA, 4, 7, bytes, sizeof( bytes ) );
	pool.limit = cost - 1;
	Asset_Keep( &pool, &pakA, 4, 7, bytes, sizeof( bytes ) );
	assert( pool.skipped == 2 && !pool.count && !pool.used && !liveAllocations );
	pool.limit = cost;
	failAllocation = 1;
	Asset_Keep( &pool, &pakA, 4, 7, bytes, sizeof( bytes ) );
	failAllocation = 0;
	assert( pool.skipped == 3 && !pool.count && !pool.used );
	assert( !Asset_Copy( &pool, &pakA, 4, 7, dst, sizeof( dst ) ) );
	Asset_Keep( &pool, &pakA, 4, 7, bytes, sizeof( bytes ) );
	Asset_Keep( &pool, &pakB, 4, 7, bytes, sizeof( bytes ) );
	assert( pool.count == 1 && pool.used == cost && pool.skipped == 4 );
	assert( !Asset_Copy( &pool, &pakB, 4, 7, dst, sizeof( dst ) ) );
	assert( Asset_Copy( &pool, &pakA, 4, 7, dst, sizeof( dst ) ) );
	assert( !memcmp( dst, bytes, sizeof( dst ) ) );
	Asset_Purge( &pool, &pakA );
	assert( !pool.count && !pool.used && !liveAllocations );
	Asset_Keep( &pool, &pakB, 4, 7, bytes, sizeof( bytes ) );
	assert( pool.count == 1 && pool.used == cost && pool.limit == cost );
	Asset_Purge( &pool, NULL );
	assert( !liveAllocations );
}

static void test_private_copies( void ) {
	assetPool_t pool = { 0 };
	unsigned char src[] = { 0x7f, 0, 1, 2 }, dst[6] = { 9, 9, 9, 9, 9, 9 };
	const unsigned char original[] = { 9, 0x7f, 0, 1, 2, 9 };
	pool.limit = 4096;
	Asset_Keep( &pool, &pakA, 12, 42, src, sizeof( src ) );
	memset( src, 0, sizeof( src ) );
	// Each miss hits the same hash bucket, but a different identity or size.
	assert( !Asset_Copy( &pool, &pakB, 12, 42, dst + 1, 4 ) );
	assert( !Asset_Copy( &pool, &pakA, 12 + ASSET_BUCKETS, 42, dst + 1, 4 ) );
	assert( !Asset_Copy( &pool, &pakA, 12, 42 + ASSET_BUCKETS, dst + 1, 4 ) );
	assert( !Asset_Copy( &pool, &pakA, 12, 42, dst + 1, 3 ) );
	assert( pool.misses == 4 && !pool.hits && !pool.saved );
	assert( !memcmp( dst, "\x09\x09\x09\x09\x09\x09", sizeof( dst ) ) );
	pool.saved = UINT32_MAX;
	assert( Asset_Copy( &pool, &pakA, 12, 42, dst + 1, 4 ) );
	assert( !memcmp( dst, original, sizeof( dst ) ) );
	memset( dst + 1, 5, 4 );
	assert( Asset_Copy( &pool, &pakA, 12, 42, dst + 1, 4 ) );
	assert( !memcmp( dst, original, sizeof( dst ) ) );
	assert( pool.hits == 2 && pool.misses == 4 && pool.saved == (uint64_t)UINT32_MAX + 8 );
	Asset_Purge( &pool, NULL );
	assert( !liveAllocations );
}

static void test_pak_lifetime( void ) {
	assetPool_t pools[ASSET_KINDS] = { 0 };
	assetPool_t *models = &pools[ASSET_IQM], *skins = &pools[ASSET_TEXTURE];
	char out[4];
	models->limit = skins->limit = 4096;
	// A -> B -> A in one bucket, plus a separate asset class.
	Asset_Keep( models, &pakA, 6, 6, "old", 4 );
	Asset_Keep( models, &pakB, 6, 6, "pak", 4 );
	Asset_Keep( models, &pakA, 7, 7, "alt", 4 );
	Asset_Keep( skins, &pakA, 6, 6, "tex", 4 );
	assert( liveAllocations == 4 );
	assert( Asset_Copy( models, &pakA, 6, 6, out, 4 ) && !memcmp( out, "old", 4 ) );
	assert( Asset_Copy( skins, &pakA, 6, 6, out, 4 ) && !memcmp( out, "tex", 4 ) );
	Asset_Purge( models, &pakA );
	Asset_Purge( skins, &pakA );
	Asset_Purge( models, &pakA );
	assert( liveAllocations == 1 && models->count == 1 && models->used == sizeof( assetEntry_t ) + 4 );
	assert( !skins->count && !skins->used );
	assert( !Asset_Copy( models, &pakA, 6, 6, out, 4 ) );
	assert( !Asset_Copy( models, &pakA, 7, 7, out, 4 ) );
	assert( Asset_Copy( models, &pakB, 6, 6, out, 4 ) && !memcmp( out, "pak", 4 ) );
	// A later mount can reuse the same pack address.
	Asset_Keep( models, &pakA, 6, 6, "new", 4 );
	assert( Asset_Copy( models, &pakA, 6, 6, out, 4 ) && !memcmp( out, "new", 4 ) );
	Asset_Purge( models, NULL );
	Asset_Purge( models, NULL );
	assert( !models->count && !models->used && !liveAllocations );
	assert( !Asset_Copy( models, &pakB, 6, 6, out, 4 ) );
}

static void test_resize( void ) {
	assetPool_t pool = {0};
	const size_t cost = sizeof( assetEntry_t ) + 4;
	Asset_Resize( &pool, 2 * cost );
	Asset_Keep( &pool, &pakA, 1, 0, "one", 4 );
	Asset_Keep( &pool, &pakB, 2, 0, "two", 4 );
	Asset_Resize( &pool, 3 * cost );
	assert( pool.count == 2 && pool.used == 2 * cost );
	Asset_Resize( &pool, 2 * cost - 1 );
	assert( pool.count == 1 && pool.used == cost );
	Asset_Resize( &pool, 0 );
	assert( !pool.count && !pool.used && !liveAllocations );
}

int main( void ) {
	test_budget();
	test_resize();
	test_admission();
	test_private_copies();
	test_pak_lifetime();
	puts( "PK3 asset cache tests passed" );
	return 0;
}
