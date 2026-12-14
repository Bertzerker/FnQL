// Standalone x64 fixture. Compile once with /DUSE_VULKAN, once with /DRENDERER_GLX.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(USE_VULKAN) == defined(RENDERER_GLX)
#error Select exactly one stencil renderer
#endif

#define SHADER_MAX_VERTEXES 2000
#define SHADER_MAX_INDEXES (6 * SHADER_MAX_VERTEXES)
#ifdef RENDERER_GLX
#include "../code/renderercommon/tr_glx_iqm_limits.h"
#define INDEX_CAPACITY (GLX_IQM_BATCH_SCALE * SHADER_MAX_INDEXES)
#else
#define INDEX_CAPACITY SHADER_MAX_INDEXES
#endif
#define ARRAY_LEN(x) ((int)(sizeof(x) / sizeof((x)[0])))
#define Com_Memset memset

typedef enum { qfalse, qtrue } qboolean;
typedef uint32_t glIndex_t;
typedef struct { int integer; } cvar_t;
typedef struct iqm_s iqmData_t;
typedef struct {
	iqmData_t *data;
	int first_vertex, num_vertexes, first_triangle, num_triangles;
	const struct iqmStencilEdge_s *stencilEdges;
} srfIQModel_t;
struct iqm_s {
	int num_triangles, num_surfaces;
	int *triangles;
	srfIQModel_t *surfaces;
	float *positions;
	int *influences;
};
static struct { int stencilBits; } glConfig;
static cvar_t enabled = { 1 }, *r_stencilEdges = &enabled;
static struct {
	int numVertexes, numIndexes, iqmVertexes, iqmIndexes, iqmSections;
	const srfIQModel_t *iqmOrder[16];
	float xyz[SHADER_MAX_VERTEXES*2][4];
	glIndex_t indexes[INDEX_CAPACITY];
	uint32_t guard;
} tess;

#include "../code/renderercommon/tr_iqm_stencil.h"

// Keep only the view/skin state read by the production worker functions.
#define IQM_SKIN_VERTICES 8
typedef unsigned char byte;
typedef float vec3_t[3], vec4_t[4];
typedef struct { vec3_t lightDir, shadowLightDir; } trRefEntity_t;
typedef struct {
	const trRefEntity_t *entity;
	const srfIQModel_t *surface;
	int start, sideStart, sideCount;
	vec3_t sideLight;
} iqmSkin_t;
static iqmSkin_t skins[2];
static struct { const trRefEntity_t *currentEntity; } backEnd;
static int rb_skinUsed;
static vec4_t rb_skinXYZ[IQM_SKIN_VERTICES] = {
	{0,0,0,1}, {1,0,0,1}, {0,1,0,1}, {1,1,0,1}, // square facing +Z
	{0,0,0,1}, {0,0,0,1}, {0,1,0,1}, {0,0,1,1}  // padding, triangle facing +X
};
static cvar_t mode;
#ifdef USE_VULKAN
static cvar_t *r_dlightMode = &mode;
#else
static int R_GetDlightMode( void ) { return mode.integer; }
#endif

static iqmSkin_t *RB_FindIQMSkin( const trRefEntity_t *ent, const srfIQModel_t *s, qboolean reserve ) {
	int i;
	assert( !reserve );
	for ( i = 0; i < ARRAY_LEN( skins ); ++i ) {
		if ( skins[i].surface == s && skins[i].entity == ent ) return &skins[i];
	}
	return NULL;
}

#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define VectorCompare(a,b) ((a)[0]==(b)[0] && (a)[1]==(b)[1] && (a)[2]==(b)[2])
#define VectorCopy(a,b) memcpy((b),(a),sizeof(vec3_t))
#define VectorScale(a,k,b) do { int n; for(n=0;n<3;n++) (b)[n]=(a)[n]*(k); } while(0)
#define VectorSubtract(a,b,c) do { int n; for(n=0;n<3;n++) (c)[n]=(a)[n]-(b)[n]; } while(0)
static void CrossProduct( const vec3_t a, const vec3_t b, vec3_t out ) {
	out[0] = a[1]*b[2] - a[2]*b[1];
	out[1] = a[2]*b[0] - a[0]*b[2];
	out[2] = a[0]*b[1] - a[1]*b[0];
}

