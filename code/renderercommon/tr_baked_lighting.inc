// Included once per renderer, in tr_bsp.c. ALB1 is produced by tools/lighting.
// No pointers into the temporary BSP or mask buffer escape level loading.
#include "tr_baked_lighting.h"
#include <math.h>

typedef struct {
	char key[64];
	unsigned width, height;
	const byte *mask;
	qboolean applied;
} bakedPage_t;

static struct {
	void *data;
	bakedPage_t pages[512];
	unsigned count, applied;
	int mode;
	float ao, sun;
	vec3_t direction;
	qboolean ready;
} baked;
static cvar_t *r_bakedLighting, *r_bakedAOStrength, *r_bakedSunStrength;

void R_RegisterBakedLighting( void ) {
	r_bakedLighting = ri.Cvar_Get( "r_bakedLighting", "0", CVAR_ARCHIVE_ND | CVAR_LATCH );
	ri.Cvar_CheckRange( r_bakedLighting, "0", "3", CV_INTEGER );
	ri.Cvar_SetDescription( r_bakedLighting, "Static lightmaps: 0 original, 1 baked AO, 2 baked sun, 3 both. With baked sun CSM keeps moving casters. Requires matching lighting/<map>.alb." );
	r_bakedAOStrength = ri.Cvar_Get( "r_bakedAOStrength", "0.22", CVAR_ARCHIVE_ND | CVAR_LATCH );
	ri.Cvar_CheckRange( r_bakedAOStrength, "0", "1", CV_FLOAT );
	ri.Cvar_SetDescription( r_bakedAOStrength, "Maximum ambient darkening when loading baked lightmaps." );
	r_bakedSunStrength = ri.Cvar_Get( "r_bakedSunStrength", "0.36", CVAR_ARCHIVE_ND | CVAR_LATCH );
	ri.Cvar_CheckRange( r_bakedSunStrength, "0", "1", CV_FLOAT );
	ri.Cvar_SetDescription( r_bakedSunStrength, "Maximum baked directional darkening on static lightmaps. Zero keeps normal CSM." );
}

static unsigned R_BakeU32( const byte *p ) {
	return p[0] | ((unsigned)p[1]<<8) | ((unsigned)p[2]<<16) | ((unsigned)p[3]<<24);
}

static unsigned R_BakeCRC( const byte *p, size_t bytes ) {
	unsigned table[256], crc = ~0u;
	for ( unsigned i = 0; i < 256; ++i ) {
		unsigned x = i;
		for ( int k = 0; k < 8; ++k )
			x = (x >> 1) ^ ((x & 1) ? 0xedb88320u : 0u);
		table[i] = x;
	}
	while ( bytes-- ) crc = (crc >> 8) ^ table[(crc ^ *p++) & 255];
	return ~crc;
}

static qboolean R_ParseBake( const byte *p, size_t n, unsigned mapCRC ) {
	if ( n < 28 || memcmp( p, "ALB1", 4 ) || R_BakeU32( p+4 ) != mapCRC ||
		R_BakeU32( p+12 ) != R_BakeCRC( p+16, n-16 ) ) return qfalse;
	baked.count = R_BakeU32( p+8 );
	if ( !baked.count || baked.count > ARRAY_LEN(baked.pages) ) return qfalse;
	for ( int k=0; k<3; ++k ) {
		unsigned bits = R_BakeU32( p+16+4*k );
		Com_Memcpy( &baked.direction[k], &bits, sizeof(float) );
	}
	if ( !(DotProduct(baked.direction,baked.direction) >= .99f &&
		   DotProduct(baked.direction,baked.direction) <= 1.01f) )
		baked.mode &= ~2;
	p += 28;
	n -= 28;
	for ( unsigned i=0; i<baked.count; ++i ) {
		bakedPage_t *page = &baked.pages[i];
		if ( n < 72 || !p[0] || !memchr( p, 0, 64 ) ) return qfalse;
		Com_Memcpy( page->key, p, 64 );
		if ( page->key[0] != '#' && Q_stricmpn( page->key, "maps/", 5 ) ) return qfalse;
		for ( unsigned j=0; j<i; ++j )
			if ( !Q_stricmp( page->key, baked.pages[j].key ) ) return qfalse;
		page->width = R_BakeU32( p+64 );
		page->height = R_BakeU32( p+68 );
		if ( !page->width || !page->height || page->width > 4096 || page->height > 4096 ) return qfalse;
		size_t bytes = 2u * page->width * page->height;
		if ( bytes > n-72 ) return qfalse;
		page->mask = p+72;
		p += 72+bytes;
		n -= 72+bytes;
	}
	return n == 0 ? qtrue : qfalse;
}

static void R_ApplyBakedPage( const char *key, byte *pixels, int w, int h, int stride ) {
	if ( !baked.data || !pixels || w<=0 || h<=0 ) return;
	for ( unsigned i=0; i<baked.count; ++i ) {
		bakedPage_t *page = &baked.pages[i];
		if ( (unsigned)w != page->width || (unsigned)h != page->height || Q_stricmp( page->key, key ) ) continue;
		const byte *mask = page->mask;
		for ( int j=0; j<w*h; ++j, mask+=2, pixels+=stride ) {
			const float factor = (1.f-baked.ao*mask[0]) * (1.f-baked.sun*mask[1]);
			for ( int c=0; c<3; ++c ) pixels[c] = (byte)(pixels[c]*factor + .5f);
		}
		if ( !page->applied ) {
			page->applied = qtrue;
			++baked.applied;
		}
		return;
	}
}

void R_ApplyBakedExternal( const char *name, byte *pixels, int width, int height ) {
	if ( baked.data ) {
		char key[MAX_QPATH];
		COM_StripExtension( name, key, sizeof(key) );
		R_ApplyBakedPage( key, pixels, width, height, 4 );
	}
}

