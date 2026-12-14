/*
===========================================================================
Copyright (C) 2026 FnQL contributors

This file is part of FnQL.

FnQL is free software; you can redistribute it and/or modify it under the
terms of the GNU General Public License as published by the Free Software
Foundation; either version 2 of the License, or (at your option) any later
version.
===========================================================================
*/

#include "tr_vector_font.h"
#include "ql_font_text.h"
#include "../qcommon/puff.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifdef BUILD_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#endif

#define WOFF_SIGNATURE 0x774F4646u /* 'wOFF' */
#define WOFF_HEADER_SIZE 44u
#define WOFF_ENTRY_SIZE 20u
#define SFNT_HEADER_SIZE 12u
#define SFNT_ENTRY_SIZE 16u
#define WOFF_MAX_TABLES 256u
#define WOFF_MAX_SFNT_SIZE ( 64u * 1024u * 1024u )

#define R_VFONT_MAX_FACES 16
#define R_VFONT_SVG_OVERSAMPLE 16

static int vfontStricmp( const char *a, const char *b ) {
	while ( *a && *b ) {
		int ca = tolower( (unsigned char)*a );
		int cb = tolower( (unsigned char)*b );
		if ( ca != cb ) return ca - cb;
		++a;
		++b;
	}
	return tolower( (unsigned char)*a ) - tolower( (unsigned char)*b );
}

static int vfontStristr( const char *haystack, const char *needle ) {
	size_t nLen;
	if ( !haystack || !needle || !needle[0] ) return 0;
	nLen = strlen( needle );
	for ( ; *haystack; ++haystack ) {
		size_t i;
		for ( i = 0; i < nLen; ++i ) {
			if ( !haystack[i] ) return 0;
			if ( tolower( (unsigned char)haystack[i] ) != tolower( (unsigned char)needle[i] ) ) {
				break;
			}
		}
		if ( i == nLen ) return 1;
	}
	return 0;
}

static uint16_t vfontReadBE16( const uint8_t *p ) {
	return (uint16_t)( ( (uint16_t)p[0] << 8 ) | (uint16_t)p[1] );
}

static uint32_t vfontReadBE32( const uint8_t *p ) {
	return ( (uint32_t)p[0] << 24 ) | ( (uint32_t)p[1] << 16 ) |
		( (uint32_t)p[2] << 8 ) | (uint32_t)p[3];
}

static void vfontWriteBE16( uint8_t *p, uint16_t v ) {
	p[0] = (uint8_t)( ( v >> 8 ) & 0xffu );
	p[1] = (uint8_t)( v & 0xffu );
}

static void vfontWriteBE32( uint8_t *p, uint32_t v ) {
	p[0] = (uint8_t)( ( v >> 24 ) & 0xffu );
	p[1] = (uint8_t)( ( v >> 16 ) & 0xffu );
	p[2] = (uint8_t)( ( v >> 8 ) & 0xffu );
	p[3] = (uint8_t)( v & 0xffu );
}

int R_VectorFontIsWOFF( const uint8_t *data, int dataSize ) {
	if ( !data || dataSize < (int)WOFF_HEADER_SIZE ) {
		return 0;
	}
	return vfontReadBE32( data ) == WOFF_SIGNATURE;
}

typedef struct {
	uint32_t tag;
	uint32_t offset;
	uint32_t compLength;
	uint32_t origLength;
	uint32_t origChecksum;
	uint32_t sfntOffset;
} woffTableDir_t;

