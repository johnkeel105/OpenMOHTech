/*
===========================================================================
Pacific Assault .gr2 static-mesh loader.  See pa_gr2.h.

Format shape (verified against retail samples, SDK 2.4.0.6):
16-byte magic, header, section table (44-byte entries), sections
holding a type tree (32-byte member definitions) plus object data,
pointer placeholders resolved through per-section relocation tables
(offset, target section, target offset).  Root object is
granny_file_info; collections are count+pointer-to-pointer-arrays.
Vertex layout is a variant type described by component name
(Position/Normal/TextureCoordinates0/Binormal/Tangent/...).
Section compression: 0 = raw (44/45 pak8 models); 2 = Oodle1
(the shell tent) -- decompressor hook below.
===========================================================================
*/

#ifdef PA_RENDERER_SHIM
#include "../renderergl1/pa_shim.h"
#else
#include "qcommon.h"
#endif
#include "pa_gr2.h"
#include "pa_wld.h"
#include "pa_xmat.h"

#define PA_GR2_MAX_SECTIONS 64
#define PA_GR2_MAX_MESHES 4096
#define PA_GR2_MAX_VERTS 4000000
#define PA_GR2_MAX_INDICES 12000000
#define PA_GR2_MAX_CACHE 512

static const byte pa_gr2_magic[16] = {
	0xb8, 0x67, 0xb0, 0xca, 0xf8, 0x6d, 0xb1, 0x0f,
	0x84, 0x72, 0x8c, 0x7e, 0x5e, 0x19, 0x00, 0x1e
};

typedef struct {
	int section;
	int offset;
} paLoc_t;

typedef struct {
	int compression;
	int dataOffset;
	int compressedSize;
	int expandedSize;
	int relocOffset;
	int relocCount;
	int first16;
	int first8;
	byte *data;			// expanded, owned
} paSection_t;

typedef struct {
	paSection_t *secs;
	int numSecs;
	// relocation hash: key (section<<28 | offset) -> target loc
	int *relKeys;
	paLoc_t *relVals;
	int relMask;
	paLoc_t rootType;
	paLoc_t rootObj;
	qboolean failed;
	// Art-tool basis conversion to game axes.  Rows are the game
	// X/Y/Z axes expressed in model coordinates: (Back, Right, Up)
	// from ArtToolInfo.  Max models (Right +X, Up +Z, Back -Y) map
	// (x,y,z)->(-y,x,z); Maya models (Right +X, Up +Y, Back +Z) map
	// (x,y,z)->(z,x,y).  Without this every placement is turned
	// 90 degrees (dock along the beach instead of over the sea,
	// surf foam east-west, DUKW broadside, bodies lying down).
	float basis[3][3];
	// Model vertices are in art-tool units (UnitsPerMeter=100,
	// i.e. cm); PA game units are 2 cm (50 per meter), so
	// positions scale by 50/UnitsPerMeter = 0.5.  Evidence:
	// authored prefab bounds match scaled models almost exactly
	// (DUKW, tent), body 188 cm -> 94 vs actor setsize height 92,
	// surf foam z 943 -> 471 at the shoreline, dock deck
	// 260+444*0.5 = 482 just above water z=424 (unscaled: 704,
	// floating 280 above the sea).  Normals are not scaled.
	float unitScale;
} paGr2File_t;

static unsigned int PA_Rd32( const byte *p ) {
	return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
		((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

static float PA_RdFloat( const byte *p ) {
	unsigned int u = PA_Rd32( p );
	float f;
	memcpy( &f, &u, sizeof( f ) );
	return f;
}

/* ------------------------------------------------------------------ */
/* Oodle1 section decompression (compression type 2).                 */
/*                                                                    */
/* Based on the MIT-licensed clean-room decoder in                    */
/* Rasetsuu/blendergranny (io_scene_gr2/gr2/decompress/oodle1.py),    */
/* Copyright (c) 2026 ciupix and contributors.  Permission is hereby  */
/* granted, free of charge, to any person obtaining a copy of this    */
/* software and associated documentation files, to deal in the        */
/* Software without restriction, including without limitation the     */
/* rights to use, copy, modify, merge, publish, distribute,           */
/* sublicense, and/or sell copies of the Software, and to permit      */
/* persons to whom the Software is furnished to do so, subject to     */
/* the following conditions: the above copyright notice and this      */
/* permission notice shall be included in all copies or substantial    */
/* portions of the Software.  THE SOFTWARE IS PROVIDED "AS IS",       */
/* WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.                  */
/* Algorithm notes: OODLE1_NOTES.md.  No RAD code used.               */
/* ------------------------------------------------------------------ */

#define PA_OODLE_MAX_SLOTS 320

typedef struct {
	const byte *in;
	int inLen;
	int pos;			// next input byte
	int overRead;
	unsigned int low;
	unsigned int range;
	unsigned int step;
	int carry;
	qboolean failed;
} paRangeCoder_t;

typedef struct {
	int maxValue;
	int uniqueCount;
	int values[PA_OODLE_MAX_SLOTS];
	int single[PA_OODLE_MAX_SLOTS];
	int summed[PA_OODLE_MAX_SLOTS + 8];
	int singlesLength;
	int summedLength;
	int singlesTot;
	int updateTot;
	int updateRange;
	int updateMax;
	int rescaleTot;
} paModel_t;

static void PA_RcInit( paRangeCoder_t *rc, const byte *in, int inLen ) {
	memset( rc, 0, sizeof( *rc ) );
	rc->in = in;
	rc->inLen = inLen;
	if ( inLen < 1 ) {
		rc->failed = qtrue;
		return;
	}
	rc->low = in[0] >> 1;
	rc->range = 128;
	rc->carry = in[0] & 1;
	rc->pos = 1;
}

static void PA_RcRenorm( paRangeCoder_t *rc ) {
	while ( rc->range <= 0x800000u ) {
		byte b = 0;
		if ( rc->pos < rc->inLen ) {
			b = rc->in[rc->pos++];
		} else if ( ++rc->overRead > 8 ) {
			rc->failed = qtrue;
			return;
		}
		rc->low = ( ( 2 * rc->low + (unsigned int)rc->carry ) << 7 ) |
			( b >> 1 );
		rc->carry = b & 1;
		rc->range <<= 8;
	}
}

// peek normalized 14-bit count; step retained for PA_RcRemove
static int PA_RcGetBits14( paRangeCoder_t *rc ) {
	unsigned int v;
	PA_RcRenorm( rc );
	rc->step = rc->range >> 14;
	if ( rc->step == 0 ) {
		rc->failed = qtrue;
		return 0;
	}
	v = rc->low / rc->step;
	if ( v > 16383 ) v = 16383;
	return (int)v;
}

static void PA_RcRemove( paRangeCoder_t *rc, int start, int count ) {
	rc->low -= rc->step * (unsigned int)start;
	if ( start + count < 16384 ) {
		rc->range = rc->step * (unsigned int)count;
	} else {
		rc->range -= rc->step * (unsigned int)start;
	}
}

static int PA_RcGetValue( paRangeCoder_t *rc, int scale ) {
	unsigned int step, v;
	if ( scale <= 1 ) return 0;
	PA_RcRenorm( rc );
	step = rc->range / (unsigned int)scale;
	if ( step == 0 ) {
		rc->failed = qtrue;
		return 0;
	}
	v = rc->low / step;
	if ( v > (unsigned int)( scale - 1 ) ) v = scale - 1;
	rc->low -= step * v;
	if ( v + 1 < (unsigned int)scale ) {
		rc->range = step;
	} else {
		rc->range -= step * v;
	}
	return (int)v;
}

static int PA_RcGetBit( paRangeCoder_t *rc ) {
	unsigned int step, v;
	PA_RcRenorm( rc );
	step = rc->range >> 1;
	if ( step == 0 ) {
		rc->failed = qtrue;
		return 0;
	}
	v = rc->low / step;
	if ( v > 1 ) v = 1;
	rc->low -= step * v;
	if ( v + 1 < 2 ) {
		rc->range = step;
	} else {
		rc->range -= step * v;
	}
	return (int)v;
}

static void PA_ModelInit( paModel_t *m, int maxValue, int uniqueCount ) {
	int i;
	memset( m, 0, sizeof( *m ) );
	m->maxValue = maxValue;
	m->uniqueCount = uniqueCount;
	m->single[0] = 4;
	m->singlesTot = 4;
	m->updateTot = 8;
	m->updateRange = 4;
	m->singlesLength = 0;
	m->summedLength = 0;
	m->summed[0] = 32768;
	for ( i = 1; i < PA_OODLE_MAX_SLOTS + 8; i++ ) m->summed[i] = 49152;
	m->rescaleTot = maxValue * 32;
	if ( m->rescaleTot < 256 ) m->rescaleTot = 256;
	if ( m->rescaleTot > 15160 ) m->rescaleTot = 15160;
	if ( 2 * maxValue < 128 ) {
		m->updateMax = 128;
	} else {
		m->updateMax = 2 * maxValue;
		if ( m->updateMax > m->rescaleTot / 2 - 32 ) {
			m->updateMax = m->rescaleTot / 2 - 32;
		}
	}
}

static void PA_ModelRescale( paModel_t *m ) {
	int i = 1, largest = -1, largestVal = -1;
	m->single[0] >>= 1;
	m->singlesTot = m->single[0];
	while ( i <= m->singlesLength ) {
		if ( m->single[i] <= 1 ) {
			// swap-remove with last slot, re-examine index
			m->single[i] = m->single[m->singlesLength];
			m->values[i] = m->values[m->singlesLength];
			m->single[m->singlesLength] = 0;
			m->singlesLength--;
			continue;
		}
		m->single[i] >>= 1;
		m->singlesTot += m->single[i];
		if ( m->single[i] > largestVal ) {
			largestVal = m->single[i];
			largest = i;
		}
		i++;
	}
	if ( largest > 0 && largest != m->singlesLength ) {
		int ts = m->single[largest];
		int tv = m->values[largest];
		m->single[largest] = m->single[m->singlesLength];
		m->values[largest] = m->values[m->singlesLength];
		m->single[m->singlesLength] = ts;
		m->values[m->singlesLength] = tv;
	}
	if ( m->singlesLength != m->uniqueCount && m->single[0] == 0 ) {
		m->single[0] += 1;
		m->singlesTot += 1;
	}
}

static void PA_ModelRebuild( paModel_t *m ) {
	int adj = 131072 / ( m->singlesTot > 1 ? m->singlesTot : 1 );
	int k, j, next;
	m->summed[0] = 32768;
	for ( k = 1; k <= m->singlesLength; k++ ) {
		int sum = 0;
		for ( j = 0; j < k; j++ ) {
			sum += ( m->single[j] * adj ) >> 3;
		}
		m->summed[k] = 32768 + sum;
	}
	m->summedLength = m->singlesLength;
	for ( k = m->summedLength + 1; k <= m->summedLength + 7; k++ ) {
		m->summed[k] = 49152;
	}
	next = m->updateRange * 2;
	if ( next > m->updateMax ) {
		m->updateTot = m->singlesTot + m->updateMax;
	} else {
		m->updateRange = next;
		m->updateTot = m->singlesTot + next;
	}
}

// decode one symbol; escape symbols read via get_value(escapeScale)
static int PA_ModelDecode( paRangeCoder_t *rc, paModel_t *m,
		int escapeScale ) {
	int offset, lo, hi, i;
	if ( m->singlesTot >= m->updateTot ) {
		if ( m->updateTot >= m->rescaleTot ) PA_ModelRescale( m );
		PA_ModelRebuild( m );
	}
	offset = PA_RcGetBits14( rc ) + 32768;
	lo = 0;
	hi = m->summedLength;
	while ( lo < hi ) {
		int mid = ( lo + hi + 1 ) / 2;
		if ( m->summed[mid] <= offset ) lo = mid;
		else hi = mid - 1;
	}
	i = lo;
	PA_RcRemove( rc, m->summed[i] - 32768,
		m->summed[i+1] - m->summed[i] );
	m->single[i] += 1;
	m->singlesTot += 1;
	if ( i > 0 ) return m->values[i];
	// escape slot
	if ( m->singlesLength == m->summedLength || PA_RcGetBit( rc ) == 0 ) {
		int sym;
		if ( m->singlesLength + 1 >= PA_OODLE_MAX_SLOTS ) {
			rc->failed = qtrue;
			return 0;
		}
		m->singlesLength += 1;
		m->single[m->singlesLength] += 2;
		m->singlesTot += 2;
		if ( m->singlesLength == m->uniqueCount ) {
			m->singlesTot -= m->single[0];
			m->single[0] = 0;
		}
		sym = PA_RcGetValue( rc, escapeScale );
		m->values[m->singlesLength] = sym;
		return sym;
	}
	i = PA_RcGetValue( rc, m->singlesLength - m->summedLength ) +
		m->summedLength + 1;
	if ( i > m->singlesLength ) {
		rc->failed = qtrue;
		return 0;
	}
	m->single[i] += 2;
	m->singlesTot += 2;
	return m->values[i];
}

static qboolean PA_Gr2_DecompressOodle1( const byte *in, int inLen,
		byte *out, int outLen, int first16, int first8 ) {
	paRangeCoder_t rc;
	int stops[3];
	int pos = 0, block;
	if ( inLen < 37 || outLen < 0 ) return qfalse;
	stops[0] = first16;
	stops[1] = first8;
	stops[2] = outLen;
	PA_RcInit( &rc, in + 36, inLen - 36 );
	if ( rc.failed ) return qfalse;
	for ( block = 0; block < 3; block++ ) {
		const byte *h = in + block * 12;
		unsigned int w0 = PA_Rd32( h );
		unsigned int w1 = PA_Rd32( h + 4 );
		unsigned int w2 = PA_Rd32( h + 8 );
		int maxByte = w0 & 0x1ff;
		int maxOffset = w0 >> 9;
		int uniqueByte = w1 & 0x1ff;
		int uniqueOffset = w1 >> 9;
		int lenGroups[4];
		int lowCount, highCount, midCount;
		paModel_t *byteModels, *lenModels, *lowModel, *highModel;
		paModel_t **midModels;
		int lastLength = 0, bytesDecompressed = 0, i;
		int stop = stops[block];
		if ( stop > outLen ) stop = outLen;
		if ( stop <= pos ) continue;
		lenGroups[0] = ( w2 >> 24 ) & 0xff;
		lenGroups[1] = ( w2 >> 16 ) & 0xff;
		lenGroups[2] = ( w2 >> 8 ) & 0xff;
		lenGroups[3] = w2 & 0xff;
		lowCount = maxOffset + 1 < 4 ? maxOffset + 1 : 4;
		highCount = ( maxOffset >> 10 ) + 1;
		midCount = ( maxOffset >> 2 ) + 1 < 256 ?
			( maxOffset >> 2 ) + 1 : 256;
		if ( maxByte < 1 || maxByte > 256 || uniqueByte < 1 ||
				uniqueByte > maxByte || maxOffset > ( 1 << 23 ) ||
				( uniqueOffset >> 10 ) + 1 > highCount ) {
			return qfalse;
		}
		for ( i = 0; i < 4; i++ ) {
			if ( lenGroups[i] < 1 || lenGroups[i] > 65 ) return qfalse;
		}
		byteModels = (paModel_t *)Z_Malloc( 4 * sizeof( paModel_t ) );
		lenModels = (paModel_t *)Z_Malloc( 65 * sizeof( paModel_t ) );
		lowModel = (paModel_t *)Z_Malloc( sizeof( paModel_t ) );
		highModel = (paModel_t *)Z_Malloc( sizeof( paModel_t ) );
		midModels = (paModel_t **)Z_Malloc(
			highCount * sizeof( paModel_t * ) );
		memset( midModels, 0, highCount * sizeof( paModel_t * ) );
		for ( i = 0; i < 4; i++ ) {
			PA_ModelInit( &byteModels[i], maxByte - 1, uniqueByte );
		}
		for ( i = 0; i < 65; i++ ) {
			PA_ModelInit( &lenModels[i], 64, lenGroups[i / 16 > 3 ?
				3 : i / 16] );
		}
		PA_ModelInit( lowModel, lowCount - 1, lowCount );
		PA_ModelInit( highModel, highCount - 1,
			( uniqueOffset >> 10 ) + 1 );
		while ( pos < stop && !rc.failed ) {
			int lenSym = PA_ModelDecode( &rc,
				&lenModels[lastLength < 64 ? lastLength : 64], 65 );
			lastLength = lenSym;
			if ( lenSym == 0 ) {
				int b = PA_ModelDecode( &rc,
					&byteModels[pos & 3], maxByte );
				out[pos++] = (byte)( b & 0xff );
				bytesDecompressed++;
			} else {
				int length, curMax, lowPart, highPart, midPart;
				int midScale, distance, j;
				if ( lenSym <= 60 ) length = lenSym + 1;
				else if ( lenSym == 61 ) length = 128;
				else if ( lenSym == 62 ) length = 192;
				else if ( lenSym == 63 ) length = 256;
				else if ( lenSym == 64 ) length = 512;
				else {
					rc.failed = qtrue;
					break;
				}
				curMax = maxOffset < bytesDecompressed ?
					maxOffset : bytesDecompressed;
				lowPart = PA_ModelDecode( &rc, lowModel, lowCount );
				highPart = PA_ModelDecode( &rc, highModel,
					( curMax >> 10 ) + 1 );
				if ( highPart < 0 || highPart >= highCount ) {
					rc.failed = qtrue;
					break;
				}
				if ( !midModels[highPart] ) {
					midModels[highPart] = (paModel_t *)Z_Malloc(
						sizeof( paModel_t ) );
					PA_ModelInit( midModels[highPart],
						midCount - 1, midCount );
				}
				midScale = curMax >= 1024 ? 256 :
					( curMax >> 2 ) + 1;
				midPart = PA_ModelDecode( &rc,
					midModels[highPart], midScale );
				distance = lowPart + 1 + ( midPart << 2 ) +
					( highPart << 10 );
				if ( distance < 1 || distance > pos ||
						pos + length > stop ) {
					rc.failed = qtrue;
					break;
				}
				for ( j = 0; j < length; j++ ) {
					out[pos] = out[pos - distance];
					pos++;
				}
				bytesDecompressed += length;
			}
		}
		for ( i = 0; i < highCount; i++ ) {
			if ( midModels[i] ) Z_Free( midModels[i] );
		}
		Z_Free( midModels );
		Z_Free( byteModels );
		Z_Free( lenModels );
		Z_Free( lowModel );
		Z_Free( highModel );
		if ( rc.failed ) return qfalse;
	}
	return pos == outLen;
}

static qboolean PA_Gr2_DecompressSection( int compression,
		const byte *in, int inLen, byte *out, int outLen,
		int first16, int first8 ) {
	if ( compression == 2 ) {
		return PA_Gr2_DecompressOodle1( in, inLen, out, outLen,
			first16, first8 );
	}
	return qfalse;
}

static void PA_Gr2_FreeFile( paGr2File_t *gf ) {
	int i;
	if ( gf->secs ) {
		for ( i = 0; i < gf->numSecs; i++ ) {
			if ( gf->secs[i].data ) Z_Free( gf->secs[i].data );
		}
		Z_Free( gf->secs );
	}
	if ( gf->relKeys ) Z_Free( gf->relKeys );
	if ( gf->relVals ) Z_Free( gf->relVals );
	memset( gf, 0, sizeof( *gf ) );
}

static qboolean PA_Gr2_ParseHeader( paGr2File_t *gf,
		const byte *data, int len, const char *path ) {
	int i, secCnt;
	memset( gf, 0, sizeof( *gf ) );
	if ( len < 88 || memcmp( data, pa_gr2_magic, 16 ) ) {
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: %s: bad magic\n", path );
		return qfalse;
	}
	secCnt = (int)PA_Rd32( data + 48 );
	gf->rootType.section = (int)PA_Rd32( data + 52 );
	gf->rootType.offset = (int)PA_Rd32( data + 56 );
	gf->rootObj.section = (int)PA_Rd32( data + 60 );
	gf->rootObj.offset = (int)PA_Rd32( data + 64 );
	if ( secCnt <= 0 || secCnt > PA_GR2_MAX_SECTIONS ||
			88 + secCnt * 44 > len ) {
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: %s: bad section table\n", path );
		return qfalse;
	}
	gf->numSecs = secCnt;
	gf->secs = (paSection_t *)Z_Malloc( secCnt * sizeof( paSection_t ) );
	for ( i = 0; i < secCnt; i++ ) {
		const byte *e = data + 88 + i * 44;
		paSection_t *s = &gf->secs[i];
		s->compression = (int)PA_Rd32( e );
		s->dataOffset = (int)PA_Rd32( e + 4 );
		s->compressedSize = (int)PA_Rd32( e + 8 );
		s->expandedSize = (int)PA_Rd32( e + 12 );
		s->first16 = (int)PA_Rd32( e + 20 );
		s->first8 = (int)PA_Rd32( e + 24 );
		s->relocOffset = (int)PA_Rd32( e + 28 );
		s->relocCount = (int)PA_Rd32( e + 32 );
		if ( s->dataOffset < 0 || s->compressedSize < 0 ||
				s->expandedSize < 0 ||
				s->dataOffset + s->compressedSize > len ||
				s->relocOffset < 0 || s->relocCount < 0 ||
				s->relocOffset + s->relocCount * 12 > len ) {
			Com_Printf( S_COLOR_YELLOW
				"PA_Gr2: %s: section %i out of range\n", path, i );
			PA_Gr2_FreeFile( gf );
			return qfalse;
		}
		if ( s->expandedSize > 0 ) {
			s->data = (byte *)Z_Malloc( s->expandedSize );
			if ( s->compression == 0 ) {
				if ( s->compressedSize != s->expandedSize ) {
					Com_Printf( S_COLOR_YELLOW
						"PA_Gr2: %s: raw section %i size mismatch\n",
						path, i );
					PA_Gr2_FreeFile( gf );
					return qfalse;
				}
				memcpy( s->data, data + s->dataOffset, s->expandedSize );
			} else if ( !PA_Gr2_DecompressSection( s->compression,
					data + s->dataOffset, s->compressedSize,
					s->data, s->expandedSize,
					s->first16, s->first8 ) ) {
				Com_Printf( S_COLOR_YELLOW
					"PA_Gr2: %s: section %i compression %i unsupported\n",
					path, i, s->compression );
				PA_Gr2_FreeFile( gf );
				return qfalse;
			}
		}
	}
	// relocation hash
	{
		int total = 0, cap = 16;
		for ( i = 0; i < secCnt; i++ ) total += gf->secs[i].relocCount;
		while ( cap < total * 2 ) cap <<= 1;
		gf->relMask = cap - 1;
		gf->relKeys = (int *)Z_Malloc( cap * sizeof( int ) );
		gf->relVals = (paLoc_t *)Z_Malloc( cap * sizeof( paLoc_t ) );
		for ( i = 0; i < cap; i++ ) gf->relKeys[i] = -1;
		for ( i = 0; i < secCnt; i++ ) {
			paSection_t *s = &gf->secs[i];
			int j;
			for ( j = 0; j < s->relocCount; j++ ) {
				const byte *r = data + s->relocOffset + j * 12;
				int off = (int)PA_Rd32( r );
				int key = ( i << 28 ) | ( off & 0x0fffffff );
				int h = ( key * 2654435761u ) & gf->relMask;
				while ( gf->relKeys[h] != -1 ) h = ( h + 1 ) & gf->relMask;
				gf->relKeys[h] = key;
				gf->relVals[h].section = (int)PA_Rd32( r + 4 );
				gf->relVals[h].offset = (int)PA_Rd32( r + 8 );
			}
		}
	}
	return qtrue;
}

static qboolean PA_Gr2_Reloc( paGr2File_t *gf, int section, int offset,
		paLoc_t *out ) {
	int key, h;
	if ( !gf->relKeys ) return qfalse;
	key = ( section << 28 ) | ( offset & 0x0fffffff );
	h = ( key * 2654435761u ) & gf->relMask;
	while ( gf->relKeys[h] != -1 ) {
		if ( gf->relKeys[h] == key ) {
			*out = gf->relVals[h];
			return qtrue;
		}
		h = ( h + 1 ) & gf->relMask;
	}
	return qfalse;
}

static const byte *PA_Gr2_At( paGr2File_t *gf, paLoc_t loc, int need ) {
	if ( loc.section < 0 || loc.section >= gf->numSecs ) return NULL;
	if ( loc.offset < 0 ||
			loc.offset + need > gf->secs[loc.section].expandedSize ) {
		return NULL;
	}
	return gf->secs[loc.section].data + loc.offset;
}

static qboolean PA_Gr2_CStr( paGr2File_t *gf, paLoc_t loc,
		char *out, int outSize ) {
	const byte *p = PA_Gr2_At( gf, loc, 1 );
	int max, i;
	if ( !p ) return qfalse;
	max = gf->secs[loc.section].expandedSize - loc.offset;
	for ( i = 0; i < max && p[i]; i++ ) {
		if ( i < outSize - 1 ) out[i] = (char)p[i];
	}
	if ( i >= max ) return qfalse;
	out[i < outSize ? i : outSize - 1] = '\0';
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Type tree walking.  Member definition: 32 bytes                     */
/* { u32 type, name ptr, reference-type ptr, u32 arrayWidth, pad[4] } */
/* Types: 0 end, 1 inline, 2 reference, 3 ref-to-array (count+ptr to   */
/* inline elements), 4 array-of-references (count+ptr to ptr array),  */
/* 5 variant (type ptr + object ptr), 7 variant array                 */
/* (type ptr + count + data ptr), 8 string, 9 transform (68 bytes),   */
/* 10 real32, 11/13 int8, 12/14 uint8, 15/17 int16, 16/18/21 uint16,  */
/* 19 int32, 20 uint32.                                               */
/* ------------------------------------------------------------------ */

typedef struct {
	int type;
	char name[64];
	int arrayWidth;
	paLoc_t refType;
	qboolean hasRefType;
	int offset;		// offset within containing struct
	int size;
} paMember_t;

static qboolean PA_MemberSizeAlign( paGr2File_t *gf, int type,
		int arrayWidth, paLoc_t refType, qboolean hasRef,
		int *size, int *align, int depth );

static qboolean PA_TypeSizeAlign( paGr2File_t *gf, paLoc_t typeLoc,
		int *size, int *align, int depth ) {
	int pos = 0, maxAlign = 1, k;
	if ( depth > 16 ) return qfalse;
	for ( k = 0; k < 512; k++ ) {
		paLoc_t mloc = { typeLoc.section, typeLoc.offset + k * 32 };
		const byte *m = PA_Gr2_At( gf, mloc, 32 );
		int t, aw, ms, ma;
		paLoc_t ref;
		qboolean hasRef;
		if ( !m ) return qfalse;
		t = (int)PA_Rd32( m );
		if ( t == 0 ) break;
		aw = (int)PA_Rd32( m + 12 );
		hasRef = PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 8, &ref );
		if ( !PA_MemberSizeAlign( gf, t, aw, ref, hasRef, &ms, &ma,
				depth ) ) {
			return qfalse;
		}
		pos = ( pos + ma - 1 ) / ma * ma + ms;
		if ( ma > maxAlign ) maxAlign = ma;
	}
	if ( k >= 512 ) return qfalse;
	*size = ( pos + maxAlign - 1 ) / maxAlign * maxAlign;
	*align = maxAlign;
	return qtrue;
}

static qboolean PA_MemberSizeAlign( paGr2File_t *gf, int type,
		int arrayWidth, paLoc_t refType, qboolean hasRef,
		int *size, int *align, int depth ) {
	int s, a;
	switch ( type ) {
	case 1:
		if ( !hasRef ) return qfalse;
		if ( !PA_TypeSizeAlign( gf, refType, &s, &a, depth + 1 ) ) {
			return qfalse;
		}
		break;
	case 2: case 8: s = 4; a = 4; break;
	case 3: case 4: case 5: s = 8; a = 4; break;
	case 7: s = 12; a = 4; break;
	case 9: s = 68; a = 4; break;
	case 10: case 19: case 20: s = 4; a = 4; break;
	case 11: case 12: case 13: case 14: s = 1; a = 1; break;
	case 15: case 16: case 17: case 18: case 21: s = 2; a = 2; break;
	default: return qfalse;
	}
	if ( arrayWidth > 1 ) {
		s = ( ( s + a - 1 ) / a * a ) * arrayWidth;
	}
	*size = s;
	*align = a;
	return qtrue;
}

// Find member by name in a type; fills offset/size/refType.
static qboolean PA_FindMember( paGr2File_t *gf, paLoc_t typeLoc,
		const char *want, paMember_t *out ) {
	int pos = 0, k;
	for ( k = 0; k < 512; k++ ) {
		paLoc_t mloc = { typeLoc.section, typeLoc.offset + k * 32 };
		const byte *m = PA_Gr2_At( gf, mloc, 32 );
		int t, aw, ms, ma;
		paLoc_t ref, nameLoc;
		qboolean hasRef;
		char name[64];
		if ( !m ) return qfalse;
		t = (int)PA_Rd32( m );
		if ( t == 0 ) return qfalse;
		aw = (int)PA_Rd32( m + 12 );
		hasRef = PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 8, &ref );
		if ( !PA_MemberSizeAlign( gf, t, aw, ref, hasRef, &ms, &ma, 0 ) ) {
			return qfalse;
		}
		pos = ( pos + ma - 1 ) / ma * ma;
		name[0] = '\0';
		if ( PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 4, &nameLoc ) ) {
			PA_Gr2_CStr( gf, nameLoc, name, sizeof( name ) );
		}
		if ( !strcmp( name, want ) ) {
			out->type = t;
			Q_strncpyz( out->name, name, sizeof( out->name ) );
			out->arrayWidth = aw;
			out->refType = ref;
			out->hasRefType = hasRef;
			out->offset = pos;
			out->size = ms;
			return qtrue;
		}
		pos += ms;
	}
	return qfalse;
}

// count+ptr member (types 3/4) at obj+member offset
static qboolean PA_GetCountPtr( paGr2File_t *gf, paLoc_t obj,
		const paMember_t *mem, int *count, paLoc_t *ptr ) {
	paLoc_t at = { obj.section, obj.offset + mem->offset };
	const byte *p = PA_Gr2_At( gf, at, 8 );
	if ( !p ) return qfalse;
	*count = (int)PA_Rd32( p );
	if ( *count < 0 ) return qfalse;
	if ( *count == 0 ) {
		ptr->section = -1; ptr->offset = 0;
		return qtrue;
	}
	return PA_Gr2_Reloc( gf, at.section, at.offset + 4, ptr );
}

// reference member (type 2); qfalse if null
static qboolean PA_GetRef( paGr2File_t *gf, paLoc_t obj,
		const paMember_t *mem, paLoc_t *ptr ) {
	return PA_Gr2_Reloc( gf, obj.section, obj.offset + mem->offset, ptr );
}

static qboolean PA_GetString( paGr2File_t *gf, paLoc_t obj,
		const paMember_t *mem, char *out, int outSize ) {
	paLoc_t loc;
	out[0] = '\0';
	if ( !PA_GetRef( gf, obj, mem, &loc ) ) return qfalse;
	return PA_Gr2_CStr( gf, loc, out, outSize );
}

// ArtToolInfo Right/Up/Back -> basis rows (Back, Right, Up).
// Defaults to the Max basis when absent/unreadable.
static void PA_ParseArtToolBasis( paGr2File_t *gf ) {
	static const float defBasis[3][3] = {
		{ 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 }
	};
	static const char *names[3] = {
		"BackVector", "RightVector", "UpVector"
	};
	paMember_t mem;
	paLoc_t infoLoc;
	int a, i;
	memcpy( gf->basis, defBasis, sizeof( gf->basis ) );
	gf->unitScale = 0.5f;	// assume cm when ArtToolInfo absent
	if ( !PA_FindMember( gf, gf->rootType, "ArtToolInfo", &mem ) ||
			!mem.hasRefType ||
			!PA_GetRef( gf, gf->rootObj, &mem, &infoLoc ) ) {
		return;
	}
	{
		paMember_t um;
		const byte *p;
		if ( PA_FindMember( gf, mem.refType, "UnitsPerMeter", &um ) &&
				( p = PA_Gr2_At( gf, (paLoc_t){ infoLoc.section,
					infoLoc.offset + um.offset }, 4 ) ) ) {
			float upm = PA_RdFloat( p );
			if ( upm > 0.0f ) gf->unitScale = 50.0f / upm;
		}
	}
	for ( a = 0; a < 3; a++ ) {
		paMember_t vm;
		const byte *p;
		if ( !PA_FindMember( gf, mem.refType, names[a], &vm ) ) {
			continue;
		}
		p = PA_Gr2_At( gf, (paLoc_t){ infoLoc.section,
				infoLoc.offset + vm.offset }, 12 );
		if ( !p ) continue;
		for ( i = 0; i < 3; i++ ) {
			gf->basis[a][i] = PA_RdFloat( p + i * 4 );
		}
	}
}

// Convert one model-space vector to game axes via gf->basis.
static void PA_BasisConvert( const paGr2File_t *gf, float *v ) {
	float in[3] = { v[0], v[1], v[2] };
	int a;
	for ( a = 0; a < 3; a++ ) {
		v[a] = in[0] * gf->basis[a][0] + in[1] * gf->basis[a][1] +
			in[2] * gf->basis[a][2];
	}
}

// array-of-references element i (type 4 collection)
static qboolean PA_RefArrayElem( paGr2File_t *gf, paLoc_t arrayPtr,
		int index, paLoc_t *out ) {
	return PA_Gr2_Reloc( gf, arrayPtr.section,
		arrayPtr.offset + index * 4, out );
}

/* ------------------------------------------------------------------ */
/* Extraction                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
	paLoc_t loc;
	int numVerts;
	float *positions, *normals, *uvs, *uv1s, *tangents, *binormals;
	unsigned char *boneIndices, *boneWeights;	// numVerts * 4
	qboolean skinned;
} paVertexData_t;

typedef struct {
	paLoc_t loc;
	int numIndices;
	unsigned int *indices;
	int numGroups;
	paGr2TriGroup_t *groups;
} paTopology_t;

static void PA_FreeVertexDatas( paVertexData_t *vds, int n ) {
	int i;
	if ( !vds ) return;
	for ( i = 0; i < n; i++ ) {
		if ( vds[i].positions ) Z_Free( vds[i].positions );
		if ( vds[i].normals ) Z_Free( vds[i].normals );
		if ( vds[i].uvs ) Z_Free( vds[i].uvs );
		if ( vds[i].uv1s ) Z_Free( vds[i].uv1s );
		if ( vds[i].tangents ) Z_Free( vds[i].tangents );
		if ( vds[i].binormals ) Z_Free( vds[i].binormals );
		if ( vds[i].boneIndices ) Z_Free( vds[i].boneIndices );
		if ( vds[i].boneWeights ) Z_Free( vds[i].boneWeights );
	}
	Z_Free( vds );
}

static void PA_FreeTopologies( paTopology_t *tops, int n ) {
	int i;
	if ( !tops ) return;
	for ( i = 0; i < n; i++ ) {
		if ( tops[i].indices ) Z_Free( tops[i].indices );
		if ( tops[i].groups ) Z_Free( tops[i].groups );
	}
	Z_Free( tops );
}

// component offset within vertex element, -1 if absent
static int PA_ComponentOffset( paGr2File_t *gf, paLoc_t layoutType,
		const char *want, int *elemSize ) {
	int pos = 0, k, es, ea;
	if ( !PA_TypeSizeAlign( gf, layoutType, &es, &ea, 0 ) ) return -2;
	*elemSize = es;
	for ( k = 0; k < 64; k++ ) {
		paLoc_t mloc = { layoutType.section, layoutType.offset + k * 32 };
		const byte *m = PA_Gr2_At( gf, mloc, 32 );
		int t, aw, ms, ma;
		paLoc_t ref, nameLoc;
		char name[64];
		if ( !m ) return -2;
		t = (int)PA_Rd32( m );
		if ( t == 0 ) break;
		aw = (int)PA_Rd32( m + 12 );
		if ( !PA_MemberSizeAlign( gf, t, aw, ref,
				PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 8, &ref ),
				&ms, &ma, 0 ) ) {
			return -2;
		}
		pos = ( pos + ma - 1 ) / ma * ma;
		name[0] = '\0';
		if ( PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 4, &nameLoc ) ) {
			PA_Gr2_CStr( gf, nameLoc, name, sizeof( name ) );
		}
		if ( !strcmp( name, want ) ) return pos;
		pos += ms;
	}
	return -1;
}

static qboolean PA_ExtractVertexData( paGr2File_t *gf, paLoc_t vdType,
		paLoc_t vdLoc, paVertexData_t *out ) {
	paMember_t mem;
	paLoc_t at, layoutType, dataLoc;
	const byte *p;
	int count, elemSize, i;
	int offPos, offNorm, offUV, offUV1, offTan, offBin;
	int offBoneIdx, offBoneW;
	memset( out, 0, sizeof( *out ) );
	out->loc = vdLoc;
	if ( !PA_FindMember( gf, vdType, "Vertices", &mem ) ) return qfalse;
	at.section = vdLoc.section;
	at.offset = vdLoc.offset + mem.offset;
	p = PA_Gr2_At( gf, at, 12 );
	if ( !p ) return qfalse;
	count = (int)PA_Rd32( p + 4 );
	if ( count < 0 || count > PA_GR2_MAX_VERTS ) return qfalse;
	out->numVerts = count;
	if ( count == 0 ) return qtrue;
	if ( !PA_Gr2_Reloc( gf, at.section, at.offset, &layoutType ) ) {
		return qfalse;
	}
	if ( !PA_Gr2_Reloc( gf, at.section, at.offset + 8, &dataLoc ) ) {
		return qfalse;
	}
	offPos = PA_ComponentOffset( gf, layoutType, "Position", &elemSize );
	offNorm = PA_ComponentOffset( gf, layoutType, "Normal", &elemSize );
	offUV = PA_ComponentOffset( gf, layoutType,
		"TextureCoordinates0", &elemSize );
	offUV1 = PA_ComponentOffset( gf, layoutType,
			"TextureCoordinates1", &elemSize );
	offTan = PA_ComponentOffset( gf, layoutType, "Tangent", &elemSize );
	offBin = PA_ComponentOffset( gf, layoutType, "Binormal", &elemSize );
	offBoneW = PA_ComponentOffset( gf, layoutType,
		"BoneWeights", &elemSize );
	offBoneIdx = PA_ComponentOffset( gf, layoutType,
		"BoneIndices", &elemSize );
	out->skinned = ( offBoneW >= 0 || offBoneIdx >= 0 );
	if ( offPos < 0 || elemSize <= 0 ) return qfalse;
	if ( !PA_Gr2_At( gf, dataLoc, count * elemSize ) ) return qfalse;
	out->positions = (float *)Z_Malloc( count * 3 * sizeof( float ) );
	if ( offNorm >= 0 ) out->normals =
		(float *)Z_Malloc( count * 3 * sizeof( float ) );
	if ( offUV >= 0 ) out->uvs =
		(float *)Z_Malloc( count * 2 * sizeof( float ) );
	if ( offUV1 >= 0 ) out->uv1s =
		(float *)Z_Malloc( count * 2 * sizeof( float ) );
	if ( offTan >= 0 ) out->tangents =
		(float *)Z_Malloc( count * 3 * sizeof( float ) );
	if ( offBin >= 0 ) out->binormals =
		(float *)Z_Malloc( count * 3 * sizeof( float ) );
	if ( offBoneIdx >= 0 && offBoneW >= 0 ) {
		out->boneIndices = (unsigned char *)Z_Malloc( count * 4 );
		out->boneWeights = (unsigned char *)Z_Malloc( count * 4 );
	}
	for ( i = 0; i < count; i++ ) {
		const byte *v = gf->secs[dataLoc.section].data +
			dataLoc.offset + i * elemSize;
		out->positions[i*3+0] = PA_RdFloat( v + offPos );
		out->positions[i*3+1] = PA_RdFloat( v + offPos + 4 );
		out->positions[i*3+2] = PA_RdFloat( v + offPos + 8 );
		if ( out->normals ) {
			out->normals[i*3+0] = PA_RdFloat( v + offNorm );
			out->normals[i*3+1] = PA_RdFloat( v + offNorm + 4 );
			out->normals[i*3+2] = PA_RdFloat( v + offNorm + 8 );
		}
		if ( out->uvs ) {
			out->uvs[i*2+0] = PA_RdFloat( v + offUV );
			out->uvs[i*2+1] = PA_RdFloat( v + offUV + 4 );
		}
		if ( out->uv1s ) {
			out->uv1s[i*2+0] = PA_RdFloat( v + offUV1 );
			out->uv1s[i*2+1] = PA_RdFloat( v + offUV1 + 4 );
		}
		if ( out->tangents ) {
			out->tangents[i*3+0] = PA_RdFloat( v + offTan );
			out->tangents[i*3+1] = PA_RdFloat( v + offTan + 4 );
			out->tangents[i*3+2] = PA_RdFloat( v + offTan + 8 );
		}
		if ( out->binormals ) {
			out->binormals[i*3+0] = PA_RdFloat( v + offBin );
			out->binormals[i*3+1] = PA_RdFloat( v + offBin + 4 );
			out->binormals[i*3+2] = PA_RdFloat( v + offBin + 8 );
		}
		if ( out->boneIndices ) {
			memcpy( &out->boneIndices[i*4], v + offBoneIdx, 4 );
			memcpy( &out->boneWeights[i*4], v + offBoneW, 4 );
		}
		PA_BasisConvert( gf, &out->positions[i*3] );
		out->positions[i*3+0] *= gf->unitScale;
		out->positions[i*3+1] *= gf->unitScale;
		out->positions[i*3+2] *= gf->unitScale;
		if ( out->normals ) PA_BasisConvert( gf, &out->normals[i*3] );
		if ( out->tangents ) PA_BasisConvert( gf, &out->tangents[i*3] );
		if ( out->binormals ) PA_BasisConvert( gf, &out->binormals[i*3] );
	}
	return qtrue;
}

static qboolean PA_ExtractTopology( paGr2File_t *gf, paLoc_t topoType,
		paLoc_t topoLoc, paTopology_t *out ) {
	paMember_t mem;
	int count, i;
	paLoc_t ptr;
	memset( out, 0, sizeof( *out ) );
	out->loc = topoLoc;
	/* Triangle groups (MaterialIndex/TriFirst/TriCount) */
	if ( PA_FindMember( gf, topoType, "Groups", &mem ) &&
			mem.hasRefType &&
			PA_GetCountPtr( gf, topoLoc, &mem, &count, &ptr ) &&
			count > 0 && count <= 4096 ) {
		paMember_t miMem, tfMem, tcMem;
		int gsize, galign, gi;
		if ( PA_FindMember( gf, mem.refType, "MaterialIndex",
					&miMem ) &&
				PA_FindMember( gf, mem.refType, "TriFirst",
					&tfMem ) &&
				PA_FindMember( gf, mem.refType, "TriCount",
					&tcMem ) &&
				PA_TypeSizeAlign( gf, mem.refType, &gsize,
					&galign, 0 ) && gsize > 0 &&
				PA_Gr2_At( gf, ptr, count * gsize ) ) {
			out->numGroups = count;
			out->groups = (paGr2TriGroup_t *)Z_Malloc(
				count * sizeof( paGr2TriGroup_t ) );
			for ( gi = 0; gi < count; gi++ ) {
				paLoc_t gloc = { ptr.section,
					ptr.offset + gi * gsize };
				const byte *gp;
				paGr2TriGroup_t *gr = &out->groups[gi];
				gp = PA_Gr2_At( gf, (paLoc_t){ gloc.section,
					gloc.offset + miMem.offset }, 4 );
				gr->materialIndex = gp ?
					(int)PA_Rd32( gp ) : 0;
				gp = PA_Gr2_At( gf, (paLoc_t){ gloc.section,
					gloc.offset + tfMem.offset }, 4 );
				gr->triFirst = gp ? (int)PA_Rd32( gp ) : 0;
				gp = PA_Gr2_At( gf, (paLoc_t){ gloc.section,
					gloc.offset + tcMem.offset }, 4 );
				gr->triCount = gp ? (int)PA_Rd32( gp ) : 0;
				if ( gr->triFirst < 0 ) gr->triFirst = 0;
				if ( gr->triCount < 0 ) gr->triCount = 0;
			}
		}
	}
	// 32-bit Indices first, then 16-bit Indices16
	if ( PA_FindMember( gf, topoType, "Indices", &mem ) &&
			PA_GetCountPtr( gf, topoLoc, &mem, &count, &ptr ) &&
			count > 0 ) {
		if ( count > PA_GR2_MAX_INDICES ) return qfalse;
		if ( !PA_Gr2_At( gf, ptr, count * 4 ) ) return qfalse;
		out->numIndices = count;
		out->indices = (unsigned int *)Z_Malloc(
			count * sizeof( unsigned int ) );
		for ( i = 0; i < count; i++ ) {
			out->indices[i] = PA_Rd32(
				gf->secs[ptr.section].data + ptr.offset + i * 4 );
		}
		return qtrue;
	}
	if ( PA_FindMember( gf, topoType, "Indices16", &mem ) &&
			PA_GetCountPtr( gf, topoLoc, &mem, &count, &ptr ) &&
			count > 0 ) {
		if ( count > PA_GR2_MAX_INDICES ) return qfalse;
		if ( !PA_Gr2_At( gf, ptr, count * 2 ) ) return qfalse;
		out->numIndices = count;
		out->indices = (unsigned int *)Z_Malloc(
			count * sizeof( unsigned int ) );
		for ( i = 0; i < count; i++ ) {
			const byte *p = gf->secs[ptr.section].data +
				ptr.offset + i * 2;
			out->indices[i] = p[0] | ( p[1] << 8 );
		}
		return qtrue;
	}
	return qtrue;	// no indices: empty topology, not fatal
}

