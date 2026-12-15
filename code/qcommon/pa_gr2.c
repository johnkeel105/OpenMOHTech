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
			int best = 99;
			for ( i = 0; i < nStages; i++ ) {
				if ( stageId[i] < best ) {
					best = stageId[i];
					diffuseStage = i;
				}
			}
		}
		if ( diffuseStage >= 0 )
			Q_strncpyz( xm->diffuse, stageTex[diffuseStage],
				sizeof( xm->diffuse ) );
		/* placeholder / normal-map diffuse (NPC skins are swapped
		   in at runtime via .hag): flat fallback beats purple */
		if ( strstr( xm->diffuse, "notexture" ) ||
				strstr( xm->diffuse, "_nm." ) ||
				strstr( xm->diffuse, "/nm/" ) ) {
			xm->diffuse[0] = '\0';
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

static qboolean PA_Gr2_Extract( paGr2File_t *gf, paGr2Model_t *model,
		const char *path ) {
	int nVD = 0, nTopo = 0, nMesh = 0, nMat = 0, nSkel = 0;
	int nModel = 0, nAnim = 0, i;
	paLoc_t vdArr, topoArr, meshArr, matArr, skelArr, modelArr, animArr;
	paLoc_t vdType, topoType, meshType, matType, skelType, modelType,
		animType;
	paVertexData_t *vds = NULL;
	paTopology_t *tops = NULL;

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
		// material binding: first binding's material name
		if ( PA_FindMember( gf, meshType, "MaterialBindings", &mem ) ) {
			int nb;
			paLoc_t bp;
			if ( PA_GetCountPtr( gf, meshLoc, &mem, &nb, &bp ) &&
					nb > 0 && mem.hasRefType ) {
				paMember_t matMem;
				paLoc_t matLoc;
				if ( PA_FindMember( gf, mem.refType, "Material",
						&matMem ) &&
						PA_GetRef( gf, bp, &matMem, &matLoc ) ) {
					paMember_t nameMem;
					if ( PA_FindMember( gf, matType, "Name",
							&nameMem ) ) {
						PA_GetString( gf, matLoc, &nameMem,
							mesh->materialName,
							sizeof( mesh->materialName ) );
					}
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
	PA_FreeVertexDatas( vds, nVD );
	PA_FreeTopologies( tops, nTopo );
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
	}
	if ( model->meshes ) Z_Free( model->meshes );
	if ( model->bones ) Z_Free( model->bones );
	Z_Free( model );
}

static void PA_Gr2_ClearAnimCache( void );

void PA_Gr2_ClearCache( void ) {
	int i;
	for ( i = 0; i < pa_cacheCount; i++ ) PA_Gr2_FreeModel( pa_cache[i] );
	pa_cacheCount = 0;
	PA_Gr2_ClearAnimCache();
}

const paGr2Model_t *PA_Gr2_LoadModel( const char *path ) {
	int i;
	paGr2Model_t *model;
	void *buf = NULL;
	long len;
	paGr2File_t gf;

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
			}
			if ( model->meshes ) Z_Free( model->meshes );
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
				/* controls are one value per knot in PA data;
				   if the count disagrees, trust the smaller */
				if ( out->numKnots > count / dim )
					out->numKnots = count / dim;
			}
		}
	}
	if ( !out->controls ) out->numKnots = 0;
	return qtrue;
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
	if ( PA_FindMember( gf, animType, "Duration", &mem ) ) {
		const byte *p = PA_Gr2_At( gf, (paLoc_t){ animLoc.section,
			animLoc.offset + mem.offset }, 4 );
		if ( p ) anim->duration = PA_RdFloat( p );
	}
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
			Com_Printf( "PA_Gr2: anim %s: %.3fs, %i tracks\n",
				path, anim->duration, anim->numTracks );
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
   (caller keeps bind component). */
static qboolean PA_EvalCurve( const paGr2Curve_t *curve, float t,
		float *out ) {
	int i, dim = curve->dim;
	if ( curve->numKnots <= 0 || !curve->knots || !curve->controls ) {
		return qfalse;
	}
	if ( curve->numKnots == 1 || t <= curve->knots[0] ) {
		memcpy( out, curve->controls, dim * sizeof( float ) );
		return qtrue;
	}
	if ( t >= curve->knots[curve->numKnots - 1] ) {
		memcpy( out, &curve->controls[( curve->numKnots - 1 ) * dim],
			dim * sizeof( float ) );
		return qtrue;
	}
	i = 0;
	while ( i < curve->numKnots - 2 && curve->knots[i + 1] < t ) i++;
	{
		float span = curve->knots[i + 1] - curve->knots[i];
		float f = span > 0.0f ? ( t - curve->knots[i] ) / span : 0.0f;
		const float *a = &curve->controls[i * dim];
		const float *b = &curve->controls[( i + 1 ) * dim];
		if ( dim == 4 ) {
			float dot = a[0]*b[0] + a[1]*b[1] + a[2]*b[2] +
				a[3]*b[3];
			float s = dot < 0.0f ? -1.0f : 1.0f;
			float len;
			int k;
			for ( k = 0; k < 4; k++ )
				out[k] = a[k] * ( 1.0f - f ) + s * b[k] * f;
			len = (float)sqrt( out[0]*out[0] + out[1]*out[1] +
				out[2]*out[2] + out[3]*out[3] );
			if ( len > 0.0f ) {
				for ( k = 0; k < 4; k++ ) out[k] /= len;
			} else {
				out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
			}
		} else {
			int k;
			for ( k = 0; k < dim; k++ )
				out[k] = a[k] * ( 1.0f - f ) + b[k] * f;
		}
	}
	return qtrue;
}

