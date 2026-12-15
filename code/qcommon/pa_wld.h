/*
===========================================================================
Pacific Assault .wld/.lum placement layer.

Clean-room parser for the PERSISTENT/PROP XML serialization used by
Medal of Honor: Pacific Assault world companions (.wld placement,
.lum lightmap overrides).  Behaviour derived from retail data files.

Physics is intentionally off/stubbed: the havoc flag is preserved on
each instance but no physics body is created (all shell placements
ship with havoc=0).
===========================================================================
*/
#ifndef PA_WLD_H
#define PA_WLD_H

#include "q_shared.h"

#define PA_WLD_MAX_MODEL 256
#define PA_WLD_MAX_CLASS 64

typedef struct paWldInstance_s {
	char	className[PA_WLD_MAX_CLASS];
	char	model[PA_WLD_MAX_MODEL];	// .gr2 reference, may be empty
	char	resourceReference[PA_WLD_MAX_MODEL];
	float	matrix[16];			// row-major 4x4, identity if unset
	float	origin[3];
	float	quat[4];			// x y z w
	float	scale;
	float	worldMin[3];
	float	worldMax[3];
	int		havoc;
	int		shadowFlags;
	int		uniqueId;
	qboolean modelMissing;			// .gr2 not found in filesystem
} paWldInstance_t;

typedef struct paWldLightOverride_s {
	char	materialName[PA_WLD_MAX_MODEL];
	char	textureName[PA_WLD_MAX_MODEL];
	char	textureStage[64];
	int		uniqueId;
} paWldLightOverride_t;

// Load companion .wld (and .lum if present) for a map path such as
// "maps/shell_start.bsp".  No companion file is a silent no-op, so
// Allied Assault maps are unaffected.  Returns instance count.
int PA_Wld_LoadForMap( const char *mapName );
void PA_Wld_Clear( void );

int PA_Wld_NumInstances( void );
const paWldInstance_t *PA_Wld_GetInstances( void );
int PA_Wld_NumLightOverrides( void );
const paWldLightOverride_t *PA_Wld_GetLightOverrides( void );
const char *PA_Wld_TerrainFileName( void );

/* Global light from .wld PGlobalLight/GlobalWorldInfo.
   VECTOR4 colours are (unused, r, g, b); direction points from
   sun toward scene (shell_start: 0.557 -0.321 -0.766, i.e.
   elevation 50 / azimuth 330, matching worldspawn
   global_light_direction "50 330").  Inset extents are the
   terrain lightmap (shadow inset) world XY bounds. */
typedef struct paWldGlobalLight_s {
	qboolean valid;
	float ambient[3];
	float sunColor[3];
	float sunDirection[3];
	float insetExtents[2][4];
} paWldGlobalLight_t;
const paWldGlobalLight_t *PA_Wld_GlobalLight( void );

/* Pacific .ter heightfield collision (basic): rasterized from the
   same leaf patches the renderer bakes.  Loaded with the .wld
   companion; absent on AA maps.  PA_Terrain_Trace sweeps a box
   (mins/maxs relative to start/end) against the heightfield and
   returns qtrue if it hits closer than *fraction (updated in
   place, with plane normal / startsolid / allsolid filled). */
qboolean PA_Terrain_HasHeightfield( void );
qboolean PA_Terrain_HeightAt( float x, float y, float *height );
qboolean PA_Terrain_Trace( const float start[3], const float end[3],
	const float mins[3], const float maxs[3], float *fraction,
	float normal[3], qboolean *startsolid, qboolean *allsolid );

#endif // PA_WLD_H