#include "../code/renderercommon/tr_iqm_stencil_jobs.h"

static iqmStencilEdge_t storage[SHADER_MAX_INDEXES];
static glIndex_t expected[INDEX_CAPACITY];

// Independent reference for the old unsorted triangle walk, reverse scan,
// vertex traversal, capacity check and renderer-specific winding.
static int Legacy( const int *facing ) {
	static struct { int to, lit; } lists[SHADER_MAX_VERTEXES][MAX_EDGE_DEFS];
	int counts[SHADER_MAX_VERTEXES] = { 0 };
	int i, j, k, base = 0, out = 0;
	for ( i = 0; i < tess.iqmSections; ++i ) {
		const srfIQModel_t *s = tess.iqmOrder[i];
		const int *tri = s->data->triangles + 3 * s->first_triangle;
		for ( j = 0; j < s->num_triangles; ++j, tri += 3 ) {
			for ( k = 0; k < 3; ++k ) {
				int x = base + tri[k] - s->first_vertex;
				int y = base + tri[(k + 1) % 3] - s->first_vertex;
				int n = counts[x]++;
				assert( n < MAX_EDGE_DEFS );
				lists[x][n].to = y;
				lists[x][n].lit = facing[j];
			}
		}
		facing += s->num_triangles;
		base += s->num_vertexes;
	}
	assert( base == tess.numVertexes );
	for ( i = 0; i < base; ++i ) {
		for ( j = 0; j < counts[i]; ++j ) {
			int to = lists[i][j].to;
			if ( !lists[i][j].lit ) continue;
			for ( k = 0; k < counts[to]; ++k ) {
				if ( lists[to][k].to == i && lists[to][k].lit ) break;
			}
			if ( k < counts[to] ) continue;
			if ( out + 6 > INDEX_CAPACITY ) return out;
#ifdef USE_VULKAN
			expected[out++] = i;  expected[out++] = to;        expected[out++] = i + base;
			expected[out++] = to; expected[out++] = to + base; expected[out++] = i + base;
#else
			expected[out++] = i;  expected[out++] = i + base;  expected[out++] = to;
			expected[out++] = to; expected[out++] = i + base;  expected[out++] = to + base;
#endif
		}
	}
	return out;
}

static void Batch( const srfIQModel_t *first, const srfIQModel_t *second ) {
	tess.iqmSections = second ? 2 : 1;
	tess.iqmOrder[0] = first;
	tess.iqmOrder[1] = second;
	tess.iqmVertexes = first->num_vertexes + ( second ? second->num_vertexes : 0 );
	tess.iqmIndexes = 3 * ( first->num_triangles + ( second ? second->num_triangles : 0 ) );
	tess.numVertexes = tess.iqmVertexes;
	tess.numIndexes = tess.iqmIndexes;
}

static void Compare( const int *facing ) {
	int n;
	tess.numIndexes = tess.iqmIndexes;
	assert( R_UseIQMStencilEdges() );
	n = Legacy( facing );
	tess.guard = 0x1234abcd;
	R_CalcIQMStencilEdges( facing );
	assert( tess.guard == 0x1234abcd && tess.numIndexes == n );
	assert( memcmp( expected, tess.indexes, n * sizeof( glIndex_t ) ) == 0 );
}