static qboolean PA_Collection( paGr2File_t *gf, const char *name,
		int *count, paLoc_t *arrayPtr, paLoc_t *elemType ) {
	paMember_t mem;
	if ( !PA_FindMember( gf, gf->rootType, name, &mem ) ) return qfalse;
	if ( !PA_GetCountPtr( gf, gf->rootObj, &mem, count, arrayPtr ) ) {
		return qfalse;
	}
	*elemType = mem.refType;
	return mem.hasRefType;
}


/* ------------------------------------------------------------------ */
/* Embedded XMaterial extraction (XMAT_RESOLUTION.md).  Materials     */
/* ship inside the .gr2: per-Granny-material ExtendedData XML and a   */
/* master Model_Info_Node Model_Data XML with LOD/hull bindings.      */
/* ------------------------------------------------------------------ */

typedef struct {
	char id[32];
	char name[PA_GR2_MAX_NAME];
	char metamaterial[64];
	char diffuse[PA_GR2_MAX_PATH];
	char lightmap[PA_GR2_MAX_PATH];
	char env[PA_GR2_MAX_PATH];
	char normal[PA_GR2_MAX_PATH];
	float specular;
	int alphaBlend;
	int alphaTest;
	int alphaRef;
	int cullMode;
} paXMat_t;

#define PA_GR2_MAX_XMATS 1024
#define PA_GR2_MAX_BINDINGS 4096

typedef struct {
	unsigned int meshId;
	char ref[32];
	qboolean hull;
} paBinding_t;

// ExtendedData variant -> malloc'd copy of a string member.
// wantName NULL = first string containing needle.
static char *PA_ExtString( paGr2File_t *gf, paLoc_t objLoc,
		paLoc_t objType, const char *wantName, const char *needle ) {
	paMember_t mem;
	paLoc_t extType, extObj;
	int pos = 0, k;
	if ( !PA_FindMember( gf, objType, "ExtendedData", &mem ) ) return NULL;
	if ( !PA_Gr2_Reloc( gf, objLoc.section, objLoc.offset + mem.offset,
			&extType ) ||
			!PA_Gr2_Reloc( gf, objLoc.section,
			objLoc.offset + mem.offset + 4, &extObj ) ) return NULL;
	for ( k = 0; k < 512; k++ ) {
		paLoc_t mloc = { extType.section, extType.offset + k * 32 };
		const byte *m = PA_Gr2_At( gf, mloc, 32 );
		int t, aw, ms, ma;
		paLoc_t ref, nameLoc;
		qboolean hasRef;
		char name[64];
		if ( !m ) return NULL;
		t = (int)PA_Rd32( m );
		if ( t == 0 ) break;
		aw = (int)PA_Rd32( m + 12 );
		hasRef = PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 8, &ref );
		if ( !PA_MemberSizeAlign( gf, t, aw, ref, hasRef, &ms, &ma, 0 ) )
			return NULL;
		pos = ( pos + ma - 1 ) / ma * ma;
		name[0] = '\0';
		if ( PA_Gr2_Reloc( gf, mloc.section, mloc.offset + 4, &nameLoc ) )
			PA_Gr2_CStr( gf, nameLoc, name, sizeof( name ) );
		if ( t == 8 && ( !wantName || !strcmp( name, wantName ) ) ) {
			paLoc_t sloc;
			if ( PA_Gr2_Reloc( gf, extObj.section, extObj.offset + pos,
					&sloc ) ) {
				const byte *p = PA_Gr2_At( gf, sloc, 1 );
				if ( p ) {
					int max = gf->secs[sloc.section].expandedSize -
						sloc.offset;
					int len = 0;
					char *out;
					while ( len < max && p[len] ) len++;
					if ( len < max && ( !needle ||
							strstr( (const char *)p, needle ) ) ) {
						out = (char *)Z_Malloc( len + 1 );
						memcpy( out, p, len + 1 );
						return out;
					}
				}
			}
			if ( wantName ) return NULL;
		}
		pos += ms;
	}
	return NULL;
}

// PROP value within [begin,end): name="prop" ...>value<
static qboolean PA_XmlProp( const char *begin, const char *end,
		const char *prop, char *out, int outSize ) {
	char pat[96];
	const char *p;
	Com_sprintf( pat, sizeof( pat ), "name=\"%s\"", prop );
	p = strstr( begin, pat );
	if ( !p || p >= end ) return qfalse;
	p = strchr( p, '>' );
	if ( !p || p >= end ) return qfalse;
	p++;
	{
		const char *q = strchr( p, '<' );
		int len;
		if ( !q || q > end ) q = end;
		len = (int)( q - p );
		while ( len > 0 && ( p[0] == ' ' || p[0] == '\t' ||
				p[0] == '\n' || p[0] == '\r' || p[0] == '"' ) ) {
			p++; len--;
		}
		while ( len > 0 && ( p[len-1] == ' ' || p[len-1] == '\t' ||
				p[len-1] == '\n' || p[len-1] == '\r' ||
				p[len-1] == '"' ) ) len--;
		if ( len >= outSize ) len = outSize - 1;
		memcpy( out, p, len );
		out[len] = '\0';
	}
	return qtrue;
}