static void R_BeginBakedLighting( const char *map, byte *bsp, int size, const lump_t *lightmaps ) {
	char path[MAX_QPATH];
	Com_Memset( &baked, 0, sizeof(baked) );
	if ( !r_bakedLighting || !r_bakedLighting->integer ) return;
	baked.mode = r_bakedLighting->integer;
	if ( !(r_bakedSunStrength->value > 0) ) baked.mode &= ~2;
	if ( strlen(map)+14 >= sizeof(path) ) return;
	Com_sprintf( path, sizeof(path), "lighting/%s.alb", map );
	int len = ri.FS_ReadFile( path, NULL );
	if ( len < 28 || len > 135000000 || ri.FS_ReadFile( path, &baked.data ) != len ||
		!baked.data || !R_ParseBake( (const byte *)baked.data, (size_t)len, R_BakeCRC(bsp,(size_t)size) ) ) {
		if ( baked.data ) ri.FS_FreeFile( baked.data );
		Com_Memset( &baked, 0, sizeof(baked) );
		ri.Printf( PRINT_WARNING, "Baked lighting: missing or invalid %s, using original lighting\n", path );
		return;
	}
	baked.ao = (baked.mode & 1) ? r_bakedAOStrength->value/255.f : 0;
	baked.sun = (baked.mode & 2) ? r_bakedSunStrength->value/255.f : 0;
	// FS_ReadFile returns a private, writable copy. Both packed and ordinary
	// internal lightmaps pass through this same input before their RGB shift.
	if ( !r_vertexLight->integer && glConfig.hardwareType != GLHW_PERMEDIA2 ) {
		const int bytes = LIGHTMAP_SIZE*LIGHTMAP_SIZE*3;
		for ( int i=0; i<lightmaps->filelen/bytes; ++i ) {
			char key[24];
			Com_sprintf( key, sizeof(key), "#%d", i );
			R_ApplyBakedPage( key, bsp+lightmaps->fileofs+i*bytes, LIGHTMAP_SIZE, LIGHTMAP_SIZE, 3 );
		}
	}
}

static void R_EndBakedLighting( void ) {
	if ( !baked.data ) return;
	ri.FS_FreeFile( baked.data );
	baked.data = NULL;
	for ( unsigned i=0; i<baked.count; ++i ) baked.pages[i].mask = NULL;
	baked.ready = (baked.mode & 2) && baked.applied == baked.count &&
		tr.worldSun.valid && DotProduct( baked.direction, tr.worldSun.directionToSun ) > .9999f ? qtrue : qfalse;
	ri.Printf( PRINT_ALL, "Baked lighting: mode %d, %u/%u atlases, moving-only CSM %d\n",
		baked.mode, baked.applied, baked.count, (int)baked.ready );
}

qboolean R_BakedSunActive( void ) { return baked.ready; }

// The moving-only atlas contains no BSP depth. Treat this extra layer as
// contact shading, fading each tap from 80 to 120 world units along the
// light ray. A zero scale gives full weight to the regular CSM comparison.
float R_BakedContactScale( float depthExtent ) {
	return baked.ready ? depthExtent / 40.0f : 0.0f;
}

// Only world faces have a reliable plane in world space here. In particular
// a ceiling directly below a pickup can be inside the contact range.
qboolean R_BakedSunBackface( const surfaceType_t *surface, const shader_t *shader, const vec3_t eye ) {
	const srfSurfaceFace_t *face;
	float sun;
	if ( !baked.ready || *surface != SF_FACE || shader->numDeforms || shader->remappedShader ) {
		return qfalse;
	}
	face = (const srfSurfaceFace_t *)surface;
	sun = DotProduct( face->plane.normal, tr.worldSun.directionToSun );
	if ( shader->cullType == CT_BACK_SIDED ||
		( shader->cullType == CT_TWO_SIDED && DotProduct( eye, face->plane.normal ) < face->plane.dist ) ) {
		sun = -sun;
	}
	return sun < -0.001f ? qtrue : qfalse;
}

// BSP triangles are clockwise. For a two-sided surface use the side actually
// seen by the viewer. Smoothed vertex normals cannot identify an overhang.
int R_BakedTriangleFacing( const vec3_t a, const vec3_t b, const vec3_t c, const vec3_t eye ) {
	vec3_t ab, ac, normal, view;
	float sun;
	VectorSubtract( b, a, ab );
	VectorSubtract( c, a, ac );
	CrossProduct( ac, ab, normal );
	sun = DotProduct( normal, tr.worldSun.directionToSun );
	if ( eye ) {
		VectorSubtract( eye, a, view );
		if ( DotProduct( view, normal ) < 0 ) sun = -sun;
	}
	return sun < 0 ? BAKED_AWAY_FROM_SUN : BAKED_TOWARD_SUN;
}

// Compact the existing receiver batch only, including overflow flushes.
// No effect on the original geometry, caster indices or model-space draws.
void R_FilterBakedReceivers( void ) {
	int i, count = 0;
	if ( !baked.ready || backEnd.currentEntity != &tr.worldEntity ) return;
	for ( i = 0; i + 2 < tess.numIndexes; i += 3 ) {
		const glIndex_t a = tess.indexes[i], b = tess.indexes[i+1], c = tess.indexes[i+2];
		if ( R_BakedTriangleFacing( tess.xyz[a], tess.xyz[b], tess.xyz[c],
				backEnd.viewParms.or.origin ) == BAKED_AWAY_FROM_SUN ) continue;
		tess.indexes[count++] = a;
		tess.indexes[count++] = b;
		tess.indexes[count++] = c;
	}
	tess.numIndexes = count;
}
