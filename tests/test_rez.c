/*
===========================================================================
Copyright (C) 2026 the OpenMOHTech contributors

This file is part of OpenMOHTech source code.

OpenMOHTech source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.
===========================================================================
*/

/*
 * test_rez.c -- standalone test for the Pacific Assault .rez reader.
 *
 * Usage: test_rez <pak.rez> [more.rez ...]
 *
 * For every entry in each archive: stream-decode it in small chunks
 * (exercising decoder state across reads), check the produced size
 * matches the directory, and print a per-archive summary with an
 * FNV-1a hash of all decoded content so results can be compared
 * against reference unpackers. Exit status is non-zero on any failure.
 * No game data is included in this test; point it at your own install.
 */

#include "../code/qcommon/rez.h"

static unsigned long long Fnv1a( unsigned long long hash, const unsigned char *data, size_t len )
{
	size_t i;
	for ( i = 0; i < len; i++ ) {
		hash ^= data[i];
		hash *= 1099511628211ULL;
	}
	return hash;
}

int main( int argc, char **argv )
{
	int arg, failures = 0;

	if ( argc < 2 ) {
		fprintf( stderr, "usage: %s <pak.rez> [more.rez ...]\n", argv[0] );
		return 2;
	}

	for ( arg = 1; arg < argc; arg++ ) {
		rez_archive_t archive;
		unsigned long long hash = 1469598103934665603ULL;
		unsigned long long total = 0;
		int i, bad = 0;

		if ( Rez_Open( argv[arg], &archive ) != 0 ) {
			fprintf( stderr, "%s: failed to open\n", argv[arg] );
			failures++;
			continue;
		}

		for ( i = 0; i < archive.numEntries; i++ ) {
			rez_stream_t stream;
			unsigned char buffer[997]; /* odd size: cross decoder boundaries */
			size_t got;
			unsigned produced = 0;

			if ( Rez_StreamOpen( &stream, archive.file, &archive.entries[i] ) != 0 ) {
				bad++;
				continue;
			}
			while ( ( got = Rez_StreamRead( &stream, buffer, sizeof( buffer ) ) ) > 0 ) {
				hash = Fnv1a( hash, buffer, got );
				produced += (unsigned)got;
			}
			if ( produced != archive.entries[i].uncompSize ) {
				fprintf( stderr, "%s: %s produced %u of %u bytes\n",
					argv[arg], archive.entries[i].name,
					produced, archive.entries[i].uncompSize );
				bad++;
			}
			total += produced;
		}

		printf( "%s: %d entries, %llu bytes, fnv1a %016llx, %d bad\n",
			argv[arg], archive.numEntries, total, hash, bad );
		if ( bad ) {
			failures++;
		}
		Rez_Close( &archive );
	}

	return failures ? 1 : 0;
}