// Parse every class="Material" block in xml into xmats[].
static int PA_ParseXMats( const char *xml, paXMat_t *xmats, int max,
		int count ) {
	const char *p = xml;
	while ( count < max &&
			( p = strstr( p, "class=\"Material\"" ) ) != NULL ) {
		const char *next = strstr( p + 16, "class=\"Material\"" );
		const char *end = next ? next : p + strlen( p );
		paXMat_t *xm = &xmats[count];
		char stageTex[8][PA_GR2_MAX_PATH];
		int stageId[8], nStages = 0, i, diffuseStage;
		const char *sp = p;
		memset( xm, 0, sizeof( *xm ) );
		// id="..." follows class=
		{
			const char *idp = strstr( p, "id=\"" );
			if ( idp && idp < end ) {
				int len = 0;
				idp += 4;
				while ( idp[len] && idp[len] != '"' &&
						len < (int)sizeof( xm->id ) - 1 ) len++;
				memcpy( xm->id, idp, len );
				xm->id[len] = '\0';
			}
		}
		PA_XmlProp( p, end, "name_material", xm->name, sizeof( xm->name ) );
		PA_XmlProp( p, end, "name_metamaterial", xm->metamaterial,
			sizeof( xm->metamaterial ) );
		{
			char buf[32];
			if ( PA_XmlProp( p, end, "specular", buf, sizeof( buf ) ) )
				xm->specular = (float)atof( buf );
			if ( PA_XmlProp( p, end, "alpha_blend_func", buf, sizeof( buf ) ) )
				xm->alphaBlend = atoi( buf );
			if ( PA_XmlProp( p, end, "alpha_test_enable", buf, sizeof( buf ) ) )
				xm->alphaTest = atoi( buf );
			if ( PA_XmlProp( p, end, "alpha_ref", buf, sizeof( buf ) ) )
				xm->alphaRef = atoi( buf );
			if ( PA_XmlProp( p, end, "cull_mode", buf, sizeof( buf ) ) )
				xm->cullMode = atoi( buf );
		}
		// TextureStage blocks in order: stage_id + name_texture pairs
		while ( nStages < 8 &&
				( sp = strstr( sp, "class=\"TextureStage\"" ) ) != NULL &&
				sp < end ) {
			const char *send = strstr( sp + 20, "class=\"TextureStage\"" );
			char buf[32];
			if ( !send || send > end ) send = end;
			stageId[nStages] = nStages;
			if ( PA_XmlProp( sp, send, "stage_id", buf, sizeof( buf ) ) )
				stageId[nStages] = atoi( buf );
			stageTex[nStages][0] = '\0';
			PA_XmlProp( sp, send, "name_texture", stageTex[nStages],
				PA_GR2_MAX_PATH );
			nStages++;
			sp += 20;
		}
		// diffuse stage by metamaterial (measured, XMAT_RESOLUTION.md)
		diffuseStage = -1;
		if ( !Q_stricmp( xm->metamaterial, "bumpmap" ) ||
				!Q_stricmp( xm->metamaterial, "bumpmap_lit" ) ||
				!Q_stricmp( xm->metamaterial, "metallic_lit_20" ) ||
				!Q_stricmp( xm->metamaterial, "view_dep_billboard_bumpmap" ) ||
				!Q_stricmp( xm->metamaterial, "skin" ) ||
				!Q_stricmp( xm->metamaterial, "clothes_highend" ) ) {
			for ( i = 0; i < nStages; i++ )
				if ( stageId[i] == 3 ) diffuseStage = i;
		}
		if ( diffuseStage < 0 ) {
			/* Prefer stage 3 (authored diffuse slot in
			   bump/billboard templates), else lowest
			   stage that is not a normal/env/LUT map.
			   Old lowest-stage pick chose the palm
			   card's _nm stage, diffuse was then cleared
			   as a normal map and the fronds baked flat
			   opaque boxes (v.09 palm tops). */
			int best = 99;
			for ( i = 0; i < nStages; i++ ) {
				const char *tex = stageTex[i];
				if ( !tex[0] || strstr( tex, "_nm" ) ||
				     strstr( tex, "/nm/" ) ||
				     Q_stristr( tex, "cubemap" ) ||
				     Q_stristr( tex, "fresnel" ) ||
				     Q_stristr( tex, "_lut" ) ) {
					continue;
				}
				if ( stageId[i] == 3 ) {
					diffuseStage = i;
					break;
				}
				if ( stageId[i] < best ) {
					best = stageId[i];
					diffuseStage = i;
				}
			}
		}
		if ( diffuseStage >= 0 )
			Q_strncpyz( xm->diffuse, stageTex[diffuseStage],
				sizeof( xm->diffuse ) );
		/* Env/reflect stage is authored data, not a template
		   implication: metallic_lit_20 Garand ships
		   normal(0)+env(1 sunset_cubemap)+diffuse(3),
		   specular 0 -- reflection is that env texture,
		   not an invented white sheen.
		   Stage 1 is env for metallic and eyes (pa_xmat.h). */
		if ( !Q_stricmp( xm->metamaterial, "metallic_lit_20" ) ||
				!Q_stricmp( xm->metamaterial, "metallic_lit_11" ) ||
				!Q_stricmp( xm->metamaterial, "eyes" ) ) {
			for ( i = 0; i < nStages; i++ )
				if ( stageId[i] == 1 )
					Q_strncpyz( xm->env, stageTex[i],
						sizeof( xm->env ) );
		}
		/* placeholder / normal-map diffuse (NPC skins are swapped
		   in at runtime via .hag): flat fallback beats purple */
		if ( strstr( xm->diffuse, "notexture" ) ||
				strstr( xm->diffuse, "_nm." ) ||
				strstr( xm->diffuse, "/nm/" ) ) {
			xm->diffuse[0] = '\0';
		}
		/* Normal stage (0 for bump/metallic/default_lit
		   two-stage): carried so the renderer can give
		   authored bump surfaces their sun gloss; GL1
		   has no per-pixel normal pass. */
		for ( i = 0; i < nStages; i++ ) {
			if ( stageId[i] == 0 &&
			     ( strstr( stageTex[i], "_nm" ) ||
			       strstr( xm->metamaterial, "bump" ) ||
			       strstr( xm->metamaterial, "metallic" ) ||
			       !Q_stricmp( xm->metamaterial,
					"default_lit" ) ) ) {
				Q_strncpyz( xm->normal, stageTex[i],
					sizeof( xm->normal ) );
			}
		}
		if ( strstr( xm->metamaterial, "lightmap" ) ) {
			for ( i = 0; i < nStages; i++ ) {
				if ( stageId[i] == 2 )
					Q_strncpyz( xm->lightmap, stageTex[i],
						sizeof( xm->lightmap ) );
			}
		}
		count++;
		p += 16;
	}
	return count;
}

static int PA_ParseBindings( const char *xml, paBinding_t *binds,
		int max, int count, qboolean hull ) {
	const char *pat = hull ? "class=\"xgranny_hull_binding\"" :
		"class=\"xgranny_mesh_binding\"";
	const char *p = xml;
	while ( count < max && ( p = strstr( p, pat ) ) != NULL ) {
		const char *next = strstr( p + 16, "class=\"xgranny_" );
		const char *end = next ? next : p + strlen( p );
		char buf[64];
		if ( PA_XmlProp( p, end, "MeshUniqueId", buf, sizeof( buf ) ) ) {
			binds[count].meshId = (unsigned int)strtoul( buf, NULL, 10 );
			binds[count].hull = hull;
			binds[count].ref[0] = '\0';
			if ( !hull ) {
				const char *xmProp = strstr( p, "name=\"XMaterial\"" );
				const char *r = xmProp && xmProp < end ?
					strstr( xmProp, "<REF>" ) : strstr( p, "<REF>" );
				if ( r && r < end ) {
					int len = 0;
					r += 5;
					while ( r[len] && r[len] != '<' &&
							len < (int)sizeof( binds[count].ref ) - 1 )
						len++;
					memcpy( binds[count].ref, r, len );
					binds[count].ref[len] = '\0';
				}
			}
			count++;
		}
		p += 16;
	}
	return count;
}

/* Bones/tags: name + parent + bind-pose world position, composed
   through the parent chain from each bone's Granny transform
   (type 9, 68 bytes: u32 flags [1=position 2=orientation
   4=scaleShear], position[3], orientation quat[4] xyzw,
   scaleShear[3][3]).  Positions converted to game axes/units
   like vertices.  This is the gettagposition source for script
   tags (tent tag_coffee); animation tracks remain skipped. */
static void PA_ExtractBones( paGr2File_t *gf, paGr2Model_t *model,
		int nSkel, paLoc_t skelArr, paLoc_t skelType ) {
	int s, cap = 0;
	/* world matrices (3x4, column-vector) parallel to model->bones */
	float *world = NULL;
	for ( s = 0; s < nSkel; s++ ) {
		paLoc_t skelLoc, bp;
		paMember_t bonesMem, nameMem, parentMem, xformMem, invMem;
		qboolean hasInvMem;
		int nb, b, boneSize, boneAlign, base;
		if ( !PA_RefArrayElem( gf, skelArr, s, &skelLoc ) ) continue;
		if ( !PA_FindMember( gf, skelType, "Bones", &bonesMem ) ||
		     !bonesMem.hasRefType ) continue;
		if ( !PA_GetCountPtr( gf, skelLoc, &bonesMem, &nb, &bp ) ||
		     nb <= 0 || nb > 8192 ) continue;
		if ( !PA_TypeSizeAlign( gf, bonesMem.refType, &boneSize,
				&boneAlign, 0 ) || boneSize <= 0 ) continue;
		hasInvMem = PA_FindMember( gf, bonesMem.refType,
			"InverseWorldTransform", &invMem );
		if ( !PA_FindMember( gf, bonesMem.refType, "Name", &nameMem ) ||
		     !PA_FindMember( gf, bonesMem.refType, "ParentIndex",
				&parentMem ) ||
		     !PA_FindMember( gf, bonesMem.refType, "Transform",
				&xformMem ) ) {
			Com_Printf( S_COLOR_YELLOW
				"PA_Gr2: %s: bone members not found\n",
				model->path );
			continue;
		}
		if ( model->numBones + nb > cap ) {
			int newCap = model->numBones + nb;
			paGr2Bone_t *grown = (paGr2Bone_t *)Z_Malloc(
				sizeof( paGr2Bone_t ) * newCap );
			float *grownW = (float *)Z_Malloc(
				sizeof( float ) * 12 * newCap );
			if ( model->bones ) {
				memcpy( grown, model->bones,
					sizeof( paGr2Bone_t ) * model->numBones );
				memcpy( grownW, world,
					sizeof( float ) * 12 * model->numBones );
				Z_Free( model->bones );
				Z_Free( world );
			}
			model->bones = grown;
			world = grownW;
			cap = newCap;
		}
		base = model->numBones;
		for ( b = 0; b < nb; b++ ) {
			paLoc_t boneLoc = { bp.section,
				bp.offset + b * boneSize };
			paGr2Bone_t *bone = &model->bones[base + b];
			const byte *p;
			float local[12];
			float *w = &world[( base + b ) * 12];
			int parent = -1, r, c, k;
			memset( bone, 0, sizeof( *bone ) );
			bone->skeleton = s;
			bone->localQuat[3] = 1.0f;
			bone->localScaleShear[0] = bone->localScaleShear[4] =
				bone->localScaleShear[8] = 1.0f;
			bone->invWorld[0] = bone->invWorld[5] =
				bone->invWorld[10] = bone->invWorld[15] = 1.0f;
			if ( hasInvMem ) {
				const byte *ip = PA_Gr2_At( gf,
					(paLoc_t){ boneLoc.section,
					boneLoc.offset + invMem.offset }, 64 );
				if ( ip ) {
					int ii;
					for ( ii = 0; ii < 16; ii++ )
						bone->invWorld[ii] =
							PA_RdFloat( ip + ii * 4 );
				}
			}
			PA_GetString( gf, boneLoc, &nameMem, bone->name,
				sizeof( bone->name ) );
			p = PA_Gr2_At( gf, (paLoc_t){ boneLoc.section,
				boneLoc.offset + parentMem.offset }, 4 );
			if ( p ) parent = (int)PA_Rd32( p );
			bone->parent = ( parent >= 0 && parent < b ) ?
				base + parent : -1;
			/* local matrix = T * R(quat) * scaleShear */
			for ( r = 0; r < 12; r++ ) local[r] = 0.0f;
			local[0] = local[5] = local[10] = 1.0f;
			p = PA_Gr2_At( gf, (paLoc_t){ boneLoc.section,
				boneLoc.offset + xformMem.offset }, 68 );
			if ( p && xformMem.type == 9 ) {
				unsigned int flags = PA_Rd32( p );
				bone->localFlags = (int)flags;
				if ( flags & 1 ) {
					bone->localPos[0] = PA_RdFloat( p + 4 );
					bone->localPos[1] = PA_RdFloat( p + 8 );
					bone->localPos[2] = PA_RdFloat( p + 12 );
				}
				if ( flags & 2 ) {
					bone->localQuat[0] = PA_RdFloat( p + 16 );
					bone->localQuat[1] = PA_RdFloat( p + 20 );
					bone->localQuat[2] = PA_RdFloat( p + 24 );
					bone->localQuat[3] = PA_RdFloat( p + 28 );
				}
				if ( flags & 4 ) {
					int ii;
					for ( ii = 0; ii < 9; ii++ )
						bone->localScaleShear[ii] =
							PA_RdFloat( p + 32 + ii * 4 );
				}
				float rot[9] = { 1,0,0, 0,1,0, 0,0,1 };
				float ss[9] = { 1,0,0, 0,1,0, 0,0,1 };
				if ( flags & 2 ) {
					float x = PA_RdFloat( p + 16 );
					float y = PA_RdFloat( p + 20 );
					float z = PA_RdFloat( p + 24 );
					float qw = PA_RdFloat( p + 28 );
					rot[0] = 1 - 2 * ( y*y + z*z );
					rot[1] = 2 * ( x*y - z*qw );
					rot[2] = 2 * ( x*z + y*qw );
					rot[3] = 2 * ( x*y + z*qw );
					rot[4] = 1 - 2 * ( x*x + z*z );
					rot[5] = 2 * ( y*z - x*qw );
					rot[6] = 2 * ( x*z - y*qw );
					rot[7] = 2 * ( y*z + x*qw );
					rot[8] = 1 - 2 * ( x*x + y*y );
				}
				if ( flags & 4 ) {
					for ( k = 0; k < 9; k++ )
						ss[k] = PA_RdFloat( p + 32 + k * 4 );
				}
				for ( r = 0; r < 3; r++ )
					for ( c = 0; c < 3; c++ ) {
						float sum = 0.0f;
						for ( k = 0; k < 3; k++ )
							sum += rot[r*3+k] * ss[k*3+c];
						local[r*4+c] = sum;
					}
				if ( flags & 1 ) {
					local[3]  = PA_RdFloat( p + 4 );
					local[7]  = PA_RdFloat( p + 8 );
					local[11] = PA_RdFloat( p + 12 );
				}
			}
			if ( bone->parent >= 0 ) {
				const float *pw = &world[bone->parent * 12];
				for ( r = 0; r < 3; r++ ) {
					for ( c = 0; c < 3; c++ ) {
						float sum = 0.0f;
						for ( k = 0; k < 3; k++ )
							sum += pw[r*4+k] * local[k*4+c];
						w[r*4+c] = sum;
					}
					w[r*4+3] = pw[r*4+0] * local[3] +
						pw[r*4+1] * local[7] +
						pw[r*4+2] * local[11] + pw[r*4+3];
				}
			} else {
				memcpy( w, local, sizeof( local ) );
			}
			bone->worldPos[0] = w[3];
			bone->worldPos[1] = w[7];
			bone->worldPos[2] = w[11];
			/* bone local axes are the world matrix columns;
			   convert each to game axes (viewmodel JO_gun) */
			for ( c = 0; c < 3; c++ ) {
				bone->worldAxis[c][0] = w[0*4+c];
				bone->worldAxis[c][1] = w[1*4+c];
				bone->worldAxis[c][2] = w[2*4+c];
				PA_BasisConvert( gf, bone->worldAxis[c] );
			}
			PA_BasisConvert( gf, bone->worldPos );
			bone->worldPos[0] *= gf->unitScale;
			bone->worldPos[1] *= gf->unitScale;
			bone->worldPos[2] *= gf->unitScale;
		}
		model->numBones += nb;
	}
	if ( world ) Z_Free( world );
}


/* Material collection pre-extract: name + Maps (usage -> mapped
   material -> texture FromFileName) + own Texture file. */
typedef struct {
	paLoc_t loc;
	char name[PA_GR2_MAX_NAME];
	char textureFile[PA_GR2_MAX_PATH];
	int numMaps;
	paGr2MaterialMap_t *maps;
} paMatInfo_t;

static void PA_TextureFileName( paGr2File_t *gf, paLoc_t matLoc,
		paLoc_t matType, char *out, int outSize ) {
	paMember_t texMem, nameMem;
	paLoc_t texLoc;
	out[0] = '\0';
	if ( PA_FindMember( gf, matType, "Texture", &texMem ) &&
			texMem.hasRefType &&
			PA_GetRef( gf, matLoc, &texMem, &texLoc ) &&
			PA_FindMember( gf, texMem.refType, "FromFileName",
				&nameMem ) ) {
		PA_GetString( gf, texLoc, &nameMem, out, outSize );
	}
}

static paMatInfo_t *PA_ExtractMaterials( paGr2File_t *gf, int nMat,
		paLoc_t matArr, paLoc_t matType ) {
	paMatInfo_t *mats;
	int i;
	if ( nMat <= 0 || nMat > 8192 ) return NULL;
	mats = (paMatInfo_t *)Z_Malloc( nMat * sizeof( paMatInfo_t ) );
	for ( i = 0; i < nMat; i++ ) {
		paMember_t mem;
		if ( !PA_RefArrayElem( gf, matArr, i, &mats[i].loc ) ) {
			mats[i].loc.section = -1;
			continue;
		}
		if ( PA_FindMember( gf, matType, "Name", &mem ) ) {
			PA_GetString( gf, mats[i].loc, &mem, mats[i].name,
				sizeof( mats[i].name ) );
		}
		PA_TextureFileName( gf, mats[i].loc, matType,
			mats[i].textureFile, sizeof( mats[i].textureFile ) );
		if ( PA_FindMember( gf, matType, "Maps", &mem ) &&
				mem.hasRefType ) {
			int nm, mi, msize, malign;
			paLoc_t mp;
			paMember_t usageMem, mapMem;
			if ( PA_GetCountPtr( gf, mats[i].loc, &mem, &nm,
						&mp ) && nm > 0 && nm <= 256 &&
					PA_FindMember( gf, mem.refType, "Usage",
						&usageMem ) &&
					PA_FindMember( gf, mem.refType, "Map",
						&mapMem ) &&
					PA_TypeSizeAlign( gf, mem.refType, &msize,
						&malign, 0 ) && msize > 0 ) {
				mats[i].numMaps = nm;
				mats[i].maps = (paGr2MaterialMap_t *)
					Z_Malloc( nm *
					sizeof( paGr2MaterialMap_t ) );
				for ( mi = 0; mi < nm; mi++ ) {
					paLoc_t mloc = { mp.section,
						mp.offset + mi * msize };
					paGr2MaterialMap_t *map =
						&mats[i].maps[mi];
					paLoc_t subLoc;
					map->bindingIndex = -1;
					PA_GetString( gf, mloc, &usageMem,
						map->usage,
						sizeof( map->usage ) );
					if ( mapMem.hasRefType &&
							PA_GetRef( gf, mloc,
							&mapMem, &subLoc ) ) {
						paMember_t nameMem;
						if ( PA_FindMember( gf,
								mapMem.refType,
								"Name",
								&nameMem ) ) {
							PA_GetString( gf,
								subLoc,
								&nameMem,
								map->materialName,
								sizeof( map->materialName ) );
						}
						PA_TextureFileName( gf, subLoc,
							mapMem.refType,
							map->textureFile,
							sizeof( map->textureFile ) );
					}
				}
			}
		}
	}
	return mats;
}

static void PA_FreeMatInfos( paMatInfo_t *mats, int nMat ) {
	int i;
	if ( !mats ) return;
	for ( i = 0; i < nMat; i++ ) {
		if ( mats[i].maps ) Z_Free( mats[i].maps );
	}
	Z_Free( mats );
}