static void TestOrderAndGuards( void ) {
	// Two open triangles and a closed tetrahedron. Draw the latter first.
	int tri[] = { 7,8,9, 9,8,10, 23,24,25, 23,26,24, 24,26,25, 25,26,23 };
	srfIQModel_t s[2];
	iqmData_t d = { 6, 2, tri, s, NULL, NULL };
	int mask, facing[6], i;
	s[0] = (srfIQModel_t){ &d, 7, 4, 0, 2, NULL };
	s[1] = (srfIQModel_t){ &d, 23, 4, 2, 4, NULL };
	glConfig.stencilBits = 3;
	assert( R_IQMStencilBytes( 6 ) == 0 );
	glConfig.stencilBits = 8;
	enabled.integer = 0;
	assert( R_IQMStencilBytes( 6 ) == 18 * sizeof( storage[0] ) );
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	assert( s[0].stencilEdges == storage && s[1].stencilEdges == storage + 6 );
	Batch( &s[1], &s[0] );
	assert( !R_UseIQMStencilEdges() );
	enabled.integer = 1;
	for ( mask = 0; mask < 64; ++mask ) {
		for ( i = 0; i < 6; ++i ) facing[i] = ( mask >> i ) & 1;
		Compare( facing );
	}
	Batch( &s[1], &s[0] );
	tess.numIndexes++;
	assert( !R_UseIQMStencilEdges() );
	tess.numIndexes--;
	tess.numVertexes++;
	assert( !R_UseIQMStencilEdges() );
	tess.numVertexes--;
	tess.iqmSections = 17;
	assert( !R_UseIQMStencilEdges() );
	tess.iqmSections = 0;
	assert( !R_UseIQMStencilEdges() );
	s[1].first_triangle = 0;
	s[1].num_triangles = 2;
	s[1].first_vertex = 7;
	d.num_triangles = 2;
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	Batch( &s[0], &s[1] );
	assert( s[0].stencilEdges && !s[1].stencilEdges && !R_UseIQMStencilEdges() );
	R_BuildIQMStencilEdges( &d, NULL, qfalse );
	assert( !s[0].stencilEdges && !s[1].stencilEdges );
}

static void TestUnsupportedEdges( void ) {
	int i, tri[3 * (MAX_EDGE_DEFS + 1)] = { 0,1,2, 1,0,3, 1,0,4 };
	srfIQModel_t s;
	iqmData_t d = { 3, 1, tri, &s, NULL, NULL };
	s = (srfIQModel_t){ &d, 0, 5, 0, 3, NULL };
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	assert( !s.stencilEdges ); // two reverse faces
	s.num_triangles = 1;
	s.num_vertexes = 2;
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	assert( !s.stencilEdges ); // index belongs to a different section
	for ( i = 0; i <= MAX_EDGE_DEFS; ++i ) {
		tri[3*i] = 0;
		tri[3*i + 1] = 2*i + 1;
		tri[3*i + 2] = 2*i + 2;
	}
	s.num_vertexes = 2 * (MAX_EDGE_DEFS + 1) + 1;
	d.num_triangles = MAX_EDGE_DEFS + 1;
	s.num_triangles = MAX_EDGE_DEFS;
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	assert( s.stencilEdges );
	s.num_triangles++;
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	assert( !s.stencilEdges );
}

static void TestTruncation( void ) {
	// More output than fits. Repeated same-directed edges have no reverse.
	static int tri[SHADER_MAX_INDEXES], facing[SHADER_MAX_INDEXES/3];
	int i, nt = INDEX_CAPACITY / 18 + 1;
	srfIQModel_t s;
	iqmData_t d = { nt, 1, tri, &s, NULL, NULL };
	assert( nt <= ARRAY_LEN( facing ) );
	s = (srfIQModel_t){ &d, 0, SHADER_MAX_VERTEXES, 0, nt, NULL };
	for ( i = 0; i < nt; ++i ) {
		int v = 3 * ( i % ( SHADER_MAX_VERTEXES / 3 ) );
		tri[3*i] = v + 2;
		tri[3*i + 1] = v;
		tri[3*i + 2] = v + 1;
		facing[i] = 1;
	}
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	Batch( &s, NULL );
	Compare( facing );
	assert( tess.numIndexes == INDEX_CAPACITY );
}

static void ExpectFallback( const vec3_t dir ) {
	glIndex_t saved[9];
	assert( tess.numIndexes == ARRAY_LEN( saved ) );
	memset( tess.indexes, 0xab, sizeof( saved ) );
	memcpy( saved, tess.indexes, sizeof( saved ) );
	assert( !RB_EmitPreparedIQMSides( dir ) );
	assert( tess.numIndexes == ARRAY_LEN( saved ) );
	assert( !memcmp( saved, tess.indexes, sizeof( saved ) ) );
}

