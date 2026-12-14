// Optional static visibility for the current BSP and its moving contact layer.
#ifndef FNQL_BAKED_LIGHTING_H
#define FNQL_BAKED_LIGHTING_H
void R_RegisterBakedLighting( void );
void R_ApplyBakedExternal( const char *name, byte *pixels, int width, int height );
qboolean R_BakedSunActive( void );
float R_BakedContactScale( float depthExtent );
qboolean R_BakedSunBackface( const surfaceType_t *surface, const shader_t *shader, const vec3_t eye );
void R_FilterBakedReceivers( void );
#define BAKED_TOWARD_SUN 1
#define BAKED_AWAY_FROM_SUN 2
int R_BakedTriangleFacing( const vec3_t a, const vec3_t b, const vec3_t c, const vec3_t eye );
#endif