static qboolean PA_Gr2_Extract( paGr2File_t *gf, paGr2Model_t *model,
		const char *path ) {
	int nVD = 0, nTopo = 0, nMesh = 0, nMat = 0, nSkel = 0;
	int nModel = 0, nAnim = 0, i;
	paLoc_t vdArr, topoArr, meshArr, matArr, skelArr, modelArr, animArr;
	paLoc_t vdType, topoType, meshType, matType, skelType, modelType,
		animType;
	paVertexData_t *vds = NULL;
	paTopology_t *tops = NULL;
	paMatInfo_t *matInfos = NULL;

	PA_ParseArtToolBasis( gf );

	if ( !PA_Collection( gf, "VertexDatas", &nVD, &vdArr, &vdType ) ||
			!PA_Collection( gf, "TriTopologies", &nTopo, &topoArr,
				&topoType ) ||
			!PA_Collection( gf, "Meshes", &nMesh, &meshArr, &meshType ) ) {
		Com_Printf( S_COLOR_YELLOW
			"PA_Gr2: %s: missing core collections\n", path );
		return qfalse;
	}
	PA_Collection( gf, "Materials", &nMat, &matArr, &matType );
	PA_Collection( gf, "Skeletons", &nSkel, &skelArr, &skelType );
	PA_Collection( gf, "Models", &nModel, &modelArr, &modelType );
	PA_Collection( gf, "Animations", &nAnim, &animArr, &animType );
	if ( nMesh < 0 || nMesh > PA_GR2_MAX_MESHES || nVD < 0 ||
			nVD > PA_GR2_MAX_MESHES || nTopo < 0 ||
			nTopo > PA_GR2_MAX_MESHES ) {
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: %s: implausible counts\n",
			path );
		return qfalse;
	}
	matInfos = PA_ExtractMaterials( gf, nMat, matArr, matType );
	model->numMaterials = nMat;
	model->numSkeletons = nSkel;
	model->numModels = nModel;
	model->numAnimations = nAnim;

	// bones/tags: name + parent + bind-pose world position
	// (animation tracks still skipped)
	PA_ExtractBones( gf, model, nSkel, skelArr, skelType );
	memcpy( model->basis, gf->basis, sizeof( model->basis ) );
	model->unitScale = gf->unitScale;
	/* resolve mesh BoneBindings names to global bone indices
	   (meshes are extracted after this point in PA_Gr2_Extract,
	   so resolution happens at the end -- see below) */
	model->totalBones = model->numBones;

	if ( nVD > 0 ) vds = (paVertexData_t *)Z_Malloc(
		nVD * sizeof( paVertexData_t ) );
	for ( i = 0; i < nVD; i++ ) {
		paLoc_t loc;
		if ( !PA_RefArrayElem( gf, vdArr, i, &loc ) ||
				!PA_ExtractVertexData( gf, vdType, loc, &vds[i] ) ) {
			Com_Printf( S_COLOR_YELLOW
				"PA_Gr2: %s: vertex data %i failed\n", path, i );
			PA_FreeVertexDatas( vds, nVD );
			return qfalse;
		}
	}
	if ( nTopo > 0 ) tops = (paTopology_t *)Z_Malloc(
		nTopo * sizeof( paTopology_t ) );
	for ( i = 0; i < nTopo; i++ ) {
		paLoc_t loc;
		if ( !PA_RefArrayElem( gf, topoArr, i, &loc ) ||
				!PA_ExtractTopology( gf, topoType, loc, &tops[i] ) ) {
			Com_Printf( S_COLOR_YELLOW
				"PA_Gr2: %s: topology %i failed\n", path, i );
			PA_FreeVertexDatas( vds, nVD );
			PA_FreeTopologies( tops, nTopo );
			return qfalse;
		}
	}

	model->numMeshes = nMesh;
	if ( nMesh > 0 ) model->meshes = (paGr2Mesh_t *)Z_Malloc(
		nMesh * sizeof( paGr2Mesh_t ) );
	for ( i = 0; i < nMesh; i++ ) {
		paLoc_t meshLoc, vdLoc, topoLoc;
		paMember_t mem;
		paGr2Mesh_t *mesh = &model->meshes[i];
		paVertexData_t *vd = NULL;
		paTopology_t *topo = NULL;
		int j;
		mesh->meshId = -1;
		mesh->modelIndex = -1;
		mesh->fogEnable = -1;
		if ( !PA_RefArrayElem( gf, meshArr, i, &meshLoc ) ) goto fail;
		if ( PA_FindMember( gf, meshType, "Name", &mem ) ) {
			PA_GetString( gf, meshLoc, &mem, mesh->name,
				sizeof( mesh->name ) );
		}
		if ( !PA_FindMember( gf, meshType, "PrimaryVertexData", &mem ) ||
				!PA_GetRef( gf, meshLoc, &mem, &vdLoc ) ) goto fail;
		if ( !PA_FindMember( gf, meshType, "PrimaryTopology", &mem ) ||
				!PA_GetRef( gf, meshLoc, &mem, &topoLoc ) ) goto fail;
		for ( j = 0; j < nVD; j++ ) {
			if ( vds[j].loc.section == vdLoc.section &&
					vds[j].loc.offset == vdLoc.offset ) vd = &vds[j];
		}
		for ( j = 0; j < nTopo; j++ ) {
			if ( tops[j].loc.section == topoLoc.section &&
					tops[j].loc.offset == topoLoc.offset ) {
				topo = &tops[j];
			}
		}
		if ( !vd || !topo ) goto fail;
		// steal buffers
		mesh->numVerts = vd->numVerts;
		mesh->skinned = vd->skinned;
		if ( mesh->skinned ) model->numSkinnedMeshes++;
		mesh->positions = vd->positions; vd->positions = NULL;
		mesh->normals = vd->normals; vd->normals = NULL;
		mesh->uvs = vd->uvs; vd->uvs = NULL;
		mesh->uv1s = vd->uv1s; vd->uv1s = NULL;
		mesh->tangents = vd->tangents; vd->tangents = NULL;
		mesh->binormals = vd->binormals; vd->binormals = NULL;
		mesh->boneIndices = vd->boneIndices; vd->boneIndices = NULL;
		mesh->boneWeights = vd->boneWeights; vd->boneWeights = NULL;
		mesh->numIndices = topo->numIndices;
		mesh->indices = topo->indices; topo->indices = NULL;
		mesh->numGroups = topo->numGroups;
		mesh->groups = topo->groups; topo->groups = NULL;
		/* MaterialBindings: every binding's material name +
		   its Maps; mesh->materialName stays binding 0 for
		   the existing master-XML assignment below. */
		if ( PA_FindMember( gf, meshType, "MaterialBindings",
				&mem ) && mem.hasRefType ) {
			int nb, bi, bsize, balign, totalMaps = 0;
			paLoc_t bp;
			paMember_t matMem;
			if ( PA_GetCountPtr( gf, meshLoc, &mem, &nb, &bp ) &&
					nb > 0 && nb <= 256 &&
					PA_FindMember( gf, mem.refType,
						"Material", &matMem ) &&
					PA_TypeSizeAlign( gf, mem.refType,
						&bsize, &balign, 0 ) &&
					bsize > 0 ) {
				mesh->numMaterialBindings = nb;
				mesh->materialBindings =
					(paGr2MaterialBinding_t *)Z_Malloc(
					nb * sizeof( paGr2MaterialBinding_t ) );
				for ( bi = 0; bi < nb; bi++ ) {
					paLoc_t bindLoc = { bp.section,
						bp.offset + bi * bsize };
					paLoc_t matLoc;
					paGr2MaterialBinding_t *bind =
						&mesh->materialBindings[bi];
					int mi2;
					bind->fogEnable = -1;
					if ( !PA_GetRef( gf, bindLoc, &matMem,
							&matLoc ) ) continue;
					for ( mi2 = 0; mi2 < nMat; mi2++ ) {
						if ( matInfos &&
							matInfos[mi2].loc.section ==
								matLoc.section &&
							matInfos[mi2].loc.offset ==
								matLoc.offset ) {
							Q_strncpyz( bind->name,
								matInfos[mi2].name,
								sizeof( bind->name ) );
							totalMaps +=
								matInfos[mi2].numMaps;
							if ( matInfos[mi2].textureFile[0] )
								totalMaps++;
							break;
						}
					}
					if ( !bind->name[0] ) {
						paMember_t nameMem;
						if ( PA_FindMember( gf, matType,
								"Name",
								&nameMem ) ) {
							PA_GetString( gf, matLoc,
								&nameMem,
								bind->name,
								sizeof( bind->name ) );
						}
					}
				}
				if ( nb > 0 ) {
					Q_strncpyz( mesh->materialName,
						mesh->materialBindings[0].name,
						sizeof( mesh->materialName ) );
				}
				if ( totalMaps > 0 ) {
					int outMap = 0;
					mesh->materialMaps =
						(paGr2MaterialMap_t *)Z_Malloc(
						totalMaps *
						sizeof( paGr2MaterialMap_t ) );
					for ( bi = 0; bi < nb; bi++ ) {
						paLoc_t bindLoc = { bp.section,
							bp.offset + bi * bsize };
						paLoc_t matLoc;
						int mi2, k;
						if ( !PA_GetRef( gf, bindLoc,
								&matMem,
								&matLoc ) )
							continue;
						for ( mi2 = 0; mi2 < nMat; mi2++ ) {
							if ( !matInfos ||
								matInfos[mi2].loc.section !=
									matLoc.section ||
								matInfos[mi2].loc.offset !=
									matLoc.offset )
								continue;
							if ( matInfos[mi2].textureFile[0] ) {
								paGr2MaterialMap_t *map =
									&mesh->materialMaps[outMap++];
								map->bindingIndex = bi;
								Q_strncpyz( map->usage,
									"Texture",
									sizeof( map->usage ) );
								Q_strncpyz( map->materialName,
									matInfos[mi2].name,
									sizeof( map->materialName ) );
								Q_strncpyz( map->textureFile,
									matInfos[mi2].textureFile,
									sizeof( map->textureFile ) );
							}
							for ( k = 0; k <
									matInfos[mi2].numMaps;
									k++ ) {
								mesh->materialMaps[outMap] =
									matInfos[mi2].maps[k];
								mesh->materialMaps[outMap].bindingIndex = bi;
								outMap++;
							}
							break;
						}
					}
					mesh->numMaterialMaps = outMap;
				}
			}
		}
		if ( PA_FindMember( gf, meshType, "BoneBindings", &mem ) ) {
			int nb;
			paLoc_t bp;
			if ( PA_GetCountPtr( gf, meshLoc, &mem, &nb, &bp ) &&
					nb > 0 && nb <= 4096 ) {
				mesh->numBoneBindings = nb;
				if ( mem.hasRefType ) {
					paMember_t nameMem;
					int bindSize, bindAlign, bi2;
					if ( PA_FindMember( gf, mem.refType,
							"BoneName", &nameMem ) &&
							PA_TypeSizeAlign( gf,
							mem.refType, &bindSize,
							&bindAlign, 0 ) &&
							bindSize > 0 ) {
						mesh->boneBindingNames =
							(char (*)[PA_GR2_MAX_NAME])
							Z_Malloc( nb *
							PA_GR2_MAX_NAME );
						for ( bi2 = 0; bi2 < nb; bi2++ ) {
							paLoc_t bindLoc = {
								bp.section,
								bp.offset +
								bi2 * bindSize };
							PA_GetString( gf,
								bindLoc,
								&nameMem,
								mesh->boneBindingNames[bi2],
								PA_GR2_MAX_NAME );
						}
					}
				}
			}
		}
		// ExtendedData variant: Mesh_ID if present
		if ( PA_FindMember( gf, meshType, "ExtendedData", &mem ) ) {
			paLoc_t extType, extObj;
			if ( PA_Gr2_Reloc( gf, meshLoc.section,
					meshLoc.offset + mem.offset, &extType ) &&
					PA_Gr2_Reloc( gf, meshLoc.section,
					meshLoc.offset + mem.offset + 4, &extObj ) ) {
				paMember_t idMem;
				if ( PA_FindMember( gf, extType, "Mesh_ID", &idMem ) ) {
					const byte *p = PA_Gr2_At( gf,
						(paLoc_t){ extObj.section,
							extObj.offset + idMem.offset }, 4 );
					if ( p ) mesh->meshId = (int)PA_Rd32( p );
				}
			}
		}
		// bounds
		if ( mesh->numVerts > 0 ) {
			int v, a;
			for ( a = 0; a < 3; a++ ) {
				mesh->mins[a] = mesh->maxs[a] = mesh->positions[a];
			}
			for ( v = 0; v < mesh->numVerts; v++ ) {
				for ( a = 0; a < 3; a++ ) {
					float x = mesh->positions[v*3+a];
					if ( x < mesh->mins[a] ) mesh->mins[a] = x;
					if ( x > mesh->maxs[a] ) mesh->maxs[a] = x;
				}
			}
		}
		model->totalVerts += mesh->numVerts;
		model->totalIndices += mesh->numIndices;
		if ( i == 0 ) {
			memcpy( model->mins, mesh->mins, sizeof( model->mins ) );
			memcpy( model->maxs, mesh->maxs, sizeof( model->maxs ) );
		} else {
			int a;
			for ( a = 0; a < 3; a++ ) {
				if ( mesh->mins[a] < model->mins[a] ) {
					model->mins[a] = mesh->mins[a];
				}
				if ( mesh->maxs[a] > model->maxs[a] ) {
					model->maxs[a] = mesh->maxs[a];
				}
			}
		}
		continue;
	fail:
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: %s: mesh %i failed\n",
			path, i );
		PA_FreeMatInfos( matInfos, nMat );
		PA_FreeVertexDatas( vds, nVD );
		PA_FreeTopologies( tops, nTopo );
		return qfalse;
	}

	// Embedded materials: master Model_Data bindings first, then
	// per-Granny-material ExtendedData fallback by material name,
	// then external materials/<name>.xmat where embedded is
	// absent (campaign/MP models; pa_xmat.h stage semantics).
	{
		paXMat_t *xmats = (paXMat_t *)Z_Malloc(
			sizeof( paXMat_t ) * PA_GR2_MAX_XMATS );
		paBinding_t *binds = (paBinding_t *)Z_Malloc(
			sizeof( paBinding_t ) * PA_GR2_MAX_BINDINGS );
		int nX = 0, nB = 0, assigned = 0, hulls = 0;
		int extAssigned = 0, extMissed = 0;
		// master XML from skeleton bones (Model_Info_Node)
		for ( i = 0; i < nSkel; i++ ) {
			paLoc_t skelLoc;
			paMember_t bones;
			int nb, b, boneSize, boneAlign;
			paLoc_t bp;
			if ( !PA_RefArrayElem( gf, skelArr, i, &skelLoc ) ) continue;
			if ( !PA_FindMember( gf, skelType, "Bones", &bones ) ||
					!bones.hasRefType ) continue;
			if ( !PA_GetCountPtr( gf, skelLoc, &bones, &nb, &bp ) ||
					nb <= 0 || nb > 100000 ) continue;
			if ( !PA_TypeSizeAlign( gf, bones.refType, &boneSize,
					&boneAlign, 0 ) || boneSize <= 0 ) continue;
			for ( b = 0; b < nb; b++ ) {
				paLoc_t boneLoc = { bp.section,
					bp.offset + b * boneSize };
				char *xml = PA_ExtString( gf, boneLoc, bones.refType,
					"Model_Data", "xgranny_file_info" );
				if ( xml ) {
					nX = PA_ParseXMats( xml, xmats,
						PA_GR2_MAX_XMATS, nX );
					nB = PA_ParseBindings( xml, binds,
						PA_GR2_MAX_BINDINGS, nB, qfalse );
					nB = PA_ParseBindings( xml, binds,
						PA_GR2_MAX_BINDINGS, nB, qtrue );
					Z_Free( xml );
				}
			}
		}
		// per-material embedded defs, keyed by Granny material name
		{
			int baseX = nX;
			for ( i = 0; i < nMat && nX < PA_GR2_MAX_XMATS; i++ ) {
				paLoc_t matLoc;
				paMember_t nameMem;
				char matName[PA_GR2_MAX_NAME];
				char *xml;
				if ( !PA_RefArrayElem( gf, matArr, i, &matLoc ) ) continue;
				matName[0] = '\0';
				if ( PA_FindMember( gf, matType, "Name", &nameMem ) )
					PA_GetString( gf, matLoc, &nameMem, matName,
						sizeof( matName ) );
				xml = PA_ExtString( gf, matLoc, matType, NULL,
					"xgranny_file_info" );
				if ( xml ) {
					int before = nX;
					nX = PA_ParseXMats( xml, xmats,
						PA_GR2_MAX_XMATS, nX );
					if ( nX > before && !xmats[before].name[0] )
						Q_strncpyz( xmats[before].name, matName,
							sizeof( xmats[before].name ) );
					Z_Free( xml );
				}
			}
			(void)baseX;
		}
		if ( nX == 0 ) {
			int sec;
			for ( sec = 0; sec < gf->numSecs; sec++ ) {
				const byte *data = gf->secs[sec].data;
				int size = gf->secs[sec].expandedSize, off;
				if ( !data || size <= 0 ) continue;
				for ( off = 0; off + 32 < size; off++ ) {
					if ( !memcmp( data + off,
							"<PERSISTENT class=\"xgranny_file_info\"",
							32 ) ) {
						/* XML is NUL-terminated in section;
						   copy to be safe for strstr parsers */
						int len = 0;
						char *xml;
						while ( off + len < size &&
								data[off + len] ) len++;
						xml = (char *)Z_Malloc( len + 1 );
						memcpy( xml, data + off, len );
						xml[len] = '\0';
						nX = PA_ParseXMats( xml, xmats,
							PA_GR2_MAX_XMATS, nX );
						nB = PA_ParseBindings( xml, binds,
							PA_GR2_MAX_BINDINGS, nB, qfalse );
						nB = PA_ParseBindings( xml, binds,
							PA_GR2_MAX_BINDINGS, nB, qtrue );
						Z_Free( xml );
						off += len;
					}
				}
			}
		}
		for ( i = 0; i < nMesh; i++ ) {
			paGr2Mesh_t *mesh = &model->meshes[i];
			const paXMat_t *xm = NULL;
			int j;
			for ( j = 0; j < nB; j++ ) {
				if ( binds[j].meshId ==
						(unsigned int)mesh->meshId ) {
					if ( binds[j].hull ) {
						mesh->hull = qtrue;
						hulls++;
					} else {
						int k;
						for ( k = 0; k < nX; k++ ) {
							if ( !Q_stricmp( xmats[k].id,
									binds[j].ref ) ) {
								xm = &xmats[k];
								break;
							}
						}
					}
				}
			}
			if ( !xm && mesh->materialName[0] ) {
				for ( j = 0; j < nX; j++ ) {
					if ( !Q_stricmp( xmats[j].name,
							mesh->materialName ) ) {
						xm = &xmats[j];
						break;
					}
				}
			}
			if ( xm ) {
				Q_strncpyz( mesh->diffuseTex, xm->diffuse,
					sizeof( mesh->diffuseTex ) );
				Q_strncpyz( mesh->lightmapTex, xm->lightmap,
					sizeof( mesh->lightmapTex ) );
				Q_strncpyz( mesh->metamaterial, xm->metamaterial,
					sizeof( mesh->metamaterial ) );
				Q_strncpyz( mesh->envTex, xm->env,
					sizeof( mesh->envTex ) );
				Q_strncpyz( mesh->normalTex, xm->normal,
					sizeof( mesh->normalTex ) );
				mesh->specular = xm->specular;
				mesh->alphaBlend = xm->alphaBlend;
				mesh->alphaTest = xm->alphaTest;
				mesh->alphaRef = xm->alphaRef;
				mesh->cullMode = xm->cullMode;
				assigned++;
			}
			/* External .xmat where embedded is absent, or
			   embedded carries no diffuse (skin placeholder
			   swapped via .hag; external skin/clothes defs
			   name the real diffuse at stage 3).  Embedded
			   lightmap/blend/cull win when present. */
			if ( !mesh->hull && mesh->materialName[0] &&
					( !xm || !mesh->diffuseTex[0] ) ) {
				const paXMatDef_t *ext =
					PA_XMat_Load( mesh->materialName );
				if ( ext ) {
					if ( !mesh->diffuseTex[0] )
						Q_strncpyz( mesh->diffuseTex,
							ext->diffuse,
							sizeof( mesh->diffuseTex ) );
					if ( !mesh->lightmapTex[0] )
						Q_strncpyz( mesh->lightmapTex,
							ext->lightmap,
							sizeof( mesh->lightmapTex ) );
					if ( !xm ) {
						Q_strncpyz( mesh->metamaterial,
							ext->metamaterial,
							sizeof( mesh->metamaterial ) );
						mesh->alphaBlend = ext->alphaBlend;
						mesh->alphaTest = ext->alphaTest;
						mesh->alphaRef = ext->alphaRef;
						mesh->cullMode =
							ext->cullMode > 0 ?
							ext->cullMode : 0;
					}
					mesh->fogEnable = ext->fogEnable;
					if ( !xm ) {
						Q_strncpyz( mesh->envTex, ext->env,
							sizeof( mesh->envTex ) );
						mesh->specular = ext->specular;
					}
					if ( !mesh->normalTex[0] )
						Q_strncpyz( mesh->normalTex,
							ext->normal,
							sizeof( mesh->normalTex ) );
					mesh->uvScroll[0] = ext->uvScroll[0];
					mesh->uvScroll[1] = ext->uvScroll[1];
					mesh->uvRotateSpeed = ext->uvRotateSpeed;
					mesh->throb = ext->throb;
					mesh->throbColor[0] = ext->throbColor[0];
					mesh->throbColor[1] = ext->throbColor[1];
					mesh->throbColor[2] = ext->throbColor[2];
					extAssigned++;
				} else if ( !xm ) {
					extMissed++;
				}
			}
		}
		/* Per-binding render fields for triangle groups:
		   binding 0 mirrors the mesh assignment above; later
		   bindings resolve embedded-by-name, then external
		   .xmat, then fall back to binding 0 fields. */
		for ( i = 0; i < nMesh; i++ ) {
			paGr2Mesh_t *mesh = &model->meshes[i];
			int bi;
			for ( bi = 0; bi < mesh->numMaterialBindings; bi++ ) {
				paGr2MaterialBinding_t *bind =
					&mesh->materialBindings[bi];
				const paXMat_t *xm = NULL;
				int j;
				if ( bi == 0 ) {
					Q_strncpyz( bind->diffuseTex,
						mesh->diffuseTex,
						sizeof( bind->diffuseTex ) );
					Q_strncpyz( bind->lightmapTex,
						mesh->lightmapTex,
						sizeof( bind->lightmapTex ) );
					Q_strncpyz( bind->metamaterial,
						mesh->metamaterial,
						sizeof( bind->metamaterial ) );
					Q_strncpyz( bind->envTex, mesh->envTex,
						sizeof( bind->envTex ) );
				Q_strncpyz( bind->normalTex, mesh->normalTex,
					sizeof( bind->normalTex ) );
					bind->specular = mesh->specular;
					bind->alphaBlend = mesh->alphaBlend;
					bind->alphaTest = mesh->alphaTest;
					bind->alphaRef = mesh->alphaRef;
					bind->cullMode = mesh->cullMode;
					bind->fogEnable = mesh->fogEnable;
					bind->uvScroll[0] = mesh->uvScroll[0];
					bind->uvScroll[1] = mesh->uvScroll[1];
					bind->uvRotateSpeed =
						mesh->uvRotateSpeed;
					bind->throb = mesh->throb;
					memcpy( bind->throbColor,
						mesh->throbColor,
						sizeof( bind->throbColor ) );
					continue;
				}
				for ( j = 0; j < nX; j++ ) {
					if ( bind->name[0] &&
						!Q_stricmp( xmats[j].name,
							bind->name ) ) {
						xm = &xmats[j];
						break;
					}
				}
				if ( xm ) {
					Q_strncpyz( bind->diffuseTex, xm->diffuse,
						sizeof( bind->diffuseTex ) );
					Q_strncpyz( bind->lightmapTex,
						xm->lightmap,
						sizeof( bind->lightmapTex ) );
					Q_strncpyz( bind->metamaterial,
						xm->metamaterial,
						sizeof( bind->metamaterial ) );
					Q_strncpyz( bind->envTex, xm->env,
						sizeof( bind->envTex ) );
				Q_strncpyz( bind->normalTex, xm->normal,
					sizeof( bind->normalTex ) );
					bind->specular = xm->specular;
					bind->alphaBlend = xm->alphaBlend;
					bind->alphaTest = xm->alphaTest;
					bind->alphaRef = xm->alphaRef;
					bind->cullMode = xm->cullMode;
				} else if ( bind->name[0] ) {
					const paXMatDef_t *ext =
						PA_XMat_Load( bind->name );
					if ( ext ) {
						Q_strncpyz( bind->diffuseTex,
							ext->diffuse,
							sizeof( bind->diffuseTex ) );
						Q_strncpyz( bind->lightmapTex,
							ext->lightmap,
							sizeof( bind->lightmapTex ) );
						Q_strncpyz( bind->metamaterial,
							ext->metamaterial,
							sizeof( bind->metamaterial ) );
						bind->alphaBlend = ext->alphaBlend;
						bind->alphaTest = ext->alphaTest;
						bind->alphaRef = ext->alphaRef;
						bind->cullMode = ext->cullMode > 0 ?
							ext->cullMode : 0;
						bind->fogEnable = ext->fogEnable;
						Q_strncpyz( bind->envTex, ext->env,
							sizeof( bind->envTex ) );
				Q_strncpyz( bind->normalTex, ext->normal,
					sizeof( bind->normalTex ) );
						bind->specular = ext->specular;
						bind->uvScroll[0] = ext->uvScroll[0];
						bind->uvScroll[1] = ext->uvScroll[1];
						bind->uvRotateSpeed =
							ext->uvRotateSpeed;
						bind->throb = ext->throb;
						memcpy( bind->throbColor,
							ext->throbColor,
							sizeof( bind->throbColor ) );
					}
				}
				if ( !bind->diffuseTex[0] &&
						!bind->lightmapTex[0] &&
						mesh->numMaterialBindings > 0 ) {
					/* unresolved group material: keep the
					   mesh material rather than flat */
					paGr2MaterialBinding_t *b0 =
						&mesh->materialBindings[0];
					Q_strncpyz( bind->diffuseTex,
						b0->diffuseTex,
						sizeof( bind->diffuseTex ) );
					Q_strncpyz( bind->lightmapTex,
						b0->lightmapTex,
						sizeof( bind->lightmapTex ) );
					Q_strncpyz( bind->metamaterial,
						b0->metamaterial,
						sizeof( bind->metamaterial ) );
					Q_strncpyz( bind->envTex, b0->envTex,
						sizeof( bind->envTex ) );
					bind->specular = b0->specular;
				}
			}
		}
		if ( nX > 0 || nB > 0 || extAssigned > 0 || extMissed > 0 ) {
			Com_Printf( "PA_Gr2: %s: %i embedded materials, "
				"%i bindings, %i meshes assigned, %i hull, "
				"%i external .xmat, %i external miss\n",
				path, nX, nB, assigned, hulls,
				extAssigned, extMissed );
		}
		Z_Free( xmats );
		Z_Free( binds );
	}
	/* resolve mesh BoneBindings names to global bone indices */
	{
		int mi;
		for ( mi = 0; mi < model->numMeshes; mi++ ) {
			paGr2Mesh_t *m = &model->meshes[mi];
			int bi;
			if ( !m->numBoneBindings ) continue;
			m->boneBindingBones = (int *)Z_Malloc(
				m->numBoneBindings * sizeof( int ) );
			for ( bi = 0; bi < m->numBoneBindings; bi++ ) {
				int k, found = -1;
				for ( k = 0; k < model->numBones; k++ ) {
					if ( !strcmp( model->bones[k].name,
							m->boneBindingNames ? m->boneBindingNames[bi] : "" ) ) {
						found = k;
						break;
					}
				}
				m->boneBindingBones[bi] = found;
			}
		}
	}
	/* Model objects: name, skeleton binding, InitialPlacement,
	   MeshBindings -> mesh indices (mesh->modelIndex = first
	   binding model).  Mesh locs are re-read from meshArr. */
	if ( nModel > 0 && nModel <= 8192 ) {
		model->modelObjects = (paGr2ModelObject_t *)Z_Malloc(
			nModel * sizeof( paGr2ModelObject_t ) );
		for ( i = 0; i < nModel; i++ ) {
			paGr2ModelObject_t *obj = &model->modelObjects[i];
			paLoc_t modelLoc;
			paMember_t mem;
			obj->skeletonIndex = -1;
			obj->placementQuat[3] = 1.0f;
			obj->placementScaleShear[0] = 1.0f;
			obj->placementScaleShear[4] = 1.0f;
			obj->placementScaleShear[8] = 1.0f;
			if ( !PA_RefArrayElem( gf, modelArr, i, &modelLoc ) )
				continue;
			if ( PA_FindMember( gf, modelType, "Name", &mem ) ) {
				PA_GetString( gf, modelLoc, &mem, obj->name,
					sizeof( obj->name ) );
			}
			if ( PA_FindMember( gf, modelType, "Skeleton",
					&mem ) ) {
				paLoc_t skelLoc;
				int si;
				if ( PA_GetRef( gf, modelLoc, &mem,
						&skelLoc ) ) {
					for ( si = 0; si < nSkel; si++ ) {
						paLoc_t sl;
						if ( PA_RefArrayElem( gf,
								skelArr, si,
								&sl ) &&
							sl.section ==
								skelLoc.section &&
							sl.offset ==
								skelLoc.offset ) {
							obj->skeletonIndex = si;
							break;
						}
					}
				}
			}
			if ( PA_FindMember( gf, modelType,
					"InitialPlacement", &mem ) ) {
				const byte *tp = PA_Gr2_At( gf,
					(paLoc_t){ modelLoc.section,
					modelLoc.offset + mem.offset }, 68 );
				if ( tp ) {
					int k;
					obj->placementFlags =
						(int)PA_Rd32( tp );
					for ( k = 0; k < 3; k++ )
						obj->placementPos[k] =
							PA_RdFloat( tp + 4 + k * 4 );
					for ( k = 0; k < 4; k++ )
						obj->placementQuat[k] =
							PA_RdFloat( tp + 16 + k * 4 );
					for ( k = 0; k < 9; k++ )
						obj->placementScaleShear[k] =
							PA_RdFloat( tp + 32 + k * 4 );
				}
			}
			if ( PA_FindMember( gf, modelType, "MeshBindings",
					&mem ) && mem.hasRefType ) {
				int nb, bi, bsize, balign, out = 0;
				paLoc_t bp;
				paMember_t meshMem;
				if ( PA_GetCountPtr( gf, modelLoc, &mem, &nb,
						&bp ) && nb > 0 && nb <= 8192 &&
					PA_FindMember( gf, mem.refType,
						"Mesh", &meshMem ) &&
					PA_TypeSizeAlign( gf, mem.refType,
						&bsize, &balign, 0 ) &&
					bsize > 0 ) {
					obj->meshIndices = (int *)Z_Malloc(
						nb * sizeof( int ) );
					for ( bi = 0; bi < nb; bi++ ) {
						paLoc_t bindLoc = { bp.section,
							bp.offset + bi * bsize };
						paLoc_t meshLoc;
						int mi2;
						if ( !PA_GetRef( gf, bindLoc,
								&meshMem,
								&meshLoc ) )
							continue;
						for ( mi2 = 0; mi2 < nMesh; mi2++ ) {
							paLoc_t ml;
							if ( PA_RefArrayElem( gf,
									meshArr,
									mi2, &ml ) &&
								ml.section ==
									meshLoc.section &&
								ml.offset ==
									meshLoc.offset ) {
								obj->meshIndices[out++] = mi2;
								if ( model->meshes[mi2].modelIndex < 0 )
									model->meshes[mi2].modelIndex = i;
								break;
							}
						}
					}
					obj->numMeshBindings = out;
				}
			}
		}
	}
	PA_FreeMatInfos( matInfos, nMat );
	PA_FreeVertexDatas( vds, nVD );
	PA_FreeTopologies( tops, nTopo );
	return qtrue;
}