/* local 3x4 (row-major, column-vector) = T * R(quat) * scaleShear */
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

/* Shared pose -> game-space skin matrices.  Exactly one of anim /
   poseModel may be non-NULL; both NULL = bind pose. */
static void PA_ComputeSkinMatrices( const paGr2Model_t *model,
		const paGr2Anim_t *anim, float time, qboolean loop,
		const paGr2Model_t *poseModel, float *mats ) {
	float *world;
	int i, r, c, k;
	if ( !model || !mats ) return;
	if ( model->numBones <= 0 ) return;
	world = (float *)Z_Malloc( sizeof( float ) * 12 * model->numBones );
	if ( anim && anim->duration > 0.0f ) {
		if ( loop ) {
			time = (float)fmod( time, anim->duration );
			if ( time < 0.0f ) time += anim->duration;
		} else {
			if ( time < 0.0f ) time = 0.0f;
			if ( time > anim->duration ) time = anim->duration;
		}
	}
	for ( i = 0; i < model->numBones; i++ ) {
		const paGr2Bone_t *bone = &model->bones[i];
		int flags = bone->localFlags;
		float pos[3], quat[4], ss[9], local[12];
		float *w = &world[i * 12];
		memcpy( pos, bone->localPos, sizeof( pos ) );
		memcpy( quat, bone->localQuat, sizeof( quat ) );
		memcpy( ss, bone->localScaleShear, sizeof( ss ) );
		if ( anim && !anim->failed ) {
			int t;
			for ( t = 0; t < anim->numTracks; t++ ) {
				const paGr2Track_t *track = &anim->tracks[t];
				if ( strcmp( track->name, bone->name ) ) continue;
				if ( PA_EvalCurve( &track->position, time,
						pos ) ) flags |= 1;
				if ( PA_EvalCurve( &track->orientation,
						time, quat ) ) flags |= 2;
				if ( PA_EvalCurve( &track->scaleShear,
						time, ss ) ) flags |= 4;
				break;
			}
		} else if ( poseModel ) {
			int t;
			for ( t = 0; t < poseModel->numBones; t++ ) {
				const paGr2Bone_t *pb = &poseModel->bones[t];
				if ( strcmp( pb->name, bone->name ) ) continue;
				flags = pb->localFlags;
				memcpy( pos, pb->localPos, sizeof( pos ) );
				memcpy( quat, pb->localQuat, sizeof( quat ) );
				memcpy( ss, pb->localScaleShear, sizeof( ss ) );
				break;
			}
		}
		PA_LocalMatrix( flags, pos, quat, ss, local );
		if ( bone->parent >= 0 && bone->parent < i ) {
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
		/* skin native K = World * invWorld^T, then game:
		   rot' = B * Krot * B^T, t' = unitScale * B * Kt */
		{
			float krot[9], kt[3], tmp[9];
			float *out = &mats[i * 12];
			for ( r = 0; r < 3; r++ ) {
				for ( c = 0; c < 3; c++ ) {
					float sum = 0.0f;
					for ( k = 0; k < 3; k++ )
						sum += w[r*4+k] *
							bone->invWorld[c*4+k];
					krot[r*3+c] = sum;
				}
				kt[r] = w[r*4+0] * bone->invWorld[12] +
					w[r*4+1] * bone->invWorld[13] +
					w[r*4+2] * bone->invWorld[14] +
					w[r*4+3];
			}
			for ( r = 0; r < 3; r++ )
				for ( c = 0; c < 3; c++ ) {
					float sum = 0.0f;
					for ( k = 0; k < 3; k++ )
						sum += model->basis[r][k] *
							krot[k*3+c];
					tmp[r*3+c] = sum;
				}
			for ( r = 0; r < 3; r++ ) {
				for ( c = 0; c < 3; c++ ) {
					float sum = 0.0f;
					for ( k = 0; k < 3; k++ )
						sum += tmp[r*3+k] *
							model->basis[c][k];
					out[r*4+c] = sum;
				}
				out[r*4+3] = model->unitScale *
					( model->basis[r][0] * kt[0] +
					  model->basis[r][1] * kt[1] +
					  model->basis[r][2] * kt[2] );
			}
		}
	}
	Z_Free( world );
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
