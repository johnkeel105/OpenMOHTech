/*
===========================================================================
Bridge A shim (RENDER_DRAW.md): pa_wld.c / pa_gr2.c are compiled a
second time into the dlopen'd renderer, with their qcommon service
calls mapped onto the refimport_t table.  No ABI change.  The
dependency surface is exactly: FS_ReadFile/FS_ReadFileEx/FS_FreeFile,
FS_FOpenFileRead/FS_FCloseFile, Z_Malloc/Z_Free, Com_Printf, plus
q_shared helpers (Q_strncpyz/Q_stricmp/Com_sprintf).
===========================================================================
*/
#ifndef PA_SHIM_H
#define PA_SHIM_H

#include "../qcommon/q_shared.h"
#include "../renderercommon/tr_public.h"

extern refimport_t ri;

/* qcommon Z_Malloc zeroes (memory.c); ri.Malloc (Z_TagMalloc) does
 * not, and the pa parsers rely on zeroed nodes/models.  Match it. */
static void *PA_ShimMalloc( int size ) {
	void *buf = ri.Malloc( size );
	if ( buf ) {
		memset( buf, 0, size );
	}
	return buf;
}

#define Z_Malloc( size )		PA_ShimMalloc( size )
#define Z_Free( ptr )			ri.Free( ptr )
#define Com_Printf( ... )		ri.Printf( PRINT_ALL, __VA_ARGS__ )
#define FS_ReadFile				ri.FS_ReadFile
#define FS_ReadFileEx			ri.FS_ReadFileEx
#define FS_FreeFile				ri.FS_FreeFile
#define FS_FOpenFileRead		ri.FS_OpenFile
#define FS_FCloseFile			ri.FS_CloseFile

#endif // PA_SHIM_H