int PA_Gr2_GroupBindingIndex( const paGr2Mesh_t *mesh,
		const paGr2TriGroup_t *group ) {
	int idx;
	if ( !mesh || mesh->numMaterialBindings <= 0 ) return -1;
	idx = group ? group->materialIndex : 0;
	/* exporter wrote 1 for many lone-binding meshes; clamp */
	if ( idx < 0 ) idx = 0;
	if ( idx >= mesh->numMaterialBindings )
		idx = mesh->numMaterialBindings - 1;
	return idx;
}

qboolean PA_Gr2_MeshPlacementMatrix( const paGr2Model_t *model,
		const paGr2Mesh_t *mesh, float m[12] ) {
	const paGr2ModelObject_t *obj;
	float local[12], rot[9] = { 1,0,0, 0,1,0, 0,0,1 };
	int r, c, k;
	memset( m, 0, 12 * sizeof( float ) );
	m[0] = m[5] = m[10] = 1.0f;
	if ( !model || !mesh || mesh->modelIndex < 0 ||
			mesh->modelIndex >= model->numModels ||
			!model->modelObjects ) {
		return qfalse;
	}
	obj = &model->modelObjects[mesh->modelIndex];
	if ( !obj->placementFlags ) return qfalse;
	if ( obj->placementFlags & 2 ) {
		float x = obj->placementQuat[0], y = obj->placementQuat[1];
		float z = obj->placementQuat[2], w = obj->placementQuat[3];
		float len = (float)sqrt( x*x + y*y + z*z + w*w );
		if ( len > 0.0f ) { x /= len; y /= len; z /= len; w /= len; }
		rot[0] = 1 - 2 * ( y*y + z*z );
		rot[1] = 2 * ( x*y - z*w );
		rot[2] = 2 * ( x*z + y*w );
		rot[3] = 2 * ( x*y + z*w );
		rot[4] = 1 - 2 * ( x*x + z*z );
		rot[5] = 2 * ( y*z - x*w );
		rot[6] = 2 * ( x*z - y*w );
		rot[7] = 2 * ( y*z + x*w );
		rot[8] = 1 - 2 * ( x*x + y*y );
	}
	memset( local, 0, sizeof( local ) );
	for ( r = 0; r < 3; r++ ) {
		for ( c = 0; c < 3; c++ ) {
			if ( obj->placementFlags & 4 ) {
				float sum = 0.0f;
				for ( k = 0; k < 3; k++ )
					sum += rot[r*3+k] *
						obj->placementScaleShear[k*3+c];
				local[r*4+c] = sum;
			} else {
				local[r*4+c] = rot[r*3+c];
			}
		}
		local[r*4+3] = ( obj->placementFlags & 1 ) ?
			obj->placementPos[r] : 0.0f;
	}
	/* native -> game: m = B * local * B^T for rotation part,
	   translation basis-converted and unit-scaled, matching
	   vertex/bone conversion.  B rows are model->basis. */
	for ( r = 0; r < 3; r++ ) {
		for ( c = 0; c < 3; c++ ) {
			float sum = 0.0f;
			int a, b;
			for ( a = 0; a < 3; a++ )
				for ( b = 0; b < 3; b++ )
					sum += model->basis[r][a] *
						local[a*4+b] *
						model->basis[c][b];
			m[r*4+c] = sum;
		}
		m[r*4+3] = ( local[3] * model->basis[r][0] +
			local[7] * model->basis[r][1] +
			local[11] * model->basis[r][2] ) *
			model->unitScale;
	}
	return qtrue;
}

/* ------------------------------------------------------------------ */
/* Cache + public API                                                 */
/* ------------------------------------------------------------------ */

static paGr2Model_t *pa_cache[PA_GR2_MAX_CACHE];
static int pa_cacheCount;

static void PA_Gr2_FreeModel( paGr2Model_t *model ) {
	int i;
	if ( !model ) return;
	for ( i = 0; i < model->numMeshes; i++ ) {
		paGr2Mesh_t *m = &model->meshes[i];
		if ( m->positions ) Z_Free( m->positions );
		if ( m->normals ) Z_Free( m->normals );
		if ( m->uvs ) Z_Free( m->uvs );
		if ( m->uv1s ) Z_Free( m->uv1s );
		if ( m->tangents ) Z_Free( m->tangents );
		if ( m->binormals ) Z_Free( m->binormals );
		if ( m->boneIndices ) Z_Free( m->boneIndices );
		if ( m->boneWeights ) Z_Free( m->boneWeights );
		if ( m->boneBindingBones ) Z_Free( m->boneBindingBones );
		if ( m->boneBindingNames ) Z_Free( m->boneBindingNames );
		if ( m->indices ) Z_Free( m->indices );
		if ( m->groups ) Z_Free( m->groups );
		if ( m->materialBindings ) Z_Free( m->materialBindings );
		if ( m->materialMaps ) Z_Free( m->materialMaps );
	}
	if ( model->meshes ) Z_Free( model->meshes );
	if ( model->modelObjects ) {
		for ( i = 0; i < model->numModels; i++ ) {
			if ( model->modelObjects[i].meshIndices )
				Z_Free( model->modelObjects[i].meshIndices );
		}
		Z_Free( model->modelObjects );
	}
	if ( model->bones ) Z_Free( model->bones );
	Z_Free( model );
}

static void PA_Gr2_ClearAnimCache( void );

int PA_Gr2_CacheCount( void ) { return pa_cacheCount; }

void PA_Gr2_ClearCache( void ) {
	int i;
	for ( i = 0; i < pa_cacheCount; i++ ) PA_Gr2_FreeModel( pa_cache[i] );
	pa_cacheCount = 0;
	PA_Gr2_ClearAnimCache();
}

const paGr2Model_t *PA_Gr2_LoadModel( const char *pathIn ) {
	int i;
	paGr2Model_t *model;
	void *buf = NULL;
	long len;
	paGr2File_t gf;
	char norm[PA_GR2_MAX_PATH];
	const char *path = norm;
	char *p;
	Q_strncpyz( norm, pathIn, sizeof( norm ) );
	for ( p = norm; *p; p++ ) if ( *p == '\\' ) *p = '/';
	while ( !Q_stricmpn( "models/models/", norm, 14 ) ) {
		memmove( norm, norm + 7, strlen( norm + 7 ) + 1 );
	}
	if ( !Q_stricmp( norm,
		"models/mission5/naturals/grass/grass_group_a.gr2" ) ) {
		/* absent from every pak (only grass_group_a.dds ships);
		   72 tarawa instances referenced it */
		Q_strncpyz( norm,
			"models/mission5/naturals/grass/grass_group01.gr2",
			sizeof( norm ) );
	}

	for ( i = 0; i < pa_cacheCount; i++ ) {
		if ( !Q_stricmp( pa_cache[i]->path, path ) ) return pa_cache[i];
	}
	model = (paGr2Model_t *)Z_Malloc( sizeof( paGr2Model_t ) );
	Q_strncpyz( model->path, path, sizeof( model->path ) );
	model->failed = qtrue;
	if ( pa_cacheCount < PA_GR2_MAX_CACHE ) {
		pa_cache[pa_cacheCount++] = model;
	}
	len = FS_ReadFile( path, &buf );
	if ( len > 0 && buf ) {
		/* .hag is a text definition (skelmodel <stem>.gr2),
		   not Granny data: resolve to the same-stem .gr2.
		   22 Bataan crate instances referenced a .hag. */
		int plen = (int)strlen( path );
		if ( plen > 4 && !Q_stricmp( path + plen - 4, ".hag" ) ) {
			char gr2path[PA_GR2_MAX_PATH];
			Q_strncpyz( gr2path, path, sizeof( gr2path ) );
			Q_strncpyz( gr2path + plen - 4, ".gr2",
				sizeof( gr2path ) - ( plen - 4 ) );
			FS_FreeFile( buf );
			buf = NULL;
			len = FS_ReadFile( gr2path, &buf );
			if ( len > 0 && buf ) {
				Com_Printf( "PA_Gr2: %s resolved via %s\n",
					path, gr2path );
			}
		}
	}
	if ( len <= 0 || !buf ) {
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: %s: not found\n", path );
		return model;
	}
	if ( PA_Gr2_ParseHeader( &gf, (const byte *)buf, (int)len, path ) ) {
		if ( PA_Gr2_Extract( &gf, model, path ) ) {
			model->failed = qfalse;
		}
		PA_Gr2_FreeFile( &gf );
	}
	FS_FreeFile( buf );
	if ( model->failed ) {
		// drop partial meshes, keep placeholder
		int n = model->numMeshes;
		model->numMeshes = n;
		{
			paGr2Model_t tmp = *model;
			tmp.numMeshes = n;
			// free mesh buffers but keep the model shell
			for ( i = 0; i < n; i++ ) {
				paGr2Mesh_t *m = &model->meshes[i];
				if ( m->positions ) Z_Free( m->positions );
				if ( m->normals ) Z_Free( m->normals );
				if ( m->uvs ) Z_Free( m->uvs );
		if ( m->uv1s ) Z_Free( m->uv1s );
				if ( m->tangents ) Z_Free( m->tangents );
				if ( m->binormals ) Z_Free( m->binormals );
				if ( m->boneIndices ) Z_Free( m->boneIndices );
				if ( m->boneWeights ) Z_Free( m->boneWeights );
				if ( m->boneBindingBones )
					Z_Free( m->boneBindingBones );
				if ( m->boneBindingNames )
					Z_Free( m->boneBindingNames );
				if ( m->indices ) Z_Free( m->indices );
				if ( m->groups ) Z_Free( m->groups );
				if ( m->materialBindings )
					Z_Free( m->materialBindings );
				if ( m->materialMaps )
					Z_Free( m->materialMaps );
			}
			if ( model->meshes ) Z_Free( model->meshes );
			if ( model->modelObjects ) {
				for ( i = 0; i < model->numModels; i++ ) {
					if ( model->modelObjects[i].meshIndices )
						Z_Free( model->modelObjects[i].meshIndices );
				}
				Z_Free( model->modelObjects );
				model->modelObjects = NULL;
			}
			model->meshes = NULL;
			model->numMeshes = 0;
			model->totalVerts = 0;
			model->totalIndices = 0;
			(void)tmp;
		}
	}
	return model;
}

void PA_Gr2_LoadForWldInstances( void ) {
	int i, n = PA_Wld_NumInstances();
	const paWldInstance_t *inst = PA_Wld_GetInstances();
	int unique = 0, loaded = 0, failed = 0;
	if ( n <= 0 || !inst ) return;
	for ( i = 0; i < n; i++ ) {
		int j;
		qboolean seen = qfalse;
		const paGr2Model_t *model;
		if ( !inst[i].model[0] ) continue;
		for ( j = 0; j < i; j++ ) {
			if ( !Q_stricmp( inst[j].model, inst[i].model ) ) {
				seen = qtrue;
				break;
			}
		}
		if ( seen ) continue;
		unique++;
		model = PA_Gr2_LoadModel( inst[i].model );
		if ( model->failed ) {
			failed++;
		} else {
			loaded++;
			Com_Printf( "PA_Gr2: %s: %i meshes, %i verts, %i indices, "
				"bounds (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
				model->path, model->numMeshes, model->totalVerts,
				model->totalIndices,
				model->mins[0], model->mins[1], model->mins[2],
				model->maxs[0], model->maxs[1], model->maxs[2] );
		}
	}
	Com_Printf( "PA_Gr2: %i unique models: %i loaded, %i failed/missing\n",
		unique, loaded, failed );
	PA_Col_BakeForWldInstances();
}

/* ------------------------------------------------------------------ */
/* COL/hull mesh collision                                             */
/*                                                                     */
/* Retail .gr2 models carry collision geometry the renderer filters  */
/* out (COL_* meshes and xgranny_hull_binding meshes: Bataan alone   */
/* 1394 such meshes).  Nothing consumed them, so characters walked   */
/* through buildings, sandbags, crates, trees and fell through       */
/* floors/roofs that exist only as models -- the "holes in maps".    */
/* Bake those triangles to world space at map load, spatial-hash     */
/* them, and sweep the movement box as a set of sample segments      */
/* (bottom + mid-height footprint) against them.  Walls are          */
/* double-sided (guard-tower sides), floors/ceilings single-sided    */
/* so a spawn or step that lands inside a hull can escape upward.    */
/* ------------------------------------------------------------------ */

typedef struct paColTri_s {
	float v[3][3];
	float mins[3], maxs[3];
	float normal[3];
	int stamp;
	int surf;
	qboolean soft;	/* soft-foliage canopy hull (see below) */
} paColTri_t;

typedef struct paColEntry_s {
	int tri;
	int next;
} paColEntry_t;

#define PA_COL_HASH 16384
#define PA_COL_CELL 256.0f
static paColTri_t *pa_colTris;
static int pa_colNumTris, pa_colMaxTris;
static int *pa_colHash;
static paColEntry_t *pa_colEntries;
static int pa_colNumEntries, pa_colMaxEntries;
static int pa_colStamp;

static void PA_Col_Clear( void ) {
	if ( pa_colTris ) Z_Free( pa_colTris );
	if ( pa_colEntries ) Z_Free( pa_colEntries );
	if ( pa_colHash ) Z_Free( pa_colHash );
	pa_colTris = NULL; pa_colEntries = NULL; pa_colHash = NULL;
	pa_colNumTris = pa_colMaxTris = 0;
	pa_colNumEntries = pa_colMaxEntries = 0;
}

static qboolean PA_Col_IsColMesh( const paGr2Mesh_t *mesh ) {
	const char *name = mesh->name;
	if ( mesh->hull ) return qtrue;
	if ( !name[0] ) return qfalse;
	return !Q_stricmpn( name, "COL_", 4 ) ||
		strstr( name, "_COL" ) != NULL ||
		Q_stristr( name, "collision" ) != NULL;
}

static void PA_Col_InstanceMatrix( const paWldInstance_t *inst,
		float m[16] ) {
	int i;
	if ( !strcmp( inst->className, "OrientedClientEntityGroup" ) ) {
		memcpy( m, inst->matrix, sizeof( float ) * 16 );
		return;
	}
	{
		float x = inst->quat[0], y = inst->quat[1];
		float z = inst->quat[2], w = inst->quat[3];
		float s = inst->scale != 0.0f ? inst->scale : 1.0f;
		float r[9];
		r[0]=1-2*(y*y+z*z); r[1]=2*(x*y-z*w);   r[2]=2*(x*z+y*w);
		r[3]=2*(x*y+z*w);   r[4]=1-2*(x*x+z*z); r[5]=2*(y*z-x*w);
		r[6]=2*(x*z-y*w);   r[7]=2*(y*z+x*w);   r[8]=1-2*(x*x+y*y);
		for ( i = 0; i < 16; i++ ) m[i] = 0.0f;
		m[0]=r[0]*s; m[1]=r[3]*s; m[2]=r[6]*s;
		m[4]=r[1]*s; m[5]=r[4]*s; m[6]=r[7]*s;
		m[8]=r[2]*s; m[9]=r[5]*s; m[10]=r[8]*s;
		m[12]=inst->origin[0]; m[13]=inst->origin[1];
		m[14]=inst->origin[2]; m[15]=1.0f;
	}
}

static void PA_Col_Xform( const float m[16], const float in[3],
		float out[3] ) {
	out[0] = in[0]*m[0] + in[1]*m[4] + in[2]*m[8] + m[12];
	out[1] = in[0]*m[1] + in[1]*m[5] + in[2]*m[9] + m[13];
	out[2] = in[0]*m[2] + in[1]*m[6] + in[2]*m[10] + m[14];
}

static int PA_Col_CellHash( int cx, int cy ) {
	unsigned int h = (unsigned int)( cx * 73856093 ) ^
		(unsigned int)( cy * 19349663 );
	return (int)( h & ( PA_COL_HASH - 1 ) );
}

static void PA_Col_AddTri( const float a[3], const float b[3],
		const float c[3], int surf, qboolean soft ) {
	paColTri_t *tri;
	float e1[3], e2[3], n[3], len;
	int i, cx0, cx1, cy0, cy1, cx, cy;
	if ( pa_colNumTris >= pa_colMaxTris ) {
		int newMax = pa_colMaxTris ? pa_colMaxTris * 2 : 65536;
		paColTri_t *grown = (paColTri_t *)Z_Malloc(
			sizeof( *grown ) * newMax );
		if ( pa_colTris ) {
			memcpy( grown, pa_colTris,
				sizeof( *grown ) * pa_colNumTris );
			Z_Free( pa_colTris );
		}
		pa_colTris = grown;
		pa_colMaxTris = newMax;
	}
	tri = &pa_colTris[pa_colNumTris];
	for ( i = 0; i < 3; i++ ) {
		tri->v[0][i] = a[i]; tri->v[1][i] = b[i]; tri->v[2][i] = c[i];
		tri->mins[i] = a[i] < b[i] ? ( a[i] < c[i] ? a[i] : c[i] )
			: ( b[i] < c[i] ? b[i] : c[i] );
		tri->maxs[i] = a[i] > b[i] ? ( a[i] > c[i] ? a[i] : c[i] )
			: ( b[i] > c[i] ? b[i] : c[i] );
		e1[i] = b[i] - a[i];
		e2[i] = c[i] - a[i];
	}
	n[0] = e1[1]*e2[2] - e1[2]*e2[1];
	n[1] = e1[2]*e2[0] - e1[0]*e2[2];
	n[2] = e1[0]*e2[1] - e1[1]*e2[0];
	len = (float)sqrt( n[0]*n[0] + n[1]*n[1] + n[2]*n[2] );
	if ( len < 0.001f ) return;
	tri->normal[0] = n[0]/len;
	tri->normal[1] = n[1]/len;
	tri->normal[2] = n[2]/len;
	tri->stamp = 0;
	tri->surf = surf;
	tri->soft = soft;
	pa_colNumTris++;
	cx0 = (int)floor( tri->mins[0] / PA_COL_CELL );
	cx1 = (int)floor( tri->maxs[0] / PA_COL_CELL );
	cy0 = (int)floor( tri->mins[1] / PA_COL_CELL );
	cy1 = (int)floor( tri->maxs[1] / PA_COL_CELL );
	/* No span cap: capping at 32 cells made big floor/wall
	   tris collide only inside an 8192u square and pass
	   through outside it ("squared areas partly collision",
	   v.09).  Entry count is bounded by tri area/cell^2 and
	   the bake log reports it. */
	for ( cy = cy0; cy <= cy1; cy++ ) {
		for ( cx = cx0; cx <= cx1; cx++ ) {
			paColEntry_t *e;
			int bucket;
			if ( pa_colNumEntries >= pa_colMaxEntries ) {
				int newMax = pa_colMaxEntries ?
					pa_colMaxEntries * 2 : 131072;
				paColEntry_t *grown =
					(paColEntry_t *)Z_Malloc(
						sizeof( *grown ) * newMax );
				if ( pa_colEntries ) {
					memcpy( grown, pa_colEntries,
						sizeof( *grown ) *
						pa_colNumEntries );
					Z_Free( pa_colEntries );
				}
				pa_colEntries = grown;
				pa_colMaxEntries = newMax;
			}
			e = &pa_colEntries[pa_colNumEntries];
			e->tri = pa_colNumTris - 1;
			bucket = PA_Col_CellHash( cx, cy );
			e->next = pa_colHash[bucket];
			pa_colHash[bucket] = pa_colNumEntries;
			pa_colNumEntries++;
		}
	}
}

/* Soft-foliage model identity for collision diagnostics and
   trace treatment: bushes/brush/ferns/plants/grass whose
   authored hull is a canopy volume, not architecture.
   Filler walls / bush walls / trees stay solid: they are
   authored boundary/cover geometry. */
static qboolean PA_Col_IsSoftFoliage( const char *model ) {
	static const char *soft[] = {
		"bush", "fern", "plant", "grass", "weed", "vine",
		"bamboo", "reed", "cattail", "leafy", "shrub", NULL
	};
	int i;
	if ( !model ) return qfalse;
	if ( Q_stristr( model, "/manmade/" ) ) {
		return qfalse;	/* chair_bamboo is furniture */
	}
	if ( Q_stristr( model, "filler" ) ||
	     Q_stristr( model, "wall" ) ||
	     Q_stristr( model, "cover" ) ) {
		return qfalse;
	}
	for ( i = 0; soft[i]; i++ ) {
		if ( Q_stristr( model, soft[i] ) ) return qtrue;
	}
	return qfalse;
}

void PA_Col_BakeForWldInstances( void ) {
	int i, n = PA_Wld_NumInstances();
	const paWldInstance_t *inst = PA_Wld_GetInstances();
	int colMeshes = 0, colInstances = 0;
	int softTris = 0, softInstances = 0;
	const paGr2Model_t *seen[512];
	int numSeen = 0;
#ifdef PA_RENDERER_SHIM
	return;
#endif
	PA_Col_Clear();
	if ( n <= 0 || !inst ) return;
	pa_colHash = (int *)Z_Malloc( sizeof( int ) * PA_COL_HASH );
	for ( i = 0; i < PA_COL_HASH; i++ ) pa_colHash[i] = -1;
	for ( i = 0; i < n; i++ ) {
		const paGr2Model_t *model;
		float m[16];
		int mi, instTris = 0;
		qboolean soft = qfalse;
		if ( !inst[i].model[0] ||
			 !strcmp( inst[i].className, "WaterObjectDesc" ) ||
			 Q_stristr( inst[i].model, "_surf" ) ||
			 Q_stristr( inst[i].model, "skybox" ) ) {
			continue;
		}
		model = PA_Gr2_LoadModel( inst[i].model );
		if ( !model || model->failed ) continue;
		if ( model->numMeshes > 0 &&
			 model->numSkinnedMeshes * 2 >= model->numMeshes &&
			 model->totalBones >= 40 ) {
			continue;
		}
		PA_Col_InstanceMatrix( &inst[i], m );
		{
			soft = PA_Col_IsSoftFoliage( inst[i].model );
			int si;
			qboolean seenModel = qfalse;
			for ( si = 0; si < numSeen; si++ ) {
				if ( seen[si] == model ) {
					seenModel = qtrue;
					break;
				}
			}
			if ( !seenModel && numSeen < 512 ) {
				seen[numSeen++] = model;
				if ( soft ) {
					for ( mi = 0;
					      mi < model->numMeshes;
					      mi++ ) {
						const paGr2Mesh_t *cm =
							&model->meshes[mi];
						float mn[3], mx[3];
						int vi, k;
						if ( !PA_Col_IsColMesh( cm ) ||
						     !cm->positions ) {
							continue;
						}
						for ( k = 0; k < 3; k++ ) {
							mn[k] = 1e30f;
							mx[k] = -1e30f;
						}
						for ( vi = 0;
						      vi < cm->numVerts;
						      vi++ ) {
							for ( k = 0; k < 3;
							      k++ ) {
								float v =
								cm->positions[vi*3+k];
								if ( v < mn[k] )
									mn[k] = v;
								if ( v > mx[k] )
									mx[k] = v;
							}
						}
						Com_Printf( "PA_ColSoft: %s "
							"mesh=%s hull=%i "
							"tris=%i size="
							"%.0fx%.0fx%.0f\n",
							inst[i].model,
							cm->name, cm->hull,
							cm->numIndices / 3,
							mx[0]-mn[0],
							mx[1]-mn[1],
							mx[2]-mn[2] );
					}
				}
			}
		}
		for ( mi = 0; mi < model->numMeshes; mi++ ) {
			const paGr2Mesh_t *mesh = &model->meshes[mi];
			int t;
			if ( !PA_Col_IsColMesh( mesh ) || mesh->skinned ||
				 !mesh->positions || !mesh->indices ) {
				continue;
			}
			colMeshes++;
			{
				float mm[16], ip[12];
				memcpy( mm, m, sizeof( mm ) );
				if ( PA_Gr2_MeshPlacementMatrix( model, mesh,
						ip ) ) {
					float ip16[16], out[16];
					int r, c, k;
					memset( ip16, 0, sizeof( ip16 ) );
					for ( r = 0; r < 3; r++ )
						for ( c = 0; c < 3; c++ )
							ip16[c*4+r] = ip[r*4+c];
					ip16[12] = ip[3]; ip16[13] = ip[7];
					ip16[14] = ip[11]; ip16[15] = 1.0f;
					for ( c = 0; c < 4; c++ )
						for ( r = 0; r < 4; r++ ) {
							float sum = 0.0f;
							for ( k = 0; k < 4; k++ )
								sum += mm[k*4+r] *
									ip16[c*4+k];
							out[c*4+r] = sum;
						}
					memcpy( mm, out, sizeof( mm ) );
				}
			for ( t = 0; t + 2 < mesh->numIndices; t += 3 ) {
				unsigned int ia = mesh->indices[t];
				unsigned int ib = mesh->indices[t+1];
				unsigned int ic = mesh->indices[t+2];
				float a[3], b[3], c[3];
				if ( ia >= (unsigned int)mesh->numVerts ||
					 ib >= (unsigned int)mesh->numVerts ||
					 ic >= (unsigned int)mesh->numVerts ) {
					continue;
				}
				PA_Col_Xform( mm, &mesh->positions[ia*3], a );
				PA_Col_Xform( mm, &mesh->positions[ib*3], b );
				PA_Col_Xform( mm, &mesh->positions[ic*3], c );
				PA_Col_AddTri( a, b, c,
					PA_SurfFromName( mesh->name,
						PA_SurfFromName( inst[i].model,
							SURF_WOOD ) ),
					soft );
				instTris++;
			}
			}
		}
		if ( instTris ) {
			colInstances++;
			if ( soft ) {
				softInstances++;
				softTris += instTris;
			}
		}
	}
	Com_Printf( "PA_Col: %i collision tris from %i COL/hull meshes "
		"on %i instances (%i hash entries); soft-foliage "
		"%i tris on %i instances (movement-pass, point-hit)\n",
		pa_colNumTris, colMeshes, colInstances,
		pa_colNumEntries, softTris, softInstances );
}

qboolean PA_Col_HasCollision( void ) {
	return pa_colNumTris > 0;
}