static void TestPreparedSides( void ) {
	int tri[] = { 7,8,9, 9,8,10, 20,21,22 };
	srfIQModel_t s[2];
	iqmData_t d = { 3, 2, tri, s, NULL, NULL };
	trRefEntity_t ent = { {1,0,-1}, {2,0,1} };
	const vec3_t clamped = { 0.2f, 0, 0.1f };
	int pass;
	s[0] = (srfIQModel_t){ &d, 7, 4, 0, 2, NULL };
	s[1] = (srfIQModel_t){ &d, 20, 3, 2, 1, NULL };
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	backEnd.currentEntity = &ent;
	rb_skinUsed = IQM_SKIN_VERTICES;
	for ( pass = 2; pass >= 0; --pass ) {
		int facing[] = { pass < 2, pass == 0, pass == 0 };
		const float *dir = pass == 0 ? clamped : ent.lightDir;
		int n;
		mode.integer = pass == 0 ? 2 : 1;
		ent.lightDir[0] = pass == 2 ? -1.0f : 1.0f;
		rb_sideUsed = 0;
		skins[0] = (iqmSkin_t){ &ent, &s[0], 0, -1, 0, {0} };
		skins[1] = (iqmSkin_t){ &ent, &s[1], 5, -1, 0, {0} };
		RB_PlanIQMSides( &skins[0] );
		RB_PlanIQMSides( &skins[0] ); // repeated submission must not consume space
		RB_PlanIQMSides( &skins[1] );
		assert( skins[0].sideStart == 0 && skins[1].sideStart == 6 && rb_sideUsed == 9 );
		assert( VectorCompare( skins[0].sideLight, dir ) );
		// Workers can finish in any order. Emit in the batch's order.
		RB_BuildIQMSides( &skins[1] );
		RB_BuildIQMSides( &skins[0] );
		Batch( &s[1], &s[0] );
		n = Legacy( facing );
		assert( RB_EmitPreparedIQMSides( dir ) );
		assert( tess.numIndexes == n && !memcmp( tess.indexes, expected, n * sizeof( glIndex_t ) ) );
	}
	// Reject even if only the last section is stale. Keep input intact.
	Batch( &s[1], &s[0] );
	assert( skins[1].sideCount == 3 && skins[0].sideCount == 4 );
	skins[0].sideLight[0] = 1;
	ExpectFallback( clamped );
	skins[0].sideLight[0] = clamped[0];
	skins[0].surface = NULL;
	ExpectFallback( clamped );
	skins[0].surface = &s[0];
	skins[0].sideStart = -1;
	rb_sideUsed = ARRAY_LEN( rb_sideIds ) - 5;
	RB_PlanIQMSides( &skins[0] );
	assert( skins[0].sideStart == -1 );
	ExpectFallback( clamped );
}

static void TestSeams( void ) {
	// Vertex zero is padding. The first pair shares a geometric edge AB
	// with separate UV vertices. The optional third face also contains BA.
	int tri[] = { 1,2,3, 4,5,6, 7,8,9 };
	float pos[] = { 9,9,9, 0,0,0, 1,0,0, 0,1,0,
		1,0,0, 0,0,0, 0,-1,0, 1,0,0, 0,0,0, 0,0,1 };
	// The importer represents each distinct joint/weight tuple by an ID.
	int inf[] = { 0, 11,12,13, 12,11,14, 12,11,15 };
	int both[] = { 1,1 }, one[] = { 1,0 };
	srfIQModel_t s;
	iqmData_t d = { 3, 1, tri, &s, pos, inf };
	iqmStencilEdge_t paired[] = { {0,1,0,1}, {1,0,1,0}, {4,3,2,-1}, {6,7,3,-1} };
	int i;
	s = (srfIQModel_t){ &d, 1, 6, 0, 2, NULL };
	R_BuildIQMStencilEdges( &d, storage, qfalse );
	Batch( &s, NULL );
	Compare( both );
	assert( tess.numIndexes == 36 );

	R_BuildIQMStencilEdges( &d, storage, qtrue );
	assert( s.stencilEdges && storage[0].reverse == 1 && storage[3].reverse == 0 );
	R_CalcIQMStencilEdges( both );
	assert( tess.numIndexes == 24 ); // four outer edges remain
	Compare( one ); // edge still casts when only one face is lit
	assert( tess.numIndexes == 18 );

	inf[4] = 99;
	R_BuildIQMStencilEdges( &d, storage, qtrue );
	Compare( both );
	inf[4] = 12;
	pos[3 * 4] = 1.001f;
	R_BuildIQMStencilEdges( &d, storage, qtrue );
	Compare( both );
	pos[3 * 4] = 1;
	d.influences = NULL;
	R_BuildIQMStencilEdges( &d, storage, qtrue );
	Compare( both );
	d.influences = inf;
	d.positions = NULL;
	R_BuildIQMStencilEdges( &d, storage, qtrue );
	Compare( both );
	d.positions = pos;

	s.num_vertexes = 9;
	s.num_triangles = 3;
	R_BuildIQMStencilEdges( &d, storage, qtrue );
	assert( s.stencilEdges );
	for ( i = 0; i < 9; ++i ) assert( storage[i].reverse == -1 );
	// An existing index pair on the same line also prevents a new pairing.
	R_PairStencilSeams( paired, ARRAY_LEN( paired ), pos + 3, inf + 1, 9 );
	assert( paired[0].reverse == 1 && paired[1].reverse == 0 );
	assert( paired[2].reverse == -1 && paired[3].reverse == -1 );
}

