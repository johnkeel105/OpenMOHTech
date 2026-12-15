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
	unsigned char	*boneIndices;	// numVerts * 4, into boneBindingBones
	unsigned char	*boneWeights;	// numVerts * 4, 0..255
	int				*boneBindingBones; // numBoneBindings global bone idx, -1 ?
	char			(*boneBindingNames)[PA_GR2_MAX_NAME];
} paGr2Mesh_t;

/* Skeleton bone/tag, bind pose.  worldPos is model-space in game
   axes/units (basis + unit scale applied, like vertex positions),
   composed through the parent chain -- the gettagposition source
   for script tags (e.g. tent tag_coffee for coffee steam). */
typedef struct paGr2Bone_s {
	char			name[PA_GR2_MAX_NAME];
	int				parent;			// index into bones, -1 = root
	float			worldPos[3];
	float			worldAxis[3][3];	// bone local X/Y/Z axes in
									// game axes (fwd/left/up)
	/* bind-pose local transform, native art-tool space (cm) */
	int				localFlags;		// 1 pos, 2 quat, 4 scaleShear
	float			localPos[3];
	float			localQuat[4];	// xyzw
	float			localScaleShear[9];
	/* InverseWorldTransform as stored (row-vector convention:
	   translation in last row); transpose for column-vector use */
	float			invWorld[16];
	int				skeleton;		// which skeleton in the file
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
	float			basis[3][3];	// art-tool -> game axes rows
	float			unitScale;		// art units -> game units
} paGr2Model_t;

/* Animation: one .gr2 file's first Animation, transform tracks by
   bone name.  Curves are keyframed in PA data: Degree 0 = constant
   (1 knot), Degree 2 = one control value per knot (verified
   idle/run/shoot/death: controls == knots * dim); evaluation is
   linear (position/scaleShear) / nlerp (orientation) between
   knots -- exact at knots, dense keys make this visually exact.
   Empty curve = keep bind-pose local component. */
typedef struct paGr2Curve_s {
	int				degree;
	int				numKnots;
	float			*knots;
	int				dim;			// 3 pos, 4 quat, 9 scaleShear
	float			*controls;		// numKnots * dim
} paGr2Curve_t;

typedef struct paGr2Track_s {
	char			name[PA_GR2_MAX_NAME];
	paGr2Curve_t	position;
	paGr2Curve_t	orientation;
	paGr2Curve_t	scaleShear;
} paGr2Track_t;

typedef struct paGr2Anim_s {
	char			path[PA_GR2_MAX_PATH];
	qboolean		failed;
	float			duration;
	int				numTracks;
	paGr2Track_t	*tracks;
} paGr2Anim_t;

// Cached load through the rez-aware filesystem.  Never returns NULL.
const paGr2Model_t *PA_Gr2_LoadModel( const char *path );
void PA_Gr2_ClearCache( void );

// Cached animation load (transform tracks only).  Never NULL.
const paGr2Anim_t *PA_Gr2_LoadAnim( const char *path );

/* Skinning.  mats is model->numBones * 12 floats: per-bone 3x4
   (row-major, column-vector) skin matrices in GAME axes/units,
   mapping bind-pose game-space vertices to posed game-space.
   anim may be NULL (bind pose).  time in seconds; loop wraps,
   otherwise clamps (death holds last frame). */
void PA_Gr2_ComputeBoneMatrices( const paGr2Model_t *model,
		const paGr2Anim_t *anim, float time, qboolean loop,
		float *mats );
/* Same, but pose locals come from another model's skeleton by
   bone name (FPS arms: player_arms.gr2 skinned by the arms idle
   file's skeleton, whose locals are the authored pose). */
void PA_Gr2_BoneMatricesFromPose( const paGr2Model_t *model,
		const paGr2Model_t *poseModel, float *mats );
/* Skin one vertex (bind game-space pos/normal in, posed out).
   Unskinned mesh / bad indices: copies input. */
void PA_Gr2_SkinVertex( const paGr2Mesh_t *mesh, int vertIndex,
		const float *mats, const float *inPos, const float *inNrm,
		float *outPos, float *outNrm );

// After PA_Wld_LoadForMap: attempt every unique instance model once,
// log loaded/failed counts.  No instances = no-op (AA unaffected).
void PA_Gr2_LoadForWldInstances( void );

/* COL/hull mesh collision baked from .wld instances (pa_gr2.c).
   PA_Col_Trace mirrors PA_Terrain_Trace's contract. */
void PA_Col_BakeForWldInstances( void );
qboolean PA_Col_HasCollision( void );
qboolean PA_Col_Trace( const float start[3], const float end[3],
	const float mins[3], const float maxs[3], float *fraction,
	float normal[3], qboolean *startsolid, qboolean *allsolid );

#endif // PA_GR2_H
