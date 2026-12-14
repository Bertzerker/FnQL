// Standalone x64 test. No Vulkan loader, driver or display required.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#define TR_VERTEX_CACHE_AUDIT
#include "../code/renderercommon/tr_vertex_cache.h"

static tr_vertex_cache_t cache;
static unsigned char mirror[TR_VERTEX_CACHE_BYTES], gpu[TR_VERTEX_CACHE_BYTES];

static void test_pack( void )
{
	uint32_t src[66], reference;
	uint16_t dst[66];
	int n, i, j;
	for ( n = 1; n <= 63; ++n ) {
		for ( j = -1; j < n; ++j ) {
			reference = 0;
			for ( i = 0; i < n; ++i ) {
				uint32_t value = ( i & 1 ) ? 65535u : (uint32_t)i * 127u;
				if ( i == j ) value |= 1u << ( 16 + ( j & 15 ) );
				src[i + 1] = value;
				reference |= value;
			}
			dst[0] = dst[n + 1] = 123;
			assert( tr_pack_indices( dst + 1, src + 1, n ) == reference );
			assert( dst[0] == 123 && dst[n + 1] == 123 );
			for ( i = 1; i <= n; ++i ) assert( dst[i] == (uint16_t)src[i] );
		}
	}
}

static void submit( void )
{
	uint32_t tail = TR_VERTEX_CACHE_BYTES - cache.transient;
	assert( cache.uploaded <= cache.used && cache.used <= tail );
	memcpy( gpu + cache.uploaded, mirror + cache.uploaded, cache.used - cache.uploaded );
	memcpy( gpu + tail, mirror + tail, cache.transient );
	cache.uploaded = cache.used;
}

static void test_admission( void )
{
	unsigned char data[4096] = { 1 };
	uint32_t i, offset, collision;
	for ( i = 0; i < TR_VERTEX_CACHE_PROMOTE; ++i ) {
		tr_vertex_cache_begin( &cache );
		offset = tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) );
		assert( offset != ~0u && !( offset & 31 ) );
		assert( tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) ) == offset );
		assert( cache.repeated == sizeof( data ) );
		if ( i + 1 < TR_VERTEX_CACHE_PROMOTE ) {
			assert( !cache.used );
			submit();
		}
	}
	// Abandon the first recording with a permanent range.
	assert( cache.used == sizeof( data ) && cache.uploaded == 0 );
	tr_vertex_cache_begin( &cache );
	assert( tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) ) == 0 );
	assert( !cache.reused );
	submit();
	assert( !memcmp( gpu, data, sizeof( data ) ) );
	tr_vertex_cache_begin( &cache );
	assert( tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) ) == 0 );
	assert( cache.reused == sizeof( data ) );
	data[9] = 7; // same sampled hash, different pose
	collision = tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) );
	assert( collision && collision != ~0u );
	submit();
	assert( gpu[9] == 0 && gpu[collision + 9] == 7 );
	assert( tr_vertex_cache_store( &cache, mirror, data, 32 ) == ~0u );
	assert( tr_vertex_cache_store( &cache, mirror, data, 2049 ) == ~0u );
	assert( tr_vertex_cache_store( &cache, mirror, gpu, TR_VERTEX_CACHE_BYTES ) == ~0u );
	cache.frame = UINT32_MAX;
	tr_vertex_cache_begin( &cache );
	assert( cache.frame == 1 && !cache.used && !cache.uploaded && !cache.transient );
}

static void test_frames( void )
{
	static unsigned char draws[64][4128];
	uint32_t offsets[64], sizes[64], frame, i;
	for ( frame = 0; frame < 300; ++frame ) {
		tr_vertex_cache_begin( &cache );
		for ( i = 0; i < 64; ++i ) {
			const uint32_t key = ( i + frame ) % 32;
			sizes[i] = 4096 + ( key % 5 ) * 4;
			memset( draws[i], (int)key, sizes[i] );
			if ( key < 8 ) draws[i][0] = (unsigned char)frame;
			if ( key >= 24 ) draws[i][9] = (unsigned char)( frame + i );
			offsets[i] = tr_vertex_cache_store( &cache, mirror, draws[i], sizes[i] );
			assert( offsets[i] == ~0u || offsets[i] <= TR_VERTEX_CACHE_BYTES - sizes[i] );
		}
		if ( frame % 17 == 0 ) continue;
		submit();
		for ( i = 0; i < 64; ++i ) {
			if ( offsets[i] != ~0u ) assert( !memcmp( gpu + offsets[i], draws[i], sizes[i] ) );
		}
	}
	assert( cache.reused && cache.repeated );
}

static void test_budget( void )
{
	unsigned char data[4096] = { 7 };
	unsigned i;
	assert( tr_vertex_budget_mib( 8192, 2, 0 ) == 24 );
	assert( tr_vertex_budget_mib( 8192, 2, 48 ) == 48 );
	assert( tr_vertex_budget_mib( 12288, 2, 0 ) == 48 );
	assert( tr_vertex_budget_mib( 8192, 2, 24 ) == 24 );
	assert( tr_vertex_budget_mib( 4096, 2, 96 ) == 32 );
	assert( tr_vertex_budget_mib( 16384, 2, 512 ) == 96 );
	assert( tr_vertex_budget_mib( 2048, 2, 0 ) == 24 );
	memset( &cache, 0, sizeof( cache ) );
	for ( i = 0; i < TR_VERTEX_CACHE_PROMOTE; ++i ) {
		tr_vertex_cache_begin( &cache );
		assert( tr_vertex_cache_store_sized( &cache, mirror, data, sizeof( data ), 6144 ) == 2048 );
	}
	assert( cache.blocked == 1 && cache.blockedBytes == 4096 );
	data[0]++;
	assert( tr_vertex_cache_store_sized( &cache, mirror, data, sizeof( data ), 6144 ) == ~0u );
	assert( cache.fallback == 1 );
	tr_vertex_cache_begin( &cache );
	assert( !cache.fallback && !cache.blocked && !cache.blockedBytes );
}

static void test_audit( void )
{
	static tr_vertex_audit_t audit;
	unsigned char data[4096] = { 7 };
	unsigned i;
	memset( &cache, 0, sizeof( cache ) );
	for ( i = 0; i < 4; ++i ) {
		tr_vertex_cache_begin( &cache );
		if ( i == 2 ) data[9]++;
		assert( tr_vertex_cache_store( &cache, mirror, data, sizeof( data ) ) != ~0u );
		assert( tr_vertex_audit_reupload( &audit, &cache, mirror, TR_VERTEX_CACHE_BYTES ) ==
			( i % 2 ? sizeof( data ) : 0 ) );
	}
	tr_vertex_audit_clear( &audit );
	assert( !audit.tail && !audit.frame );
}

int main( void )
{
	test_pack();
	test_admission();
	test_frames();
	test_budget();
	test_audit();
	puts( "Shared GLX/Vulkan vertex cache and index packing passed" );
	return 0;
}
