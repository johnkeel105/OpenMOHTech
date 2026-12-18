/*
===========================================================================
Pacific Assault .gr2 (Granny 2) static-mesh loader.

Clean-room reader for the serialized-object-graph format used by
Medal of Honor: Pacific Assault models.  Behaviour derived from
retail data files and public format facts (see GR2_FORMAT.md in the
project notes); no RAD or EA code.  Renderer-agnostic, mirroring
pa_wld: instances come from PA_Wld_GetInstances(), models are cached
by path, failures return a placeholder (failed=qtrue, zero meshes)
with one warning per unique path.  Skeletal animation, track-mask
blending and IK are implemented clean-room from retail data and
the required Granny behaviour surface.  Physics off.
===========================================================================
*/
#ifndef PA_GR2_H
#define PA_GR2_H

#include "q_shared.h"

#define PA_GR2_MAX_PATH 256
#define PA_GR2_MAX_NAME 128

/* Triangle group: contiguous triangle range sharing one
   MaterialBinding (retail census pak1/5/8/9: 34,968 topologies,
   only WallStone_C_01 has 2 groups; MaterialIndex is the
   binding index, clamped when exporter wrote 1 for a lone
   binding). */
typedef struct paGr2TriGroup_s {
	int				materialIndex;
	int				triFirst;
	int				triCount;
} paGr2TriGroup_t;

/* One MaterialBinding resolved to render fields.  Binding 0
   mirrors the mesh-level fields (master-XML assignment wins
   there); later bindings resolve by material name. */
typedef struct paGr2MaterialBinding_s {
	char			name[PA_GR2_MAX_NAME];
	char			diffuseTex[PA_GR2_MAX_PATH];
	char			lightmapTex[PA_GR2_MAX_PATH];
	char			metamaterial[64];
	char			envTex[PA_GR2_MAX_PATH];
	char			normalTex[PA_GR2_MAX_PATH];
	float			specular;	// authored specular prop
	int				alphaBlend;
	int				alphaTest;
	int				alphaRef;
	int				cullMode;
	int				fogEnable;
	float			uvScroll[2];
	float			uvRotateSpeed;
	qboolean		throb;
	float			throbColor[3];
} paGr2MaterialBinding_t;

/* Material Maps entry: usage -> mapped material -> texture
   file (Maya shading-network names in PA data, e.g. mdiffuse,
   normalCamera; textureFile is FromFileName, may be a dev
   Z:/ path).  bindingIndex = owning MaterialBinding. */
typedef struct paGr2MaterialMap_s {
	int				bindingIndex;
	char			usage[64];
	char			materialName[PA_GR2_MAX_NAME];
	char			textureFile[PA_GR2_MAX_PATH];
} paGr2MaterialMap_t;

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
	char			envTex[PA_GR2_MAX_PATH]; // authored env/reflect stage, empty = none
	char		normalTex[PA_GR2_MAX_PATH]; // authored normal stage, empty = none
	float			specular;	// authored specular prop (Garand: 0)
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
	int				numGroups;
	paGr2TriGroup_t	*groups;
	int				numMaterialBindings;
	paGr2MaterialBinding_t *materialBindings;
	int				numMaterialMaps;
	paGr2MaterialMap_t *materialMaps;
	int				modelIndex;	// first Model binding this mesh, -1 none
} paGr2Mesh_t;

/* Model object: skeleton binding, InitialPlacement transform
   (native art space; flags 1 pos / 2 quat / 4 scaleShear) and
   its MeshBindings as mesh indices.  Retail census: 11,075
   models, 458 with non-identity InitialPlacement, every mesh
   in a bound file is bound. */
