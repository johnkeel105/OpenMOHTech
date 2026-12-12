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

/* rez.c -- Pacific Assault .rez (MOPA) archive reader. See rez.h. */

#include "rez.h"

static unsigned Rez_ReadU32LE( const unsigned char *p )
{
	return (unsigned)p[0]
		| ((unsigned)p[1] << 8)
		| ((unsigned)p[2] << 16)
		| ((unsigned)p[3] << 24);
}

int Rez_Open( const char *path, rez_archive_t *archive )
{
	unsigned char header[32];
	unsigned dirSize, count, i;
	long fileSize;
	size_t nameBytes;
	unsigned char *table = NULL;

	memset( archive, 0, sizeof( *archive ) );

	archive->file = fopen( path, "rb" );
	if ( !archive->file ) {
		return -1;
	}

	if ( fread( header, 1, sizeof( header ), archive->file ) != sizeof( header )
		|| memcmp( header, "MOPA", 4 ) != 0
		|| Rez_ReadU32LE( header + 4 ) != 1 ) {
		Rez_Close( archive );
		return -1;
	}

	dirSize = Rez_ReadU32LE( header + 8 );
	count = Rez_ReadU32LE( header + 28 );

	/* Directory (entries + names) runs from offset 24 to 24+dirSize.
	 * Sanity: it must at least hold the entry table and fit the file. */
	if ( fseek( archive->file, 0, SEEK_END ) != 0 ) {
		Rez_Close( archive );
		return -1;
	}
	fileSize = ftell( archive->file );
	if ( fileSize < 0
		|| dirSize < 8 + count * 16
		|| 24 + (long)dirSize > fileSize ) {
		Rez_Close( archive );
		return -1;
	}

	table = (unsigned char *)malloc( count ? count * 16 : 1 );
	archive->entries = (rez_entry_t *)calloc( count ? count : 1, sizeof( rez_entry_t ) );
	nameBytes = dirSize - 8 - count * 16;
	archive->names = (char *)malloc( nameBytes + 1 );
	if ( !table || !archive->entries || !archive->names ) {
		free( table );
		Rez_Close( archive );
		return -1;
	}

	if ( fseek( archive->file, 32, SEEK_SET ) != 0
		|| fread( table, 1, count * 16, archive->file ) != count * 16
		|| fread( archive->names, 1, nameBytes, archive->file ) != nameBytes ) {
		free( table );
		Rez_Close( archive );
		return -1;
	}
	archive->names[nameBytes] = '\0';
	archive->numEntries = (int)count;

	for ( i = 0; i < count; i++ ) {
		const unsigned char *e = table + i * 16;
		rez_entry_t *entry = &archive->entries[i];
		unsigned nameField = Rez_ReadU32LE( e + 8 );
		unsigned nameOffset = nameField & 0x1fffffffu;

		entry->dataOffset = Rez_ReadU32LE( e + 0 );
		entry->uncompSize = Rez_ReadU32LE( e + 4 );
		entry->compType = (int)( nameField >> 29 );
		entry->compSize = Rez_ReadU32LE( e + 12 );

		/* Name offsets are relative to offset 24; the name block we
		 * read starts at 32 + count*16, i.e. 8 + count*16 into the
		 * directory counted from 24. */
		if ( nameOffset < 8 + count * 16
			|| nameOffset - ( 8 + count * 16 ) >= nameBytes
			|| entry->compType > REZ_COMP_RLE
			|| (long)entry->dataOffset + (long)entry->compSize > fileSize ) {
			free( table );
			Rez_Close( archive );
			return -1;
		}
		entry->name = archive->names + ( nameOffset - ( 8 + count * 16 ) );
	}

	free( table );
	return 0;
}

void Rez_Close( rez_archive_t *archive )
{
	if ( archive->file ) {
		fclose( archive->file );
	}
	free( archive->entries );
	free( archive->names );
	memset( archive, 0, sizeof( *archive ) );
}

int Rez_StreamOpen( rez_stream_t *stream, FILE *file, const rez_entry_t *entry )
{
	memset( stream, 0, sizeof( *stream ) );
	stream->file = file;
	stream->dataOffset = entry->dataOffset;
	stream->compSize = entry->compSize;
	stream->uncompSize = entry->uncompSize;
	stream->compType = entry->compType;
	return Rez_StreamReset( stream );
}

int Rez_StreamReset( rez_stream_t *stream )
{
	stream->compRemaining = stream->compSize;
	stream->outRemaining = stream->uncompSize;
	stream->outPos = 0;
	stream->inPos = 0;
	stream->inLen = 0;
	stream->flagBits = 0;
	stream->flagCount = 0;
	memset( stream->history, 0, sizeof( stream->history ) );
	stream->historyPos = 0;
	stream->matchDistance = 0;
	stream->matchLength = 0;
	stream->rleLiteral = 0;
	stream->rleRepeat = 0;
	stream->rleByte = 0;

	if ( fseek( stream->file, (long)stream->dataOffset, SEEK_SET ) != 0 ) {
		return -1;
	}
	return 0;
}

/* Next compressed byte, or -1 when the compressed stream is exhausted. */
static int Rez_NextByte( rez_stream_t *stream )
{
	if ( stream->inPos >= stream->inLen ) {
		size_t want = stream->compRemaining;
		if ( want == 0 ) {
			return -1;
		}
		if ( want > sizeof( stream->inBuf ) ) {
			want = sizeof( stream->inBuf );
		}
		stream->inLen = fread( stream->inBuf, 1, want, stream->file );
		stream->inPos = 0;
		if ( stream->inLen == 0 ) {
			stream->compRemaining = 0;
			return -1;
		}
		stream->compRemaining -= (unsigned)stream->inLen;
	}
	return stream->inBuf[stream->inPos++];
}

