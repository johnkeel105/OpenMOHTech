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
#include "surfaceflags.h"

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
	char	material[PA_WLD_MAX_MODEL];	// WaterObjectDesc material_name
	int		waterType;		// WaterObjectDesc water_type (2 ocean, 16 river)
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
	float insetExtents[3][4];	// m_InsetExtents1..3 (3 may be zero)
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
	float normal[3], qboolean *startsolid, qboolean *allsolid,
	int *surf );
/* Bullet-impact surface class from a retail model/material
   name (COL props carry no authored surface type; retail
   metamaterials do, but collision tris are not tagged with
   them).  Keyword census over Wake/Bataan instance names. */
int PA_SurfFromName( const char *name, int fallback );

/* ConvexBrush volumes (.wld ConvexBrushList, 2026-12-15 census:
   every .wld carries the list; shell_start ships one +/-16
   notexture template cube, campaign maps carry authored volumes).
   Faces are stored as outward-normal planes (normal + dist from
   the first face vertex); a point is inside when it is behind
   every plane.  materialName classifies the volume: names with
   water/ocean are water volumes, everything else is collision.
   Consumption: parsed, classified, point-queryable, and swept
   in CM_BoxTrace via PA_Convex_Trace (solid volumes only).  PA_Convex_PointContents returns a CONTENTS_* style bit
   (CONTENTS_WATER 0x20 / CONTENTS_SOLID 1) or 0. */
#define PA_CONVEX_MAX_FACES 32
typedef struct paConvexBrush_s {
	char	materialName[PA_WLD_MAX_MODEL];
	float	mins[3];
	float	maxs[3];
	float	planes[PA_CONVEX_MAX_FACES][4];	/* normal xyz, dist */
	int		numFaces;
	int		numVerts;
	int		havoc;
	qboolean isWater;
} paConvexBrush_t;
int PA_Convex_NumBrushes( void );
const paConvexBrush_t *PA_Convex_GetBrushes( void );
int PA_Convex_PointContents( const float point[3] );

/* Water volumes for movement (wade/swim): retail WaterObjectDesc
   instances carry the authored surface (world_pos z, the same
   level the renderer draws) and XY bounds (world_min/world_max);
   a point at/below that surface inside the bounds is water,
   unless the .ter terrain there rises above the surface (land
   inside the ocean rectangle is not water).  ConvexBrush water
   volumes count too.  PA_PointContents is the combined query
   CM_PointContents ORs into the BSP contents on PA maps; the
   wade/swim response itself is the inherited pmove waterlevel
   behaviour (retail PA swim specifics not yet derived). */
int PA_Water_NumVolumes( void );
int PA_PointContents( const float point[3] );
qboolean PA_Convex_Trace( const float start[3], const float end[3],
	const float mins[3], const float maxs[3], float *fraction,
	float normal[3], qboolean *startsolid, qboolean *allsolid,
	int *surf );

/* .wdb culling tree (2026-12-15): PERSISTENT DBRecord tree, each
   record carrying GeomAabb bounding_volumes, antiportals list,
   children, flags/index/visibleIndex/isVisibilityRecord/score.
   shell_start: 185 records.  Consumption today: parsed and
   point-queryable (smallest containing record = the visibility
   cell a point belongs to); frustum culling of baked surfaces
   still brute-forces (defer OK per checklist) because records
   carry no surface/object references in the data we can see --
   only AABBs -- so the tree alone cannot name what to draw. */
typedef struct paWdbRecord_s {
	float	mins[3];
	float	maxs[3];
	int		depth;
	int		flags;
	int		index;
	int		visibleIndex;
	int		numChildren;
	int		numAntiportals;
	qboolean isVisibilityRecord;
} paWdbRecord_t;
int PA_Wdb_NumRecords( void );
const paWdbRecord_t *PA_Wdb_GetRecords( void );
/* Index of smallest-volume record containing point, or -1. */
int PA_Wdb_PointQuery( const float point[3] );

#endif // PA_WLD_H