#include "../code/renderercommon/tr_stencil.h"
static cvar_t transfer;
cvar_t *r_stencilTransfer = &transfer;
static stencilProfile_t diag;
stencilProfile_t *rb_stencilProfile = &diag;
#define VectorMA(a,k,b,c) do { int n; for(n=0;n<3;n++) (c)[n]=(a)[n]+(k)*(b)[n]; } while(0)
#include "../code/renderercommon/tr_stencil_volume.h"

// Compare ordered positions, not just counts. The two backends have opposite
// winding, and an in-place remap must never overwrite a later source point.
static void TestTransfers( void ) {
	static vec3_t reference[INDEX_CAPACITY];
	const vec3_t light = { 0.125f, -0.5f, 0.1f };
	const int n = SHADER_MAX_VERTEXES;
	int pass, i, j;
	transfer.integer = -1;
#ifdef RENDERER_GLX
	assert( R_StencilTransferMode() == 11 );
#else
	assert( R_StencilTransferMode() == 2 );
#endif
	for ( pass = 0; pass <= 15; ++pass ) {
		transfer.integer = pass;
		tess.numVertexes = n;
		tess.numIndexes = 0;
		tess.guard = 123456;
		memset( &diag, 0, sizeof( diag ) );
		for ( i = 0; i < n; ++i ) {
			for ( j = 0; j < 3; ++j ) tess.xyz[i][j] = (float)( i * ( 1 + j ) );
		}
		VectorCopy( tess.xyz[7], tess.xyz[n-1] );
		for ( i = 0; i < INDEX_CAPACITY / 6; ++i ) {
			R_EmitStencilSide( i%2 ? 7 : n-1, i%3 ? 0 : n-5 );
		}
		RB_ProjectStencilVolume( light );
		assert( tess.numVertexes == ( (pass & 2) ? ( (pass & 4) ? 3 : 4 ) : n ) );
		assert( tess.numIndexes == INDEX_CAPACITY && tess.guard == 123456 );
		assert( diag.sourceVerts == 2*n && diag.drawVerts == 2*tess.numVertexes );
		assert( diag.sides == INDEX_CAPACITY/6 );
		for ( i = 0; i < tess.numIndexes; ++i ) {
			assert( tess.indexes[i] < (unsigned)(2*tess.numVertexes) );
			if ( !pass ) {
				VectorCopy( tess.xyz[tess.indexes[i]], reference[i] );
			} else {
				assert( !memcmp( reference[i], tess.xyz[tess.indexes[i]], sizeof( vec3_t ) ) );
			}
		}
	}
	tess.numVertexes = n;
	tess.numIndexes = 0;
	RB_ProjectStencilVolume( light );
	assert( tess.numVertexes == n && tess.numIndexes == 0 );
	// A full ring has no unused vertices, no self-overwrite and no remap.
	for ( i = 0; i < n; ++i ) {
		tess.xyz[i][0] = (float)i;
		R_EmitStencilSide( i, (i+1)%n );
	}
	RB_ProjectStencilVolume( light );
	assert( tess.numVertexes == n && tess.indexes[6*(n-1)] == (unsigned)(n-1) );
}

int main( void ) {
	TestTransfers();
	TestOrderAndGuards();
	TestUnsupportedEdges();
	TestTruncation();
	TestPreparedSides();
	TestSeams();
	puts( "IQM stencil edge tests passed" );
	return 0;
}