static void Rez_Emit( rez_stream_t *stream, unsigned char *out, size_t *produced, unsigned char byte )
{
	out[(*produced)++] = byte;
	stream->history[stream->historyPos] = byte;
	stream->historyPos = ( stream->historyPos + 1 ) & 4095;
	stream->outRemaining--;
	stream->outPos++;
}

/* Emit len bytes already in out at *produced (caller filled them),
 * updating the LZSS history ring and counters. */
static void Rez_EmitBulk( rez_stream_t *stream, unsigned char *out, size_t *produced, size_t len )
{
	size_t i;
	for ( i = 0; i < len; i++ ) {
		stream->history[stream->historyPos] = out[*produced + i];
		stream->historyPos = ( stream->historyPos + 1 ) & 4095;
	}
	*produced += len;
	stream->outRemaining -= (unsigned)len;
	stream->outPos += (unsigned)len;
}

/* Refill the input buffer; returns bytes available (0 = exhausted). */
static size_t Rez_Fill( rez_stream_t *stream )
{
	size_t want;
	if ( stream->inPos < stream->inLen ) {
		return stream->inLen - stream->inPos;
	}
	want = stream->compRemaining;
	if ( want == 0 ) {
		return 0;
	}
	if ( want > sizeof( stream->inBuf ) ) {
		want = sizeof( stream->inBuf );
	}
	stream->inLen = fread( stream->inBuf, 1, want, stream->file );
	stream->inPos = 0;
	stream->compRemaining -= (unsigned)stream->inLen;
	return stream->inLen;
}

size_t Rez_StreamRead( rez_stream_t *stream, void *buffer, size_t len )
{
	unsigned char *out = (unsigned char *)buffer;
	size_t produced = 0;

	if ( len > stream->outRemaining ) {
		len = stream->outRemaining;
	}

	while ( produced < len ) {
		size_t room = len - produced;

		if ( stream->compType == REZ_COMP_NONE ) {
			size_t avail = Rez_Fill( stream );
			size_t take;
			if ( avail == 0 ) {
				break;
			}
			take = avail < room ? avail : room;
			memcpy( out + produced, stream->inBuf + stream->inPos, take );
			stream->inPos += take;
			Rez_EmitBulk( stream, out, &produced, take );
		} else if ( stream->compType == REZ_COMP_RLE ) {
			if ( stream->rleRepeat > 0 ) {
				size_t take = (size_t)stream->rleRepeat < room
					? (size_t)stream->rleRepeat : room;
				memset( out + produced, stream->rleByte, take );
				stream->rleRepeat -= (int)take;
				Rez_EmitBulk( stream, out, &produced, take );
			} else if ( stream->rleLiteral > 0 ) {
				size_t avail = Rez_Fill( stream );
				size_t take;
				if ( avail == 0 ) {
					break;
				}
				take = avail;
				if ( take > (size_t)stream->rleLiteral ) {
					take = (size_t)stream->rleLiteral;
				}
				if ( take > room ) {
					take = room;
				}
				memcpy( out + produced, stream->inBuf + stream->inPos, take );
				stream->inPos += take;
				stream->rleLiteral -= (int)take;
				Rez_EmitBulk( stream, out, &produced, take );
			} else {
				int control = Rez_NextByte( stream );
				if ( control < 0 ) {
					break;
				}
				if ( control < 128 ) {
					stream->rleLiteral = control + 1;
				} else {
					int byte = Rez_NextByte( stream );
					if ( byte < 0 ) {
						break;
					}
					/* 0x80 repeats 129 times: no PackBits no-op. */
					stream->rleRepeat = 257 - control;
					stream->rleByte = (unsigned char)byte;
				}
			}
		} else { /* REZ_COMP_LZSS */
			if ( stream->matchLength > 0 ) {
				size_t take = (size_t)stream->matchLength < room
					? (size_t)stream->matchLength : room;
				size_t i;
				for ( i = 0; i < take; i++ ) {
					Rez_Emit( stream, out, &produced, stream->history[
						( stream->historyPos + 4096 - stream->matchDistance ) & 4095 ] );
				}
				stream->matchLength -= (int)take;
				continue;
			}
			if ( stream->flagCount == 0 ) {
				int flag = Rez_NextByte( stream );
				if ( flag < 0 ) {
					break;
				}
				stream->flagBits = (unsigned)flag;
				stream->flagCount = 8;
			}
			stream->flagCount--;
			if ( stream->flagBits & 1 ) {
				int byte = Rez_NextByte( stream );
				if ( byte < 0 ) {
					break;
				}
				Rez_Emit( stream, out, &produced, (unsigned char)byte );
			} else {
				int lo = Rez_NextByte( stream );
				int hi = ( lo < 0 ) ? -1 : Rez_NextByte( stream );
				unsigned field;
				if ( hi < 0 ) {
					break;
				}
				field = (unsigned)lo | ( (unsigned)hi << 8 );
				stream->matchDistance = 4096 - (int)( field & 4095 );
				stream->matchLength = (int)( field >> 12 ) + 3;
			}
			stream->flagBits >>= 1;
		}
	}

	return produced;
}
