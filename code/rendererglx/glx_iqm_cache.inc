// Included in glx_stream.cpp, sharing its GL dispatch and binding tracker.
// Keep GPU storage unmapped. In particular on an external GPU a persistently
// mapped host array can mean a PCIe read on every pass of every draw.
#include "../renderercommon/tr_glx_iqm_limits.h"

struct IQMSlot {
	tr_vertex_cache_t cache;
	unsigned char *mirror;
	GLuint buffer;
	void *fence;
	bool validated;
};

struct IQMStats {
	unsigned draws, uploads, bytes, reused, repeated, fallbacks, submitMode;
};

static cvar_t *r_glxIQMCache, *r_glxIQMUpload, *r_glxAsyncSubmit;
static struct {
	IQMSlot slots[2];
	IQMStats current, last;
	unsigned slot;
	bool active, blocked, failed;
} iqm {};

static void GLX_IQMShutdown()
{
	for ( IQMSlot &slot : iqm.slots ) {
		if ( slot.fence ) {
			s_fns.DeleteSync( slot.fence );
		}
		if ( slot.buffer ) {
			s_fns.DeleteBuffers( 1, &slot.buffer );
		}
		delete[] slot.mirror;
	}
	std::memset( &iqm, 0, sizeof( iqm ) );
}

static bool GLX_IQMBegin( StreamState *state, IQMSlot &slot )
{
	if ( slot.fence ) {
		// Honor an existing fence even on the first frame after a mode change.
		GLenum result = s_fns.ClientWaitSync( slot.fence, 0, 0 );
		if ( result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED ) {
			iqm.failed = result != GL_TIMEOUT_EXPIRED;
			return false;
		}
		s_fns.DeleteSync( slot.fence );
		slot.fence = nullptr;
	}
	if ( !slot.buffer ) {
		slot.mirror = new (std::nothrow) unsigned char[TR_VERTEX_CACHE_BYTES];
		if ( !slot.mirror ) {
			iqm.failed = true;
			return false;
		}
		GLX_Stream_ClearGLErrors();
		s_fns.GenBuffers( 1, &slot.buffer );
		if ( !slot.buffer ) {
			iqm.failed = true;
			return false;
		}
		GLuint old = GLX_Stream_BindPreserving( state, slot.buffer );
		s_fns.BufferStorage( GL_ARRAY_BUFFER, TR_VERTEX_CACHE_BYTES, nullptr, GL_DYNAMIC_STORAGE_BIT );
		GLX_Stream_RestoreBinding( state, old );
		if ( GLX_Stream_GetGLError() != GL_NO_ERROR ) {
			iqm.failed = true;
			return false;
		}
	}
	tr_vertex_cache_begin( &slot.cache );
	iqm.active = true;
	return true;
}

static void GLX_IQMFrameComplete()
{
	if ( iqm.active ) {
		IQMSlot &slot = iqm.slots[iqm.slot];
		slot.cache.uploaded = slot.cache.used;
		iqm.current.reused = slot.cache.reused;
		iqm.current.repeated = slot.cache.repeated;
		// Only these unmapped buffers use ordered BufferSubData updates in
		// one context. The driver handles prior draws that reference the same
		// bytes. Never apply this to the persistently mapped stream ring.
		if ( iqm.current.submitMode != 2 ) {
			slot.fence = s_fns.FenceSync( GL_SYNC_GPU_COMMANDS_COMPLETE, 0 );
			if ( !slot.fence ) {
				iqm.failed = true;
			}
		}
	}
	iqm.last = iqm.current;
	iqm.current = {};
	iqm.blocked = iqm.active = false;
	iqm.slot ^= 1;
}

// Limit the change to steady-state IQM rendering. After a cache miss
// that required a fallback, resume normal polling for at least one frame.
qboolean GLX_Stream_BeginAsyncFrame( StreamState *state, qboolean allow )
{
	iqm.current.submitMode = 0;
	if ( !allow || !state || !r_glxAsyncSubmit || !r_glxAsyncSubmit->integer ||
		!iqm.last.draws || iqm.last.fallbacks || iqm.failed ||
		GLX_Stream_DrawEnabled( *state ) || ( state->r_glxStreamTess && state->r_glxStreamTess->integer ) ||
		!GLX_Stream_IQMRanges( state, nullptr ) ) {
		// Deferred errors belong to a frame with ignoreGLErrors enabled.
		// Report them once on exit before resuming the strict frame check.
		if ( state && iqm.last.submitMode ) {
			// A second stereo eye must keep its own errors for GL_CheckErrors.
			iqm.last.submitMode = 0;
			for ( int i = 0; i < 8; ++i ) {
				const GLenum err = GLX_Stream_GetGLError();
				if ( err == GL_NO_ERROR ) {
					break;
				}
				RI().Printf( PRINT_WARNING, "GLx: deferred GL error 0x%x during async submission.\n", unsigned( err ) );
			}
		}
		return qfalse;
	}
	iqm.current.submitMode = r_glxAsyncSubmit->integer;
	return qtrue;
}