static qboolean PA_Col_SegTri( const float start[3],
		const float dir[3], float maxT, const paColTri_t *tri,
		float *outT ) {
	float e1[3], e2[3], p[3], q[3], tv[3];
	float det, inv, u, v, t;
	int i;
	for ( i = 0; i < 3; i++ ) {
		e1[i] = tri->v[1][i] - tri->v[0][i];
		e2[i] = tri->v[2][i] - tri->v[0][i];
	}
	p[0] = dir[1]*e2[2] - dir[2]*e2[1];
	p[1] = dir[2]*e2[0] - dir[0]*e2[2];
	p[2] = dir[0]*e2[1] - dir[1]*e2[0];
	det = e1[0]*p[0] + e1[1]*p[1] + e1[2]*p[2];
	/* Walls double-sided: COL hulls are closed solids, and a
	   player inside a guard tower moving outward crosses the
	   side walls' back faces -- single-sided test let him
	   fall through the sides (v.09).  Floors/ceilings stay
	   single-sided so a spawn/step inside a hull can still
	   escape vertically.  Caller flips normal vs move. */
	if ( det < 0.000001f && det > -0.000001f ) return qfalse;
	if ( det < 0 && ( tri->normal[2] > 0.5f ||
			tri->normal[2] < -0.5f ) ) return qfalse;
	inv = 1.0f / det;
	for ( i = 0; i < 3; i++ ) tv[i] = start[i] - tri->v[0][i];
	u = ( tv[0]*p[0] + tv[1]*p[1] + tv[2]*p[2] ) * inv;
	if ( u < -0.001f || u > 1.001f ) return qfalse;
	q[0] = tv[1]*e1[2] - tv[2]*e1[1];
	q[1] = tv[2]*e1[0] - tv[0]*e1[2];
	q[2] = tv[0]*e1[1] - tv[1]*e1[0];
	v = ( dir[0]*q[0] + dir[1]*q[1] + dir[2]*q[2] ) * inv;
	if ( v < -0.001f || u + v > 1.001f ) return qfalse;
	t = ( e2[0]*q[0] + e2[1]*q[1] + e2[2]*q[2] ) * inv;
	if ( t < 0 || t > maxT ) return qfalse;
	*outT = t;
	return qtrue;
}

/* Sunk-box gap: sample segments are single-sided, so a box
   whose bottom has already sunk below a COL floor/ramp never
   crosses its front face again and falls through.  Detect a
   sample sitting just behind an upward-facing triangle (its
   projection inside the triangle, depth <= 8u) and report a
   fraction-0 startsolid hit -- unless the move escapes along
   the normal, which must stay free (same contract as the
   terrain trace).  Upward faces only: near-wall samples inside
   a hull would otherwise false-block parallel movement. */
static qboolean PA_Col_SunkFloor( const float start[3],
		const float dir[3], const paColTri_t *tri ) {
	float rel[3], proj[3], e1[3], e2[3], w[3];
	float dist, d00, d01, d11, d20, d21, denom, u, v;
	int i;
	if ( tri->normal[2] < 0.5f ) return qfalse;
	for ( i = 0; i < 3; i++ ) rel[i] = start[i] - tri->v[0][i];
	dist = rel[0]*tri->normal[0] + rel[1]*tri->normal[1] +
		rel[2]*tri->normal[2];
	if ( dist >= -0.125f || dist < -8.0f ) return qfalse;
	/* escaping along the normal: let it out, no startsolid */
	if ( dir[0]*tri->normal[0] + dir[1]*tri->normal[1] +
	     dir[2]*tri->normal[2] > 0.125f ) return qfalse;
	for ( i = 0; i < 3; i++ ) {
		proj[i] = start[i] - dist * tri->normal[i];
		e1[i] = tri->v[1][i] - tri->v[0][i];
		e2[i] = tri->v[2][i] - tri->v[0][i];
		w[i] = proj[i] - tri->v[0][i];
	}
	d00 = e1[0]*e1[0] + e1[1]*e1[1] + e1[2]*e1[2];
	d01 = e1[0]*e2[0] + e1[1]*e2[1] + e1[2]*e2[2];
	d11 = e2[0]*e2[0] + e2[1]*e2[1] + e2[2]*e2[2];
	d20 = w[0]*e1[0] + w[1]*e1[1] + w[2]*e1[2];
	d21 = w[0]*e2[0] + w[1]*e2[1] + w[2]*e2[2];
	denom = d00 * d11 - d01 * d01;
	if ( denom < 0.000001f ) return qfalse;
	u = ( d11 * d20 - d01 * d21 ) / denom;
	v = ( d00 * d21 - d01 * d20 ) / denom;
	return u >= -0.001f && v >= -0.001f && u + v <= 1.001f;
}

qboolean PA_Col_Trace( const float start[3], const float end[3],
		const float mins[3], const float maxs[3], float *fraction,
		float normal[3], qboolean *startsolid, qboolean *allsolid,
		int *surf ) {
	float dir[3], dist, bestT;
	float segMins[3], segMaxs[3];
	float offsets[27][3];
	int numOffsets = 0, oi, i;
	int cx0, cx1, cy0, cy1, cx, cy;
	const paColTri_t *bestTri = NULL;
	qboolean sunkHit = qfalse;
	(void)allsolid;
#ifdef PA_RENDERER_SHIM
	return qfalse;
#endif
	if ( !pa_colNumTris || !pa_colHash ) return qfalse;
	for ( i = 0; i < 3; i++ ) dir[i] = end[i] - start[i];
	dist = (float)sqrt( dir[0]*dir[0] + dir[1]*dir[1] +
		dir[2]*dir[2] );
	if ( dist < 0.001f ) return qfalse;
	if ( maxs[0] - mins[0] < 0.1f && maxs[1] - mins[1] < 0.1f &&
		 maxs[2] - mins[2] < 0.1f ) {
		offsets[0][0] = offsets[0][1] = offsets[0][2] = 0;
		numOffsets = 1;
	} else {
		float zs[3];
		int zi, ix, iy;
		/* Bottom samples sit exactly on the box bottom:
		   at mins[2]+1 landing stopped ~0.9u sunk into
		   COL floors and the 0.25u ground trace only just
		   crossed the surface.  Top samples near maxs[2]
		   stop the head passing through lintels/branches
		   (only bottom+mid were sampled before). */
		zs[0] = mins[2];
		zs[1] = ( mins[2] + maxs[2] ) * 0.5f;
		zs[2] = maxs[2] - 1.0f;
		for ( zi = 0; zi < 3; zi++ ) {
			for ( iy = -1; iy <= 1; iy++ ) {
				for ( ix = -1; ix <= 1; ix++ ) {
					offsets[numOffsets][0] =
						( ix < 0 ? mins[0] :
						  ix > 0 ? maxs[0] : 0 ) * 0.7f;
					offsets[numOffsets][1] =
						( iy < 0 ? mins[1] :
						  iy > 0 ? maxs[1] : 0 ) * 0.7f;
					offsets[numOffsets][2] = zs[zi];
					numOffsets++;
				}
			}
		}
	}
	for ( i = 0; i < 3; i++ ) {
		float lo = start[i] < end[i] ? start[i] : end[i];
		float hi = start[i] > end[i] ? start[i] : end[i];
		segMins[i] = lo + mins[i] - 1.0f;
		segMaxs[i] = hi + maxs[i] + 1.0f;
	}
	cx0 = (int)floor( segMins[0] / PA_COL_CELL );
	cx1 = (int)floor( segMaxs[0] / PA_COL_CELL );
	cy0 = (int)floor( segMins[1] / PA_COL_CELL );
	cy1 = (int)floor( segMaxs[1] / PA_COL_CELL );
	if ( cx1 - cx0 > 64 ) cx1 = cx0 + 64;
	if ( cy1 - cy0 > 64 ) cy1 = cy0 + 64;
	bestT = *fraction;
	pa_colStamp++;
	if ( pa_colStamp == 0x7fffffff ) {
		for ( i = 0; i < pa_colNumTris; i++ ) {
			pa_colTris[i].stamp = 0;
		}
		pa_colStamp = 1;
	}
	for ( cy = cy0; cy <= cy1 && bestT > 0; cy++ ) {
		for ( cx = cx0; cx <= cx1 && bestT > 0; cx++ ) {
			int ei;
			for ( ei = pa_colHash[PA_Col_CellHash( cx, cy )];
				 ei >= 0 && bestT > 0;
				 ei = pa_colEntries[ei].next ) {
				int triIdx = pa_colEntries[ei].tri;
				const paColTri_t *e;
				if ( triIdx < 0 ||
					 triIdx >= pa_colNumTris ) continue;
				if ( pa_colTris[triIdx].stamp ==
						pa_colStamp ) continue;
				pa_colTris[triIdx].stamp = pa_colStamp;
				e = &pa_colTris[triIdx];
				/* Soft-foliage canopy hulls: movement
				   (box) traces pass through brush --
				   the double-sided card/hull soup
				   trapped the player inside bushes
				   (v.12 "caught on bushes/brush");
				   point traces (bullets/LOS/impacts)
				   still hit them.  Filler/bush walls
				   and cover stay solid (not soft). */
				if ( e->soft && numOffsets > 1 ) {
					continue;
				}
				if ( e->maxs[0] < segMins[0] ||
					 e->mins[0] > segMaxs[0] ||
					 e->maxs[1] < segMins[1] ||
					 e->mins[1] > segMaxs[1] ||
					 e->maxs[2] < segMins[2] ||
					 e->mins[2] > segMaxs[2] ) {
					continue;
				}
				for ( oi = 0; oi < numOffsets; oi++ ) {
					float s[3], t;
					s[0] = start[0] + offsets[oi][0];
					s[1] = start[1] + offsets[oi][1];
					s[2] = start[2] + offsets[oi][2];
					if ( PA_Col_SunkFloor( s, dir, e ) ) {
						bestT = 0;
						bestTri = e;
						sunkHit = qtrue;
						break;
					}
					if ( PA_Col_SegTri( s, dir, bestT,
							e, &t ) ) {
						bestT = t;
						bestTri = e;
						if ( bestT <= 0 ) break;
					}
				}
			}
		}
	}
	if ( !bestTri ) return qfalse;
	/* Sunk-floor hit is ground, not startsolid (slice B);
	   surface type still reported for impacts (slice C). */
	(void)startsolid;
	if ( surf ) *surf = bestTri->surf;
	bestT -= 0.125f / dist;
	if ( bestT < 0 ) bestT = 0;
	*fraction = bestT;
	normal[0] = bestTri->normal[0];
	normal[1] = bestTri->normal[1];
	normal[2] = bestTri->normal[2];
	if ( !sunkHit && normal[0]*dir[0] + normal[1]*dir[1] +
			normal[2]*dir[2] > 0 ) {
		normal[0] = -normal[0];
		normal[1] = -normal[1];
		normal[2] = -normal[2];
	}
	return qtrue;
}


/* ------------------------------------------------------------------ */
/* Animation tracks + skinning                                        */
/* ------------------------------------------------------------------ */

#define PA_GR2_MAX_ANIMS 64
static paGr2Anim_t *pa_animCache[PA_GR2_MAX_ANIMS];
static int pa_animCacheCount;

static void PA_Gr2_FreeAnim( paGr2Anim_t *anim ) {
	int i;
	if ( !anim ) return;
	for ( i = 0; i < anim->numTracks; i++ ) {
		paGr2Track_t *t = &anim->tracks[i];
		if ( t->position.knots ) Z_Free( t->position.knots );
		if ( t->position.controls ) Z_Free( t->position.controls );
		if ( t->orientation.knots ) Z_Free( t->orientation.knots );
		if ( t->orientation.controls ) Z_Free( t->orientation.controls );
		if ( t->scaleShear.knots ) Z_Free( t->scaleShear.knots );
		if ( t->scaleShear.controls ) Z_Free( t->scaleShear.controls );
	}
	if ( anim->tracks ) Z_Free( anim->tracks );
	for ( i = 0; i < anim->numScalarTracks; i++ ) {
		paGr2Curve_t *c = &anim->scalarTracks[i].value;
		if ( c->knots ) Z_Free( c->knots );
		if ( c->controls ) Z_Free( c->controls );
	}
	if ( anim->scalarTracks ) Z_Free( anim->scalarTracks );
	if ( anim->textEvents ) Z_Free( anim->textEvents );
	Z_Free( anim );
}

static qboolean PA_ExtractCurve( paGr2File_t *gf, paLoc_t trackLoc,
		const paMember_t *curveMem, int dim, paGr2Curve_t *out ) {
	paLoc_t curveLoc;
	paMember_t mem;
	const byte *p;
	memset( out, 0, sizeof( *out ) );
	out->dim = dim;
	if ( !curveMem->hasRefType ) return qfalse;
	curveLoc.section = trackLoc.section;
	curveLoc.offset = trackLoc.offset + curveMem->offset;
	if ( PA_FindMember( gf, curveMem->refType, "Degree", &mem ) &&
			( p = PA_Gr2_At( gf, (paLoc_t){ curveLoc.section,
			curveLoc.offset + mem.offset }, 4 ) ) ) {
		out->degree = (int)PA_Rd32( p );
	}
	if ( PA_FindMember( gf, curveMem->refType, "Knots", &mem ) ) {
		int count;
		paLoc_t ptr;
		if ( PA_GetCountPtr( gf, curveLoc, &mem, &count, &ptr ) &&
				count > 0 && count < 100000 ) {
			p = PA_Gr2_At( gf, ptr, count * 4 );
			if ( p ) {
				int i;
				out->numKnots = count;
				out->knots = (float *)Z_Malloc( count * 4 );
				for ( i = 0; i < count; i++ )
					out->knots[i] = PA_RdFloat( p + i * 4 );
			}
		}
	}
	if ( PA_FindMember( gf, curveMem->refType, "Controls", &mem ) ) {
		int count;
		paLoc_t ptr;
		if ( PA_GetCountPtr( gf, curveLoc, &mem, &count, &ptr ) &&
				count > 0 && count < 1000000 ) {
			p = PA_Gr2_At( gf, ptr, count * 4 );
			if ( p ) {
				int i;
				out->controls = (float *)Z_Malloc( count * 4 );
				for ( i = 0; i < count; i++ )
					out->controls[i] = PA_RdFloat( p + i * 4 );
				out->numControls = count / dim;
			}
		}
	}
	if ( !out->controls ) out->numKnots = 0;
	return qtrue;
}

static qboolean PA_MemberFloat( paGr2File_t *gf, paLoc_t obj,
		paLoc_t type, const char *name, float *out ) {
	paMember_t mem;
	const byte *p;
	if ( !PA_FindMember( gf, type, name, &mem ) ) return qfalse;
	p = PA_Gr2_At( gf, (paLoc_t){ obj.section,
		obj.offset + mem.offset }, 4 );
	if ( !p ) return qfalse;
	*out = PA_RdFloat( p );
	return qtrue;
}

static qboolean PA_MemberVec3( paGr2File_t *gf, paLoc_t obj,
		paLoc_t type, const char *name, float out[3] ) {
	paMember_t mem;
	const byte *p;
	int i;
	if ( !PA_FindMember( gf, type, name, &mem ) ) return qfalse;
	p = PA_Gr2_At( gf, (paLoc_t){ obj.section,
		obj.offset + mem.offset }, 12 );
	if ( !p ) return qfalse;
	for ( i = 0; i < 3; i++ ) out[i] = PA_RdFloat( p + i * 4 );
	return qtrue;
}

/* Scalar + text tracks of one track group (empty in all PA
   retail data; extracted for behaviour completeness). */
static void PA_ExtractNonTransformTracks( paGr2File_t *gf,
		paLoc_t groupLoc, paLoc_t groupType,
		paGr2Anim_t *anim ) {
	paMember_t mem, nameMem, curveMem;
	paLoc_t arr;
	int n = 0, size, align, t;

	if ( PA_FindMember( gf, groupType, "ScalarTracks", &mem ) &&
			mem.hasRefType &&
			PA_GetCountPtr( gf, groupLoc, &mem, &n, &arr ) &&
			n > 0 && n <= 4096 &&
			PA_TypeSizeAlign( gf, mem.refType, &size, &align, 0 ) &&
			size > 0 &&
			PA_FindMember( gf, mem.refType, "Name", &nameMem ) &&
			PA_FindMember( gf, mem.refType, "ValueCurve",
				&curveMem ) ) {
		paGr2ScalarTrack_t *grown = (paGr2ScalarTrack_t *)
			Z_Malloc( sizeof( paGr2ScalarTrack_t ) *
				( anim->numScalarTracks + n ) );
		if ( anim->scalarTracks ) {
			memcpy( grown, anim->scalarTracks,
				sizeof( paGr2ScalarTrack_t ) *
					anim->numScalarTracks );
			Z_Free( anim->scalarTracks );
		}
		anim->scalarTracks = grown;
		for ( t = 0; t < n; t++ ) {
			paLoc_t loc = { arr.section,
				arr.offset + t * size };
			paGr2ScalarTrack_t *st =
				&anim->scalarTracks[
					anim->numScalarTracks + t];
			memset( st, 0, sizeof( *st ) );
			PA_GetString( gf, loc, &nameMem, st->name,
				sizeof( st->name ) );
			PA_ExtractCurve( gf, loc, &curveMem, 1,
				&st->value );
		}
		anim->numScalarTracks += n;
	}

	n = 0;
	if ( PA_FindMember( gf, groupType, "TextTracks", &mem ) &&
			mem.hasRefType &&
			PA_GetCountPtr( gf, groupLoc, &mem, &n, &arr ) &&
			n > 0 && n <= 4096 &&
			PA_TypeSizeAlign( gf, mem.refType, &size, &align, 0 ) &&
			size > 0 &&
			PA_FindMember( gf, mem.refType, "Name", &nameMem ) ) {
		paMember_t entriesMem;
		if ( !PA_FindMember( gf, mem.refType, "Entries",
				&entriesMem ) || !entriesMem.hasRefType ) {
			return;
		}
		for ( t = 0; t < n; t++ ) {
			paLoc_t loc = { arr.section,
				arr.offset + t * size };
			paLoc_t entryArr;
			paMember_t tsMem, textMem;
			char trackName[64];
			int nEntries = 0, eSize, eAlign, e;
			PA_GetString( gf, loc, &nameMem, trackName,
				sizeof( trackName ) );
			if ( !PA_GetCountPtr( gf, loc, &entriesMem,
					&nEntries, &entryArr ) ||
					nEntries <= 0 || nEntries > 65536 ||
					!PA_TypeSizeAlign( gf,
						entriesMem.refType,
						&eSize, &eAlign, 0 ) ||
					eSize <= 0 ||
					!PA_FindMember( gf,
						entriesMem.refType,
						"TimeStamp", &tsMem ) ||
					!PA_FindMember( gf,
						entriesMem.refType,
						"Text", &textMem ) ) {
				continue;
			}
			{
				paGr2TextEvent_t *grown =
					(paGr2TextEvent_t *)Z_Malloc(
					sizeof( paGr2TextEvent_t ) *
					( anim->numTextEvents +
						nEntries ) );
				if ( anim->textEvents ) {
					memcpy( grown,
						anim->textEvents,
						sizeof( paGr2TextEvent_t ) *
						anim->numTextEvents );
					Z_Free( anim->textEvents );
				}
				anim->textEvents = grown;
			}
			for ( e = 0; e < nEntries; e++ ) {
				paLoc_t eLoc = { entryArr.section,
					entryArr.offset + e * eSize };
				paGr2TextEvent_t *ev = &anim->textEvents[
					anim->numTextEvents + e];
				const byte *p;
				memset( ev, 0, sizeof( *ev ) );
				Q_strncpyz( ev->trackName, trackName,
					sizeof( ev->trackName ) );
				p = PA_Gr2_At( gf, (paLoc_t){
					eLoc.section,
					eLoc.offset + tsMem.offset }, 4 );
				if ( p ) ev->time = PA_RdFloat( p );
				PA_GetString( gf, eLoc, &textMem,
					ev->text, sizeof( ev->text ) );
			}
			anim->numTextEvents += nEntries;
		}
	}
}

static qboolean PA_Gr2_ExtractAnim( paGr2File_t *gf, paGr2Anim_t *anim ) {
	int nAnim = 0, nGroups = 0, g;
	paLoc_t animArr, animType, animLoc, groupArr;
	paMember_t mem;

	PA_ParseArtToolBasis( gf );
	if ( !PA_Collection( gf, "Animations", &nAnim, &animArr,
			&animType ) || nAnim <= 0 ) {
		return qfalse;
	}
	if ( !PA_RefArrayElem( gf, animArr, 0, &animLoc ) ) return qfalse;
	memcpy( anim->basis, gf->basis, sizeof( anim->basis ) );
	anim->unitScale = gf->unitScale;
	if ( PA_FindMember( gf, animType, "Name", &mem ) ) {
		PA_GetString( gf, animLoc, &mem, anim->name,
			sizeof( anim->name ) );
	}
	PA_MemberFloat( gf, animLoc, animType, "Duration",
		&anim->duration );
	PA_MemberFloat( gf, animLoc, animType, "TimeStep",
		&anim->timeStep );
	if ( !PA_FindMember( gf, animType, "TrackGroups", &mem ) ||
			!mem.hasRefType ||
			!PA_GetCountPtr( gf, animLoc, &mem, &nGroups,
				&groupArr ) || nGroups <= 0 ) {
		return qfalse;
	}
	for ( g = 0; g < nGroups; g++ ) {
		paLoc_t groupLoc, trackArr;
		paMember_t tracksMem, nameMem, posMem, oriMem, ssMem;
		int nTracks = 0, trackSize, trackAlign, t, base;
		if ( !PA_RefArrayElem( gf, groupArr, g, &groupLoc ) ) continue;
		PA_ExtractNonTransformTracks( gf, groupLoc,
			mem.refType, anim );
		if ( g == 0 ) {
			/* root motion from the first track group */
			paMember_t gm;
			paLoc_t refLoc;
			if ( PA_FindMember( gf, mem.refType, "Name",
					&gm ) ) {
				PA_GetString( gf, groupLoc, &gm,
					anim->groupName,
					sizeof( anim->groupName ) );
			}
			if ( PA_FindMember( gf, mem.refType,
					"AccumulationFlags", &gm ) ) {
				const byte *p = PA_Gr2_At( gf,
					(paLoc_t){ groupLoc.section,
					groupLoc.offset + gm.offset },
					4 );
				if ( p ) anim->accumulationFlags =
					(int)PA_Rd32( p );
			}
			if ( PA_MemberVec3( gf, groupLoc, mem.refType,
					"LoopTranslation",
					anim->loopTranslationArt ) ) {
				memcpy( anim->loopTranslation,
					anim->loopTranslationArt,
					sizeof( anim->loopTranslation ) );
				PA_BasisConvert( gf,
					anim->loopTranslation );
				anim->loopTranslation[0] *=
					gf->unitScale;
				anim->loopTranslation[1] *=
					gf->unitScale;
				anim->loopTranslation[2] *=
					gf->unitScale;
			}
			if ( PA_FindMember( gf, mem.refType,
					"PeriodicLoop", &gm ) &&
					gm.hasRefType &&
					PA_GetRef( gf, groupLoc, &gm,
						&refLoc ) ) {
				anim->hasPeriodicLoop = qtrue;
				PA_MemberFloat( gf, refLoc, gm.refType,
					"Radius",
					&anim->periodicRadius );
				anim->periodicRadius *= gf->unitScale;
				PA_MemberFloat( gf, refLoc, gm.refType,
					"dAngle",
					&anim->periodicDAngle );
				PA_MemberFloat( gf, refLoc, gm.refType,
					"dZ", &anim->periodicDZ );
				anim->periodicDZ *= gf->unitScale;
				PA_MemberVec3( gf, refLoc, gm.refType,
					"Axis",
					anim->periodicAxisArt );
			}
			if ( PA_FindMember( gf, mem.refType,
					"RootMotion", &gm ) &&
					PA_GetRef( gf, groupLoc, &gm,
						&refLoc ) ) {
				anim->hasRootMotion = qtrue;
			}
		}
		if ( !PA_FindMember( gf, mem.refType, "TransformTracks",
				&tracksMem ) || !tracksMem.hasRefType ) continue;
		if ( !PA_GetCountPtr( gf, groupLoc, &tracksMem, &nTracks,
				&trackArr ) || nTracks <= 0 || nTracks > 8192 ) {
			continue;
		}
		if ( !PA_TypeSizeAlign( gf, tracksMem.refType, &trackSize,
				&trackAlign, 0 ) || trackSize <= 0 ) continue;
		if ( !PA_FindMember( gf, tracksMem.refType, "Name", &nameMem ) ||
				!PA_FindMember( gf, tracksMem.refType,
					"PositionCurve", &posMem ) ||
				!PA_FindMember( gf, tracksMem.refType,
					"OrientationCurve", &oriMem ) ||
				!PA_FindMember( gf, tracksMem.refType,
					"ScaleShearCurve", &ssMem ) ) {
			continue;
		}
		{
			paGr2Track_t *grown = (paGr2Track_t *)Z_Malloc(
				sizeof( paGr2Track_t ) *
				( anim->numTracks + nTracks ) );
			if ( anim->tracks ) {
				memcpy( grown, anim->tracks,
					sizeof( paGr2Track_t ) * anim->numTracks );
				Z_Free( anim->tracks );
			}
			anim->tracks = grown;
		}
		base = anim->numTracks;
		for ( t = 0; t < nTracks; t++ ) {
			paLoc_t trackLoc = { trackArr.section,
				trackArr.offset + t * trackSize };
			paGr2Track_t *track = &anim->tracks[base + t];
			memset( track, 0, sizeof( *track ) );
			PA_GetString( gf, trackLoc, &nameMem, track->name,
				sizeof( track->name ) );
			PA_ExtractCurve( gf, trackLoc, &posMem, 3,
				&track->position );
			PA_ExtractCurve( gf, trackLoc, &oriMem, 4,
				&track->orientation );
			PA_ExtractCurve( gf, trackLoc, &ssMem, 9,
				&track->scaleShear );
		}
		anim->numTracks += nTracks;
	}
	/* text events sorted by time (insertion sort; counts small) */
	{
		int i, j;
		for ( i = 1; i < anim->numTextEvents; i++ ) {
			paGr2TextEvent_t ev = anim->textEvents[i];
			for ( j = i - 1; j >= 0 &&
					anim->textEvents[j].time >
						ev.time; j-- ) {
				anim->textEvents[j + 1] =
					anim->textEvents[j];
			}
			anim->textEvents[j + 1] = ev;
		}
	}
	return anim->numTracks > 0;
}