typedef struct paGr2ModelObject_s {
	char			name[PA_GR2_MAX_NAME];
	int				skeletonIndex;
	int				placementFlags;
	float			placementPos[3];
	float			placementQuat[4];	// xyzw
	float			placementScaleShear[9];
	int				numMeshBindings;
	int				*meshIndices;
} paGr2ModelObject_t;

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
	paGr2ModelObject_t *modelObjects;
	int				numAnimations;
	int				numMaterials;
	float			mins[3];
	float			maxs[3];
	float			basis[3][3];	// art-tool -> game axes rows
	float			unitScale;		// art units -> game units
} paGr2Model_t;

/* Animation: one .gr2 file's first Animation, transform tracks by
   bone name.  Curves in PA data: Degree 0 = constant (1 knot),
   Degree 2 = one control value per knot (verified
   idle/run/shoot/death: controls == knots * dim, knots span
   [0, duration]).  Evaluation (PA_EvalCurve): standard de Boor
   B-spline when numControls == numKnots - degree - 1; PA
   degree-2 curves use quadratic Hermite through the controls
   with neighbour tangents (C1, exact at knots); degree 1
   linear, degree 3 Catmull-Rom Hermite; orientation
   renormalised.  Exact Granny basis semantics remain
   unproven (no oracle), so this is still an approximation --
   but no longer piecewise-linear.  Empty curve = keep
   bind-pose local component. */
typedef struct paGr2Curve_s {
	int				degree;
	int				numKnots;
	float			*knots;
	int				dim;			// 3 pos, 4 quat, 9 scaleShear
	int				numControls;	// control values / dim
	float			*controls;		// numControls * dim
} paGr2Curve_t;

typedef struct paGr2Track_s {
	char			name[PA_GR2_MAX_NAME];
	paGr2Curve_t	position;
	paGr2Curve_t	orientation;
	paGr2Curve_t	scaleShear;
} paGr2Track_t;

/* Non-transform tracks.  Retail census (pak1/5/8/9, 8,140 anim
   files / 11,599 track groups): ScalarTracks and TextTracks
   are present in the type tree but always empty in PA data --
   animation events in retail come from the .hag layer
   (autosteps_walk/run), not Granny text tracks.  They are
   extracted anyway so the behaviour exists and is testable. */
typedef struct paGr2ScalarTrack_s {
	char			name[PA_GR2_MAX_NAME];
	paGr2Curve_t	value;		// dim 1
} paGr2ScalarTrack_t;

typedef struct paGr2TextEvent_s {
	float			time;		// seconds into the animation
	char			trackName[64];
	char			text[128];
} paGr2TextEvent_t;

/* Root motion: the first track group drives it (retail anims
   are single-character; group name is the root track name,
   e.g. character_root, whose own curve is empty -- travel is
   carried by LoopTranslation).  Census: 1,366 groups with
   nonzero LoopTranslation, 199 with PeriodicLoop (pivot
   dAngle), RootMotion pointer never present in PA data.
   AccumulationFlags: 1 = translation, 2 = rotation,
   3 = both (11,402 of 11,599 groups). */
#define PA_GR2_ACCUM_TRANSLATION 1
#define PA_GR2_ACCUM_ROTATION	 2

typedef struct paGr2Anim_s {
	char			path[PA_GR2_MAX_PATH];
	qboolean		failed;
	char			name[PA_GR2_MAX_PATH];
	float			duration;
	float			timeStep;
	int				numTracks;
	paGr2Track_t	*tracks;
	int				numScalarTracks;
	paGr2ScalarTrack_t *scalarTracks;
	int				numTextEvents;	// sorted by time
	paGr2TextEvent_t *textEvents;
	/* root motion (first track group) */
	char			groupName[PA_GR2_MAX_NAME];
	int				accumulationFlags;
	float			loopTranslation[3];	// game axes/units
	float			loopTranslationArt[3];	// native art units
	qboolean		hasPeriodicLoop;
	float			periodicRadius;	// game units
	float			periodicDAngle;	// radians per loop
	float			periodicDZ;		// game units per loop
	float			periodicAxisArt[3];
	qboolean		hasRootMotion;	// pointer present (never in PA)
	float			basis[3][3];	// art -> game axes rows
	float			unitScale;		// art units -> game units
} paGr2Anim_t;