int R_VectorFontUnpackWOFF( const uint8_t *woffData, int woffSize,
	uint8_t **outSfntData, int *outSfntSize ) {
	uint32_t signature, flavor, declaredLen, totalSfntSize;
	uint16_t numTables;
	uint32_t dirBytes, dataCursor, i;
	uint16_t maxPow2, entrySelector;
	woffTableDir_t *tables;
	uint8_t *sfnt;

	if ( outSfntData ) *outSfntData = NULL;
	if ( outSfntSize ) *outSfntSize = 0;
	if ( !woffData || woffSize < (int)WOFF_HEADER_SIZE || !outSfntData || !outSfntSize ) {
		return 0;
	}

	signature = vfontReadBE32( woffData + 0 );
	flavor = vfontReadBE32( woffData + 4 );
	declaredLen = vfontReadBE32( woffData + 8 );
	numTables = vfontReadBE16( woffData + 12 );
	totalSfntSize = vfontReadBE32( woffData + 16 );

	if ( signature != WOFF_SIGNATURE || numTables == 0 || numTables > WOFF_MAX_TABLES ) {
		return 0;
	}
	if ( declaredLen > (uint32_t)woffSize || declaredLen < WOFF_HEADER_SIZE ) {
		return 0;
	}

	dirBytes = (uint32_t)numTables * WOFF_ENTRY_SIZE;
	if ( WOFF_HEADER_SIZE + dirBytes > (uint32_t)woffSize ) {
		return 0;
	}

	tables = (woffTableDir_t *)calloc( numTables, sizeof( woffTableDir_t ) );
	if ( !tables ) {
		return 0;
	}

	dataCursor = SFNT_HEADER_SIZE + (uint32_t)numTables * SFNT_ENTRY_SIZE;
	for ( i = 0; i < (uint32_t)numTables; ++i ) {
		const uint8_t *ent = woffData + WOFF_HEADER_SIZE + i * WOFF_ENTRY_SIZE;
		uint32_t paddedOrig;

		tables[i].tag = vfontReadBE32( ent + 0 );
		tables[i].offset = vfontReadBE32( ent + 4 );
		tables[i].compLength = vfontReadBE32( ent + 8 );
		tables[i].origLength = vfontReadBE32( ent + 12 );
		tables[i].origChecksum = vfontReadBE32( ent + 16 );

		if ( tables[i].compLength > tables[i].origLength ) {
			free( tables );
			return 0;
		}
		if ( tables[i].origLength > WOFF_MAX_SFNT_SIZE ) {
			free( tables );
			return 0;
		}
		if ( tables[i].offset > (uint32_t)woffSize ||
			tables[i].compLength > (uint32_t)woffSize - tables[i].offset ) {
			free( tables );
			return 0;
		}

		paddedOrig = ( tables[i].origLength + 3u ) & ~3u;
		if ( paddedOrig > WOFF_MAX_SFNT_SIZE - dataCursor ) {
			free( tables );
			return 0;
		}
		tables[i].sfntOffset = dataCursor;
		dataCursor += paddedOrig;
	}

	if ( totalSfntSize < dataCursor ) {
		totalSfntSize = dataCursor;
	}
	if ( totalSfntSize > WOFF_MAX_SFNT_SIZE ) {
		free( tables );
		return 0;
	}

	sfnt = (uint8_t *)calloc( 1, totalSfntSize );
	if ( !sfnt ) {
		free( tables );
		return 0;
	}

	maxPow2 = 1;
	entrySelector = 0;
	while ( (uint16_t)( maxPow2 * 2u ) <= numTables ) {
		maxPow2 = (uint16_t)( maxPow2 * 2u );
		++entrySelector;
	}

	vfontWriteBE32( sfnt + 0, flavor );
	vfontWriteBE16( sfnt + 4, numTables );
	vfontWriteBE16( sfnt + 6, (uint16_t)( maxPow2 * 16u ) );
	vfontWriteBE16( sfnt + 8, entrySelector );
	vfontWriteBE16( sfnt + 10, (uint16_t)( (uint32_t)numTables * 16u - (uint32_t)maxPow2 * 16u ) );

	for ( i = 0; i < (uint32_t)numTables; ++i ) {
		uint8_t *rec = sfnt + SFNT_HEADER_SIZE + i * SFNT_ENTRY_SIZE;
		uint8_t *dst = sfnt + tables[i].sfntOffset;
		const uint8_t *src = woffData + tables[i].offset;

		vfontWriteBE32( rec + 0, tables[i].tag );
		vfontWriteBE32( rec + 4, tables[i].origChecksum );
		vfontWriteBE32( rec + 8, tables[i].sfntOffset );
		vfontWriteBE32( rec + 12, tables[i].origLength );

		if ( tables[i].compLength == tables[i].origLength ) {
			memcpy( dst, src, tables[i].origLength );
		} else {
			/* WOFF1 wraps compressed table data with a 2-byte zlib CMF/FLG header and 4-byte Adler-32 trailer. */
			uint32_t destLen = tables[i].origLength;
			uint32_t compPayloadLen;
			const uint8_t *deflateSrc;
			int32_t rc;

			if ( tables[i].compLength < 6u ) {
				free( sfnt );
				free( tables );
				return 0;
			}
			if ( ( src[0] & 0x0fu ) != 8u || ( ( ( (uint16_t)src[0] << 8 ) | src[1] ) % 31u ) != 0u ) {
				free( sfnt );
				free( tables );
				return 0;
			}
			deflateSrc = src + 2u;
			compPayloadLen = tables[i].compLength - 6u;
			rc = puff( dst, &destLen, (uint8_t *)deflateSrc, &compPayloadLen );
			if ( rc != 0 || destLen != tables[i].origLength ) {
				free( sfnt );
				free( tables );
				return 0;
			}
		}
	}

	free( tables );
	*outSfntData = sfnt;
	*outSfntSize = (int)totalSfntSize;
	return 1;
}

typedef struct {
	char familyTag[64];
	int bold;
	uint8_t *fontBuffer;
	int fontBufferSize;
#ifdef BUILD_FREETYPE
	FT_Face face;
#endif
	int valid;
} vfontEntry_t;

typedef struct {
	int initialized;
#ifdef BUILD_FREETYPE
	FT_Library library;
#endif
	vfontEntry_t faces[R_VFONT_MAX_FACES];
	int numFaces;
	rVectorFileReadFn_t fileReadFn;
	rVectorFileFreeFn_t fileFreeFn;
	int standaloneDefaultsAttempted;
} vfontState_t;

static vfontState_t vfontState;

