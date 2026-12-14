// Exercise the real IQM stream path with a tiny GPU and deterministic fences.
// No driver, display or client assets required.
#undef NDEBUG
#include <cassert>
#include <cstring>
#include <new>
#define TR_VERTEX_CACHE_BYTES 8192u
#define TR_VERTEX_CACHE_MIN 4u
#include "../../code/renderercommon/tr_vertex_cache.h"
#include "../../code/renderercommon/tr_glx_public.h"

using GLuint = unsigned;
using GLenum = unsigned;
using qboolean = bool;
struct cvar_t { int integer; };
struct StreamState { bool persistentMapped, syncReady; cvar_t *r_glxStreamTess = nullptr; };
static bool GLX_Stream_DrawEnabled( const StreamState & ) { return false; }
qboolean GLX_Stream_IQMRanges( StreamState *, glxIQMRanges_t * );
constexpr bool qtrue = true, qfalse = false;
constexpr int GL_ARRAY_BUFFER = 1, GL_DYNAMIC_STORAGE_BIT = 2, GL_SYNC_GPU_COMMANDS_COMPLETE = 3;
constexpr int GL_ALREADY_SIGNALED = 4, GL_CONDITION_SATISFIED = 5, GL_TIMEOUT_EXPIRED = 6;
constexpr int GL_NO_ERROR = 0, SHADER_MAX_INDEXES = 24, PRINT_ALL = 0, PRINT_WARNING = 1;
static GLuint binding = 27, created, deleted, uploads, deletedSync;
static unsigned char gpu[3][TR_VERTEX_CACHE_BYTES];
static int fenceResult = GL_ALREADY_SIGNALED;
static bool fenceFailure, uploadFailure;
static int fence;
static GLuint GLX_Stream_BindPreserving( StreamState *, GLuint buffer ) {
	const GLuint old = binding;
	binding = buffer;
	return old;
}
static void GLX_Stream_RestoreBinding( StreamState *, GLuint old ) { binding = old; }
static void GLX_Stream_ClearGLErrors() {}
static GLenum GLX_Stream_GetGLError() { return uploadFailure && uploads ? 1 : GL_NO_ERROR; }
struct MockGL {
	void GenBuffers( int n, GLuint *id ) { assert( n == 1 ); *id = ++created; }
	void DeleteBuffers( int n, GLuint * ) { deleted += n; }
	void ( *BufferStorage )( int, unsigned, const void *, int ) =
		[]( int, unsigned n, const void *, int ) { assert( n == TR_VERTEX_CACHE_BYTES ); };
	void ( *BufferSubData )( int, unsigned, unsigned, const void * ) =
		[]( int, unsigned offset, unsigned n, const void *src ) {
			assert( binding == 1 || binding == 2 );
			assert( offset <= TR_VERTEX_CACHE_BYTES - n );
			std::memcpy( gpu[binding] + offset, src, n );
			++uploads;
		};
	void *FenceSync( int, int ) { return fenceFailure ? nullptr : &fence; }
	void DeleteSync( void *f ) { assert( f == &fence ); ++deletedSync; }
	GLenum ClientWaitSync( void *f, int flags, int timeout ) {
		assert( f == &fence && !flags && !timeout );
		return fenceResult;
	}
	void Printf( int, const char *, ... ) {}
};
static MockGL s_fns;
static MockGL &RI() { return s_fns; }
#include "../../code/rendererglx/glx_iqm_cache.inc"