void GLX_Stream_PrintIQMStats()
{
	const IQMStats &s = iqm.last;
	RI().Printf( PRINT_ALL, "glx: IQM cache draws %u uploads %u bytes %u reused %u repeated %u fallbacks %u failed %i\n",
		s.draws, s.uploads, s.bytes, s.reused, s.repeated, s.fallbacks, int( iqm.failed ) );
	RI().Printf( PRINT_ALL, "glx: async submit %u\n", s.submitMode );
}

qboolean GLX_Stream_IQMRanges( StreamState *state, glxIQMRanges_t *ranges )
{
	if ( ranges ) {
		ranges->uploadedBytes = 0;
	}
	if ( !r_glxIQMCache || !r_glxIQMCache->integer || !state->persistentMapped ||
		!state->syncReady || !s_fns.BufferSubData || !s_fns.BufferStorage || iqm.failed ) {
		return qfalse;
	}
	if ( !ranges ) {
		return qtrue; // client array locking decision before the first stage
	}
	IQMSlot &slot = iqm.slots[iqm.slot];
	if ( iqm.blocked || ( !iqm.active && !GLX_IQMBegin( state, slot ) ) ) {
		iqm.blocked = true;
		iqm.current.fallbacks++;
		return qfalse;
	}

	// Pack the actual draw's indices. A per-light subset can differ from
	// the original model mesh even with exactly the same vertex data.
	static uint16_t packed[GLX_IQM_BATCH_SCALE * SHADER_MAX_INDEXES + 1];
	const int count = ranges->count;
	if ( !ranges->indexes || count < 1 || count > GLX_IQM_BATCH_SCALE * SHADER_MAX_INDEXES ||
		tr_pack_indices( packed, ranges->indexes, count ) > 65535u ) {
		iqm.current.fallbacks++;
		return qfalse;
	}
	packed[count] = 0;
	auto &cache = slot.cache;
	const unsigned fixedStart = cache.used;
	const unsigned dynamicEnd = TR_VERTEX_CACHE_BYTES - cache.transient;
	bool ok = true;
	for ( int i = 0; i < 4; ++i ) {
		const void *src = i == 3 ? packed : ranges->attr[i];
		const unsigned bytes = i == 3 ? unsigned( ( count + 1 ) & ~1 ) * 2 : ranges->bytes[i];
		if ( !bytes ) {
			continue;
		}
		if ( !src || bytes > TR_VERTEX_CACHE_BYTES ) {
			ok = false;
			break;
		}
		const unsigned prior = cache.used + cache.transient;
		// A short stream can force a separate API call when the larger
		// arrays are already resident. Keep the same full byte comparison.
		unsigned offset = bytes < 1024u && !r_glxIQMUpload->integer ?
			~0u : tr_vertex_cache_store( &cache, slot.mirror, src, bytes );
		if ( offset == ~0u ) {
			// Small attributes and hash conflicts still need a stream range.
			const unsigned padded = ( bytes + 31u ) & ~31u;
			if ( padded > TR_VERTEX_CACHE_BYTES - prior ) {
				ok = false;
				break;
			}
			cache.transient += padded;
			offset = TR_VERTEX_CACHE_BYTES - cache.transient;
			std::memcpy( slot.mirror + offset, src, bytes );
		}
		if ( cache.used + cache.transient != prior ) {
			std::memset( slot.mirror + offset + bytes, 0, ( 0u - bytes ) & 31u );
		}
		ranges->offset[i] = offset;
	}
	// The cache only appends at the front and back. Coalesce each end
	// independently, even on partial fallback since it may contain new keys.
	const unsigned dynamicStart = TR_VERTEX_CACHE_BYTES - cache.transient;
	if ( cache.used != fixedStart || dynamicStart != dynamicEnd ) {
		const GLuint old = GLX_Stream_BindPreserving( state, slot.buffer );
		if ( cache.used != fixedStart ) {
			s_fns.BufferSubData( GL_ARRAY_BUFFER, fixedStart, cache.used - fixedStart, slot.mirror + fixedStart );
			iqm.current.uploads++;
		}
		if ( dynamicStart != dynamicEnd ) {
			s_fns.BufferSubData( GL_ARRAY_BUFFER, dynamicStart, dynamicEnd - dynamicStart, slot.mirror + dynamicStart );
			iqm.current.uploads++;
		}
		ranges->uploadedBytes = cache.used - fixedStart + dynamicEnd - dynamicStart;
		iqm.current.bytes += ranges->uploadedBytes;
		GLX_Stream_RestoreBinding( state, old );
		// Validate the first immutable-buffer update. Querying the driver on
		// every single draw serializes threaded GL implementations.
		if ( !slot.validated ) {
			if ( GLX_Stream_GetGLError() != GL_NO_ERROR ) {
				iqm.failed = true;
				ok = false;
			} else {
				slot.validated = true;
			}
		}
	}
	if ( !ok ) {
		iqm.current.fallbacks++;
		return qfalse;
	}
	ranges->buffer = slot.buffer;
	// A frame with only auxiliary geometry cannot qualify the next frame
	// for deferred GL error checks. Storage and fallback counts are shared.
	if ( !ranges->auxiliary ) {
		iqm.current.draws++;
	}
	return qtrue;
}