static int vfontStdioReadFile( const char *path, uint8_t **outData, int *outSize ) {
	FILE *f;
	long len;
	uint8_t *buf;

	if ( outData ) *outData = NULL;
	if ( outSize ) *outSize = 0;
	if ( !path || !path[0] ) return 0;
	f = fopen( path, "rb" );
	if ( !f ) return 0;
	if ( fseek( f, 0, SEEK_END ) != 0 ) {
		fclose( f );
		return 0;
	}
	len = ftell( f );
	if ( len <= 0 || len > (long)WOFF_MAX_SFNT_SIZE ) {
		fclose( f );
		return 0;
	}
	if ( fseek( f, 0, SEEK_SET ) != 0 ) {
		fclose( f );
		return 0;
	}
	buf = (uint8_t *)malloc( (size_t)len );
	if ( !buf ) {
		fclose( f );
		return 0;
	}
	if ( (long)fread( buf, 1, (size_t)len, f ) != len ) {
		free( buf );
		fclose( f );
		return 0;
	}
	fclose( f );
	*outData = buf;
	*outSize = (int)len;
	return 1;
}

static void vfontStdioFreeFile( uint8_t *data ) {
	free( data );
}

int R_VectorFontInit( void ) {
	if ( vfontState.initialized ) {
		return 1;
	}
#ifdef BUILD_FREETYPE
	if ( FT_Init_FreeType( &vfontState.library ) != 0 ) {
		vfontState.library = NULL;
		return 0;
	}
#endif
	vfontState.initialized = 1;
	return 1;
}

void R_VectorFontClearFaces( void ) {
	int i;
	for ( i = 0; i < R_VFONT_MAX_FACES; ++i ) {
		if ( vfontState.faces[i].valid ) {
#ifdef BUILD_FREETYPE
			if ( vfontState.faces[i].face ) {
				FT_Done_Face( vfontState.faces[i].face );
				vfontState.faces[i].face = NULL;
			}
#endif
			free( vfontState.faces[i].fontBuffer );
			memset( &vfontState.faces[i], 0, sizeof( vfontState.faces[i] ) );
		}
	}
	vfontState.numFaces = 0;
	vfontState.standaloneDefaultsAttempted = 0;
}

void R_VectorFontShutdown( void ) {
	R_VectorFontClearFaces();
#ifdef BUILD_FREETYPE
	if ( vfontState.library ) {
		FT_Done_FreeType( vfontState.library );
		vfontState.library = NULL;
	}
#endif
	vfontState.initialized = 0;
	vfontState.fileReadFn = NULL;
	vfontState.fileFreeFn = NULL;
}

void R_VectorFontSetFileLoader( rVectorFileReadFn_t readFn, rVectorFileFreeFn_t freeFn ) {
	vfontState.fileReadFn = readFn;
	vfontState.fileFreeFn = freeFn;
}

static int vfontFindSlotForTag( const char *familyTag, int bold ) {
	if ( vfontStricmp( familyTag, "normal" ) == 0 && !bold ) return R_VFONT_SLOT_NORMAL;
	if ( vfontStricmp( familyTag, "sans" ) == 0 && !bold ) return R_VFONT_SLOT_SANS;
	if ( vfontStricmp( familyTag, "mono" ) == 0 && !bold ) return R_VFONT_SLOT_MONO;
	if ( vfontStricmp( familyTag, "fallback" ) == 0 && !bold ) return R_VFONT_SLOT_FALLBACK;
	if ( vfontStricmp( familyTag, "win-fallback" ) == 0 && !bold ) return R_VFONT_SLOT_WIN_FALLBACK;
	return -1;
}

int R_VectorFontRegisterMemory( const char *familyTag, int bold,
	const uint8_t *data, int size ) {
	uint8_t *ownedBuf = NULL;
	int ownedSize = 0;
	int targetIdx = -1;
	int i;

	if ( !familyTag || !familyTag[0] || !data || size <= 0 ) {
		return -1;
	}
	if ( !R_VectorFontInit() ) {
		return -1;
	}

	if ( R_VectorFontIsWOFF( data, size ) ) {
		if ( !R_VectorFontUnpackWOFF( data, size, &ownedBuf, &ownedSize ) ) {
			return -1;
		}
	} else {
		ownedBuf = (uint8_t *)malloc( (size_t)size );
		if ( !ownedBuf ) {
			return -1;
		}
		memcpy( ownedBuf, data, (size_t)size );
		ownedSize = size;
	}

	targetIdx = vfontFindSlotForTag( familyTag, bold );
	if ( targetIdx < 0 ) {
		for ( i = R_VFONT_SLOT_COUNT; i < R_VFONT_MAX_FACES; ++i ) {
			if ( vfontState.faces[i].valid &&
				vfontStricmp( vfontState.faces[i].familyTag, familyTag ) == 0 &&
				vfontState.faces[i].bold == ( bold ? 1 : 0 ) ) {
				targetIdx = i;
				break;
			}
			if ( !vfontState.faces[i].valid && targetIdx < 0 ) {
				targetIdx = i;
			}
		}
	}
	if ( targetIdx < 0 || targetIdx >= R_VFONT_MAX_FACES ) {
		free( ownedBuf );
		return -1;
	}

	if ( vfontState.faces[targetIdx].valid ) {
#ifdef BUILD_FREETYPE
		if ( vfontState.faces[targetIdx].face ) {
			FT_Done_Face( vfontState.faces[targetIdx].face );
			vfontState.faces[targetIdx].face = NULL;
		}
#endif
		free( vfontState.faces[targetIdx].fontBuffer );
		memset( &vfontState.faces[targetIdx], 0, sizeof( vfontState.faces[targetIdx] ) );
	}

#ifdef BUILD_FREETYPE
	{
		FT_Face face = NULL;
		if ( FT_New_Memory_Face( vfontState.library, ownedBuf, ownedSize, 0, &face ) != 0 ) {
			free( ownedBuf );
			return -1;
		}
		vfontState.faces[targetIdx].face = face;
	}
#endif

	snprintf( vfontState.faces[targetIdx].familyTag,
		sizeof( vfontState.faces[targetIdx].familyTag ), "%s", familyTag );
	vfontState.faces[targetIdx].bold = bold ? 1 : 0;
	vfontState.faces[targetIdx].fontBuffer = ownedBuf;
	vfontState.faces[targetIdx].fontBufferSize = ownedSize;
	vfontState.faces[targetIdx].valid = 1;
	if ( targetIdx >= vfontState.numFaces ) {
		vfontState.numFaces = targetIdx + 1;
	}
	return targetIdx;
}

