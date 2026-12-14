/*
===========================================================================
Pacific Assault .gr2 (Granny 2) static-mesh loader.

Clean-room reader for the serialized-object-graph format used by
Medal of Honor: Pacific Assault models.  Behaviour derived from
retail data files and public format facts (see GR2_FORMAT.md in the
project notes); no RAD or EA code.  Renderer-agnostic, mirroring
pa_wld: instances come from PA_Wld_GetInstances(), models are cached
by path, failures return a placeholder (failed=qtrue, zero meshes)
with one warning per unique path.  Skeletal/animation data is
counted and skipped; bind-pose static geometry only.  Physics off.
===========================================================================
*/
#ifndef PA_GR2_H
#define PA_GR2_H

#include "q_shared.h"

#define PA_GR2_MAX_PATH 256
#define PA_GR2_MAX_NAME 128

typedef struct paGr2Mesh_s {
	char			name[PA_GR2_MAX_NAME];
	char			materialName[PA_GR2_MAX_NAME];
	int				meshId;			// ExtendedData Mesh_ID, -1 if absent
	int				numVerts;
	int				numIndices;		// triangles * 3
	float			*positions;		// numVerts * 3, Z-up game units
	float			*normals;		// numVerts * 3, may be NULL
	float			*uvs;			// numVerts * 2, may be NULL
	float			*uv1s;			// TextureCoordinates1, may be NULL
	char			diffuseTex[PA_GR2_MAX_PATH];
	char			lightmapTex[PA_GR2_MAX_PATH];
	char			metamaterial[64];
	int				alphaBlend;		// embedded alpha_blend_func
	int				alphaTest;		// embedded alpha_test_enable
	int				alphaRef;		// embedded alpha_ref (0-255)
	int				cullMode;		// embedded cull_mode
	int				fogEnable;		// external fog_enable, -1 unknown
	float			uvScroll[2];	// external UV scroll consts
	float			uvRotateSpeed;	// external UV rotation const
	qboolean		throb;			// external throbbing template
	float			throbColor[3];
	qboolean		hull;			// master hull binding (skip draw)
	float			*tangents;		// numVerts * 3, may be NULL
	float			*binormals;		// numVerts * 3, may be NULL
	unsigned int	*indices;		// widened to 32-bit
	float			mins[3];
	float			maxs[3];
	int				numBoneBindings;
	qboolean		skinned;		// vertex BoneWeights/BoneIndices present
} paGr2Mesh_t;

/* Skeleton bone/tag, bind pose.  worldPos is model-space in game
   axes/units (basis + unit scale applied, like vertex positions),
   composed through the parent chain -- the gettagposition source
   for script tags (e.g. tent tag_coffee for coffee steam). */
typedef struct paGr2Bone_s {
	char			name[PA_GR2_MAX_NAME];
	int				parent;			// index into bones, -1 = root
	float			worldPos[3];
} paGr2Bone_t;

typedef struct paGr2Model_s {
	char			path[PA_GR2_MAX_PATH];
	qboolean		failed;			// placeholder: missing/malformed/compressed
	int				numMeshes;
	paGr2Mesh_t		*meshes;
	int				totalVerts;
	int				totalIndices;
	int				numSkeletons;
	int				totalBones;
	paGr2Bone_t		*bones;			// all skeletons, parent indices
	int				numBones;		//   offset per skeleton
	int				numSkinnedMeshes;
	int				numModels;
	int				numAnimations;
	int				numMaterials;
	float			mins[3];
	float			maxs[3];
} paGr2Model_t;

// Cached load through the rez-aware filesystem.  Never returns NULL.
const paGr2Model_t *PA_Gr2_LoadModel( const char *path );
void PA_Gr2_ClearCache( void );

// After PA_Wld_LoadForMap: attempt every unique instance model once,
// log loaded/failed counts.  No instances = no-op (AA unaffected).
void PA_Gr2_LoadForWldInstances( void );

#endif // PA_GR2_H