const paGr2Anim_t *PA_Gr2_LoadAnim( const char *path ) {
	int i;
	paGr2Anim_t *anim;
	void *buf = NULL;
	long len;
	paGr2File_t gf;

	for ( i = 0; i < pa_animCacheCount; i++ ) {
		if ( !Q_stricmp( pa_animCache[i]->path, path ) )
			return pa_animCache[i];
	}
	anim = (paGr2Anim_t *)Z_Malloc( sizeof( paGr2Anim_t ) );
	Q_strncpyz( anim->path, path, sizeof( anim->path ) );
	anim->failed = qtrue;
	if ( pa_animCacheCount < PA_GR2_MAX_ANIMS ) {
		pa_animCache[pa_animCacheCount++] = anim;
	}
	len = FS_ReadFile( path, &buf );
	if ( len <= 0 || !buf ) {
		Com_Printf( S_COLOR_YELLOW "PA_Gr2: anim %s: not found\n",
			path );
		return anim;
	}
	if ( PA_Gr2_ParseHeader( &gf, (const byte *)buf, (int)len, path ) ) {
		if ( PA_Gr2_ExtractAnim( &gf, anim ) ) {
			anim->failed = qfalse;
			Com_Printf( "PA_Gr2: anim %s: %.3fs, %i tracks"
				" loopTrans (%.1f %.1f %.1f) accum %i"
				" periodic %i events %i scalar %i\n",
				path, anim->duration, anim->numTracks,
				anim->loopTranslation[0],
				anim->loopTranslation[1],
				anim->loopTranslation[2],
				anim->accumulationFlags,
				anim->hasPeriodicLoop ? 1 : 0,
				anim->numTextEvents,
				anim->numScalarTracks );
		} else {
			Com_Printf( S_COLOR_YELLOW
				"PA_Gr2: anim %s: no tracks\n", path );
		}
		PA_Gr2_FreeFile( &gf );
	}
	FS_FreeFile( buf );
	return anim;
}

/* Evaluate one curve at time t into out[dim]; qfalse = empty curve
   (caller keeps bind component).

   Semantics, clean-room from retail data: PA curves are
   Degree 0 (constant) or Degree 2 with one control per knot,
   knots spanning [0, duration] (verified idle/run/shoot/death
   + pak census of track structure).  That counting is not a
   textbook B-spline (controls == knots - degree - 1), so:
   - textbook counting: exact de Boor B-spline;
   - PA counting, degree 2/3: Catmull-Rom cubic Hermite
     through the controls with local neighbour-difference
     tangents (C1, exact at knots).  The previous degree-2
     quadratic-spline recurrence (deriv = 2*delta - deriv,
     seeded at knot 0) oscillated: measured on Frank's
     shell situp cycle it backtracked inside 85% of segments
     for 3.98x the authored angular travel (10-15Hz wobble,
     John's "very shaky" guys) and cost O(nk) per evaluation.
     Local tangents measure 1.02-1.10x travel, O(1) per eval;
   - degree 1: linear; degree 0: constant.
   Orientation (dim 4) is sign-aligned before interpolation
   and renormalised after.  Exact Granny basis semantics are
   unproven without an oracle; this replaces piecewise-linear
   with a C1 evaluation and is graded Partial, not Matched. */
static void PA_CurveControl( const paGr2Curve_t *curve, int idx,
		const float *ref, float *out ) {
	int k, dim = curve->dim;
	if ( idx < 0 ) idx = 0;
	if ( idx >= curve->numControls ) idx = curve->numControls - 1;
	for ( k = 0; k < dim; k++ )
		out[k] = curve->controls[idx * dim + k];
	if ( dim == 4 && ref ) {
		float dot = out[0]*ref[0] + out[1]*ref[1] +
			out[2]*ref[2] + out[3]*ref[3];
		if ( dot < 0.0f )
			for ( k = 0; k < 4; k++ ) out[k] = -out[k];
	}
}

static qboolean PA_EvalCurve( const paGr2Curve_t *curve, float t,
		float *out ) {
	int i, dim = curve->dim, n = curve->numKnots;
	int nc = curve->numControls;
	if ( nc <= 0 ) nc = n;	/* legacy synthetic curves */
	if ( n <= 0 || nc <= 0 || !curve->knots || !curve->controls ) {
		return qfalse;
	}
	if ( nc == 1 || curve->degree <= 0 ) {
		PA_CurveControl( curve, 0, NULL, out );
		return qtrue;
	}
	/* textbook B-spline counting: de Boor */
	if ( curve->degree >= 1 && nc == n - curve->degree - 1 &&
			n >= 2 * curve->degree + 2 ) {
		int d = curve->degree, span, r, j, k;
		float tmp[16][9];
		if ( d > 7 || dim > 9 ) return qfalse;
		if ( t <= curve->knots[d] ) {
			PA_CurveControl( curve, 0, NULL, out );
			return qtrue;
		}
		if ( t >= curve->knots[nc] ) {
			PA_CurveControl( curve, nc - 1, NULL, out );
			return qtrue;
		}
		span = d;
		while ( span < nc - 1 && curve->knots[span + 1] <= t )
			span++;
		for ( j = 0; j <= d; j++ )
			PA_CurveControl( curve, span - d + j, NULL, tmp[j] );
		for ( r = 1; r <= d; r++ ) {
			for ( j = d; j >= r; j-- ) {
				int ki = span - d + j;
				float den = curve->knots[ki + d - r + 1] -
					curve->knots[ki];
				float a = den > 0.0f ?
					( t - curve->knots[ki] ) / den : 0.0f;
				for ( k = 0; k < dim; k++ )
					tmp[j][k] = ( 1.0f - a ) * tmp[j-1][k] +
						a * tmp[j][k];
			}
		}
		for ( k = 0; k < dim; k++ ) out[k] = tmp[d][k];
	} else {
		/* PA counting: controls at knots, Hermite */
		float span, u;
		float c0[9], c1[9], cm[9], cp[9];
		if ( t <= curve->knots[0] ) {
			PA_CurveControl( curve, 0, NULL, out );
			return qtrue;
		}
		if ( t >= curve->knots[n - 1] ) {
			PA_CurveControl( curve, nc - 1, NULL, out );
			return qtrue;
		}
		{	/* binary search: knots[i] <= t < knots[i+1] */
			int lo = 0, hi = n - 2;
			while ( lo < hi ) {
				int mid = ( lo + hi + 1 ) >> 1;
				if ( curve->knots[mid] <= t ) lo = mid;
				else hi = mid - 1;
			}
			i = lo;
		}
		if ( i >= nc - 1 ) i = nc - 2;
		span = curve->knots[i + 1] - curve->knots[i];
		u = span > 0.0f ? ( t - curve->knots[i] ) / span : 0.0f;
		PA_CurveControl( curve, i, NULL, c0 );
		PA_CurveControl( curve, i + 1, c0, c1 );
		if ( curve->degree == 1 ) {
			int k;
			for ( k = 0; k < dim; k++ )
				out[k] = c0[k] * ( 1.0f - u ) + c1[k] * u;
		} else {
			/* neighbour tangents, scaled to segment */
			float tm[9], tp[9];
			float dtm, dtp;
			int k;
			PA_CurveControl( curve, i - 1, c0, cm );
			PA_CurveControl( curve, i + 2, c1, cp );
			dtm = ( i > 0 ) ?
				curve->knots[i + 1] - curve->knots[i - 1] :
				span;
			dtp = ( i + 2 < n ) ?
				curve->knots[i + 2] - curve->knots[i] :
				span;
			for ( k = 0; k < dim; k++ ) {
				tm[k] = dtm > 0.0f ?
					( c1[k] - cm[k] ) / dtm * span : 0.0f;
				tp[k] = dtp > 0.0f ?
					( cp[k] - c0[k] ) / dtp * span : 0.0f;
			}
			{
				/* Catmull-Rom cubic Hermite with the
				   local neighbour tangents above, for
				   degree 2 and 3 alike (see header
				   comment: the old degree-2 quadratic
				   recurrence backtracked/shook). */
				float u2 = u * u, u3 = u2 * u;
				float h00 = 2*u3 - 3*u2 + 1;
				float h10 = u3 - 2*u2 + u;
				float h01 = -2*u3 + 3*u2;
				float h11 = u3 - u2;
				for ( k = 0; k < dim; k++ )
					out[k] = h00 * c0[k] + h10 * tm[k] +
						h01 * c1[k] + h11 * tp[k];
			}
		}
	}
	if ( dim == 4 ) {
		float len = (float)sqrt( out[0]*out[0] + out[1]*out[1] +
			out[2]*out[2] + out[3]*out[3] );
		int k;
		if ( len > 0.0f ) {
			for ( k = 0; k < 4; k++ ) out[k] /= len;
		} else {
			out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
		}
	}
	return qtrue;
}

/* local 3x4 (row-major, column-vector) = T * R(quat) * scaleShear */
/* Root motion + animation events queries.  Times are playback
   seconds and may exceed duration when loop is set. */
qboolean PA_Gr2_AnimLoopTranslation( const paGr2Anim_t *anim,
		float out[3] ) {
	out[0] = out[1] = out[2] = 0.0f;
	if ( !anim || anim->failed ) return qfalse;
	memcpy( out, anim->loopTranslation, sizeof( float ) * 3 );
	return ( out[0] || out[1] || out[2] ) ? qtrue : qfalse;
}

float PA_Gr2_AnimRootSpeed( const paGr2Anim_t *anim ) {
	float lt[3];
	if ( !anim || anim->duration <= 0.0f ||
			!PA_Gr2_AnimLoopTranslation( anim, lt ) ) {
		return 0.0f;
	}
	return (float)sqrt( lt[0]*lt[0] + lt[1]*lt[1] +
		lt[2]*lt[2] ) / anim->duration;
}

static float PA_AnimWrapTime( const paGr2Anim_t *anim, float t,
		qboolean loop ) {
	if ( anim->duration <= 0.0f ) return 0.0f;
	if ( loop ) {
		t = (float)fmod( t, anim->duration );
		if ( t < 0.0f ) t += anim->duration;
	} else {
		if ( t < 0.0f ) t = 0.0f;
		if ( t > anim->duration ) t = anim->duration;
	}
	return t;
}

void PA_Gr2_AnimRootDelta( const paGr2Anim_t *anim,
		float t0, float t1, qboolean loop, float outDelta[3] ) {
	int k, t;
	outDelta[0] = outDelta[1] = outDelta[2] = 0.0f;
	if ( !anim || anim->failed || anim->duration <= 0.0f ) return;
	if ( loop ) {
		float loops = (float)( floor( t1 / anim->duration ) -
			floor( t0 / anim->duration ) );
		for ( k = 0; k < 3; k++ ) {
			outDelta[k] += loops *
				anim->loopTranslation[k];
		}
	}
	/* root track's own position curve within the cycle
	   (empty for character_root in PA data; pelvis bob is a
	   child track and is not root travel) */
	for ( t = 0; t < anim->numTracks; t++ ) {
		const paGr2Track_t *track = &anim->tracks[t];
		float p0[3], p1[3];
		if ( strcmp( track->name, anim->groupName ) ) continue;
		if ( PA_EvalCurve( &track->position,
				PA_AnimWrapTime( anim, t0, loop ), p0 ) &&
				PA_EvalCurve( &track->position,
				PA_AnimWrapTime( anim, t1, loop ), p1 ) ) {
			float d[3];
			int a;
			for ( k = 0; k < 3; k++ ) d[k] = p1[k] - p0[k];
			for ( a = 0; a < 3; a++ ) {
				outDelta[a] += ( d[0] *
					anim->basis[a][0] + d[1] *
					anim->basis[a][1] + d[2] *
					anim->basis[a][2] ) *
					anim->unitScale;
			}
		}
		break;
	}
}

int PA_Gr2_AnimEventsBetween( const paGr2Anim_t *anim,
		float t0, float t1, qboolean loop,
		paGr2TextEvent_t *out, int maxOut ) {
	int i, found = 0;
	if ( !anim || anim->failed || anim->duration <= 0.0f ||
			t1 <= t0 ) {
		return 0;
	}
	for ( i = 0; i < anim->numTextEvents; i++ ) {
		const paGr2TextEvent_t *ev = &anim->textEvents[i];
		float first;
		if ( loop ) {
			/* first occurrence strictly after t0 */
			float rel = (float)fmod( ev->time - t0,
				anim->duration );
			if ( rel <= 0.0f ) rel += anim->duration;
			first = t0 + rel;
			for ( ; first <= t1;
					first += anim->duration ) {
				if ( out && found < maxOut ) {
					out[found] = *ev;
				}
				found++;
				if ( found > 100000 ) return found;
			}
		} else if ( ev->time > t0 && ev->time <= t1 ) {
			if ( out && found < maxOut ) out[found] = *ev;
			found++;
		}
	}
	return found;
}

qboolean PA_Gr2_AnimScalarValue( const paGr2Anim_t *anim,
		const char *trackName, float time, qboolean loop,
		float *outValue ) {
	int i;
	if ( !anim || anim->failed || !trackName || !outValue ) {
		return qfalse;
	}
	for ( i = 0; i < anim->numScalarTracks; i++ ) {
		if ( !strcmp( anim->scalarTracks[i].name,
				trackName ) ) {
			return PA_EvalCurve(
				&anim->scalarTracks[i].value,
				PA_AnimWrapTime( anim, time, loop ),
				outValue );
		}
	}
	return qfalse;
}

static void PA_LocalMatrix( int flags, const float *pos,
		const float *quat, const float *ss, float *m ) {
	float rot[9] = { 1,0,0, 0,1,0, 0,0,1 };
	int r, c, k;
	if ( flags & 2 ) {
		float x = quat[0], y = quat[1], z = quat[2], w = quat[3];
		float len = (float)sqrt( x*x + y*y + z*z + w*w );
		if ( len > 0.0f ) { x /= len; y /= len; z /= len; w /= len; }
		rot[0] = 1 - 2 * ( y*y + z*z );
		rot[1] = 2 * ( x*y - z*w );
		rot[2] = 2 * ( x*z + y*w );
		rot[3] = 2 * ( x*y + z*w );
		rot[4] = 1 - 2 * ( x*x + z*z );
		rot[5] = 2 * ( y*z - x*w );
		rot[6] = 2 * ( x*z - y*w );
		rot[7] = 2 * ( y*z + x*w );
		rot[8] = 1 - 2 * ( x*x + y*y );
	}
	for ( r = 0; r < 3; r++ ) {
		for ( c = 0; c < 3; c++ ) {
			if ( flags & 4 ) {
				float sum = 0.0f;
				for ( k = 0; k < 3; k++ )
					sum += rot[r*3+k] * ss[k*3+c];
				m[r*4+c] = sum;
			} else {
				m[r*4+c] = rot[r*3+c];
			}
		}
		m[r*4+3] = ( flags & 1 ) ? pos[r] : 0.0f;
	}
}

/* ------------------------------------------------------------------ */
/* Track masks, partitions, layered blending, IK                      */
/*                                                                    */
/* Clean-room behaviour implementation.  Retail evidence:             */
/*  - mohpa.exe imports New/Get/Set/Invert/FreeTrackMask,             */
/*    SetTrackGroupModelMask and IdentityTrackMask;                  */
/*  - models/characters/player/base/include.hag defines the          */
/*    full_body / upper_body / lipsync / expression partitions       */
/*    by explicit bone name, ik_arm_L/R chains from                  */
/*    JO_clavicleScapula_* to JO_wrist_* with JO_loarm_* rigid;      */
/*  - player_transitions.hat defaults to 0.2s frozen cross-blends.   */
/* No EA/RAD code or pseudocode was used.                             */
/* ------------------------------------------------------------------ */

static float PA_Clamp01( float v ) {
	if ( !( v > 0.0f ) ) return 0.0f;	/* also catches NaN */
	if ( v > 1.0f ) return 1.0f;
	return v;
}

int PA_Gr2_FindBone( const paGr2Model_t *model, const char *name ) {
	int i;
	if ( !model || !name ) return -1;
	for ( i = 0; i < model->numBones; i++ ) {
		if ( !Q_stricmp( model->bones[i].name, name ) ) return i;
	}
	return -1;
}

paGr2TrackMask_t *PA_Gr2_NewTrackMask( const paGr2Model_t *model,
		float fillWeight ) {
	paGr2TrackMask_t *mask;
	int i;
	if ( !model || model->numBones <= 0 ) return NULL;
	mask = (paGr2TrackMask_t *)Z_Malloc( sizeof( *mask ) );
	mask->numBones = model->numBones;
	mask->weights = (float *)Z_Malloc(
		sizeof( float ) * model->numBones );
	for ( i = 0; i < mask->numBones; i++ ) {
		mask->weights[i] = PA_Clamp01( fillWeight );
	}
	return mask;
}

void PA_Gr2_FreeTrackMask( paGr2TrackMask_t *mask ) {
	if ( !mask ) return;
	if ( mask->weights ) Z_Free( mask->weights );
	Z_Free( mask );
}

float PA_Gr2_GetTrackMaskBoneWeight( const paGr2TrackMask_t *mask,
		int boneIndex ) {
	if ( !mask ) return 1.0f;	/* identity mask */
	if ( boneIndex < 0 || boneIndex >= mask->numBones ) return 0.0f;
	return mask->weights[boneIndex];
}

qboolean PA_Gr2_SetTrackMaskBoneWeight( paGr2TrackMask_t *mask,
		int boneIndex, float weight ) {
	if ( !mask || boneIndex < 0 || boneIndex >= mask->numBones ) {
		return qfalse;
	}
	mask->weights[boneIndex] = PA_Clamp01( weight );
	return qtrue;
}

void PA_Gr2_InvertTrackMask( paGr2TrackMask_t *mask ) {
	int i;
	if ( !mask ) return;
	for ( i = 0; i < mask->numBones; i++ ) {
		mask->weights[i] = 1.0f - PA_Clamp01( mask->weights[i] );
	}
}

paGr2TrackMask_t *PA_Gr2_NewSubtreeMask( const paGr2Model_t *model,
		const char *rootBoneName, int feather ) {
	paGr2TrackMask_t *mask;
	int root, i;
	if ( !model ) return NULL;
	root = PA_Gr2_FindBone( model, rootBoneName );
	if ( root < 0 ) return NULL;
	mask = PA_Gr2_NewTrackMask( model, 0.0f );
	if ( !mask ) return NULL;
	if ( feather < 0 ) feather = 0;
	for ( i = 0; i < model->numBones; i++ ) {
		int b = i, depth = 0, guard = 0;
		/* walk to the root: descendant (incl. root) = weight 1 */
		while ( b >= 0 && guard++ <= model->numBones ) {
			if ( b == root ) {
				mask->weights[i] = 1.0f;
				break;
			}
			b = model->bones[b].parent;
			depth++;
		}
		if ( mask->weights[i] > 0.0f || feather == 0 ) continue;
		/* ancestor of root within feather generations: ramp */
		b = root;
		depth = 0;
		guard = 0;
		while ( b >= 0 && guard++ <= model->numBones ) {
			if ( b == i ) {
				mask->weights[i] = 1.0f -
					(float)depth / (float)( feather + 1 );
				break;
			}
			b = model->bones[b].parent;
			depth++;
			if ( depth > feather ) break;
		}
	}
	return mask;
}

paGr2TrackMask_t *PA_Gr2_NewNamedMask( const paGr2Model_t *model,
		const char *const *boneNames, int numNames, int *outFound ) {
	paGr2TrackMask_t *mask;
	int i, found = 0;
	if ( outFound ) *outFound = 0;
	if ( !model || !boneNames || numNames <= 0 ) return NULL;
	mask = PA_Gr2_NewTrackMask( model, 0.0f );
	if ( !mask ) return NULL;
	for ( i = 0; i < numNames; i++ ) {
		int b = PA_Gr2_FindBone( model, boneNames[i] );
		if ( b >= 0 ) {
			mask->weights[b] = 1.0f;
			found++;
		}
	}
	if ( outFound ) *outFound = found;
	return mask;
}

/* Explicit retail partition bone lists (include.hag, pak1). */
static const char *const pa_partitionUpperBody[] = {
	"JO_lumbar2", "JO_thoracic", "JO_neck", "JO_head",
	"JO_clavicleScapula_L", "JO_shoulder_L", "JO_uparm_L",
	"JO_elbow_L", "JO_loarm_L", "JO_wrist_L",
	"JO_thmA_L", "JO_thmB_L", "JO_thmC_L", "JO_prop",
	"JO_pntA_L", "JO_pntB_L", "JO_pntC_L",
	"JO_rngA_L", "JO_rngB_L", "JO_rngC_L",
	"JO_clavicleScapula_R", "JO_shoulder_R", "JO_uparm_R",
	"JO_elbow_R", "JO_loarm_R", "JO_wrist_R",
	"JO_rngA_R", "JO_rngB_R", "JO_rngC_R",
	"JO_pntA_R", "JO_pntB_R", "JO_pntC_R", "JO_gun",
	"JO_thmA_R", "JO_thmB_R", "JO_thmC_R",
	"JO_backpack", "JO_messkit", "JO_leaf2"
};
static const char *const pa_partitionLipsync[] = {
	"JO_lip_TL", "JO_lip_TR", "JO_lip_BL", "JO_lip_BR",
	"JO_lip_R", "JO_lip_L", "JO_tongue", "JO_jaw"
};
static const char *const pa_partitionExpression[] = {
	"JO_sneer_L", "JO_sneer_R", "JO_cheek_L", "JO_cheek_R",
	"JO_eyeLid_L", "JO_eyeLid_R", "JO_brow_L", "JO_brow_R",
	"JO_eye_L", "JO_eye_R", "JO_eyes"
};

paGr2TrackMask_t *PA_Gr2_NewPlayerPartitionMask(
		const paGr2Model_t *model, paGr2Partition_t partition,
		int *outFound ) {
	if ( outFound ) *outFound = 0;
	if ( !model ) return NULL;
	switch ( partition ) {
	case PA_GR2_PARTITION_FULL_BODY:
		if ( outFound ) *outFound = model->numBones;
		return PA_Gr2_NewTrackMask( model, 1.0f );
	case PA_GR2_PARTITION_UPPER_BODY:
		return PA_Gr2_NewNamedMask( model, pa_partitionUpperBody,
			(int)( sizeof( pa_partitionUpperBody ) /
				sizeof( pa_partitionUpperBody[0] ) ),
			outFound );
	case PA_GR2_PARTITION_LIPSYNC:
		return PA_Gr2_NewNamedMask( model, pa_partitionLipsync,
			(int)( sizeof( pa_partitionLipsync ) /
				sizeof( pa_partitionLipsync[0] ) ),
			outFound );
	case PA_GR2_PARTITION_EXPRESSION:
		return PA_Gr2_NewNamedMask( model, pa_partitionExpression,
			(int)( sizeof( pa_partitionExpression ) /
				sizeof( pa_partitionExpression[0] ) ),
			outFound );
	}
	return NULL;
}

qboolean PA_Gr2_InitIKChain( const paGr2Model_t *model,
		const char *baseBoneName, const char *endBoneName,
		const char *const *rigidBoneNames, int numRigidNames,
		const float target[3], paGr2IKChain_t *outChain ) {
	int b, guard;
	if ( !model || !target || !outChain ) return qfalse;
	memset( outChain, 0, sizeof( *outChain ) );
	outChain->baseBone = PA_Gr2_FindBone( model, baseBoneName );
	outChain->endBone = PA_Gr2_FindBone( model, endBoneName );
	if ( outChain->baseBone < 0 || outChain->endBone < 0 ) {
		return qfalse;
	}
	/* end must be base or a descendant of base */
	b = outChain->endBone;
	guard = 0;
	while ( b >= 0 && b != outChain->baseBone &&
			guard++ <= model->numBones ) {
		b = model->bones[b].parent;
	}
	if ( b != outChain->baseBone ) return qfalse;
	memcpy( outChain->target, target, sizeof( outChain->target ) );
	outChain->weight = 1.0f;
	outChain->iterations = 24;
	outChain->tolerance = 0.25f;
	if ( rigidBoneNames ) {
		int i;
		for ( i = 0; i < numRigidNames &&
				outChain->numRigidBones <
					PA_GR2_IK_MAX_RIGID; i++ ) {
			int rb = PA_Gr2_FindBone( model,
				rigidBoneNames[i] );
			if ( rb >= 0 ) {
				outChain->rigidBones[
					outChain->numRigidBones++] = rb;
			}
		}
	}
	return qtrue;
}

/* One bone's local pose in native art-tool space. */
typedef struct {
	int		flags;
	float	pos[3];
	float	quat[4];	/* xyzw */
	float	ss[9];
} paGr2LocalPose_t;

static void PA_LocalPoseBind( const paGr2Bone_t *bone,
		paGr2LocalPose_t *out ) {
	out->flags = bone->localFlags;
	if ( bone->localFlags & 1 ) {
		memcpy( out->pos, bone->localPos, sizeof( out->pos ) );
	} else {
		out->pos[0] = out->pos[1] = out->pos[2] = 0.0f;
	}
	if ( bone->localFlags & 2 ) {
		memcpy( out->quat, bone->localQuat, sizeof( out->quat ) );
	} else {
		out->quat[0] = out->quat[1] = out->quat[2] = 0.0f;
		out->quat[3] = 1.0f;
	}
	if ( bone->localFlags & 4 ) {
		memcpy( out->ss, bone->localScaleShear, sizeof( out->ss ) );
	} else {
		memset( out->ss, 0, sizeof( out->ss ) );
		out->ss[0] = out->ss[4] = out->ss[8] = 1.0f;
	}
}