int R_VectorFontLoadFromPath( const char *familyTag, int bold, const char *path ) {
	uint8_t *raw = NULL;
	int rawSize = 0;
	int rc;

	if ( !path || !path[0] ) {
		return -1;
	}
	if ( vfontState.fileReadFn ) {
		if ( !vfontState.fileReadFn( path, &raw, &rawSize ) ) {
			return -1;
		}
		rc = R_VectorFontRegisterMemory( familyTag, bold, raw, rawSize );
		if ( vfontState.fileFreeFn ) {
			vfontState.fileFreeFn( raw );
		}
		return rc;
	}
	if ( !vfontStdioReadFile( path, &raw, &rawSize ) ) {
		return -1;
	}
	rc = R_VectorFontRegisterMemory( familyTag, bold, raw, rawSize );
	vfontStdioFreeFile( raw );
	return rc;
}

int R_VectorFontHasSlot( int slotIndex ) {
	if ( slotIndex < 0 || slotIndex >= R_VFONT_MAX_FACES ) return 0;
	return vfontState.faces[slotIndex].valid;
}

static void vfontEnsureStandaloneDefaults( void ) {
	int i;
	if ( vfontState.standaloneDefaultsAttempted ) return;
	for ( i = 0; i < R_VFONT_MAX_FACES; ++i ) {
		if ( vfontState.faces[i].valid ) {
			vfontState.standaloneDefaultsAttempted = 1;
			return;
		}
	}
	vfontState.standaloneDefaultsAttempted = 1;
#ifdef _WIN32
	{
		char winDir[MAX_PATH];
		char path[MAX_PATH + 64];
		UINT len = GetWindowsDirectoryA( winDir, sizeof( winDir ) );
		if ( len > 0 && len < sizeof( winDir ) ) {
			snprintf( path, sizeof( path ), "%s\\Fonts\\segoeui.ttf", winDir );
			if ( R_VectorFontLoadFromPath( "sans", 0, path ) < 0 ) {
				snprintf( path, sizeof( path ), "%s\\Fonts\\arial.ttf", winDir );
				R_VectorFontLoadFromPath( "sans", 0, path );
			}
			snprintf( path, sizeof( path ), "%s\\Fonts\\segoeuib.ttf", winDir );
			if ( R_VectorFontLoadFromPath( "sans", 1, path ) < 0 ) {
				snprintf( path, sizeof( path ), "%s\\Fonts\\arialbd.ttf", winDir );
				R_VectorFontLoadFromPath( "sans", 1, path );
			}
			snprintf( path, sizeof( path ), "%s\\Fonts\\consola.ttf", winDir );
			R_VectorFontLoadFromPath( "mono", 0, path );
			snprintf( path, sizeof( path ), "%s\\Fonts\\arialbd.ttf", winDir );
			R_VectorFontLoadFromPath( "normal", 0, path );
		}
	}
#else
	R_VectorFontLoadFromPath( "sans", 0, "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf" );
	R_VectorFontLoadFromPath( "sans", 1, "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" );
	R_VectorFontLoadFromPath( "mono", 0, "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf" );
#endif
}

