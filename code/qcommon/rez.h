/*
===========================================================================
Copyright (C) 2026 the OpenMOHTech contributors

This file is part of OpenMOHTech source code.

OpenMOHTech source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMOHTech source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMOHTech source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/*
 * rez.h -- Medal of Honor: Pacific Assault ".rez" (MOPA) archive reader.
 *
 * Pacific Assault ships its data in main/pak*.rez archives. Despite the
 * extension these have nothing to do with LithTech .rez files; the format
 * (reverse engineered from the retail data, all 30,791 entries of the
 * 1.2 data set verified) is:
 *
 *   Header, 32 bytes, little-endian u32s:
 *     +0   char[4]  'MOPA'
 *     +4   u32      version (1)
 *     +8   u32      directory size, counted from offset 24
 *                   (file data begins at 24 + this value)
 *     +12  char[12] 'LZSSRLE NONE' (method names, space padded)
 *     +24  u32      1 (directory version?)
 *     +28  u32      entry count
 *
 *   Entry table at offset 32, count * 16 bytes:
 *     +0   u32      absolute offset of this file's (compressed) data
 *     +4   u32      uncompressed size
 *     +8   u32      low 29 bits: name offset, relative to offset 24
 *                   top 3 bits: compression type (0=NONE, 1=LZSS, 2=RLE)
 *     +12  u32      compressed size
 *
 *   NUL-terminated names follow the entry table, then file data
 *   contiguous to EOF. No checksums or timestamps.
 *
 * Compression:
 *   NONE: stored.
 *   RLE:  PackBits-like, except control 0x80 repeats the next byte 129
 *         times (there is no PackBits no-op code). h<128 copies h+1
 *         literals; h>=128 repeats the next byte 257-h times.
 *   LZSS: Okumura-style. Flag bytes, LSB first: bit 1 = literal,
 *         bit 0 = match (2 bytes LE: low 12 bits position field,
 *         high 4 bits length-3). Copy distance = 4096 - position.
 *         Overlapping copies allowed. No end marker; the stream ends
 *         at the uncompressed size.
 *
 * This module is deliberately independent of qcommon so it can be
 * unit tested standalone (tests/test_rez.c).
 */

#ifndef REZ_H
#define REZ_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REZ_COMP_NONE 0
#define REZ_COMP_LZSS 1
#define REZ_COMP_RLE  2

typedef struct rez_entry_s {
	char		*name;			// points into archive name block
	unsigned	dataOffset;		// absolute offset of compressed data
	unsigned	uncompSize;
	unsigned	compSize;
	int			compType;		// REZ_COMP_*
} rez_entry_t;

typedef struct rez_archive_s {
	FILE			*file;
	int				numEntries;
	rez_entry_t		*entries;
	char			*names;		// owned name block
} rez_archive_t;

/* Open and parse the directory. Returns 0 on success. */
int Rez_Open( const char *path, rez_archive_t *archive );
void Rez_Close( rez_archive_t *archive );

/*
 * Streaming decoder for one entry. The FILE is borrowed; the caller
 * owns it and must not use it for anything else while streaming
 * (same contract as the zip code in files.cpp).
 */
#define REZ_STREAM_BUFSIZE 8192

typedef struct rez_stream_s {
	FILE		*file;
	unsigned	dataOffset;
	unsigned	compSize;
	unsigned	uncompSize;
	int			compType;

	unsigned	compRemaining;	// compressed bytes not yet read from file
	unsigned	outRemaining;	// uncompressed bytes not yet produced
	unsigned	outPos;			// uncompressed bytes produced so far

	unsigned char inBuf[REZ_STREAM_BUFSIZE];
	size_t		inPos;
	size_t		inLen;

	/* LZSS state */
	unsigned	flagBits;
	int			flagCount;
	unsigned char history[4096];
	unsigned	historyPos;
	int			matchDistance;	// >0 while a match copy is pending
	int			matchLength;

	/* RLE state */
	int			rleLiteral;		// literals left to copy, or 0
	int			rleRepeat;		// repeats left, or 0
	unsigned char rleByte;
} rez_stream_t;

/* Position the stream at the start of an entry. Returns 0 on success. */
int Rez_StreamOpen( rez_stream_t *stream, FILE *file, const rez_entry_t *entry );
/* Rewind to the start of the entry (for FS_Seek). Returns 0 on success. */
int Rez_StreamReset( rez_stream_t *stream );
/* Read up to len uncompressed bytes. Returns bytes read (0 at EOF/error). */
size_t Rez_StreamRead( rez_stream_t *stream, void *buffer, size_t len );

#ifdef __cplusplus
}
#endif

#endif /* REZ_H */