static void PA_QuatNormalize( float q[4] ) {
	float len = (float)sqrt( q[0]*q[0] + q[1]*q[1] +
		q[2]*q[2] + q[3]*q[3] );
	if ( len > 1e-8f ) {
		q[0] /= len; q[1] /= len; q[2] /= len; q[3] /= len;
	} else {
		q[0] = q[1] = q[2] = 0.0f; q[3] = 1.0f;
	}
}

/* q = a * b (apply b, then a), xyzw. */
static void PA_QuatMul( const float a[4], const float b[4],
		float out[4] ) {
	float r[4];
	r[0] = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
	r[1] = a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0];
	r[2] = a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3];
	r[3] = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
	memcpy( out, r, sizeof( r ) );
	PA_QuatNormalize( out );
}

static void PA_QuatConj( const float q[4], float out[4] ) {
	out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
}

/* Shortest-arc nlerp; exact at the ends, which is what masked
   partitions (weights 0/1) and finished cross-fades need. */
static void PA_QuatBlend( const float a[4], const float b[4],
		float f, float out[4] ) {
	float dot = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] + a[3]*b[3];
	float s = dot < 0.0f ? -1.0f : 1.0f;
	int k;
	for ( k = 0; k < 4; k++ ) {
		out[k] = a[k] * ( 1.0f - f ) + s * b[k] * f;
	}
	PA_QuatNormalize( out );
}

static float PA_LayerTime( const paGr2Anim_t *anim, float time,
		qboolean loop ) {
	if ( !anim || anim->duration <= 0.0f ) return 0.0f;
	if ( loop ) {
		time = (float)fmod( time, anim->duration );
		if ( time < 0.0f ) time += anim->duration;
	} else {
		if ( time < 0.0f ) time = 0.0f;
		if ( time > anim->duration ) time = anim->duration;
	}
	return time;
}

/* Sample one layer for one bone.  Missing track/curve components
   fall back to the bind component, matching single-anim playback. */
static void PA_SampleLayerBone( const paGr2AnimLayer_t *layer,
		float layerTime, const paGr2Bone_t *bone,
		const paGr2LocalPose_t *bind, paGr2LocalPose_t *out ) {
	int t;
	*out = *bind;
	if ( !layer->anim || layer->anim->failed ) return;
	for ( t = 0; t < layer->anim->numTracks; t++ ) {
		const paGr2Track_t *track = &layer->anim->tracks[t];
		if ( strcmp( track->name, bone->name ) ) continue;
		if ( PA_EvalCurve( &track->position, layerTime,
				out->pos ) ) out->flags |= 1;
		if ( PA_EvalCurve( &track->orientation, layerTime,
				out->quat ) ) out->flags |= 2;
		if ( PA_EvalCurve( &track->scaleShear, layerTime,
				out->ss ) ) out->flags |= 4;
		break;
	}
	/* Root-motion accumulation: completed loops add
	   LoopTranslation / PeriodicLoop rotation to root bones
	   (native art space, matching local pose).  Weighted
	   blending then scales it like any other component. */
	if ( layer->accumulate && bone->parent < 0 &&
			layer->anim->duration > 0.0f ) {
		float loops = (float)floor( layer->time /
			layer->anim->duration );
		if ( loops != 0.0f ) {
			if ( layer->anim->accumulationFlags &
					PA_GR2_ACCUM_TRANSLATION ) {
				int k;
				for ( k = 0; k < 3; k++ ) {
					out->pos[k] += loops *
						layer->anim->
						loopTranslationArt[k];
				}
				out->flags |= 1;
			}
			if ( ( layer->anim->accumulationFlags &
					PA_GR2_ACCUM_ROTATION ) &&
					layer->anim->hasPeriodicLoop &&
					layer->anim->periodicDAngle ) {
				float axis[3], len, half, s;
				float qDelta[4], qOut[4];
				memcpy( axis, layer->anim->
					periodicAxisArt, sizeof( axis ) );
				len = (float)sqrt( axis[0]*axis[0] +
					axis[1]*axis[1] +
					axis[2]*axis[2] );
				if ( len > 1e-6f ) {
					half = 0.5f * loops * layer->
						anim->periodicDAngle;
					s = (float)sin( half ) / len;
					qDelta[0] = axis[0] * s;
					qDelta[1] = axis[1] * s;
					qDelta[2] = axis[2] * s;
					qDelta[3] = (float)cos( half );
					PA_QuatMul( qDelta, out->quat,
						qOut );
					memcpy( out->quat, qOut,
						sizeof( out->quat ) );
					out->flags |= 2;
				}
			}
		}
	}
}

/* Build the blended local pose for every bone.  Exactly one of
   layers / poseModel drives it; both absent = bind pose. */
static void PA_BuildLocalPose( const paGr2Model_t *model,
		const paGr2AnimLayer_t *layers, int numLayers,
		const paGr2Model_t *poseModel, paGr2LocalPose_t *pose ) {
	int i, li;
	float *layerTimes = NULL;
	if ( layers && numLayers > 0 ) {
		layerTimes = (float *)Z_Malloc(
			sizeof( float ) * numLayers );
		for ( li = 0; li < numLayers; li++ ) {
			layerTimes[li] = PA_LayerTime( layers[li].anim,
				layers[li].time, layers[li].loop );
		}
	}
	for ( i = 0; i < model->numBones; i++ ) {
		const paGr2Bone_t *bone = &model->bones[i];
		paGr2LocalPose_t bind;
		PA_LocalPoseBind( bone, &bind );
		if ( poseModel ) {
			int t;
			pose[i] = bind;
			for ( t = 0; t < poseModel->numBones; t++ ) {
				const paGr2Bone_t *pb =
					&poseModel->bones[t];
				if ( strcmp( pb->name, bone->name ) ) {
					continue;
				}
				PA_LocalPoseBind( pb, &pose[i] );
				break;
			}
			continue;
		}
		if ( !layers || numLayers <= 0 ) {
			pose[i] = bind;
			continue;
		}
		{
			float total = 0.0f, pos[3] = { 0, 0, 0 };
			float quat[4] = { 0, 0, 0, 0 }, ss[9];
			int flags = bind.flags, k;
			memset( ss, 0, sizeof( ss ) );
			for ( li = 0; li < numLayers; li++ ) {
				const paGr2AnimLayer_t *layer =
					&layers[li];
				float w;
				paGr2LocalPose_t sampled;
				if ( !layer->anim || layer->anim->failed ) {
					continue;
				}
				w = layer->weight *
					PA_Gr2_GetTrackMaskBoneWeight(
						layer->mask, i );
				if ( !( w > 1e-6f ) ) continue;
				PA_SampleLayerBone( layer,
					layerTimes[li], bone, &bind,
					&sampled );
				flags |= sampled.flags;
				for ( k = 0; k < 3; k++ ) {
					pos[k] += w * sampled.pos[k];
				}
				{
					float dot = bind.quat[0] *
						sampled.quat[0] +
						bind.quat[1] *
						sampled.quat[1] +
						bind.quat[2] *
						sampled.quat[2] +
						bind.quat[3] *
						sampled.quat[3];
					float s = dot < 0.0f ? -1.0f : 1.0f;
					for ( k = 0; k < 4; k++ ) {
						quat[k] += w * s *
							sampled.quat[k];
					}
				}
				for ( k = 0; k < 9; k++ ) {
					ss[k] += w * sampled.ss[k];
				}
				total += w;
			}
			if ( total <= 1e-6f ) {
				pose[i] = bind;
				continue;
			}
			if ( total < 1.0f ) {
				/* bind pose supplies the remainder */
				float rem = 1.0f - total;
				for ( k = 0; k < 3; k++ ) {
					pos[k] += rem * bind.pos[k];
				}
				for ( k = 0; k < 4; k++ ) {
					quat[k] += rem * bind.quat[k];
				}
				for ( k = 0; k < 9; k++ ) {
					ss[k] += rem * bind.ss[k];
				}
				total = 1.0f;
			}
			pose[i].flags = flags;
			for ( k = 0; k < 3; k++ ) {
				pose[i].pos[k] = pos[k] / total;
			}
			for ( k = 0; k < 4; k++ ) {
				pose[i].quat[k] = quat[k] / total;
			}
			PA_QuatNormalize( pose[i].quat );
			for ( k = 0; k < 9; k++ ) {
				pose[i].ss[k] = ss[k] / total;
			}
		}
	}
	if ( layerTimes ) Z_Free( layerTimes );
}

/* Native-space world matrices (3x4) for a local pose.  Parents
   must precede children, as in bind composition; out-of-order
   parents are treated as roots (existing loader assumption). */
static void PA_ComposeWorld( const paGr2Model_t *model,
		const paGr2LocalPose_t *pose, float *world ) {
	int i, r, c, k;
	for ( i = 0; i < model->numBones; i++ ) {
		float local[12];
		float *w = &world[i * 12];
		const paGr2Bone_t *bone = &model->bones[i];
		PA_LocalMatrix( pose[i].flags, pose[i].pos, pose[i].quat,
			pose[i].ss, local );
		if ( bone->parent >= 0 && bone->parent < i ) {
			const float *pw = &world[bone->parent * 12];
			for ( r = 0; r < 3; r++ ) {
				for ( c = 0; c < 3; c++ ) {
					float sum = 0.0f;
					for ( k = 0; k < 3; k++ ) {
						sum += pw[r*4+k] *
							local[k*4+c];
					}
					w[r*4+c] = sum;
				}
				w[r*4+3] = pw[r*4+0] * local[3] +
					pw[r*4+1] * local[7] +
					pw[r*4+2] * local[11] + pw[r*4+3];
			}
		} else {
			memcpy( w, local, sizeof( local ) );
		}
	}
}

/* Parent world orientation (quaternions only; scaleShear is not
   part of the IK rotation solve). */
static void PA_ParentWorldQuat( const paGr2Model_t *model,
		const paGr2LocalPose_t *pose, int boneIndex,
		float out[4] ) {
	int chain[256], n = 0, b = model->bones[boneIndex].parent;
	out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
	while ( b >= 0 && n < 256 ) {
		chain[n++] = b;
		b = model->bones[b].parent;
	}
	while ( n > 0 ) {
		float tmp[4];
		PA_QuatMul( out, pose[chain[--n]].quat, tmp );
		memcpy( out, tmp, sizeof( tmp ) );
	}
}

static float PA_VecLen( const float v[3] ) {
	return (float)sqrt( v[0]*v[0] + v[1]*v[1] + v[2]*v[2] );
}

static qboolean PA_VecNormalize( float v[3] ) {
	float len = PA_VecLen( v );
	if ( len < 1e-8f ) return qfalse;
	v[0] /= len; v[1] /= len; v[2] /= len;
	return qtrue;
}

/* Rotate one joint by a world-space axis/angle, converting the
   delta into the joint's local (parent) frame. */
static void PA_IKRotateJoint( const paGr2Model_t *model,
		paGr2LocalPose_t *pose, int boneIndex,
		const float axisWorld[3], float angle ) {
	float half = angle * 0.5f;
	float s = (float)sin( half );
	float qDelta[4], qParent[4], qParentInv[4], tmp[4], tmp2[4];
	qDelta[0] = axisWorld[0] * s;
	qDelta[1] = axisWorld[1] * s;
	qDelta[2] = axisWorld[2] * s;
	qDelta[3] = (float)cos( half );
	PA_ParentWorldQuat( model, pose, boneIndex, qParent );
	PA_QuatConj( qParent, qParentInv );
	/* qLocal' = qParent^-1 * qDelta * qParent * qLocal */
	PA_QuatMul( qDelta, qParent, tmp );
	PA_QuatMul( qParentInv, tmp, tmp2 );
	PA_QuatMul( tmp2, pose[boneIndex].quat, tmp );
	memcpy( pose[boneIndex].quat, tmp, sizeof( tmp ) );
	pose[boneIndex].flags |= 2;
}

/* CCD position IK for one chain, in native space.  The animated
   pose is the starting point, so joint bend planes and the
   rigid-bone constraint come from the animation; an optional
   pole pre-bends the chain toward the pole side. */
static void PA_SolveIKChain( const paGr2Model_t *model,
		paGr2LocalPose_t *pose, const paGr2IKChain_t *chain ) {
	int bones[256], n = 0, b, i, iter, iterations;
	float *world, target[3], pole[3], tolNative, weight;
	float (*origQuat)[4];
	qboolean hasPole = chain->hasPole;
	if ( chain->baseBone < 0 || chain->baseBone >= model->numBones ||
			chain->endBone < 0 ||
			chain->endBone >= model->numBones ) {
		return;
	}
	weight = PA_Clamp01( chain->weight );
	if ( weight <= 0.0f ) return;
	b = chain->endBone;
	while ( b >= 0 && n < 256 ) {
		bones[n++] = b;
		if ( b == chain->baseBone ) break;
		b = model->bones[b].parent;
	}
	if ( n == 0 || bones[n - 1] != chain->baseBone ) return;
	/* reverse into base..end order */
	for ( i = 0; i < n / 2; i++ ) {
		int tmp = bones[i];
		bones[i] = bones[n - 1 - i];
		bones[n - 1 - i] = tmp;
	}
	if ( n < 2 ) return;
	/* game -> native: game = unitScale * B * native, B orthonormal */
	{
		float inv = model->unitScale > 1e-8f ?
			1.0f / model->unitScale : 1.0f;
		int r;
		for ( r = 0; r < 3; r++ ) {
			target[r] = inv * ( model->basis[0][r] *
				chain->target[0] + model->basis[1][r] *
				chain->target[1] + model->basis[2][r] *
				chain->target[2] );
			pole[r] = inv * ( model->basis[0][r] *
				chain->pole[0] + model->basis[1][r] *
				chain->pole[1] + model->basis[2][r] *
				chain->pole[2] );
		}
		tolNative = ( chain->tolerance > 0.0f ?
			chain->tolerance : 0.25f ) * inv;
	}
	iterations = chain->iterations > 0 ? chain->iterations : 24;
	if ( iterations > 256 ) iterations = 256;
	world = (float *)Z_Malloc( sizeof( float ) * 12 *
		model->numBones );
	origQuat = (float (*)[4])Z_Malloc( sizeof( float ) * 4 * n );
	for ( i = 0; i < n; i++ ) {
		memcpy( origQuat[i], pose[bones[i]].quat,
			sizeof( origQuat[i] ) );
	}
	if ( hasPole ) {
		/* Pre-bend each movable joint toward the pole so CCD
		   converges on the pole side of the chain. */
		for ( i = 0; i < n - 1; i++ ) {
			float joint[3], child[3], toChild[3], toPole[3];
			float axis[3];
			int r, ri;
			qboolean rigid = qfalse;
			for ( ri = 0; ri < chain->numRigidBones; ri++ ) {
				if ( chain->rigidBones[ri] == bones[i] ) {
					rigid = qtrue;
				}
			}
			if ( rigid ) continue;
			PA_ComposeWorld( model, pose, world );
			for ( r = 0; r < 3; r++ ) {
				joint[r] = world[bones[i] * 12 + r * 4 + 3];
				child[r] = world[bones[i + 1] * 12 +
					r * 4 + 3];
				toChild[r] = child[r] - joint[r];
				toPole[r] = pole[r] - joint[r];
			}
			axis[0] = toChild[1] * toPole[2] -
				toChild[2] * toPole[1];
			axis[1] = toChild[2] * toPole[0] -
				toChild[0] * toPole[2];
			axis[2] = toChild[0] * toPole[1] -
				toChild[1] * toPole[0];
			if ( PA_VecNormalize( axis ) ) {
				PA_IKRotateJoint( model, pose, bones[i],
					axis, 0.20f );
			}
		}
	}
	for ( iter = 0; iter < iterations; iter++ ) {
		float endPos[3], err[3];
		int r;
		PA_ComposeWorld( model, pose, world );
		for ( r = 0; r < 3; r++ ) {
			endPos[r] = world[chain->endBone * 12 + r * 4 + 3];
			err[r] = target[r] - endPos[r];
		}
		if ( PA_VecLen( err ) <= tolNative ) break;
		/* CCD: end-most movable joint first */
		for ( i = n - 2; i >= 0; i-- ) {
			float joint[3], toEnd[3], toTarget[3], axis[3];
			float dot, angle;
			int ri;
			qboolean rigid = qfalse;
			for ( ri = 0; ri < chain->numRigidBones; ri++ ) {
				if ( chain->rigidBones[ri] == bones[i] ) {
					rigid = qtrue;
				}
			}
			if ( rigid ) continue;
			PA_ComposeWorld( model, pose, world );
			for ( r = 0; r < 3; r++ ) {
				joint[r] = world[bones[i] * 12 + r * 4 + 3];
				endPos[r] = world[chain->endBone * 12 +
					r * 4 + 3];
				toEnd[r] = endPos[r] - joint[r];
				toTarget[r] = target[r] - joint[r];
			}
			if ( !PA_VecNormalize( toEnd ) ||
					!PA_VecNormalize( toTarget ) ) {
				continue;
			}
			dot = toEnd[0] * toTarget[0] +
				toEnd[1] * toTarget[1] +
				toEnd[2] * toTarget[2];
			if ( dot > 1.0f ) dot = 1.0f;
			if ( dot < -1.0f ) dot = -1.0f;
			angle = (float)acos( dot );
			if ( angle < 1e-5f ) continue;
			axis[0] = toEnd[1] * toTarget[2] -
				toEnd[2] * toTarget[1];
			axis[1] = toEnd[2] * toTarget[0] -
				toEnd[0] * toTarget[2];
			axis[2] = toEnd[0] * toTarget[1] -
				toEnd[1] * toTarget[0];
			if ( !PA_VecNormalize( axis ) ) {
				/* anti-parallel: bend toward pole, else
				   any perpendicular */
				if ( hasPole ) {
					float toPole[3];
					for ( r = 0; r < 3; r++ ) {
						toPole[r] = pole[r] -
							joint[r];
					}
					axis[0] = toEnd[1] * toPole[2] -
						toEnd[2] * toPole[1];
					axis[1] = toEnd[2] * toPole[0] -
						toEnd[0] * toPole[2];
					axis[2] = toEnd[0] * toPole[1] -
						toEnd[1] * toPole[0];
				}
				if ( !PA_VecNormalize( axis ) ) {
					axis[0] = toEnd[1];
					axis[1] = -toEnd[0];
					axis[2] = 0.0f;
					if ( !PA_VecNormalize( axis ) ) {
						axis[0] = 0.0f;
						axis[1] = toEnd[2];
						axis[2] = -toEnd[1];
						PA_VecNormalize( axis );
					}
				}
				angle = 0.5f;	/* nudge out of singularity */
			}
			PA_IKRotateJoint( model, pose, bones[i], axis,
				angle );
		}
	}
	if ( weight < 1.0f ) {
		for ( i = 0; i < n; i++ ) {
			float blended[4];
			PA_QuatBlend( origQuat[i], pose[bones[i]].quat,
				weight, blended );
			memcpy( pose[bones[i]].quat, blended,
				sizeof( blended ) );
		}
	}
	Z_Free( origQuat );
	Z_Free( world );
}

/* Shared pose -> game-space skin matrices.  Layers (masked
   blend) or poseModel (authored locals by name) drive the local
   pose; IK chains then adjust it; both absent = bind pose. */
static void PA_ComputeSkinMatricesEx( const paGr2Model_t *model,
		const paGr2AnimLayer_t *layers, int numLayers,
		const paGr2Model_t *poseModel,
		const paGr2IKChain_t *chains, int numChains,
		float *mats ) {
	float *world;
	paGr2LocalPose_t *pose;
	int i, r, c, k;
	if ( !model || !mats ) return;
	if ( model->numBones <= 0 ) return;
	pose = (paGr2LocalPose_t *)Z_Malloc(
		sizeof( paGr2LocalPose_t ) * model->numBones );
	world = (float *)Z_Malloc( sizeof( float ) * 12 *
		model->numBones );
	PA_BuildLocalPose( model, layers, numLayers, poseModel, pose );
	if ( chains ) {
		for ( i = 0; i < numChains; i++ ) {
			PA_SolveIKChain( model, pose, &chains[i] );
		}
	}
	PA_ComposeWorld( model, pose, world );
	for ( i = 0; i < model->numBones; i++ ) {
		const paGr2Bone_t *bone = &model->bones[i];
		const float *w = &world[i * 12];
		/* skin native K = World * invWorld^T, then game:
		   rot' = B * Krot * B^T, t' = unitScale * B * Kt */
		float krot[9], kt[3], tmp[9];
		float *out = &mats[i * 12];
		for ( r = 0; r < 3; r++ ) {
			for ( c = 0; c < 3; c++ ) {
				float sum = 0.0f;
				for ( k = 0; k < 3; k++ ) {
					sum += w[r*4+k] *
						bone->invWorld[c*4+k];
				}
				krot[r*3+c] = sum;
			}
			kt[r] = w[r*4+0] * bone->invWorld[12] +
				w[r*4+1] * bone->invWorld[13] +
				w[r*4+2] * bone->invWorld[14] +
				w[r*4+3];
		}
		for ( r = 0; r < 3; r++ ) {
			for ( c = 0; c < 3; c++ ) {
				float sum = 0.0f;
				for ( k = 0; k < 3; k++ ) {
					sum += model->basis[r][k] *
						krot[k*3+c];
				}
				tmp[r*3+c] = sum;
			}
		}
		for ( r = 0; r < 3; r++ ) {
			for ( c = 0; c < 3; c++ ) {
				float sum = 0.0f;
				for ( k = 0; k < 3; k++ ) {
					sum += tmp[r*3+k] *
						model->basis[c][k];
				}
				out[r*4+c] = sum;
			}
			out[r*4+3] = model->unitScale *
				( model->basis[r][0] * kt[0] +
				  model->basis[r][1] * kt[1] +
				  model->basis[r][2] * kt[2] );
		}
	}
	Z_Free( world );
	Z_Free( pose );
}

static void PA_ComputeSkinMatrices( const paGr2Model_t *model,
		const paGr2Anim_t *anim, float time, qboolean loop,
		const paGr2Model_t *poseModel, float *mats ) {
	if ( anim ) {
		paGr2AnimLayer_t layer;
		layer.anim = anim;
		layer.time = time;
		layer.loop = loop;
		layer.weight = 1.0f;
		layer.mask = NULL;
		PA_ComputeSkinMatricesEx( model, &layer, 1, NULL,
			NULL, 0, mats );
	} else {
		PA_ComputeSkinMatricesEx( model, NULL, 0, poseModel,
			NULL, 0, mats );
	}
}

void PA_Gr2_ComputeBoneMatricesBlended( const paGr2Model_t *model,
		const paGr2AnimLayer_t *layers, int numLayers,
		const paGr2IKChain_t *chains, int numChains,
		float *mats ) {
	PA_ComputeSkinMatricesEx( model, layers, numLayers, NULL,
		chains, numChains, mats );
}

void PA_Gr2_ComputeBoneMatrices( const paGr2Model_t *model,
		const paGr2Anim_t *anim, float time, qboolean loop,
		float *mats ) {
	PA_ComputeSkinMatrices( model, anim, time, loop, NULL, mats );
}

void PA_Gr2_BoneMatricesFromPose( const paGr2Model_t *model,
		const paGr2Model_t *poseModel, float *mats ) {
	PA_ComputeSkinMatrices( model, NULL, 0.0f, qfalse, poseModel,
		mats );
}

void PA_Gr2_SkinVertex( const paGr2Mesh_t *mesh, int vertIndex,
		const float *mats, const float *inPos, const float *inNrm,
		float *outPos, float *outNrm ) {
	float p[3] = { 0, 0, 0 }, n[3] = { 0, 0, 0 }, total = 0.0f;
	int k, r;
	if ( !mesh || !mesh->boneIndices || !mesh->boneWeights ||
			!mesh->boneBindingBones || !mats ||
			vertIndex < 0 || vertIndex >= mesh->numVerts ) {
		memcpy( outPos, inPos, 3 * sizeof( float ) );
		if ( outNrm && inNrm )
			memcpy( outNrm, inNrm, 3 * sizeof( float ) );
		return;
	}
	for ( k = 0; k < 4; k++ ) {
		int bind = mesh->boneIndices[vertIndex * 4 + k];
		float weight = mesh->boneWeights[vertIndex * 4 + k];
		int bone;
		const float *m;
		if ( weight <= 0.0f || bind >= mesh->numBoneBindings ) continue;
		bone = mesh->boneBindingBones[bind];
		if ( bone < 0 ) continue;
		m = &mats[bone * 12];
		for ( r = 0; r < 3; r++ ) {
			p[r] += weight * ( m[r*4+0] * inPos[0] +
				m[r*4+1] * inPos[1] + m[r*4+2] * inPos[2] +
				m[r*4+3] );
			if ( inNrm ) {
				n[r] += weight * ( m[r*4+0] * inNrm[0] +
					m[r*4+1] * inNrm[1] +
					m[r*4+2] * inNrm[2] );
			}
		}
		total += weight;
	}
	if ( total <= 0.0f ) {
		memcpy( outPos, inPos, 3 * sizeof( float ) );
		if ( outNrm && inNrm )
			memcpy( outNrm, inNrm, 3 * sizeof( float ) );
		return;
	}
	for ( r = 0; r < 3; r++ ) outPos[r] = p[r] / total;
	if ( outNrm && inNrm ) {
		float len = (float)sqrt( n[0]*n[0] + n[1]*n[1] + n[2]*n[2] );
		if ( len > 0.0f ) {
			for ( r = 0; r < 3; r++ ) outNrm[r] = n[r] / len;
		} else {
			memcpy( outNrm, inNrm, 3 * sizeof( float ) );
		}
	}
}

static void PA_Gr2_ClearAnimCache( void ) {
	int i;
	for ( i = 0; i < pa_animCacheCount; i++ )
		PA_Gr2_FreeAnim( pa_animCache[i] );
	pa_animCacheCount = 0;
}