static int vfontSelectSlotForStyle( const rVectorTextStyle_t *style, int *outSyntheticBold ) {
	const char *fam = ( style && style->fontFamily[0] ) ? style->fontFamily : "sans";
	int wantBold = ( style && style->fontWeight >= 600 ) ? 1 : 0;
	int fallbackOrder[4] = {
		R_VFONT_SLOT_SANS,
		R_VFONT_SLOT_NORMAL,
		R_VFONT_SLOT_MONO,
		R_VFONT_SLOT_WIN_FALLBACK
	};
	int i;

	vfontEnsureStandaloneDefaults();
	if ( outSyntheticBold ) *outSyntheticBold = 0;

	/* First check custom family exact/substring match (respecting bold when available). */
	for ( i = R_VFONT_MAX_FACES - 1; i >= 0; --i ) {
		if ( !vfontState.faces[i].valid ) continue;
		if ( vfontStricmp( fam, vfontState.faces[i].familyTag ) == 0 &&
			vfontState.faces[i].bold == wantBold ) {
			return i;
		}
	}
	for ( i = R_VFONT_MAX_FACES - 1; i >= 0; --i ) {
		if ( !vfontState.faces[i].valid ) continue;
		if ( vfontStristr( fam, vfontState.faces[i].familyTag ) &&
			vfontState.faces[i].bold == wantBold ) {
			return i;
		}
	}

	if ( vfontStristr( fam, "mono" ) || vfontStristr( fam, "consola" ) ||
		vfontStristr( fam, "courier" ) || vfontStristr( fam, "code" ) ) {
		fallbackOrder[0] = R_VFONT_SLOT_MONO;
		fallbackOrder[1] = R_VFONT_SLOT_SANS;
	} else if ( vfontStristr( fam, "handel" ) || vfontStristr( fam, "quake" ) ||
		vfontStristr( fam, "display" ) || vfontStristr( fam, "serif" ) ) {
		fallbackOrder[0] = R_VFONT_SLOT_NORMAL;
		fallbackOrder[1] = R_VFONT_SLOT_SANS;
	}

	if ( wantBold ) {
		for ( i = 0; i < 4; ++i ) {
			int j;
			const char *tag = NULL;
			if ( fallbackOrder[i] == R_VFONT_SLOT_NORMAL ) tag = "normal";
			else if ( fallbackOrder[i] == R_VFONT_SLOT_SANS ) tag = "sans";
			else if ( fallbackOrder[i] == R_VFONT_SLOT_MONO ) tag = "mono";
			if ( tag ) {
				for ( j = 0; j < R_VFONT_MAX_FACES; ++j ) {
					if ( vfontState.faces[j].valid && vfontState.faces[j].bold &&
						vfontStricmp( vfontState.faces[j].familyTag, tag ) == 0 ) {
						return j;
					}
				}
			}
		}
	}

	for ( i = 0; i < 4; ++i ) {
		if ( vfontState.faces[fallbackOrder[i]].valid ) {
			if ( outSyntheticBold && wantBold && !vfontState.faces[fallbackOrder[i]].bold ) {
				*outSyntheticBold = 1;
			}
			return fallbackOrder[i];
		}
	}
	for ( i = 0; i < R_VFONT_MAX_FACES; ++i ) {
		if ( vfontState.faces[i].valid ) {
			if ( outSyntheticBold && wantBold && !vfontState.faces[i].bold ) {
				*outSyntheticBold = 1;
			}
			return i;
		}
	}
	return -1;
}

#ifdef BUILD_FREETYPE
static FT_Face vfontGetFace( int slotIndex ) {
	if ( slotIndex < 0 || slotIndex >= R_VFONT_MAX_FACES ) return NULL;
	if ( !vfontState.faces[slotIndex].valid ) return NULL;
	return vfontState.faces[slotIndex].face;
}

static int vfontSetFacePixelSize( FT_Face face, int scaleTenths ) {
	int charSize26Dot6;
	if ( !face || scaleTenths <= 0 ) return 0;
	charSize26Dot6 = QL_FontFaceCharSize26Dot6(
		scaleTenths, face->units_per_EM, face->ascender, face->descender );
	return FT_Set_Char_Size( face, 0, charSize26Dot6, 72, 72 ) == 0;
}

static int vfontSetFaceSvgSize( FT_Face face, float fontSize ) {
	int scaleTenths;
	float emPixels;
	FT_F26Dot6 charSize;

	if ( !face || fontSize <= 0.0f ) return 0;
	/* SVG font-size specifies EM height directly in user units. Use 16x oversampling to eliminate 26.6 grid rounding. */
	emPixels = fontSize * (float)R_VFONT_SVG_OVERSAMPLE;
	scaleTenths = (int)( emPixels * 10.0f + 0.5f );
	if ( scaleTenths < 10 ) scaleTenths = 10;
	charSize = (FT_F26Dot6)( emPixels * 64.0f + 0.5f );
	if ( charSize < 64 ) charSize = 64;
	return FT_Set_Char_Size( face, 0, charSize, 72, 72 ) == 0;
}

typedef struct {
	const rVectorOutlineSink_t *sink;
	float originX;
	float originY;
	int openSubpath;
} vfontDecomposeCtx_t;