int main()
{
	StreamState state = { true, true, nullptr };
	cvar_t enabled = { 0 };
	cvar_t mode = { 0 };
	r_glxIQMUpload = &mode;
	r_glxIQMCache = &enabled;
	unsigned int xyz[256] = {}, indices[] = { 0, 1, 2 };
	glxIQMRanges_t draw = {};
	draw.attr[0] = xyz;
	draw.bytes[0] = sizeof( xyz );
	draw.indexes = indices;
	draw.count = 3;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && !created );
	enabled.integer = 1;
	state.syncReady = false;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && !created );
	state.syncReady = true;
	assert( GLX_Stream_IQMRanges( &state, nullptr ) && !created );
	for ( unsigned i = 0; i < TR_VERTEX_CACHE_PROMOTE * 2 + 2; ++i ) {
		assert( GLX_Stream_IQMRanges( &state, &draw ) );
		if ( i == 0 ) assert( draw.uploadedBytes == sizeof( xyz ) + 32 );
		assert( draw.buffer == ( i % 2 ) + 1 && binding == 27 );
		const unsigned int old = draw.offset[0];
		const uint16_t packed[4] = { 0, 1, 2, 0 };
		assert( !std::memcmp( gpu[draw.buffer] + draw.offset[3], packed, sizeof( packed ) ) );
		assert( GLX_Stream_IQMRanges( &state, &draw ) && draw.offset[0] == old );
		assert( draw.uploadedBytes == 32 ); // short index stream is uncached in this mode
		if ( i == 0 ) {
			assert( uploads == 2 ); // position and odd-length indices coalesced, then just indices
		}
		GLX_IQMFrameComplete();
	}
	assert( iqm.last.reused == 2 * sizeof( xyz ) );
	const unsigned before = uploads;
	fenceResult = GL_TIMEOUT_EXPIRED;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && before == uploads );
	assert( draw.uploadedBytes == 0 );
	assert( binding == 27 && iqm.slots[0].fence );
	GLX_IQMFrameComplete();
	fenceResult = GL_CONDITION_SATISFIED;
	indices[2] = 65536;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && before == uploads );
	indices[2] = 2;
	xyz[17] = 123;
	assert( GLX_Stream_IQMRanges( &state, &draw ) );
	assert( !std::memcmp( gpu[draw.buffer] + draw.offset[0], xyz, sizeof( xyz ) ) );
	assert( !gpu[draw.buffer][17 * sizeof( unsigned )] );
	draw.bytes[1] = TR_VERTEX_CACHE_BYTES;
	draw.attr[1] = gpu[0];
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && binding == 27 );
	GLX_IQMFrameComplete();
	draw.bytes[1] = 0;
	assert( GLX_Stream_IQMRanges( &state, &draw ) );
	fenceFailure = true;
	GLX_IQMFrameComplete();
	assert( !GLX_Stream_IQMRanges( &state, &draw ) );
	GLX_IQMShutdown();
	assert( created == 2 && deleted == created && deletedSync && !iqm.failed );
	created = deleted = 0;
	fenceFailure = false;
	uploads = 0;
	uploadFailure = true;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && iqm.failed && binding == 27 );
	GLX_IQMShutdown();
	assert( created == 1 && deleted == created );
	created = deleted = uploads = 0;
	uploadFailure = false;
	mode.integer = 1;
	// With short streams enabled the odd-sized index list is also cached.
	assert( GLX_Stream_IQMRanges( &state, &draw ) && binding == 27 );
	assert( uploads == 1 );
	const unsigned first = draw.offset[3];
	assert( GLX_Stream_IQMRanges( &state, &draw ) && uploads == 1 );
	indices[1] = 13;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && uploads == 2 );
	assert( draw.offset[3] != first && gpu[draw.buffer][first+2] == 1 );
	assert( gpu[draw.buffer][draw.offset[3]+2] == 13 );
	draw.count = 1;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && uploads == 3 );
	assert( GLX_Stream_IQMRanges( &state, &draw ) && uploads == 3 );
	// A combined IQM draw may be larger than any individual section.
	// Exercise the exact end of the compact index scratch and its guard.
	constexpr int capacity = GLX_IQM_BATCH_SCALE * SHADER_MAX_INDEXES;
	unsigned int combined[capacity + 1] = {};
	combined[capacity - 1] = 123;
	draw.indexes = combined;
	draw.count = capacity;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && binding == 27 );
	assert( gpu[draw.buffer][draw.offset[3] + 2 * (capacity - 1)] == 123 );
	const auto combinedUploads = uploads;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && uploads == combinedUploads );
	assert( draw.uploadedBytes == 0 );
	// A silhouette may change without changing the model or the number of indices.
	combined[7] = 15;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && draw.uploadedBytes == capacity * 2 );
	assert( gpu[draw.buffer][draw.offset[3] + 2 * 7] == 15 );
	combined[7] = 0;
	assert( GLX_Stream_IQMRanges( &state, &draw ) && !draw.uploadedBytes );
	assert( gpu[draw.buffer][draw.offset[3] + 2 * 7] == 0 );
	draw.count++;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && uploads == combinedUploads + 1 );
	draw.count = capacity;
	combined[capacity - 1] = 65536;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && uploads == combinedUploads + 1 );
	GLX_IQMShutdown();

	// Fill the last two aligned ranges after the resident half has filled.
	// An overflow must leave the draw intact and force one synchronous frame.
	created = deleted = uploads = 0;
	cvar_t asyncMode = { 2 };
	r_glxAsyncSubmit = &asyncMode;
	auto &cache = iqm.slots[0].cache;
	constexpr unsigned half = TR_VERTEX_CACHE_BYTES / 2;
	xyz[0] = 45;
	draw.bytes[0] = sizeof( xyz[0] );
	draw.indexes = indices;
	draw.count = 3;
	// Start this slot before simulating earlier draws of the same frame.
	assert( GLX_IQMBegin( &state, iqm.slots[0] ) );
	cache.used = cache.uploaded = half;
	cache.transient = half - 64;
	assert( GLX_Stream_IQMRanges( &state, &draw ) );
	assert( draw.offset[0] == half + 32 && draw.offset[3] == half );
	assert( cache.used + cache.transient == TR_VERTEX_CACHE_BYTES );
	const unsigned fullUploads = uploads;
	const unsigned original = xyz[0];
	xyz[0] = 46;
	assert( !GLX_Stream_IQMRanges( &state, &draw ) && uploads == fullUploads );
	assert( !std::memcmp( gpu[1] + half + 32, &original, sizeof( original ) ) );
	assert( iqm.current.fallbacks == 1 && !iqm.failed );
	GLX_IQMFrameComplete();
	assert( !GLX_Stream_BeginAsyncFrame( &state, qtrue ) );
	assert( GLX_Stream_IQMRanges( &state, &draw ) );
	GLX_IQMFrameComplete();
	assert( GLX_Stream_BeginAsyncFrame( &state, qtrue ) );
	assert( GLX_Stream_IQMRanges( &state, &draw ) && draw.buffer == 1 );
	assert( cache.used == half && cache.transient == 64 && binding == 27 );
	assert( !std::memcmp( gpu[1] + draw.offset[0], xyz, draw.bytes[0] ) );
	GLX_IQMFrameComplete();
	GLX_IQMShutdown();
	return 0;
}