/* InitialPlacement of a mesh's bound Model as a 3x4 row-major
   column-vector matrix in GAME axes/units (identity when the
   mesh is unbound or placement is identity).  Returns qtrue
   when non-identity. */
qboolean PA_Gr2_MeshPlacementMatrix( const paGr2Model_t *model,
		const paGr2Mesh_t *mesh, float m[12] );
/* MaterialBinding index for a triangle group, clamped to the
   bindings present (-1 when the mesh has none). */
int PA_Gr2_GroupBindingIndex( const paGr2Mesh_t *mesh,
		const paGr2TriGroup_t *group );

// Cached load through the rez-aware filesystem.  Never returns NULL.
const paGr2Model_t *PA_Gr2_LoadModel( const char *path );
void PA_Gr2_ClearCache( void );
int PA_Gr2_CacheCount( void );

// Cached animation load (transform tracks only).  Never NULL.
const paGr2Anim_t *PA_Gr2_LoadAnim( const char *path );

/* Track masks: one weight per model bone, clamped to [0,1].
   This mirrors the required Granny behaviour surface
   (New/Get/Set/InvertTrackMask + IdentityTrackMask) without
   copying its implementation.  A NULL mask means identity. */
typedef struct paGr2TrackMask_s {
	int				numBones;
	float			*weights;		// numBones, 0..1
} paGr2TrackMask_t;

paGr2TrackMask_t *PA_Gr2_NewTrackMask( const paGr2Model_t *model,
		float fillWeight );
void PA_Gr2_FreeTrackMask( paGr2TrackMask_t *mask );
float PA_Gr2_GetTrackMaskBoneWeight( const paGr2TrackMask_t *mask,
		int boneIndex );
qboolean PA_Gr2_SetTrackMaskBoneWeight( paGr2TrackMask_t *mask,
		int boneIndex, float weight );
void PA_Gr2_InvertTrackMask( paGr2TrackMask_t *mask );
int PA_Gr2_FindBone( const paGr2Model_t *model, const char *name );
/* Mask containing rootBoneName and its descendants.  feather is
   the number of ancestor generations over which weight ramps
   linearly to the root (0 = hard partition edge). */
paGr2TrackMask_t *PA_Gr2_NewSubtreeMask( const paGr2Model_t *model,
		const char *rootBoneName, int feather );
/* Mask from an explicit bone-name list (retail .hag partitions
   name bones rather than defining pure subtrees).  Unknown names
   are skipped; *outFound (optional) receives the match count. */
paGr2TrackMask_t *PA_Gr2_NewNamedMask( const paGr2Model_t *model,
		const char *const *boneNames, int numNames, int *outFound );
/* Retail player partitions from
   models/characters/player/base/include.hag. */
typedef enum {
	PA_GR2_PARTITION_FULL_BODY = 0,
	PA_GR2_PARTITION_UPPER_BODY,
	PA_GR2_PARTITION_LIPSYNC,
	PA_GR2_PARTITION_EXPRESSION
} paGr2Partition_t;
paGr2TrackMask_t *PA_Gr2_NewPlayerPartitionMask(
		const paGr2Model_t *model, paGr2Partition_t partition,
		int *outFound );

/* One weighted animation layer.  Effective bone weight is
   weight * maskWeight; contributions are normalised, with any
   remainder below 1.0 supplied by the bind pose.  This gives
   both ordinary cross-fades (identity masks, weights summing to
   1) and partitions (complementary masks). */