static float vfontCoordX( FT_Pos v, float ox ) {
	return ox + ( (float)v / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
}

static float vfontCoordY( FT_Pos v, float oy ) {
	return oy - ( (float)v / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
}

static int vfontDecomposeMoveTo( const FT_Vector *to, void *user ) {
	vfontDecomposeCtx_t *ctx = (vfontDecomposeCtx_t *)user;
	if ( ctx->openSubpath && ctx->sink->closePath ) {
		ctx->sink->closePath( ctx->sink->userPtr );
	}
	ctx->openSubpath = 1;
	if ( ctx->sink->moveTo ) {
		ctx->sink->moveTo( ctx->sink->userPtr,
			vfontCoordX( to->x, ctx->originX ),
			vfontCoordY( to->y, ctx->originY ) );
	}
	return 0;
}

static int vfontDecomposeLineTo( const FT_Vector *to, void *user ) {
	vfontDecomposeCtx_t *ctx = (vfontDecomposeCtx_t *)user;
	if ( ctx->sink->lineTo ) {
		ctx->sink->lineTo( ctx->sink->userPtr,
			vfontCoordX( to->x, ctx->originX ),
			vfontCoordY( to->y, ctx->originY ) );
	}
	return 0;
}

static int vfontDecomposeConicTo( const FT_Vector *control, const FT_Vector *to, void *user ) {
	vfontDecomposeCtx_t *ctx = (vfontDecomposeCtx_t *)user;
	if ( ctx->sink->quadTo ) {
		ctx->sink->quadTo( ctx->sink->userPtr,
			vfontCoordX( control->x, ctx->originX ),
			vfontCoordY( control->y, ctx->originY ),
			vfontCoordX( to->x, ctx->originX ),
			vfontCoordY( to->y, ctx->originY ) );
	}
	return 0;
}

static int vfontDecomposeCubicTo( const FT_Vector *control1, const FT_Vector *control2,
	const FT_Vector *to, void *user ) {
	vfontDecomposeCtx_t *ctx = (vfontDecomposeCtx_t *)user;
	if ( ctx->sink->cubicTo ) {
		ctx->sink->cubicTo( ctx->sink->userPtr,
			vfontCoordX( control1->x, ctx->originX ),
			vfontCoordY( control1->y, ctx->originY ),
			vfontCoordX( control2->x, ctx->originX ),
			vfontCoordY( control2->y, ctx->originY ),
			vfontCoordX( to->x, ctx->originX ),
			vfontCoordY( to->y, ctx->originY ) );
	}
	return 0;
}

static FT_Face vfontResolveGlyphFace( int primarySlot, uint32_t codepoint, FT_UInt *outGlyphIdx ) {
	FT_Face primary = vfontGetFace( primarySlot );
	FT_UInt gIdx;
	int i;

	if ( primary ) {
		gIdx = FT_Get_Char_Index( primary, codepoint );
		if ( gIdx != 0 ) {
			if ( outGlyphIdx ) *outGlyphIdx = gIdx;
			return primary;
		}
	}
	for ( i = 0; i < R_VFONT_MAX_FACES; ++i ) {
		FT_Face cand = vfontGetFace( i );
		if ( !cand || cand == primary ) continue;
		gIdx = FT_Get_Char_Index( cand, codepoint );
		if ( gIdx != 0 ) {
			if ( outGlyphIdx ) *outGlyphIdx = gIdx;
			return cand;
		}
	}
	if ( outGlyphIdx ) *outGlyphIdx = 0;
	return primary;
}
#endif

int R_VectorFontMeasureSvgRun( const char *utf8Text, const rVectorTextStyle_t *style,
	float *outAdvance, float *outAscent, float *outDescent ) {
	if ( outAdvance ) *outAdvance = 0.0f;
	if ( outAscent ) *outAscent = 0.0f;
	if ( outDescent ) *outDescent = 0.0f;
#ifdef BUILD_FREETYPE
	{
		int syntheticBold = 0;
		int slot = vfontSelectSlotForStyle( style, &syntheticBold );
		FT_Face baseFace = vfontGetFace( slot );
		float fontSize = ( style && style->fontSize > 0.0f ) ? style->fontSize : 16.0f;
		float letterSpacing = style ? style->letterSpacing : 0.0f;
		const char *cursor = utf8Text;
		const char *end;
		FT_UInt prevGlyph = 0;
		FT_Face prevFace = NULL;
		float penX = 0.0f;
		int count = 0;

		(void)syntheticBold;
		if ( !baseFace || !utf8Text ) return 0;
		if ( !vfontSetFaceSvgSize( baseFace, fontSize ) ) return 0;
		if ( outAscent ) *outAscent = ( (float)baseFace->size->metrics.ascender / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
		if ( outDescent ) *outDescent = ( (float)baseFace->size->metrics.descender / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;

		end = utf8Text + strlen( utf8Text );
		while ( cursor < end ) {
			qlFontUtf8Result_t dec = QL_FontDecodeUtf8( cursor, end );
			FT_UInt glyphIdx = 0;
			FT_Face gFace;
			cursor += dec.bytes;

			gFace = vfontResolveGlyphFace( slot, dec.codepoint, &glyphIdx );
			if ( !gFace || !vfontSetFaceSvgSize( gFace, fontSize ) ) continue;

			if ( prevGlyph && glyphIdx && gFace == prevFace && FT_HAS_KERNING( gFace ) ) {
				FT_Vector kern;
				if ( FT_Get_Kerning( gFace, prevGlyph, glyphIdx, FT_KERNING_UNFITTED, &kern ) == 0 ) {
					penX += ( (float)kern.x / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
				}
			}
			if ( FT_Load_Glyph( gFace, glyphIdx, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING ) == 0 ) {
				if ( count > 0 ) penX += letterSpacing;
				penX += ( (float)gFace->glyph->advance.x / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
				++count;
			}
			prevGlyph = glyphIdx;
			prevFace = gFace;
		}
		if ( outAdvance ) *outAdvance = penX;
		return 1;
	}
#else
	(void)utf8Text;
	(void)style;
	return 0;
#endif
}

int R_VectorFontDecomposeSvgRun( const char *utf8Text, const rVectorTextStyle_t *style,
	float originX, float originY, const rVectorOutlineSink_t *sink, float *outNextX ) {
	if ( outNextX ) *outNextX = originX;
#ifdef BUILD_FREETYPE
	{
		int syntheticBold = 0;
		int slot = vfontSelectSlotForStyle( style, &syntheticBold );
		FT_Face baseFace = vfontGetFace( slot );
		float fontSize = ( style && style->fontSize > 0.0f ) ? style->fontSize : 16.0f;
		float letterSpacing = style ? style->letterSpacing : 0.0f;
		float ascent = 0.0f, descent = 0.0f, advance = 0.0f;
		float penX = originX;
		float baselineY = originY;
		const char *cursor = utf8Text;
		const char *end;
		FT_UInt prevGlyph = 0;
		FT_Face prevFace = NULL;
		FT_Outline_Funcs funcs;
		int count = 0;

		if ( !baseFace || !utf8Text || !sink ) return 0;
		if ( !R_VectorFontMeasureSvgRun( utf8Text, style, &advance, &ascent, &descent ) ) {
			return 0;
		}

		if ( style ) {
			if ( style->textAnchor == R_VTEXT_ANCHOR_MIDDLE ) {
				penX -= advance * 0.5f;
			} else if ( style->textAnchor == R_VTEXT_ANCHOR_END ) {
				penX -= advance;
			}

			switch ( style->baseline ) {
				case R_VTEXT_BASE_CENTRAL:
				case R_VTEXT_BASE_MIDDLE:
					baselineY += ( ascent + descent ) * 0.5f;
					break;
				case R_VTEXT_BASE_HANGING:
				case R_VTEXT_BASE_TEXT_TOP:
					baselineY += ascent;
					break;
				case R_VTEXT_BASE_TEXT_BOTTOM:
					baselineY += descent;
					break;
				case R_VTEXT_BASE_ALPHABETIC:
				default:
					break;
			}
		}

		memset( &funcs, 0, sizeof( funcs ) );
		funcs.move_to = vfontDecomposeMoveTo;
		funcs.line_to = vfontDecomposeLineTo;
		funcs.conic_to = vfontDecomposeConicTo;
		funcs.cubic_to = vfontDecomposeCubicTo;

		end = utf8Text + strlen( utf8Text );
		while ( cursor < end ) {
			qlFontUtf8Result_t dec = QL_FontDecodeUtf8( cursor, end );
			FT_UInt glyphIdx = 0;
			FT_Face gFace;
			cursor += dec.bytes;

			gFace = vfontResolveGlyphFace( slot, dec.codepoint, &glyphIdx );
			if ( !gFace || !vfontSetFaceSvgSize( gFace, fontSize ) ) continue;

			if ( prevGlyph && glyphIdx && gFace == prevFace && FT_HAS_KERNING( gFace ) ) {
				FT_Vector kern;
				if ( FT_Get_Kerning( gFace, prevGlyph, glyphIdx, FT_KERNING_UNFITTED, &kern ) == 0 ) {
					penX += ( (float)kern.x / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
				}
			}
			if ( count > 0 ) {
				penX += letterSpacing;
			}

			if ( FT_Load_Glyph( gFace, glyphIdx, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING ) == 0 ) {
				if ( gFace->glyph->format == FT_GLYPH_FORMAT_OUTLINE &&
					gFace->glyph->outline.n_contours > 0 ) {
					vfontDecomposeCtx_t ctx;
					if ( syntheticBold ) {
						FT_Pos strength = (FT_Pos)( fontSize * (float)R_VFONT_SVG_OVERSAMPLE * 2.2f );
						FT_Outline_Embolden( &gFace->glyph->outline, strength );
					}
					ctx.sink = sink;
					ctx.originX = penX;
					ctx.originY = baselineY;
					ctx.openSubpath = 0;
					FT_Outline_Decompose( &gFace->glyph->outline, &funcs, &ctx );
					if ( ctx.openSubpath && sink->closePath ) {
						sink->closePath( sink->userPtr );
					}
				}
				penX += ( (float)gFace->glyph->advance.x / 64.0f ) / (float)R_VFONT_SVG_OVERSAMPLE;
				++count;
			}
			prevGlyph = glyphIdx;
			prevFace = gFace;
		}
		if ( outNextX ) *outNextX = penX;
		return 1;
	}
#else
	(void)utf8Text;
	(void)style;
	(void)originX;
	(void)originY;
	(void)sink;
	return 0;
#endif
}

int R_VectorFontGetVertMetrics( int slotIndex, int scaleTenths,
	float *outAscent, float *outDescent, float *outLineHeight ) {
	if ( outAscent ) *outAscent = 0.0f;
	if ( outDescent ) *outDescent = 0.0f;
	if ( outLineHeight ) *outLineHeight = 0.0f;
#ifdef BUILD_FREETYPE
	{
		FT_Face face = vfontGetFace( slotIndex );
		if ( !face || scaleTenths <= 0 ) return 0;
		if ( outAscent ) {
			*outAscent = QL_FontFaceMetric( scaleTenths, face->ascender, face->ascender, face->descender );
		}
		if ( outDescent ) {
			*outDescent = QL_FontFaceMetric( scaleTenths, face->descender, face->ascender, face->descender );
		}
		if ( outLineHeight ) {
			*outLineHeight = QL_FontFaceMetric( scaleTenths,
				face->ascender - face->descender + ( face->height > ( face->ascender - face->descender ) ? ( face->height - ( face->ascender - face->descender ) ) : 0 ),
				face->ascender, face->descender );
		}
		return 1;
	}
#else
	(void)slotIndex;
	(void)scaleTenths;
	return 0;
#endif
}

int R_VectorFontHasCodepoint( int slotIndex, uint32_t codepoint ) {
#ifdef BUILD_FREETYPE
	FT_Face face = vfontGetFace( slotIndex );
	if ( !face ) return 0;
	return FT_Get_Char_Index( face, codepoint ) != 0;
#else
	(void)slotIndex;
	(void)codepoint;
	return 0;
#endif
}

float R_VectorFontGetKerning( int slotIndex, uint32_t prevCodepoint,
	uint32_t codepoint, int scaleTenths ) {
#ifdef BUILD_FREETYPE
	FT_Face face = vfontGetFace( slotIndex );
	FT_UInt gPrev, gCur;
	FT_Vector kern;

	if ( !face || !FT_HAS_KERNING( face ) || prevCodepoint == 0 || codepoint == 0 ) {
		return 0.0f;
	}
	if ( !vfontSetFacePixelSize( face, scaleTenths ) ) return 0.0f;
	gPrev = FT_Get_Char_Index( face, prevCodepoint );
	gCur = FT_Get_Char_Index( face, codepoint );
	if ( !gPrev || !gCur ) return 0.0f;
	if ( FT_Get_Kerning( face, gPrev, gCur, FT_KERNING_DEFAULT, &kern ) != 0 ) {
		return 0.0f;
	}
	return (float)kern.x / 64.0f;
#else
	(void)slotIndex;
	(void)prevCodepoint;
	(void)codepoint;
	(void)scaleTenths;
	return 0.0f;
#endif
}

int R_VectorFontMeasureGlyphAdvance( int slotIndex, uint32_t codepoint,
	int scaleTenths, float *outAdvanceX ) {
	if ( outAdvanceX ) *outAdvanceX = 0.0f;
#ifdef BUILD_FREETYPE
	{
		FT_Face face = vfontGetFace( slotIndex );
		FT_UInt gIdx;
		if ( !face || !vfontSetFacePixelSize( face, scaleTenths ) ) return 0;
		gIdx = FT_Get_Char_Index( face, codepoint );
		if ( !gIdx ) return 0;
		if ( FT_Load_Glyph( face, gIdx, FT_LOAD_NO_BITMAP ) != 0 ) return 0;
		if ( outAdvanceX ) *outAdvanceX = (float)face->glyph->advance.x / 64.0f;
		return 1;
	}
#else
	(void)slotIndex;
	(void)codepoint;
	(void)scaleTenths;
	return 0;
#endif
}

int R_VectorFontRasterizeGlyph( int slotIndex, uint32_t codepoint, int scaleTenths,
	uint8_t *alphaBuf, int bufSize, int *outWidth, int *outHeight,
	int *outBearingX, int *outBearingY, float *outAdvanceX, int *outGlyphIndex ) {
	if ( outWidth ) *outWidth = 0;
	if ( outHeight ) *outHeight = 0;
	if ( outBearingX ) *outBearingX = 0;
	if ( outBearingY ) *outBearingY = 0;
	if ( outAdvanceX ) *outAdvanceX = 0.0f;
	if ( outGlyphIndex ) *outGlyphIndex = 0;
#ifdef BUILD_FREETYPE
	{
		FT_Face face = vfontGetFace( slotIndex );
		FT_UInt gIdx;
		FT_Bitmap *bm;
		int w, h, y;

		if ( !face || scaleTenths <= 0 ) return 0;
		if ( !vfontSetFacePixelSize( face, scaleTenths ) ) return 0;

		gIdx = FT_Get_Char_Index( face, codepoint );
		if ( outGlyphIndex ) *outGlyphIndex = (int)gIdx;
		if ( FT_Load_Glyph( face, gIdx, FT_LOAD_NO_BITMAP ) != 0 ) {
			return 0;
		}
		if ( outAdvanceX ) {
			*outAdvanceX = (float)face->glyph->advance.x / 64.0f;
		}
		if ( face->glyph->format != FT_GLYPH_FORMAT_BITMAP ) {
			if ( FT_Render_Glyph( face->glyph, FT_RENDER_MODE_NORMAL ) != 0 ) {
				return 0;
			}
		}

		bm = &face->glyph->bitmap;
		w = (int)bm->width;
		h = (int)bm->rows;
		if ( outBearingX ) *outBearingX = face->glyph->bitmap_left;
		if ( outBearingY ) *outBearingY = face->glyph->bitmap_top;
		if ( outWidth ) *outWidth = w;
		if ( outHeight ) *outHeight = h;

		if ( w <= 0 || h <= 0 ) {
			return 1;
		}
		if ( !alphaBuf || bufSize < w * h ) {
			return 0;
		}
		for ( y = 0; y < h; ++y ) {
			const uint8_t *src = bm->buffer + ( bm->pitch >= 0 ? y * bm->pitch : ( h - 1 - y ) * ( -bm->pitch ) );
			memcpy( alphaBuf + y * w, src, (size_t)w );
		}
		return 1;
	}
#else
	(void)slotIndex;
	(void)codepoint;
	(void)scaleTenths;
	(void)alphaBuf;
	(void)bufSize;
	return 0;
#endif
}
