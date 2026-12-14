#ifndef TR_STENCIL_H
#define TR_STENCIL_H
extern cvar_t *r_stencilIQM, *r_stencilEdges, *r_stencilSeams, *r_stencilStats, *r_stencilTransfer;

// Use a common auto value because Cvars survive a renderer change.
enum {
	STENCIL_COMPACT = 1, STENCIL_REMAP = 2, STENCIL_SHARE = 4, STENCIL_IQM_BUFFER = 8
};
static inline int R_StencilTransferMode( void ) {
	if ( r_stencilTransfer->integer >= 0 ) return r_stencilTransfer->integer;
#ifdef RENDERER_GLX
	return STENCIL_COMPACT | STENCIL_REMAP | STENCIL_IQM_BUFFER;
#else
	return STENCIL_REMAP;
#endif
}

// Backend only. Workers never write counters into the active view.
typedef struct {
	int64_t timeUs, prepUs, joinUs, volumeUs, inlineUs;
	int workers, jobs, vertices, hits, misses, volumes, edgeHits, sideHits, viewTime, sides;
	int sourceVerts, drawVerts, xyzBytes, indexBytes, compact, streamed, uploadBytes;
} stencilProfile_t;
extern stencilProfile_t *rb_stencilProfile;
#if defined(_WIN64) && defined(USE_PMLIGHT) && ( defined(RENDERER_GLX) || defined(USE_VULKAN) )
qboolean RB_EmitPreparedIQMSides( const vec3_t lightDir );
#endif
#endif