typedef struct paGr2AnimLayer_s {
	const paGr2Anim_t	*anim;
	float				time;
	qboolean			loop;
	float				weight;
	const paGr2TrackMask_t *mask;	// NULL = identity
	/* Root-motion accumulation: each completed loop adds
	   LoopTranslation (and PeriodicLoop dAngle rotation) to
	   root bones, so an in-place cycle travels.  Off for
	   entity-placed bodies (the entity origin moves). */
	qboolean			accumulate;
} paGr2AnimLayer_t;

/* Root motion / events queries (game axes/units).
   LoopTranslation returns qfalse when zero/absent.  RootSpeed
   is |LoopTranslation| / duration (run cycle: ~246 u/s) --
   the speed the cycle was authored for.  RootDelta is the
   root travel between two playback times: LoopTranslation
   per loop boundary crossed (loop=qtrue) plus the root
   track's own position-curve delta within the cycle.
   EventsBetween collects text events in (t0, t1], wrapping
   per loop when loop=qtrue (t1 may exceed duration);
   returns the total found, writing at most maxOut. */
qboolean PA_Gr2_AnimLoopTranslation( const paGr2Anim_t *anim,
		float out[3] );
float PA_Gr2_AnimRootSpeed( const paGr2Anim_t *anim );
void PA_Gr2_AnimRootDelta( const paGr2Anim_t *anim,
		float t0, float t1, qboolean loop, float outDelta[3] );
int PA_Gr2_AnimEventsBetween( const paGr2Anim_t *anim,
		float t0, float t1, qboolean loop,
		paGr2TextEvent_t *out, int maxOut );
qboolean PA_Gr2_AnimScalarValue( const paGr2Anim_t *anim,
		const char *trackName, float time, qboolean loop,
		float *outValue );

/* IK chain solved after animation blending, before skinning.
   Bones are the inclusive ancestor chain from baseBone to
   endBone.  target/pole are model-space GAME axes/units (the
   space of bone worldPos and skin-matrix output).  Rigid bones
   keep their local rotation (retail ik_chains marks the
   forearms rigid); the solver rotates the remaining joints.
   weight blends the solved pose over the animated pose. */
#define PA_GR2_IK_MAX_RIGID 8
typedef struct paGr2IKChain_s {
	int				baseBone;
	int				endBone;
	float			target[3];
	float			pole[3];
	qboolean		hasPole;
	float			weight;			// 0..1
	int				iterations;		// <=0 = default
	float			tolerance;		// game units, <=0 = default
	int				numRigidBones;
	int				rigidBones[PA_GR2_IK_MAX_RIGID];
} paGr2IKChain_t;
/* Resolve a named retail-style chain (e.g. ik_arm_L:
   JO_clavicleScapula_L -> JO_wrist_L, rigid JO_loarm_L).
   Returns qfalse if either endpoint is absent or end is not a
   descendant of base. */
qboolean PA_Gr2_InitIKChain( const paGr2Model_t *model,
		const char *baseBoneName, const char *endBoneName,
		const char *const *rigidBoneNames, int numRigidNames,
		const float target[3], paGr2IKChain_t *outChain );

/* Skinning.  mats is model->numBones * 12 floats: per-bone 3x4
   (row-major, column-vector) skin matrices in GAME axes/units,
   mapping bind-pose game-space vertices to posed game-space.
   anim may be NULL (bind pose).  time in seconds; loop wraps,
   otherwise clamps (death holds last frame). */
void PA_Gr2_ComputeBoneMatrices( const paGr2Model_t *model,
		const paGr2Anim_t *anim, float time, qboolean loop,
		float *mats );
/* Multi-layer masked blend, optionally followed by IK chains.
   layers/chains may be NULL when their count is 0 (bind pose). */
void PA_Gr2_ComputeBoneMatricesBlended( const paGr2Model_t *model,
		const paGr2AnimLayer_t *layers, int numLayers,
		const paGr2IKChain_t *chains, int numChains, float *mats );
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
	float normal[3], qboolean *startsolid, qboolean *allsolid, int *surf );

#endif // PA_GR2_H
