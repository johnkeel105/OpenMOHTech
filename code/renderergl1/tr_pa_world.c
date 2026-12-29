/*
===========================================================================
Pacific Assault world-instance draw (textured pass 2).

Bakes .wld instances (pa_wld) + .gr2 static meshes (pa_gr2) into
world-space srfTriangles_t surfaces at world load, mirroring AA
static models (tr_staticmodels.cpp).  Bridge A (RENDER_DRAW.md):
pa_wld.c/pa_gr2.c are also compiled into this renderer behind
pa_shim.h, so this file calls them directly; duplicate parse/cache
vs qcommon, same as BSP cm-vs-tr.world.  No ABI change.

Gate is data-driven: maps without a .wld companion (all AA maps)
produce zero instances and this file is a no-op.  r_drawpaworld is
the kill switch.  Physics off: havoc flag preserved by pa_wld,
unused here.
===========================================================================
*/

#include "tr_local.h"
#include "../qcommon/pa_wld.h"
#include "../qcommon/pa_gr2.h"
#include "../qcommon/pa_xmat.h"
#include "../qcommon/pa_weapons.h"

cvar_t *r_drawpaworld;
cvar_t *r_pa_debugground;
cvar_t *r_pa_cam;
/* Menu Models (shell guys): ON by default like retail, archived
   user setting in the Settings panel.  Registered lazily here to
   avoid tr_init/tr_local churn. */
static cvar_t *r_pa_bodies;
static cvar_t *r_pa_shadows;
static cvar_t *r_drawshadows; /* retail master shadow toggle (settings.ini default 1) */ /* GL1 projected shadows, default 1 */
static cvar_t *r_pa_trigroups; /* per-group materials, default 1 */
static cvar_t *r_pa_initialplacement; /* Model IP in bake, default 1 */
/* DUKW by the pier bobbing (user memory 2026-12-14, authored):
   dukw_shell.hag idle/float_light = DUKW_shell_animFloat_light.gr2
   loop (13.27s, single point_root orientation track: roll up to
   ~7deg, pitch ~1deg, no vertical translation), float_heavy =
   animFloat_heavy (10s).  r_pa_dukwbob 1 = light (default),
   2 = heavy, 0 = static bake.  Baked surfs are re-posed per
   frame from a snapshot of the original verts. */
static cvar_t *r_pa_dukwbob;
#define PA_MAX_DUKW_SURFS 16
typedef struct paDukwSurf_s {
	srfTriangles_t *surf;
	float *orig;		/* numVerts * 6: xyz + normal, world */
	float instM[16];	/* row-vector instance matrix */
	float invA[9];		/* inverse of instM rotation/scale rows */
	const paGr2Model_t *model;
} paDukwSurf_t;
static paDukwSurf_t pa_dukwSurfs[PA_MAX_DUKW_SURFS];
static int pa_numDukwSurfs;
static qboolean pa_dukwPosed;

/* Shell guys are drawn dynamically from the BSP character
   entities (PA_ShellGuysFrame below); .wld body prefabs are the
   editor representation of those entities and are never baked.
   pa_guyMap is the current map basename for the script table. */
static char pa_guyMap[MAX_QPATH];

typedef struct paBakedSurf_s {
	srfTriangles_t *surf;
	shader_t *shader;
	vec3_t center;
	float radius;
} paBakedSurf_t;

static paBakedSurf_t *pa_surfs;
static int pa_numSurfs;
static int pa_maxSurfs;
static shader_t *pa_flatShader;
static vec3_t pa_bakedMin, pa_bakedMax;
static qboolean pa_haveBounds;
static qboolean pa_fullbright; /* skybox/terrain: no sun shading */

/* Animated ocean (2026-12-14, user: same-or-better than retail,
   waves/water felt too far out).  Diagnosis from data: geometry
   was authored-correct (water east edge x=2388, level z=424 =
   world_pos, terrain crosses 424 at x~1376-1600 by the camp,
   foam strip east edge x=2291 at the sandbags) -- but the foam
   alpha is faint (tex mean 58/255 x authored 0.45) and the ocean
   was a flat dark sheet, so the visible waterline read as the
   far terrain intersection with no wash/glint near shore.
   Fix is presentation, not placement: densified near-shore grid
   with per-frame vertex waves (authored wave angle 180 =
   shoreward, amplitude scaled to +-6 units inside the +-32
   bounds), depth-based shallow tint/alpha from a terrain height
   grid, additive normal-scroll specular glint, and a foam
   ribbon generated along the actual terrain/water crossing
   plus alpha pulsing on the authored surf strip.
   r_pa_wateranim 0 = static plane. */
static cvar_t *r_pa_wateranim;
/* MP maps span +-16824 (Wake); the old +-8192 grid clamped
   half the island to edge cells, breaking foam/shadow/depth
   there.  256x256 at the same 128u cell covers +-16384. */
#define PA_HG_N 256
#define PA_HG_CELL 128.0f
#define PA_HG_MIN -16384.0f
static float pa_terrainH[PA_HG_N * PA_HG_N];
static byte pa_terrainHValid[PA_HG_N * PA_HG_N];
/* foam ribbon chunked under tess cap: Wake contour is 1135 segs
   = 9080 verts in one surf, RB_CheckOverflow ERR_DROP killed the
   Wake client (pre-existing in world stream, found in sweep) */
#define PA_MAX_FOAM_CHUNKS 64
#define PA_FOAM_SEGS_PER_CHUNK 240 /* 1920 verts < 2048 */
static srfTriangles_t *pa_foamChunks[PA_MAX_FOAM_CHUNKS];
static int pa_numFoamChunks;
/* Per-volume water state.  The old globals (one pa_waterZ, one
   base array restarted per volume) meant Matanikau's three
   volumes indexed into each other's verts (giant sheets) and
   Wake's plane baked at the volume centre z=-7674 (no ocean).
   Surface rule from authored bounds: world_pos is the centre;
   shells 392..456 centre 424, Bridge rivers 1058..1122 centre
   1090 -- surface = worldMax-32 when height>=64, else centre. */
#define PA_MAX_WATER_VOLS 64
typedef struct {
	float z, x0, x1, y0, y1;
	float deep[3], shallow[3], transp, waveDir[2];
	int type;
	char mat[64];
	/* reflective_water family (Bataan_Ocean, water_type 32):
	   authored diffuse/env/falloff/mask stages + uv tiling/
	   speed consts, wave amplitude 0 = flat.  Rendered as a
	   flat authored-texture plane; no FFT waves, foam contour
	   or invented glint (those belong to ocean/river). */
	qboolean reflective;
	image_t *envImg;
	char diffuseTex[256], envTex[256], falloffTex[256],
		maskTex[256];
	float uvTiling[4], uvSpeed[4], uvTiling2[2], uvSpeed2[2];
	float waveAngle, waveAmp;
} paWaterVol_t;
static paWaterVol_t pa_vols[PA_MAX_WATER_VOLS];
static int pa_numVols;
/* near/glint grids chunked under tess caps (2048 verts) */
#define PA_MAX_WATER_TILES 128
static struct { srfTriangles_t *nearSurf, *glintSurf; int base, verts;
	float z; int vol; }
	pa_waterTiles[PA_MAX_WATER_TILES];
static int pa_numWaterTiles;
static float *pa_waterBase; /* per vert: x, y, shoreFactor */
static int pa_waterBaseCap;
/* per foam vert: bx, by, gradX, gradY, profile, phase */
static float *pa_foamBase;
static int pa_waterVerts, pa_foamVerts;
static float pa_waterZ; /* first ocean surface (shadow receiver) */
static shader_t *pa_surfFoamShader;
/* authored surf strip, duplicated into the retail 3 sine
   layers (periods 6.3/9.7/20.9s, combined alpha ~0.68) */
#define PA_MAX_SURF_CHUNKS 24
static srfTriangles_t *pa_surfChunks[PA_MAX_SURF_CHUNKS];
static float *pa_surfBaseSt[PA_MAX_SURF_CHUNKS];
static int pa_surfLayer[PA_MAX_SURF_CHUNKS];
static int pa_numSurfChunks;
static const float pa_foamPeriods[3] = { 6.3f, 9.7f, 20.9f };

static float PA_TerrainHeightAt( float x, float y, qboolean *valid ) {
	int gx = (int)( ( x - PA_HG_MIN ) / PA_HG_CELL );
	int gy = (int)( ( y - PA_HG_MIN ) / PA_HG_CELL );
	if ( gx < 0 ) gx = 0; if ( gx >= PA_HG_N ) gx = PA_HG_N - 1;
	if ( gy < 0 ) gy = 0; if ( gy >= PA_HG_N ) gy = PA_HG_N - 1;
	if ( valid ) *valid = pa_terrainHValid[gy * PA_HG_N + gx];
	return pa_terrainH[gy * PA_HG_N + gx];
}

/* Lighting (2026-12-14): sourced from retail data, not guessed.
   Sun/ambient/direction from .wld PGlobalLight/GlobalWorldInfo
   (shell_start ambient 0.294, sun 1 1 0.941, dir 0.557 -0.321
   -0.766 = worldspawn 75/255, 255 255 240, "50 330").
   Grade from maps/postfx_scripts/<map>_postfx.scr postfx_cc_mul
   (shell_start 0.63 0.548 0.548, cc_add 0, sat 1): retail applies
   it as a fullscreen post pass; GL1 bake folds it into vertex
   colours (and fog colour, tr_scene) instead.  Defaults are
   neutral so maps without the data are unchanged. */
static float pa_ambient[3] = { 0.294f, 0.294f, 0.294f };
static float pa_sunColor[3] = { 1.0f, 1.0f, 0.941f };
static float pa_toSun[3] = { -0.557f, 0.321f, 0.766f };
static float pa_grade[3] = { 1.0f, 1.0f, 1.0f };
static float pa_gradeAdd[3] = { 0.0f, 0.0f, 0.0f };
static float pa_gradeSat = 1.0f;

void R_PA_Grade( float grade[3] ) {
	grade[0] = pa_grade[0]; grade[1] = pa_grade[1];
	grade[2] = pa_grade[2];
}
static byte PA_Graded( float v, int channel ) {
	float g = v * pa_grade[channel] + pa_gradeAdd[channel];
	if ( g < 0.0f ) g = 0.0f;
	if ( g > 1.0f ) g = 1.0f;
	return (byte)( g * 255.0f + 0.5f );
}

/* Full postfx grade for an RGB triple: cc_mul (normalized),
   cc_add, cc_sat (retail order mul -> add -> saturation).
   Per-channel PA_Graded callers get mul+add; saturation needs
   all three channels, so main bake paths use this. */
static void PA_GradedRGB( const float v[3], byte out[3] ) {
	float g[3], lum;
	int ch;
	for ( ch = 0; ch < 3; ch++ ) {
		g[ch] = v[ch] * pa_grade[ch] + pa_gradeAdd[ch];
	}
	lum = 0.2126f * g[0] + 0.7152f * g[1] + 0.0722f * g[2];
	for ( ch = 0; ch < 3; ch++ ) {
		float s = lum + ( g[ch] - lum ) * pa_gradeSat;
		if ( s < 0.0f ) s = 0.0f;
		if ( s > 1.0f ) s = 1.0f;
		out[ch] = (byte)( s * 255.0f + 0.5f );
	}
}

/* Shared object lighting for baked props and dynamic models
   (shell guys/props, MP bodies/weapons): hemisphere ambient
   (sky above, warm ground bounce below, both scaled from the
   authored PGlobalLight ambient) + wrap diffuse sun.  Retail
   bump/metallic/character templates carry normal-mapped
   diffuse + specular + shadowmaps we discard, and its HDR
   postfx lifts shadows; plain ambient+clamped-sun left shaded
   sides at ambient only (~half retail luminance, measured
   2026-12-14).  sunScale is the shadowmap stand-in: 1 = full
   sun, ~0.1 = occluded (tent interior), from the per-guy
   sun-visibility raycast below.  ambScale lets occluded
   interiors sit a little below the outdoor hemisphere. */
static void PA_ObjectLight( const float nrm[3], float sunScale,
		float ambScale, float lit[3] ) {
	static const float skyAmb[3] = { 1.25f, 1.35f, 1.55f };
	static const float gndAmb[3] = { 1.20f, 1.00f, 0.70f };
	float d = nrm[0] * pa_toSun[0] + nrm[1] * pa_toSun[1] +
		nrm[2] * pa_toSun[2];
	float hemi = nrm[2] * 0.5f + 0.5f;
	float wrap = ( d + 0.40f ) / 1.40f;
	int ch;
	if ( wrap < 0.0f ) wrap = 0.0f;
	if ( wrap > 1.0f ) wrap = 1.0f;
	for ( ch = 0; ch < 3; ch++ ) {
		float amb = pa_ambient[ch] * ambScale *
			( gndAmb[ch] + ( skyAmb[ch] - gndAmb[ch] ) * hemi );
		lit[ch] = amb + pa_sunColor[ch] * 1.05f * wrap * sunScale;
	}
}

/* Generated material shaders, cached by diffuse|lightmap|blend. */
#define PA_MAX_MAT_SHADERS 2048
typedef struct {
	char key[512];
	shader_t *shader;
} paMatShader_t;
static paMatShader_t pa_matShaders[PA_MAX_MAT_SHADERS];
static int pa_numMatShaders;
static int pa_texDiffuseOk, pa_texDiffuseMiss;
static int pa_texLightmapOk, pa_texLightmapMiss;
static int pa_matAssigned, pa_matFlat;

/* NOTE: R_FindImageFileOld's "allowPicmip" arg is the picmip LEVEL
   (the shader path passes r_picmip->integer), not a boolean --
   passing qtrue uploaded every PA diffuse/lightmap at half size
   regardless of r_picmip. Always pass the cvar (0 = full-size
   retail texture, the desktop default). */
static image_t *PA_TexLog( image_t *img ) {
	if ( img ) {
		ri.Printf( PRINT_DEVELOPER,
			"PA_Tex: %s upload %ix%i (source %ix%i, picmip %i)\n",
			img->imgName, img->uploadWidth, img->uploadHeight,
			img->width, img->height, r_picmip->integer );
	}
	return img;
}

static image_t *PA_FindTex( const char *ref ) {
	image_t *img;
	char alt[MAX_QPATH];
	int len;
	if ( !ref[0] ) return NULL;
	img = R_FindImageFileOld( ref, qtrue, r_picmip->integer, qfalse,
		GL_REPEAT, GL_REPEAT );
	if ( img ) return PA_TexLog( img );
	len = strlen( ref );
	if ( len > 4 && !Q_stricmp( ref + len - 4, ".tga" ) ) {
		Q_strncpyz( alt, ref, sizeof( alt ) );
		Q_strncpyz( alt + len - 4, ".dds", sizeof( alt ) - ( len - 4 ) );
		img = R_FindImageFileOld( alt, qtrue, r_picmip->integer, qfalse,
			GL_REPEAT, GL_REPEAT );
		if ( img ) return PA_TexLog( img );
	}
	/* lightmap refs models/.../<map>/<name>lm.tga live in pak4 as
	   textures/Lightmaps/<map>/<name>lm_182.dds (86/86 tent) */
	if ( len > 6 && !Q_stricmp( ref + len - 6, "lm.tga" ) ) {
		const char *slash = strrchr( ref, '/' );
		const char *prev = NULL;
		const char *q;
		for ( q = ref; q < slash; q++ ) if ( *q == '/' ) prev = q;
		if ( slash && prev ) {
			char map[64], base[MAX_QPATH];
			int ml = (int)( slash - prev - 1 );
			if ( ml >= (int)sizeof( map ) ) ml = sizeof( map ) - 1;
			memcpy( map, prev + 1, ml ); map[ml] = '\0';
			Q_strncpyz( base, slash + 1, sizeof( base ) );
			base[strlen( base ) - 4] = '\0';
			Com_sprintf( alt, sizeof( alt ),
				"textures/Lightmaps/%s/%s_182.dds", map, base );
			img = R_FindImageFileOld( alt, qtrue, r_picmip->integer, qfalse,
				GL_REPEAT, GL_REPEAT );
			if ( img ) return PA_TexLog( img );
		}
	}
	return NULL;
}

/* Lightmap textures are authored half-range for a 2x multiply
   (inset median ~0.40 shell_start, sunlit max ~0.62; mesh
   lightmaps same convention, cf. default_2x template): retail
   DX9 light stage doubles them before the postfx grade.
   GL1 vertex colour caps at 1, so pre-scale the image x2
   (clamped) on upload.  Cached by ref; clamp wrap (lightmap
   UVs are atlases, REPEAT bleeds neighbouring charts). */
#define PA_MAX_LM2X 512
static struct { char ref[MAX_QPATH]; image_t *img; } pa_lm2x[PA_MAX_LM2X];
static int pa_numLm2x;
static image_t *PA_FindLightmap( const char *ref ) {
	int i;
	byte *pic = NULL;
	int w = 0, h = 0, px;
	char alt[MAX_QPATH], iname[MAX_QPATH];
	image_t *img;
	if ( !ref[0] ) return NULL;
	for ( i = 0; i < pa_numLm2x; i++ ) {
		if ( !Q_stricmp( pa_lm2x[i].ref, ref ) ) {
			return pa_lm2x[i].img;
		}
	}
	Q_strncpyz( alt, ref, sizeof( alt ) );
	if ( !( R_LoadRawImage( alt, &pic, &w, &h ) && pic && w > 0 ) ) {
		int len = strlen( alt );
		if ( len > 4 && !Q_stricmp( alt + len - 4, ".tga" ) ) {
			Q_strncpyz( alt + len - 4, ".dds",
				sizeof( alt ) - ( len - 4 ) );
			R_LoadRawImage( alt, &pic, &w, &h );
		}
	}
	if ( !pic || w <= 0 || h <= 0 ) {
		/* legacy lm.tga -> textures/Lightmaps/<map>/<base>_182
		   fallback lives in PA_FindTex; keep it for refs the
		   raw loader cannot resolve (no 2x there). */
		img = PA_FindTex( ref );
	} else {
		for ( px = 0; px < w * h; px++ ) {
			int ch;
			for ( ch = 0; ch < 3; ch++ ) {
				int v = pic[px * 4 + ch] * 2;
				pic[px * 4 + ch] =
					(byte)( v > 255 ? 255 : v );
			}
			pic[px * 4 + 3] = 255;
		}
		Com_sprintf( iname, sizeof( iname ), "*pa_lm2x_%i",
			pa_numLm2x );
		img = R_CreateImageOld( iname, pic, w, h, 1, 1,
			r_picmip->integer, qtrue, qtrue, 0,
			GL_CLAMP, GL_CLAMP );
		ri.Free( pic );
	}
	if ( pa_numLm2x < PA_MAX_LM2X ) {
		Q_strncpyz( pa_lm2x[pa_numLm2x].ref, ref,
			sizeof( pa_lm2x[0].ref ) );
		pa_lm2x[pa_numLm2x].img = img;
		pa_numLm2x++;
	}
	return img;
}

/* Sky cards: clamp-to-edge.  Plain GL_CLAMP blends the black
   border colour into edge texels under linear/mip filtering --
   the black seam at every card corner/horizon (v.09 report);
   REPEAT wraps the opposite edge in.  CLAMP_TO_EDGE is the
   retail card behaviour. */
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
static image_t *PA_FindTexClamp( const char *ref ) {
	image_t *img;
	char alt[MAX_QPATH];
	int len;
	if ( !ref[0] ) return NULL;
	img = R_FindImageFileOld( ref, qtrue, r_picmip->integer,
		qfalse, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE );
	if ( img ) return PA_TexLog( img );
	len = strlen( ref );
	if ( len > 4 && !Q_stricmp( ref + len - 4, ".tga" ) ) {
		Q_strncpyz( alt, ref, sizeof( alt ) );
		Q_strncpyz( alt + len - 4, ".dds",
			sizeof( alt ) - ( len - 4 ) );
		img = R_FindImageFileOld( alt, qtrue,
			r_picmip->integer, qfalse, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE );
		if ( img ) return PA_TexLog( img );
	}
	return NULL;
}

/* .lum InstanceMaterialOverride: per-instance lightmap baked
   for this placement (textures/Lightmaps/<map>/<mat>lm_<id>).
   Parsed since the .wld loader landed but never applied:
   reused buildings got the generic model lightmap or none
   (Airfield 47/153 missing, bunkers lit wrong).  Set by
   PA_BakeMeshGroups per group; PA_MeshShader consumes it. */
static const char *pa_lmOverrideTex;
static int pa_lmOverrideHits;
/* Effective blend/atest for the material being created in
   PA_MeshShader (blend+lm cutout conversion, see there). */
static int pa_effBlend, pa_effAtest;
static const char *PA_LmOverrideFor( const paWldInstance_t *inst,
		const char *matName ) {
	const paWldLightOverride_t *ov = PA_Wld_GetLightOverrides();
	int i, n = PA_Wld_NumLightOverrides();
	if ( !inst || !matName || !matName[0] ) return NULL;
	for ( i = 0; i < n; i++ ) {
		if ( ov[i].uniqueId == inst->uniqueId &&
		     !Q_stricmp( ov[i].materialName, matName ) &&
		     !Q_stricmp( ov[i].textureStage, "light" ) ) {
			return ov[i].textureName;
		}
	}
	return NULL;
}
/* MP models ship BLANK_MATERIAL: the .lum material_name is
   the mesh-name suffix (Model_LOD_0_fuel_truck1 ->
   fuel_truck1).  Shell tent carries real material names.
   Try binding/material name, then mesh suffixes. */
static const char *PA_LmOverrideForMesh(
		const paWldInstance_t *inst,
		const paGr2Mesh_t *mesh, const char *bindName ) {
	const char *hit;
	const char *p;
	if ( bindName && ( hit = PA_LmOverrideFor( inst,
			bindName ) ) ) return hit;
	if ( ( hit = PA_LmOverrideFor( inst,
			mesh->materialName ) ) ) return hit;
	p = Q_stristr( mesh->name, "_LOD_0_" );
	if ( p && ( hit = PA_LmOverrideFor( inst, p + 7 ) ) ) {
		return hit;
	}
	p = Q_stristr( mesh->name, "_LOD0_" );
	if ( p && ( hit = PA_LmOverrideFor( inst, p + 6 ) ) ) {
		return hit;
	}
	return PA_LmOverrideFor( inst, mesh->name );
}

/* Authored surf/shore foam strip, by material identity, not a
   "_surf" substring (that also matched e.g. *_surface parts and
   missed Bataan's strip entirely): material name ending _Shore
   (Model_LOD_0_Bataan_Shore, shoresurf diffuse) or _Surf
   (Shell_Start_Surf), shoresurf diffuse, or the ocean_shore
   metamaterial from the external .xmat. */
static qboolean PA_IsSurfMaterial( const paGr2Mesh_t *mesh ) {
	const char *mn = mesh->materialName;
	int len = (int)strlen( mn );
	if ( !Q_stricmp( mesh->metamaterial, "ocean_shore" ) ) {
		return qtrue;
	}
	if ( Q_stristr( mesh->diffuseTex, "shoresurf" ) ) {
		return qtrue;
	}
	if ( len > 6 && !Q_stricmp( mn + len - 6, "_shore" ) ) {
		return qtrue;
	}
	if ( len > 5 && !Q_stricmp( mn + len - 5, "_surf" ) ) {
		return qtrue;
	}
	/* mesh-name fallback for bindings whose material name is a
	   generic lambert/Default: Model_LOD_0_<X>_Shore/_Surf */
	len = (int)strlen( mesh->name );
	if ( len > 6 && !Q_stricmp( mesh->name + len - 6, "_shore" ) ) {
		return qtrue;
	}
	if ( len > 5 && !Q_stricmp( mesh->name + len - 5, "_surf" ) ) {
		return qtrue;
	}
	return qfalse;
}

static float PA_EnvStrength( const paGr2Mesh_t *mesh ) {
	float ambLum = 0.2126f * pa_ambient[0]
		+ 0.7152f * pa_ambient[1] + 0.0722f * pa_ambient[2];
	float sunLum = 0.2126f * pa_sunColor[0]
		+ 0.7152f * pa_sunColor[1] + 0.0722f * pa_sunColor[2];
	float envLight = ambLum + 0.5f * sunLum;
	float base;
	if ( envLight < 0.12f ) envLight = 0.12f;
	if ( envLight > 0.85f ) envLight = 0.85f;
	base = mesh->specular > 0.0f ?
			( mesh->specular > 0.35f ? 0.35f : mesh->specular ) :
		mesh->envTex[0] ?
			( !Q_stricmp( mesh->metamaterial,
				"metallic_lit_20" ) ? 0.10f : 0.035f ) :
		mesh->normalTex[0] && !mesh->lightmapTex[0] ? 0.12f :
			0.0f;
	return base * envLight;
}

static shader_t *PA_MeshShader( const paGr2Mesh_t *mesh ) {
	char key[512];
	int i;
	image_t *diffuse = NULL, *lightmap = NULL, *env = NULL;
	shader_t *shader;
	char name[MAX_QPATH];
	/* .lum per-instance lightmap wins over the generic
	   model lightmap (and supplies one where the model
	   ships none) */
	const char *lmTex = pa_lmOverrideTex ? pa_lmOverrideTex :
		mesh->lightmapTex;
	if ( !mesh->diffuseTex[0] && !lmTex[0] ) {
		pa_matFlat++;
		return pa_flatShader;
	}
	Com_sprintf( key, sizeof( key ), "%s|%s|%s|%s|%s|%g|%i|%i|%i|%i|%i|%g|%g|%g|%i|%.2f",
		mesh->diffuseTex, lmTex, mesh->metamaterial,
		mesh->envTex, mesh->normalTex, mesh->specular,
		mesh->alphaBlend, mesh->alphaTest, pa_fullbright,
		mesh->cullMode, mesh->fogEnable, mesh->uvScroll[0],
		mesh->uvScroll[1], mesh->uvRotateSpeed, mesh->throb,
		pa_ambient[1] + 0.5f * pa_sunColor[1] );
	for ( i = 0; i < pa_numMatShaders; i++ ) {
		if ( !strcmp( pa_matShaders[i].key, key ) )
			return pa_matShaders[i].shader;
	}
	if ( mesh->diffuseTex[0] ) {
		diffuse = pa_fullbright ?
			PA_FindTexClamp( mesh->diffuseTex ) :
			PA_FindTex( mesh->diffuseTex );
		if ( diffuse ) pa_texDiffuseOk++; else pa_texDiffuseMiss++;
	}
	/* Alpha-card cutout in the NORMAL map alpha: palm frond
	   diffuse alpha is all 255, the card_nm alpha carries the
	   frond silhouette (retail bump shader samples opacity
	   there).  Without this the alpha test passes everywhere
	   and palm tops bake as opaque boxes (v.09).  Composite
	   diffuse RGB + normal alpha when diffuse has no cutout
	   of its own. */
	/* No name whitelist: the alpha statistics below are the
	   gate (diffuse has no cutout, normal alpha is a real
	   cutout).  The old billboard/card/leaf/palm/tree/filler
	   name list missed weeds/frond/vine/rope/overhang cards,
	   which kept all-255 diffuse alpha and drew as boxes.
	   Blend cards included: composited alpha blends the
	   silhouette instead of a translucent square. */
	if ( diffuse && ( mesh->alphaTest || mesh->alphaBlend ) &&
	     mesh->normalTex[0] &&
	     Q_stricmp( mesh->normalTex, mesh->diffuseTex ) &&
	     !pa_fullbright ) {
		byte *dpic = NULL, *npic = NULL;
		int dw = 0, dh = 0, nw = 0, nh = 0;
		if ( R_LoadRawImage( mesh->diffuseTex, &dpic, &dw, &dh ) &&
		     dpic && dw > 0 && dh > 0 &&
		     R_LoadRawImage( mesh->normalTex, &npic, &nw, &nh ) &&
		     npic && nw > 0 && nh > 0 ) {
			int px, dCut = 0;
			int nClear = 0, nOpaque = 0, nMid = 0;
			for ( px = 0; px < dw * dh; px++ ) {
				if ( dpic[px*4+3] < 128 ) dCut++;
			}
			for ( px = 0; px < nw * nh; px++ ) {
				if ( npic[px*4+3] < 32 ) nClear++;
				else if ( npic[px*4+3] > 200 ) nOpaque++;
				else nMid++;
			}
			/* Bimodal cutout only: normal alpha on
			   characters/vehicles is a specular mask
			   (mid values), compositing it punched
			   holes (us_johnson, model_94 in the
			   Bougainville run).  Card silhouettes are
			   clear/opaque with few mid pixels. */
			if ( dCut * 20 < dw * dh &&
			     nClear * 10 > nw * nh &&
			     nOpaque * 4 > nw * nh &&
			     nMid * 5 < nw * nh ) {
				char iname[MAX_QPATH];
				int x, y;
				for ( y = 0; y < dh; y++ ) {
					for ( x = 0; x < dw; x++ ) {
						int nx = x * nw / dw;
						int ny = y * nh / dh;
						dpic[(y*dw+x)*4+3] =
							npic[(ny*nw+nx)*4+3];
					}
				}
				Com_sprintf( iname, sizeof( iname ),
					"*pa_cardalpha_%i",
					pa_numMatShaders );
				diffuse = R_CreateImageOld( iname, dpic,
					dw, dh, 1, 1, r_picmip->integer,
					qtrue, qtrue, 0,
					GL_REPEAT, GL_REPEAT );
				ri.Printf( PRINT_ALL,
					"PA_World: card alpha from normal "
					"%s + %s (%ix%i)\n",
					mesh->diffuseTex, mesh->normalTex,
					dw, dh );
			}
		}
		if ( dpic ) ri.Free( dpic );
		if ( npic ) ri.Free( npic );
	}
	if ( lmTex[0] ) {
		lightmap = PA_FindLightmap( lmTex );
		if ( lightmap ) pa_texLightmapOk++; else pa_texLightmapMiss++;
	}
	/* Blend+lightmap cutout cards (weeds, fronds: blend=1,
	   atest=0, lightmapped) cannot collapse diffuse+lightmap
	   in GL1, so the lightmap stage tinted the whole quad
	   square.  When diffuse alpha is a true cutout (near-
	   transparent background + opaque silhouette, not glass
	   mid-alpha), render as alpha-test instead: collapsed
	   single stage, retail silhouette.  Cached under the
	   authored blend+lm key, so this runs once per material. */
	{
		int effBlend = mesh->alphaBlend;
		int effAtest = mesh->alphaTest;
		if ( diffuse && lightmap && effBlend && !effAtest &&
		     !pa_fullbright ) {
			byte *pic = NULL;
			int w = 0, h = 0, px, clear = 0, opaque = 0;
			if ( R_LoadRawImage( mesh->diffuseTex, &pic,
					&w, &h ) && pic && w > 0 && h > 0 ) {
				for ( px = 0; px < w * h; px++ ) {
					if ( pic[px*4+3] < 32 ) clear++;
					else if ( pic[px*4+3] > 200 ) opaque++;
				}
				if ( clear * 20 > w * h &&
				     opaque * 5 > w * h ) {
					effBlend = 0;
					effAtest = 1;
					ri.Printf( PRINT_ALL,
						"PA_World: blend+lm cutout "
						"-> atest %s clear=%i%% "
						"opaque=%i%%\n",
						mesh->diffuseTex,
						clear * 100 / ( w * h ),
						opaque * 100 / ( w * h ) );
				}
			}
			if ( pic ) ri.Free( pic );
		}
		pa_effBlend = effBlend;
		pa_effAtest = effAtest;
	}
	if ( mesh->envTex[0] ) {
		env = PA_FindTex( mesh->envTex );
	} else if ( mesh->normalTex[0] && !pa_fullbright &&
			!lightmap ) {
		/* Authored bump surface (vehicles/props:
		   default_lit/bumpmap normal+diffuse, no env
		   stage): retail specular is sun x normal-map.
		   GL1 stand-in is a low fresnel env sheen with
		   the authored sunset cubemap; normal detail
		   itself is the deferred per-pixel pass. */
		env = PA_FindTex(
			"textures/ocean/sunset_cubemap.tga" );
	}
	if ( !diffuse && !lightmap ) {
		pa_matFlat++;
		shader = pa_flatShader;
	} else if ( diffuse && PA_IsSurfMaterial( mesh ) ) {
		/* Surf foam: embedded material is metallic_lit_20 with
		   alpha_blend 1, but the external ocean_shore .xmat for
		   the same model carries the animation constants
		   (alpha 0.45, Direction & Offset -0.25 0 0.5 0).
		   Layer mode 5 = blend, no depth write, tcMod scroll,
		   sorts after the ocean plane.  Previously filtered
		   outright: pre-unit-scale it baked at z=943, 2x size,
		   depth-blocking the ocean. */
		Com_sprintf( name, sizeof( name ), "<pa_surf_%i>",
			pa_numMatShaders );
		/* Foam texture RGB is near-black (mean 23/255); the
		   alpha channel carries the foam (mean 58, max 198).
		   Retail ocean_shore shades white foam by that alpha,
		   which a GL1 diffuse stage cannot extract -- decode
		   the texture and rebuild it white-with-alpha. */
		{
			byte *pic = NULL;
			int w = 0, h = 0, px;
			if ( R_LoadRawImage( mesh->diffuseTex, &pic, &w, &h ) &&
			     pic && w > 0 && h > 0 ) {
				char iname[MAX_QPATH];
				for ( px = 0; px < w * h; px++ ) {
					pic[px * 4 + 0] = 255;
					pic[px * 4 + 1] = 255;
					pic[px * 4 + 2] = 255;
				}
				Com_sprintf( iname, sizeof( iname ),
					"*pa_surf_foam_%i", pa_numMatShaders );
				diffuse = R_CreateImageOld( iname, pic, w, h,
					1, 1, r_picmip->integer, qtrue, qtrue, 0,
					GL_REPEAT, GL_REPEAT );
				ri.Free( pic );
				ri.Printf( PRINT_ALL,
					"PA_World: surf foam image %ix%i "
					"white-from-alpha %s\n", w, h,
					mesh->diffuseTex );
			}
		}
		shader = R_PA_CreateLayerShader( name, diffuse, 5 );
		pa_surfFoamShader = shader; /* reused by foam ribbon */
		pa_matAssigned++;
	} else {
		/* placeholder diffuse = white (vertex tint) under lightmap */
		Com_sprintf( name, sizeof( name ), "<pa_mat_%i>",
			pa_numMatShaders );
		/* Reflection only where retail authored it: an
		   env/reflect stage or a nonzero specular prop.
		   Census 2026-12-15: every held external .xmat has
		   specular 0, and the Garand's embedded
		   metallic_lit_20 has specular 0, stages
		   normal(0)+env(1 sunset_cubemap)+diffuse(3) --
		   reflection exists but is the authored env
		   texture (mean 118/119/127), not the previous
		   white fresnel sheen that washed the viewmodel
		   whitish at grazing angles along the barrel.
		   Materials with no env stage and specular 0 get
		   no sheen at all. */
		shader = R_PA_CreateMaterialShader( name, diffuse, lightmap, env,
			pa_effBlend, pa_effAtest != 0,
			/* authored fog_enable=0 (external .xmat) is
			   nofog, same as skybox; -1 unknown = fogged */
			pa_fullbright || mesh->fogEnable == 0,
			pa_fullbright ? 3 : mesh->cullMode,
			/* Env sheen is lit by the map, not constant: the
			   additive fresnel stage ignored PGlobalLight, so
			   guns/props carried a full sunset reflection
			   indoors and on night maps, brighter than their
			   diffuse.  PA_EnvStrength scales by map light. */
			PA_EnvStrength( mesh ),
			mesh->uvScroll[0], mesh->uvScroll[1],
			mesh->uvRotateSpeed, mesh->throb );
		pa_matAssigned++;
	}
	ri.Printf( PRINT_ALL, "PA_Mat: %s matname=%s meta=%s diffuse=%s "
		"lightmap=%s env=%s specular=%g blend=%i atest=%i cull=%i "
		"aref=%i effblend=%i effatest=%i normal=%s\n",
		mesh->name, mesh->materialName, mesh->metamaterial,
		mesh->diffuseTex,
		lmTex, mesh->envTex, mesh->specular,
		mesh->alphaBlend, mesh->alphaTest, mesh->cullMode,
		mesh->alphaRef, pa_effBlend, pa_effAtest,
		mesh->normalTex );
	if ( pa_numMatShaders < PA_MAX_MAT_SHADERS ) {
		Q_strncpyz( pa_matShaders[pa_numMatShaders].key, key,
			sizeof( pa_matShaders[0].key ) );
		pa_matShaders[pa_numMatShaders].shader = shader;
		pa_numMatShaders++;
	}
	return shader;
}

/* Shader for one triangle group's MaterialBinding: shallow-copy
   the mesh with the binding's resolved fields. */
static shader_t *PA_GroupShader( const paGr2Mesh_t *mesh,
		const paGr2TriGroup_t *group ) {
	int bi = PA_Gr2_GroupBindingIndex( mesh, group );
	paGr2Mesh_t copy;
	const paGr2MaterialBinding_t *bind;
	if ( bi <= 0 ) return PA_MeshShader( mesh );
	bind = &mesh->materialBindings[bi];
	copy = *mesh;
	Q_strncpyz( copy.materialName, bind->name,
		sizeof( copy.materialName ) );
	Q_strncpyz( copy.diffuseTex, bind->diffuseTex,
		sizeof( copy.diffuseTex ) );
	Q_strncpyz( copy.lightmapTex, bind->lightmapTex,
		sizeof( copy.lightmapTex ) );
	Q_strncpyz( copy.metamaterial, bind->metamaterial,
		sizeof( copy.metamaterial ) );
	Q_strncpyz( copy.envTex, bind->envTex, sizeof( copy.envTex ) );
	Q_strncpyz( copy.normalTex, bind->normalTex,
		sizeof( copy.normalTex ) );
	copy.specular = bind->specular;
	copy.alphaBlend = bind->alphaBlend;
	copy.alphaTest = bind->alphaTest;
	copy.alphaRef = bind->alphaRef;
	copy.cullMode = bind->cullMode;
	copy.fogEnable = bind->fogEnable;
	copy.uvScroll[0] = bind->uvScroll[0];
	copy.uvScroll[1] = bind->uvScroll[1];
	copy.uvRotateSpeed = bind->uvRotateSpeed;
	copy.throb = bind->throb;
	memcpy( copy.throbColor, bind->throbColor,
		sizeof( copy.throbColor ) );
	return PA_MeshShader( &copy );
}

static void PA_GrowSurfs( void ) {
	if ( pa_numSurfs < pa_maxSurfs ) {
		return;
	}
	{
		int newMax = pa_maxSurfs ? pa_maxSurfs * 2 : 256;
		paBakedSurf_t *grown = (paBakedSurf_t *)ri.Malloc( sizeof( *grown ) * newMax );
		if ( pa_surfs ) {
			memcpy( grown, pa_surfs, sizeof( *grown ) * pa_numSurfs );
			ri.Free( pa_surfs );
		}
		pa_surfs = grown;
		pa_maxSurfs = newMax;
	}
}


/* ---- GL1 shadows: static projected silhouettes ----
   Retail census: dynamic shadowmaps (shadow_cast 47% /
   shadow_receive 48% of metamaterial records, heights 20/100/400,
   r_drawshadows + cg_shadows 0/1/2, default_projshadow /
   default_2x_shadow templates) PLUS baked terrain lightmap
   insets i1/i2 (already multiplied here -- i2 visibly carries
   tent/palm/dock/DUKW silhouettes on the sand) PLUS the
   terrain/<map>.dds hillshade.  shadow_flags is 0 on every
   shell instance, so no per-instance opt-out data exists.

   2026-12-14 evening (user: blob shadow for the jeep "didn't
   really make sense", asked for a normal static shadow): the
   radial-ellipse blob is replaced by a proper static projected
   shadow.  Each prop instance's actual triangles (merged per
   instance; per-mesh for tent/building interiors, where the
   canvas/roof shadow is already in the inset) are projected
   along the authored sun direction (pa_toSun from .wld
   GlobalLight) onto the receiver -- terrain heightfield
   (iterated, so the silhouette conforms to slopes), water
   plane, or the prop's floor/deck plane -- and rasterized
   into an alpha mask on the CPU at bake time.  Masks are
   blurred for penumbra (more for taller props), packed into
   a 1024 atlas, and drawn as terrain-conformed decal grids
   (layer-shader mode 8: black alpha, no depth write, sorts
   after water).  Uniform mask alpha avoids the stacking/
   blotching that drawing projected triangles directly would
   cause; overlapping props still darken each other slightly,
   which reads as contact occlusion.

   Foliage skipped: inset already carries palm/tree shadows
   on terrain, and alpha-test canopy cards would cast a solid
   silhouette.  Alpha-blend/alpha-test/skinned meshes never
   cast (glass, wire, sway).  Dynamic entities keep cg_shadows
   blob/precise (cgame).  r_pa_shadows 0 disables. */
static int pa_shadowCount;
static int pa_shadowDropped;
static int pa_shadowAtlasSeq;

static void PA_TransformPoint( const float m[16], const float *in,
		float *out );

static qboolean PA_ShadowSkip( const char *model ) {
	static const char *skip[] = {
		"_surf", "_shore", "shoresurf", "sky", "palm",
		"corona", "glow",
		"tree", "bush", "grass", "bamboo", "plant", "fern",
		"leaf", "leaves", "vine", NULL
	};
	int i;
	for ( i = 0; skip[i]; i++ ) {
		if ( Q_stristr( model, skip[i] ) ) return qtrue;
	}
	return qfalse;
}

static qboolean PA_ShadowMeshSkip( const char *meshName ) {
	/* tent canvas/ropes/poles/glass: the tent's terrain
	   shadow is in the inset; interior props still cast */
	return Q_stristr( meshName, "Tent_" ) ||
		Q_stristr( meshName, "Ropes" ) ||
		Q_stristr( meshName, "Poles" ) ||
		Q_stristr( meshName, "Glass" );
}

/* receiver modes */
#define PA_SHADOW_TERRAIN 0
#define PA_SHADOW_WATER   1
#define PA_SHADOW_PLANE   2

typedef struct paShadowGroup_s {
	char model[128];
	char mesh[64];
	vec3_t mn, mx;
	float baseZ;
	float alphaScale;	/* <1 for interior per-mesh clusters */
	float *tris;		/* numTris * 9 world-space xyz */
	int numTris;
	/* filled by PA_ShadowMakeMask */
	byte *mask;
	int maskW, maskH;
	vec2_t projMin, projMax;
	int mode;
	float planeZ;
	byte alpha;
	/* filled by atlas packing */
	int atlas;
	float uv[4];		/* u0 v0 u1 v1 */
} paShadowGroup_t;

#define PA_MAX_SHADOW_GROUPS 1024
#define PA_MAX_SHADOW_TRIS 600000
static paShadowGroup_t *pa_shadowGroups[PA_MAX_SHADOW_GROUPS];
static int pa_numShadowGroups;
static int pa_shadowTotalTris;

/* Per-mesh candidates for the instance currently baking.
   Tent interior props are meshes inside the single tent
   instance, so candidates are kept per mesh and merged (or
   not) at instance flush. */
#define PA_MAX_SHADOW_CAND 256
static struct {
	vec3_t mn, mx;
	char name[64];
	float *tris;		/* NULL + numTris -1: too big to store */
	int numTris;
} pa_cand[PA_MAX_SHADOW_CAND];
static int pa_numCand;

static void PA_ShadowCandidate( const paWldInstance_t *inst,
		const paGr2Mesh_t *mesh, const float m[16],
		const vec3_t mn, const vec3_t mx ) {
	int numTris, tri, i;
	if ( r_pa_shadows && !r_pa_shadows->integer ) return;
	if ( pa_numCand >= PA_MAX_SHADOW_CAND ) return;
	if ( PA_ShadowSkip( inst->model ) ) return;
	if ( PA_ShadowMeshSkip( mesh->name ) ) return;
	if ( mesh->alphaBlend || mesh->alphaTest || mesh->skinned ) {
		return;
	}
	VectorCopy( mn, pa_cand[pa_numCand].mn );
	VectorCopy( mx, pa_cand[pa_numCand].mx );
	Q_strncpyz( pa_cand[pa_numCand].name, mesh->name, 64 );
	numTris = mesh->numIndices / 3;
	if ( numTris <= 0 || numTris > 24000 ) {
		pa_cand[pa_numCand].tris = NULL;
		pa_cand[pa_numCand].numTris = -1;
		pa_numCand++;
		return;
	}
	pa_cand[pa_numCand].tris =
		(float *)ri.Malloc( sizeof( float ) * numTris * 9 );
	pa_cand[pa_numCand].numTris = numTris;
	for ( tri = 0; tri < numTris; tri++ ) {
		float *dst = &pa_cand[pa_numCand].tris[tri * 9];
		for ( i = 0; i < 3; i++ ) {
			unsigned int vi = mesh->indices[tri * 3 + i];
			if ( vi < (unsigned int)mesh->numVerts ) {
				PA_TransformPoint( m,
					&mesh->positions[vi * 3],
					&dst[i * 3] );
			} else {
				dst[i * 3] = dst[i * 3 + 1] =
					dst[i * 3 + 2] = 0.0f;
			}
		}
	}
	pa_numCand++;
}

static void PA_ShadowAddGroup( const char *model,
		const char *meshName, const vec3_t mn,
		const vec3_t mx, float baseZ, float alphaScale,
		float *tris, int numTris ) {
	paShadowGroup_t *g;
	if ( pa_numShadowGroups >= PA_MAX_SHADOW_GROUPS ||
	     pa_shadowTotalTris + numTris > PA_MAX_SHADOW_TRIS ) {
		ri.Free( tris );
		pa_shadowDropped++;
		return;
	}
	g = (paShadowGroup_t *)ri.Malloc( sizeof( *g ) );
	memset( g, 0, sizeof( *g ) );
	Q_strncpyz( g->model, model, sizeof( g->model ) );
	Q_strncpyz( g->mesh, meshName ? meshName : "",
		sizeof( g->mesh ) );
	VectorCopy( mn, g->mn );
	VectorCopy( mx, g->mx );
	g->baseZ = baseZ;
	g->alphaScale = alphaScale;
	g->tris = tris;
	g->numTris = numTris;
	g->atlas = -1;
	pa_shadowGroups[pa_numShadowGroups++] = g;
	pa_shadowTotalTris += numTris;
}

static void PA_FlushMeshShadows( const paWldInstance_t *inst,
		const vec3_t instMin, const vec3_t instMax ) {
	float extX = instMax[0] - instMin[0];
	float extY = instMax[1] - instMin[1];
	float height = instMax[2] - instMin[2];
	int i, totalTris = 0;
	qboolean merged;
	for ( i = 0; i < pa_numCand; i++ ) {
		if ( pa_cand[i].numTris > 0 ) {
			totalTris += pa_cand[i].numTris;
		}
	}
	/* One silhouette per prop instance (jeep body+wheels+
	   windshield together).  Tent/building-sized instances
	   fall back to per-mesh so interior props cast without
	   re-casting the canvas/roof the inset already carries. */
	merged = !Q_stristr( inst->model, "tent" ) &&
		extX >= 12.0f && extY >= 12.0f &&
		extX <= 1700.0f && extY <= 1700.0f &&
		height >= 12.0f && height <= 800.0f &&
		totalTris > 0 && totalTris <= 90000;
	if ( merged ) {
		float *tris = (float *)ri.Malloc(
			sizeof( float ) * totalTris * 9 );
		int ofs = 0;
		for ( i = 0; i < pa_numCand; i++ ) {
			if ( pa_cand[i].numTris > 0 ) {
				memcpy( &tris[ofs], pa_cand[i].tris,
					sizeof( float ) *
					pa_cand[i].numTris * 9 );
				ofs += pa_cand[i].numTris * 9;
				ri.Free( pa_cand[i].tris );
			}
		}
		PA_ShadowAddGroup( inst->model, "", instMin, instMax,
			instMin[2], 1.0f, tris, totalTris );
	} else {
		/* Cluster overlapping meshes into one silhouette:
		   the shell jeep is Jeep_Body_01/02 + Jeep_Wheels
		   meshes inside the tent instance, and three
		   overlapping decals would stack to near-black.
		   Footprint overlap >35% of the smaller mesh and
		   bases within 80 units merge (crate stacks too). */
		static int clusterOf[PA_MAX_SHADOW_CAND];
		int numClusters = 0;
		for ( i = 0; i < pa_numCand; i++ ) {
			int c;
			clusterOf[i] = -1;
			if ( pa_cand[i].numTris <= 0 ) continue;
			for ( c = 0; c < i; c++ ) {
				float ox, oy, areaI, areaC, overlap;
				if ( clusterOf[c] < 0 ) continue;
				ox = ( pa_cand[i].mx[0] < pa_cand[c].mx[0] ?
					pa_cand[i].mx[0] : pa_cand[c].mx[0] ) -
					( pa_cand[i].mn[0] > pa_cand[c].mn[0] ?
					pa_cand[i].mn[0] : pa_cand[c].mn[0] );
				oy = ( pa_cand[i].mx[1] < pa_cand[c].mx[1] ?
					pa_cand[i].mx[1] : pa_cand[c].mx[1] ) -
					( pa_cand[i].mn[1] > pa_cand[c].mn[1] ?
					pa_cand[i].mn[1] : pa_cand[c].mn[1] );
				if ( ox <= 0.0f || oy <= 0.0f ) continue;
				areaI = ( pa_cand[i].mx[0] - pa_cand[i].mn[0] ) *
					( pa_cand[i].mx[1] - pa_cand[i].mn[1] );
				areaC = ( pa_cand[c].mx[0] - pa_cand[c].mn[0] ) *
					( pa_cand[c].mx[1] - pa_cand[c].mn[1] );
				overlap = ox * oy;
				if ( overlap > 0.5f *
				     ( areaI < areaC ? areaI : areaC ) &&
				     overlap > 0.3f *
				     ( areaI > areaC ? areaI : areaC ) &&
				     pa_cand[i].mn[2] - pa_cand[c].mn[2] < 80.0f &&
				     pa_cand[c].mn[2] - pa_cand[i].mn[2] < 80.0f ) {
					clusterOf[i] = clusterOf[c];
					break;
				}
			}
			if ( clusterOf[i] < 0 ) {
				clusterOf[i] = numClusters++;
			}
		}
		for ( i = 0; i < numClusters; i++ ) {
			vec3_t cmn = { 1e30f, 1e30f, 1e30f };
			vec3_t cmx = { -1e30f, -1e30f, -1e30f };
			const char *cname = "";
			float *tris;
			int c, cTris = 0, ofs = 0;
			float ex, ey, eh;
			for ( c = 0; c < pa_numCand; c++ ) {
				int a;
				if ( clusterOf[c] != i ) continue;
				if ( !cname[0] ) cname = pa_cand[c].name;
				cTris += pa_cand[c].numTris;
				for ( a = 0; a < 3; a++ ) {
					if ( pa_cand[c].mn[a] < cmn[a] ) {
						cmn[a] = pa_cand[c].mn[a];
					}
					if ( pa_cand[c].mx[a] > cmx[a] ) {
						cmx[a] = pa_cand[c].mx[a];
					}
				}
			}
			ex = cmx[0] - cmn[0];
			ey = cmx[1] - cmn[1];
			eh = cmx[2] - cmn[2];
			if ( cTris <= 0 || cmn[2] > instMin[2] + 70.0f ||
			     ex < 12.0f || ey < 12.0f ||
			     ex > 900.0f || ey > 900.0f || eh < 12.0f ) {
				for ( c = 0; c < pa_numCand; c++ ) {
					if ( clusterOf[c] == i &&
					     pa_cand[c].tris ) {
						ri.Free( pa_cand[c].tris );
					}
				}
				continue;
			}
			tris = (float *)ri.Malloc(
				sizeof( float ) * cTris * 9 );
			for ( c = 0; c < pa_numCand; c++ ) {
				if ( clusterOf[c] != i ) continue;
				memcpy( &tris[ofs], pa_cand[c].tris,
					sizeof( float ) *
					pa_cand[c].numTris * 9 );
				ofs += pa_cand[c].numTris * 9;
				ri.Free( pa_cand[c].tris );
			}
			/* interior clusters sit under canvas/roof:
			   softer than full-sun outdoor shadows */
			PA_ShadowAddGroup( inst->model, cname, cmn, cmx,
				cmn[2], 0.88f, tris, cTris );
		}
		for ( i = 0; i < pa_numCand; i++ ) {
			if ( pa_cand[i].numTris <= 0 && pa_cand[i].tris ) {
				ri.Free( pa_cand[i].tris );
			}
		}
	}
	pa_numCand = 0;
}

/* Bilinear terrain height (grid samples are 128-unit cell
   averages; nearest-cell steps would crease the decal). */
static float PA_ShadowTerrainZ( float x, float y,
		qboolean *valid ) {
	float fx = ( x - PA_HG_MIN ) / PA_HG_CELL - 0.5f;
	float fy = ( y - PA_HG_MIN ) / PA_HG_CELL - 0.5f;
	int gx = (int)floorf( fx ), gy = (int)floorf( fy );
	float tx = fx - gx, ty = fy - gy;
	float h[4];
	int i, anyValid = 0;
	static const int ofs[4][2] = {
		{ 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 }
	};
	for ( i = 0; i < 4; i++ ) {
		int cx = gx + ofs[i][0], cy = gy + ofs[i][1];
		if ( cx < 0 ) cx = 0;
		if ( cx >= PA_HG_N ) cx = PA_HG_N - 1;
		if ( cy < 0 ) cy = 0;
		if ( cy >= PA_HG_N ) cy = PA_HG_N - 1;
		h[i] = pa_terrainH[cy * PA_HG_N + cx];
		if ( pa_terrainHValid[cy * PA_HG_N + cx] ) {
			anyValid = 1;
		}
	}
	if ( valid ) *valid = anyValid ? qtrue : qfalse;
	return ( h[0] * ( 1 - tx ) + h[1] * tx ) * ( 1 - ty ) +
		( h[2] * ( 1 - tx ) + h[3] * tx ) * ty;
}

static int PA_ShadowPow2( float extent ) {
	int s = 32;
	while ( s < 256 && s * 3.0f < extent ) s <<= 1;
	return s;
}

static qboolean PA_ShadowMakeMask( paShadowGroup_t *g ) {
	float height = g->mx[2] - g->mn[2];
	float cx = ( g->mn[0] + g->mx[0] ) * 0.5f;
	float cy = ( g->mn[1] + g->mx[1] ) * 0.5f;
	qboolean thValid = qfalse;
	float thC, recvZ, pad, extX, extY, sunLum, sunF, alphaF;
	float *proj;
	int i, tri, coverage = 0, passes, pass;
	if ( height < 10.0f || g->numTris <= 0 ) return qfalse;
	if ( pa_toSun[2] < 0.08f ) return qfalse; /* sun down */
	thC = PA_ShadowTerrainZ( cx, cy, &thValid );
	if ( pa_waterZ > -9000.0f &&
	     g->baseZ < pa_waterZ + 12.0f &&
	     g->mx[2] > pa_waterZ + 20.0f &&
	     ( !thValid || thC < pa_waterZ + 80.0f ) ) {
		/* DUKW hull / dock posts: base under water,
		   shadow lands on the water (and shore sand
		   where terrain pokes through, in decal z) */
		g->mode = PA_SHADOW_WATER;
		g->planeZ = pa_waterZ;
	} else if ( thValid && g->baseZ - thC <= 25.0f &&
		    g->baseZ - thC >= -90.0f ) {
		g->mode = PA_SHADOW_TERRAIN;
		g->planeZ = thC;
	} else {
		/* floor/deck/table plane at the prop's base */
		g->mode = PA_SHADOW_PLANE;
		g->planeZ = g->baseZ;
	}
	recvZ = g->planeZ;
	proj = (float *)ri.Malloc(
		sizeof( float ) * g->numTris * 3 * 2 );
	g->projMin[0] = g->projMin[1] = 1e30f;
	g->projMax[0] = g->projMax[1] = -1e30f;
	for ( i = 0; i < g->numTris * 3; i++ ) {
		const float *v = &g->tris[i * 3];
		float t = ( v[2] - recvZ ) / pa_toSun[2];
		float px, py;
		int iter;
		if ( t < 0.0f ) t = 0.0f;
		if ( t > 4000.0f ) t = 4000.0f;
		px = v[0] - pa_toSun[0] * t;
		py = v[1] - pa_toSun[1] * t;
		if ( g->mode == PA_SHADOW_TERRAIN ) {
			/* conform to slopes: reproject onto the
			   terrain height at the landing point */
			for ( iter = 0; iter < 2; iter++ ) {
				float th = PA_ShadowTerrainZ( px, py,
					NULL );
				t = ( v[2] - th ) / pa_toSun[2];
				if ( t < 0.0f ) t = 0.0f;
				if ( t > 4000.0f ) t = 4000.0f;
				px = v[0] - pa_toSun[0] * t;
				py = v[1] - pa_toSun[1] * t;
			}
		}
		proj[i * 2] = px;
		proj[i * 2 + 1] = py;
		if ( px < g->projMin[0] ) g->projMin[0] = px;
		if ( py < g->projMin[1] ) g->projMin[1] = py;
		if ( px > g->projMax[0] ) g->projMax[0] = px;
		if ( py > g->projMax[1] ) g->projMax[1] = py;
	}
	pad = 7.0f + height * 0.03f; /* penumbra room */
	g->projMin[0] -= pad; g->projMin[1] -= pad;
	g->projMax[0] += pad; g->projMax[1] += pad;
	extX = g->projMax[0] - g->projMin[0];
	extY = g->projMax[1] - g->projMin[1];
	if ( extX < 16.0f || extY < 16.0f ||
	     extX > 2600.0f || extY > 2600.0f ) {
		ri.Free( proj );
		return qfalse;
	}
	g->maskW = PA_ShadowPow2( extX );
	g->maskH = PA_ShadowPow2( extY );
	g->mask = (byte *)ri.Malloc( g->maskW * g->maskH );
	memset( g->mask, 0, g->maskW * g->maskH );
	for ( tri = 0; tri < g->numTris; tri++ ) {
		float px[3], py[3], area2;
		int x0, x1, y0, y1, x, y;
		for ( i = 0; i < 3; i++ ) {
			px[i] = ( proj[( tri * 3 + i ) * 2] -
				g->projMin[0] ) / extX * g->maskW;
			py[i] = ( proj[( tri * 3 + i ) * 2 + 1] -
				g->projMin[1] ) / extY * g->maskH;
		}
		area2 = ( px[1] - px[0] ) * ( py[2] - py[0] ) -
			( py[1] - py[0] ) * ( px[2] - px[0] );
		if ( area2 > -1e-6f && area2 < 1e-6f ) continue;
		x0 = (int)floorf( px[0] < px[1] ?
			( px[0] < px[2] ? px[0] : px[2] ) :
			( px[1] < px[2] ? px[1] : px[2] ) );
		x1 = (int)ceilf( px[0] > px[1] ?
			( px[0] > px[2] ? px[0] : px[2] ) :
			( px[1] > px[2] ? px[1] : px[2] ) );
		y0 = (int)floorf( py[0] < py[1] ?
			( py[0] < py[2] ? py[0] : py[2] ) :
			( py[1] < py[2] ? py[1] : py[2] ) );
		y1 = (int)ceilf( py[0] > py[1] ?
			( py[0] > py[2] ? py[0] : py[2] ) :
			( py[1] > py[2] ? py[1] : py[2] ) );
		if ( x0 < 0 ) x0 = 0;
		if ( y0 < 0 ) y0 = 0;
		if ( x1 > g->maskW - 1 ) x1 = g->maskW - 1;
		if ( y1 > g->maskH - 1 ) y1 = g->maskH - 1;
		for ( y = y0; y <= y1; y++ ) {
			for ( x = x0; x <= x1; x++ ) {
				float fx = x + 0.5f, fy = y + 0.5f;
				float w0 = ( ( px[1] - fx ) *
					( py[2] - fy ) - ( py[1] - fy ) *
					( px[2] - fx ) ) / area2;
				float w1 = ( ( px[2] - fx ) *
					( py[0] - fy ) - ( py[2] - fy ) *
					( px[0] - fx ) ) / area2;
				float w2 = 1.0f - w0 - w1;
				if ( w0 >= -0.001f && w1 >= -0.001f &&
				     w2 >= -0.001f ) {
					byte *pxl = &g->mask[
						y * g->maskW + x];
					if ( !*pxl ) coverage++;
					*pxl = 255;
				}
			}
		}
	}
	ri.Free( proj );
	if ( coverage < 24 ) {
		ri.Free( g->mask );
		g->mask = NULL;
		return qfalse;
	}
	/* penumbra: separable 3-tap box blur, more passes for
	   taller props (shadow edge softens with height) */
	passes = height > 220.0f ? 3 : ( height > 90.0f ? 2 : 1 );
	for ( pass = 0; pass < passes; pass++ ) {
		byte *tmp = (byte *)ri.Malloc( g->maskW * g->maskH );
		int x, y;
		for ( y = 0; y < g->maskH; y++ ) {
			for ( x = 0; x < g->maskW; x++ ) {
				int xm = x > 0 ? x - 1 : x;
				int xp = x < g->maskW - 1 ? x + 1 : x;
				tmp[y * g->maskW + x] = (byte)( (
					g->mask[y * g->maskW + xm] +
					g->mask[y * g->maskW + x] * 2 +
					g->mask[y * g->maskW + xp] ) / 4 );
			}
		}
		for ( y = 0; y < g->maskH; y++ ) {
			int ym = y > 0 ? y - 1 : y;
			int yp = y < g->maskH - 1 ? y + 1 : y;
			for ( x = 0; x < g->maskW; x++ ) {
				g->mask[y * g->maskW + x] = (byte)( (
					tmp[ym * g->maskW + x] +
					tmp[y * g->maskW + x] * 2 +
					tmp[yp * g->maskW + x] ) / 4 );
			}
		}
		ri.Free( tmp );
	}
	sunLum = 0.299f * pa_sunColor[0] + 0.587f * pa_sunColor[1] +
		0.114f * pa_sunColor[2];
	sunF = sunLum * ( 0.30f + 0.70f * pa_toSun[2] );
	if ( sunF < 0.15f ) sunF = 0.15f;
	if ( sunF > 1.0f ) sunF = 1.0f;
	alphaF = ( g->mode == PA_SHADOW_PLANE ? 120.0f : 170.0f ) *
		g->alphaScale * sunF *
		( 1.0f - ( height < 320.0f ? height : 320.0f ) /
		320.0f * 0.22f );
	if ( alphaF < 40.0f ) alphaF = 40.0f;
	if ( alphaF > 165.0f ) alphaF = 165.0f;
	g->alpha = (byte)alphaF;
	ri.Printf( PRINT_DEVELOPER,
		"PA_Shadow: %s%s%s tris %i mask %ix%i cover %i "
		"proj (%.0f %.0f)-(%.0f %.0f) mode %i alpha %i\n",
		g->model, g->mesh[0] ? " mesh=" : "", g->mesh,
		g->numTris, g->maskW, g->maskH, coverage,
		g->projMin[0], g->projMin[1],
		g->projMax[0], g->projMax[1], g->mode, g->alpha );
	return qtrue;
}

#define PA_SHADOW_ATLAS 1024
#define PA_MAX_SHADOW_ATLASES 6

static void PA_ShadowDecalSurf( paShadowGroup_t *g,
		shader_t *shader ) {
	float extX = g->projMax[0] - g->projMin[0];
	float extY = g->projMax[1] - g->projMin[1];
	int segX = (int)( extX / 48.0f ) + 2;
	int segY = (int)( extY / 48.0f ) + 2;
	int nvX, nvY, gx, gy, vi = 0, ii = 0;
	srfTriangles_t *surf;
	paBakedSurf_t *bs;
	if ( segX < 4 ) segX = 4;
	if ( segX > 16 ) segX = 16;
	if ( segY < 4 ) segY = 4;
	if ( segY > 16 ) segY = 16;
	nvX = segX + 1;
	nvY = segY + 1;
	PA_GrowSurfs();
	bs = &pa_surfs[pa_numSurfs++];
	surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ),
		h_low );
	memset( surf, 0, sizeof( *surf ) );
	surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
	surf->vitaVboSurfIdx = -1;
#endif
	surf->numVerts = nvX * nvY;
	surf->numIndexes = segX * segY * 6;
	surf->verts = (drawVert_t *)ri.Hunk_Alloc(
		sizeof( drawVert_t ) * nvX * nvY, h_low );
	surf->indexes = (int *)ri.Hunk_Alloc(
		sizeof( int ) * segX * segY * 6, h_low );
	for ( gy = 0; gy < nvY; gy++ ) {
		for ( gx = 0; gx < nvX; gx++, vi++ ) {
			drawVert_t *dv = &surf->verts[vi];
			float fu = (float)gx / segX;
			float fv = (float)gy / segY;
			qboolean thValid = qfalse;
			float th, z;
			memset( dv, 0, sizeof( *dv ) );
			dv->xyz[0] = g->projMin[0] + fu * extX;
			dv->xyz[1] = g->projMin[1] + fv * extY;
			th = PA_ShadowTerrainZ( dv->xyz[0],
				dv->xyz[1], &thValid );
			if ( g->mode == PA_SHADOW_TERRAIN ) {
				z = th + 2.4f;
				/* prop base on a floor/deck a little
				   above the terrain sample: don't
				   sink the decal under it */
				if ( g->baseZ > th + 10.0f &&
				     z < g->baseZ - 8.0f ) {
					z = g->baseZ - 8.0f;
				}
			} else if ( g->mode == PA_SHADOW_WATER ) {
				z = g->planeZ + 1.8f;
				if ( thValid && th > g->planeZ &&
				     th + 2.4f > z ) {
					z = th + 2.4f;
				}
			} else {
				z = g->planeZ + 1.6f;
				if ( thValid && th + 2.4f > z &&
				     th < g->baseZ + 40.0f ) {
					z = th + 2.4f;
				}
			}
			dv->xyz[2] = z;
			dv->normal[2] = 1.0f;
			dv->st[0] = g->uv[0] + fu * ( g->uv[2] - g->uv[0] );
			dv->st[1] = g->uv[1] + fv * ( g->uv[3] - g->uv[1] );
			dv->color[0] = dv->color[1] = dv->color[2] = 255;
			dv->color[3] = g->alpha;
			if ( vi == 0 ) {
				VectorCopy( dv->xyz, surf->bounds[0] );
				VectorCopy( dv->xyz, surf->bounds[1] );
			} else {
				int a;
				for ( a = 0; a < 3; a++ ) {
					if ( dv->xyz[a] <
					     surf->bounds[0][a] ) {
						surf->bounds[0][a] =
							dv->xyz[a];
					}
					if ( dv->xyz[a] >
					     surf->bounds[1][a] ) {
						surf->bounds[1][a] =
							dv->xyz[a];
					}
				}
			}
		}
	}
	for ( gy = 0; gy < segY; gy++ ) {
		for ( gx = 0; gx < segX; gx++ ) {
			int a = gy * nvX + gx;
			surf->indexes[ii++] = a;
			surf->indexes[ii++] = a + 1;
			surf->indexes[ii++] = a + nvX + 1;
			surf->indexes[ii++] = a;
			surf->indexes[ii++] = a + nvX + 1;
			surf->indexes[ii++] = a + nvX;
		}
	}
	bs->surf = surf;
	bs->shader = shader;
	VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
	VectorScale( bs->center, 0.5f, bs->center );
	bs->radius = 0.5f * Distance( surf->bounds[0],
		surf->bounds[1] );
	VectorCopy( bs->center, surf->localOrigin );
	surf->radius = bs->radius;
	pa_shadowCount++;
}

/* Groups are queued during instance bake and flushed after
   terrain+water, when the height grid and water level exist. */
static void PA_FlushDeferredShadows( void ) {
	int order[PA_MAX_SHADOW_GROUPS];
	int i, j, numOk = 0;
	struct {
		byte *pic;
		int x, y, rowH;
		shader_t *shader;
	} atlases[PA_MAX_SHADOW_ATLASES];
	int numAtlases = 0;
	if ( r_pa_shadows && !r_pa_shadows->integer ) {
		for ( i = 0; i < pa_numShadowGroups; i++ ) {
			ri.Free( pa_shadowGroups[i]->tris );
			ri.Free( pa_shadowGroups[i] );
		}
		pa_numShadowGroups = 0;
		pa_shadowTotalTris = 0;
		return;
	}
	for ( i = 0; i < pa_numShadowGroups; i++ ) {
		if ( PA_ShadowMakeMask( pa_shadowGroups[i] ) ) {
			order[numOk++] = i;
		}
	}
	/* shelf-pack tallest masks first */
	for ( i = 1; i < numOk; i++ ) {
		int key = order[i];
		for ( j = i - 1; j >= 0 &&
		     pa_shadowGroups[order[j]]->maskH <
		     pa_shadowGroups[key]->maskH; j-- ) {
			order[j + 1] = order[j];
		}
		order[j + 1] = key;
	}
	memset( atlases, 0, sizeof( atlases ) );
	for ( i = 0; i < numOk; i++ ) {
		paShadowGroup_t *g = pa_shadowGroups[order[i]];
		int needW = g->maskW + 8, needH = g->maskH + 8;
		int a, x, y;
		for ( a = 0; a < numAtlases; a++ ) {
			if ( atlases[a].x + needW <= PA_SHADOW_ATLAS &&
			     atlases[a].y + needH <= PA_SHADOW_ATLAS ) {
				break;
			}
			if ( atlases[a].y + atlases[a].rowH + needH <=
			     PA_SHADOW_ATLAS &&
			     needW <= PA_SHADOW_ATLAS ) {
				atlases[a].y += atlases[a].rowH;
				atlases[a].x = 0;
				atlases[a].rowH = 0;
				break;
			}
		}
		if ( a >= numAtlases ) {
			if ( numAtlases >= PA_MAX_SHADOW_ATLASES ) {
				pa_shadowDropped++;
				continue;
			}
			a = numAtlases++;
			atlases[a].pic = (byte *)ri.Malloc(
				PA_SHADOW_ATLAS * PA_SHADOW_ATLAS * 4 );
			memset( atlases[a].pic, 0,
				PA_SHADOW_ATLAS * PA_SHADOW_ATLAS * 4 );
			atlases[a].x = atlases[a].y = atlases[a].rowH = 0;
		}
		x = atlases[a].x + 4;
		y = atlases[a].y + 4;
		for ( j = 0; j < g->maskH; j++ ) {
			int px;
			for ( px = 0; px < g->maskW; px++ ) {
				byte *dst = &atlases[a].pic[
					( ( y + j ) * PA_SHADOW_ATLAS +
					x + px ) * 4];
				dst[0] = 10; dst[1] = 10; dst[2] = 13;
				dst[3] = g->mask[j * g->maskW + px];
			}
		}
		g->atlas = a;
		g->uv[0] = (float)x / PA_SHADOW_ATLAS;
		g->uv[1] = (float)y / PA_SHADOW_ATLAS;
		g->uv[2] = (float)( x + g->maskW ) / PA_SHADOW_ATLAS;
		g->uv[3] = (float)( y + g->maskH ) / PA_SHADOW_ATLAS;
		atlases[a].x += needW;
		if ( needH > atlases[a].rowH ) {
			atlases[a].rowH = needH;
		}
	}
	for ( i = 0; i < numAtlases; i++ ) {
		char name[MAX_QPATH];
		image_t *img;
		if ( r_pa_shadows && r_pa_shadows->integer >= 2 ) {
			/* developer: dump atlas alpha as PPM */
			FILE *f = fopen( "/tmp/pa_shadow_atlas.ppm",
				"wb" );
			if ( f ) {
				int px;
				fprintf( f, "P6\n%i %i\n255\n",
					PA_SHADOW_ATLAS,
					PA_SHADOW_ATLAS );
				for ( px = 0; px < PA_SHADOW_ATLAS *
				     PA_SHADOW_ATLAS; px++ ) {
					byte a = atlases[i].pic[px * 4 + 3];
					fputc( a, f );
					fputc( a, f );
					fputc( a, f );
				}
				fclose( f );
			}
		}
		Com_sprintf( name, sizeof( name ),
			"*pa_shadow_atlas_%i", pa_shadowAtlasSeq );
		img = R_CreateImageOld( name, atlases[i].pic,
			PA_SHADOW_ATLAS, PA_SHADOW_ATLAS,
			1, 1, 0, qtrue, qtrue, 0, GL_CLAMP, GL_CLAMP );
		Com_sprintf( name, sizeof( name ),
			"<pa_shadow_%i>", pa_shadowAtlasSeq );
		pa_shadowAtlasSeq++;
		atlases[i].shader = R_PA_CreateLayerShader( name,
			img, 8 );
		ri.Free( atlases[i].pic );
	}
	for ( i = 0; i < numOk; i++ ) {
		paShadowGroup_t *g = pa_shadowGroups[order[i]];
		if ( g->atlas >= 0 ) {
			PA_ShadowDecalSurf( g,
				atlases[g->atlas].shader );
		}
	}
	for ( i = 0; i < pa_numShadowGroups; i++ ) {
		if ( pa_shadowGroups[i]->mask ) {
			ri.Free( pa_shadowGroups[i]->mask );
		}
		ri.Free( pa_shadowGroups[i]->tris );
		ri.Free( pa_shadowGroups[i] );
	}
	pa_numShadowGroups = 0;
	pa_shadowTotalTris = 0;
	if ( pa_shadowDropped ) {
		ri.Printf( PRINT_ALL,
			"PA_Shadow: %i shadow groups dropped (caps)\n",
			pa_shadowDropped );
		pa_shadowDropped = 0;
	}
}



/* Row-vector transform: p' = p * M, translation in m[12..14].
   Matches .wld MATRIX4 layout (basis rows, translation last row). */
static void PA_TransformPoint( const float m[16], const float *in, float *out ) {
	out[0] = in[0] * m[0] + in[1] * m[4] + in[2] * m[8]  + m[12];
	out[1] = in[0] * m[1] + in[1] * m[5] + in[2] * m[9]  + m[13];
	out[2] = in[0] * m[2] + in[1] * m[6] + in[2] * m[10] + m[14];
}

static void PA_TransformNormal( const float m[16], const float *in, float *out ) {
	float len;
	out[0] = in[0] * m[0] + in[1] * m[4] + in[2] * m[8];
	out[1] = in[0] * m[1] + in[1] * m[5] + in[2] * m[9];
	out[2] = in[0] * m[2] + in[1] * m[6] + in[2] * m[10];
	len = sqrtf( out[0] * out[0] + out[1] * out[1] + out[2] * out[2] );
	if ( len > 0.0001f ) {
		out[0] /= len; out[1] /= len; out[2] /= len;
	} else {
		out[0] = 0; out[1] = 0; out[2] = 1;
	}
}

/* Compose row-vector matrix for prefab/non-oriented instances from
   quat (x,y,z,w) + scale + origin.  Oriented groups carry MATRIX4. */
static void PA_InstanceMatrix( const paWldInstance_t *inst, float m[16] ) {
	int i;
	if ( !strcmp( inst->className, "OrientedClientEntityGroup" ) ) {
		memcpy( m, inst->matrix, sizeof( float ) * 16 );
		return;
	}
	{
		float x = inst->quat[0], y = inst->quat[1];
		float z = inst->quat[2], w = inst->quat[3];
		float s = inst->scale != 0.0f ? inst->scale : 1.0f;
		/* column-vector rotation R, stored transposed for row-vector use */
		float r[9];
		r[0] = 1 - 2 * ( y * y + z * z ); r[1] = 2 * ( x * y - z * w );     r[2] = 2 * ( x * z + y * w );
		r[3] = 2 * ( x * y + z * w );     r[4] = 1 - 2 * ( x * x + z * z ); r[5] = 2 * ( y * z - x * w );
		r[6] = 2 * ( x * z - y * w );     r[7] = 2 * ( y * z + x * w );     r[8] = 1 - 2 * ( x * x + y * y );
		for ( i = 0; i < 16; i++ ) {
			m[i] = 0.0f;
		}
		/* m[row][col] = R[col][row] * scale */
		m[0] = r[0] * s; m[1] = r[3] * s; m[2]  = r[6] * s;
		m[4] = r[1] * s; m[5] = r[4] * s; m[6]  = r[7] * s;
		m[8] = r[2] * s; m[9] = r[5] * s; m[10] = r[8] * s;
		m[12] = inst->origin[0];
		m[13] = inst->origin[1];
		m[14] = inst->origin[2];
		m[15] = 1.0f;
	}
}

static qboolean PA_MeshFiltered( const char *name, int *isCol, int *isLod ) {
	const char *p;
	*isCol = 0;
	*isLod = 0;
	if ( !name || !name[0] ) {
		return qfalse;
	}
	if ( !Q_stricmpn( name, "COL_", 4 ) || strstr( name, "_COL" ) ||
	     strstr( name, "collision" ) || strstr( name, "Collision" ) ) {
		*isCol = 1;
		return qtrue;
	}
	/* LODn with n>=1: keep highest detail (no suffix / LOD0) only.
	   ExtendedData LOD bindings are not parsed yet; name heuristic. */
	for ( p = name; *p; p++ ) {
		/* LODn and LOD_n (billboard impostor cards are LOD_1/2) */
		if ( ( p[0] == 'L' || p[0] == 'l' ) &&
		     ( p[1] == 'O' || p[1] == 'o' ) &&
		     ( p[2] == 'D' || p[2] == 'd' ) &&
		     ( ( p[3] >= '1' && p[3] <= '9' ) ||
		       ( p[3] == '_' && p[4] >= '1' && p[4] <= '9' ) ) ) {
			*isLod = 1;
			return qtrue;
		}
	}
	return qfalse;
}

/* Destroyed-state meshes (destroyed_LOD_0_*) ship in the same
   .gr2 as the intact Model_LOD_0_* set; retail swaps them in on
   destruction (Morpheus/script state we do not run), so baking
   both z-fights intact + wreck.  Skip destroyed_* only when an
   intact Model_* sibling exists in the same model: a
   destroyed-only model is an authored wreck and stays. */
static qboolean PA_MeshDestroyedState( const paGr2Model_t *model,
		const paGr2Mesh_t *mesh ) {
	int i;
	if ( Q_stricmpn( mesh->name, "destroyed_", 10 ) ) {
		return qfalse;
	}
	for ( i = 0; i < model->numMeshes; i++ ) {
		if ( !Q_stricmpn( model->meshes[i].name, "Model_", 6 ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

/* Co-located destroyed prefab: Airfield places fuel_truck_des
   at the exact spot of an intact fuel_truck (the swap-in wreck)
   as well as sole _des trucks that are authored wrecks.  Skip
   a *_des instance only when the intact same-stem model is
   placed at (nearly) the same spot. */
static qboolean PA_DestroyedPrefabColocated(
		const paWldInstance_t *instances, int num, int idx ) {
	const paWldInstance_t *inst = &instances[idx];
	char intact[PA_WLD_MAX_MODEL];
	int len = (int)strlen( inst->model ), j;
	float cx, cy, cz;
	if ( len < 9 || Q_stricmp( inst->model + len - 8, "_des.gr2" ) ) {
		return qfalse;
	}
	Com_sprintf( intact, sizeof( intact ), "%.*s.gr2",
		len - 8, inst->model );
	cx = 0.5f * ( inst->worldMin[0] + inst->worldMax[0] );
	cy = 0.5f * ( inst->worldMin[1] + inst->worldMax[1] );
	cz = 0.5f * ( inst->worldMin[2] + inst->worldMax[2] );
	if ( !inst->worldMin[0] && !inst->worldMax[0] ) {
		cx = inst->origin[0]; cy = inst->origin[1];
		cz = inst->origin[2];
	}
	for ( j = 0; j < num; j++ ) {
		const paWldInstance_t *o = &instances[j];
		float ox, oy, oz;
		if ( j == idx || Q_stricmp( o->model, intact ) ) {
			continue;
		}
		ox = 0.5f * ( o->worldMin[0] + o->worldMax[0] );
		oy = 0.5f * ( o->worldMin[1] + o->worldMax[1] );
		oz = 0.5f * ( o->worldMin[2] + o->worldMax[2] );
		if ( !o->worldMin[0] && !o->worldMax[0] ) {
			ox = o->origin[0]; oy = o->origin[1];
			oz = o->origin[2];
		}
		if ( fabsf( ox - cx ) < 128.0f &&
		     fabsf( oy - cy ) < 128.0f &&
		     fabsf( oz - cz ) < 128.0f ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void PA_ModelTint( const char *model, byte color[4] ) {
	unsigned int hash = 2166136261u;
	const char *p;
	for ( p = model; *p; p++ ) {
		hash ^= (unsigned char)*p;
		hash *= 16777619u;
	}
	color[0] = (byte)( 150 + ( hash & 0x3f ) );
	color[1] = (byte)( 150 + ( ( hash >> 8 ) & 0x3f ) );
	color[2] = (byte)( 150 + ( ( hash >> 16 ) & 0x3f ) );
	color[3] = 255;
}

/* Bake one mesh of one instance, chunked under tess limits. */
static int PA_BakeMesh( const paWldInstance_t *inst, const paGr2Mesh_t *mesh,
						const float m[16], const byte color[4],
						shader_t *meshShader,
						vec3_t instMin, vec3_t instMax,
						int triFirst, int triCount,
						qboolean shadowCandidate ) {
	int *remap;
	int numChunks = 0;
	int tri, i;
	int chunkVerts = 0, chunkIndexes = 0;
	vec3_t meshMin = { 1e30f, 1e30f, 1e30f };
	vec3_t meshMax = { -1e30f, -1e30f, -1e30f };
	drawVert_t *verts = NULL;
	int *indexes = NULL;

	if ( mesh->numVerts <= 0 || mesh->numIndices < 3 ) {
		return 0;
	}
	remap = (int *)ri.Malloc( sizeof( int ) * mesh->numVerts );

	/* chunk buffers allocated at tess caps, copied to hunk on flush */
	verts = (drawVert_t *)ri.Malloc( sizeof( drawVert_t ) * SHADER_MAX_VERTEXES );
	indexes = (int *)ri.Malloc( sizeof( int ) * SHADER_MAX_INDEXES );

	for ( i = 0; i < mesh->numVerts; i++ ) {
		remap[i] = -1;
	}

	{
		int triEnd = mesh->numIndices;
		if ( triCount >= 0 ) {
			triEnd = ( triFirst + triCount ) * 3;
			if ( triEnd > mesh->numIndices )
				triEnd = mesh->numIndices;
		}
		for ( tri = triFirst * 3; tri + 2 < triEnd; tri += 3 ) {
		unsigned int idx[3];
		int need = 0;
		idx[0] = mesh->indices[tri];
		idx[1] = mesh->indices[tri + 1];
		idx[2] = mesh->indices[tri + 2];
		if ( idx[0] >= (unsigned int)mesh->numVerts ||
		     idx[1] >= (unsigned int)mesh->numVerts ||
		     idx[2] >= (unsigned int)mesh->numVerts ) {
			continue;
		}
		for ( i = 0; i < 3; i++ ) {
			if ( remap[idx[i]] < 0 ) {
				need++;
			}
		}
		/* RB_CheckOverflow errors at >= MAX, so stay strictly below */
		if ( chunkVerts + need >= SHADER_MAX_VERTEXES ||
		     chunkIndexes + 3 >= SHADER_MAX_INDEXES ) {
			/* flush chunk */
			srfTriangles_t *surf;
			paBakedSurf_t *bs;
			int v;
			PA_GrowSurfs();
			bs = &pa_surfs[pa_numSurfs++];
			surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
			memset( surf, 0, sizeof( *surf ) );
			surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
			surf->vitaVboSurfIdx = -1;
#endif
			surf->numVerts = chunkVerts;
			surf->numIndexes = chunkIndexes;
			surf->verts = (drawVert_t *)ri.Hunk_Alloc(
				sizeof( drawVert_t ) * chunkVerts, h_low );
			surf->indexes = (int *)ri.Hunk_Alloc(
				sizeof( int ) * chunkIndexes, h_low );
			memcpy( surf->verts, verts, sizeof( drawVert_t ) * chunkVerts );
			memcpy( surf->indexes, indexes, sizeof( int ) * chunkIndexes );
			bs->surf = surf;
			bs->shader = meshShader;
			/* bounds filled by caller per instance below via instMin/Max
			   accumulated so far; final pass fixes centre/radius */
			for ( v = 0; v < chunkVerts; v++ ) {
				int a;
				for ( a = 0; a < 3; a++ ) {
					if ( surf->verts[v].xyz[a] < surf->bounds[0][a] || v == 0 ) {
						surf->bounds[0][a] = surf->verts[v].xyz[a];
					}
					if ( surf->verts[v].xyz[a] > surf->bounds[1][a] || v == 0 ) {
						surf->bounds[1][a] = surf->verts[v].xyz[a];
					}
				}
			}
			VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
			VectorScale( bs->center, 0.5f, bs->center );
			bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
			VectorCopy( bs->center, surf->localOrigin );
			surf->radius = bs->radius;
			numChunks++;
			chunkVerts = 0;
			chunkIndexes = 0;
			for ( i = 0; i < mesh->numVerts; i++ ) {
				remap[i] = -1;
			}
			need = 0;
			for ( i = 0; i < 3; i++ ) {
				if ( remap[idx[i]] < 0 ) {
					need++;
				}
			}
		}
		for ( i = 0; i < 3; i++ ) {
			unsigned int vi = idx[i];
			if ( remap[vi] < 0 ) {
				drawVert_t *dv = &verts[chunkVerts];
				float nrm[3] = { 0, 0, 1 };
				memset( dv, 0, sizeof( *dv ) );
				PA_TransformPoint( m, &mesh->positions[vi * 3], dv->xyz );
				if ( mesh->normals ) {
					PA_TransformNormal( m, &mesh->normals[vi * 3], nrm );
				}
				VectorCopy( nrm, dv->normal );
				if ( mesh->uvs ) {
					dv->st[0] = mesh->uvs[vi * 2];
					dv->st[1] = mesh->uvs[vi * 2 + 1];
				}
				if ( mesh->uv1s ) {
					dv->lightmap[0] = mesh->uv1s[vi * 2];
					dv->lightmap[1] = mesh->uv1s[vi * 2 + 1];
				} else if ( mesh->uvs ) {
					dv->lightmap[0] = dv->st[0];
					dv->lightmap[1] = dv->st[1];
				}
				{
					/* Object lighting (2026-12-14): plain
					   ambient+sun left non-lightmapped props
					   (jeep/DUKW bumpmap, dock/sandbags
					   default_lit) flat -- shaded sides got
					   ambient 0.294 only, ~half retail
					   luminance (jeep median 40 vs ref 76,
					   barrel 33 vs 61; sand matched).
					   Retail bump/metallic templates carry
					   normal-mapped diffuse + specular +
					   shadowmaps we discard, and its HDR
					   postfx lifts shadows.  GL1 same-or-
					   better: hemisphere ambient (sky above,
					   warm sand bounce below, from authored
					   ambient) + wrap diffuse softening the
					   terminator; specular sheen is a
					   fresnel env stage in the shader
					   (R_PA_CreateMaterialShader).  Template
					   notes: default_2x is authored 2x
					   bright, default_uniform_lit is
					   normal-independent, default_prelit is
					   baked into the diffuse.  Lightmapped
					   meshes keep near-neutral (lightmap
					   carries sun+ambient) with a small
					   lift for the same shadow lift. */
					float lit[3];
					int ch;
					if ( !Q_stricmp( mesh->metamaterial,
							"default_uniform_lit" ) ) {
						/* normal-independent: flat
						   hemisphere midpoint + fixed
						   wrap, as before */
						float flatNrm[3] = { 0, 0, 0 };
						PA_ObjectLight( flatNrm, 1.93f,
							1.0f, lit );
					} else {
						PA_ObjectLight( nrm, 1.0f, 1.0f,
							lit );
					}
					if ( !Q_stricmp( mesh->metamaterial,
							"default_2x" ) ) {
						for ( ch = 0; ch < 3; ch++ )
							lit[ch] *= 1.6f;
					} else if ( !Q_stricmp( mesh->metamaterial,
							"default_prelit" ) ) {
						for ( ch = 0; ch < 3; ch++ )
							lit[ch] = 1.0f;
					}
					if ( pa_fullbright ) {
						/* skybox ungraded: warm grade turned
						   blue-grey horizon mauve in LDR */
						dv->color[0] = dv->color[1] =
							dv->color[2] = 255;
					} else if ( meshShader != pa_flatShader &&
						   ( mesh->lightmapTex[0] ||
						     pa_lmOverrideTex ) ) {
						/* lightmap stage is 2x now;
						   vertex stays neutral */
						for ( ch = 0; ch < 3; ch++ )
							dv->color[ch] = PA_Graded( 1.0f, ch );
					} else if ( meshShader != pa_flatShader ) {
						for ( ch = 0; ch < 3; ch++ )
							dv->color[ch] = PA_Graded( lit[ch], ch );
					} else {
						for ( ch = 0; ch < 3; ch++ )
							dv->color[ch] = PA_Graded(
								color[ch] / 255.0f * lit[ch], ch );
					}
					dv->color[3] = color[3];
				}
				remap[vi] = chunkVerts++;
				{
					int a;
					for ( a = 0; a < 3; a++ ) {
						if ( dv->xyz[a] < instMin[a] ) instMin[a] = dv->xyz[a];
						if ( dv->xyz[a] > instMax[a] ) instMax[a] = dv->xyz[a];
						if ( dv->xyz[a] < meshMin[a] ) meshMin[a] = dv->xyz[a];
						if ( dv->xyz[a] > meshMax[a] ) meshMax[a] = dv->xyz[a];
						if ( !pa_haveBounds || dv->xyz[a] < pa_bakedMin[a] ) {
							pa_bakedMin[a] = dv->xyz[a];
						}
						if ( !pa_haveBounds || dv->xyz[a] > pa_bakedMax[a] ) {
							pa_bakedMax[a] = dv->xyz[a];
						}
					}
					pa_haveBounds = qtrue;
				}
			}
			indexes[chunkIndexes++] = remap[vi];
		}
	}
	}
	if ( chunkIndexes >= 3 ) {
		/* final partial chunk: same flush via recursion-free copy */
		srfTriangles_t *surf;
		paBakedSurf_t *bs;
		int v;
		PA_GrowSurfs();
		bs = &pa_surfs[pa_numSurfs++];
		surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
		memset( surf, 0, sizeof( *surf ) );
		surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
		surf->vitaVboSurfIdx = -1;
#endif
		surf->numVerts = chunkVerts;
		surf->numIndexes = chunkIndexes;
		surf->verts = (drawVert_t *)ri.Hunk_Alloc(
			sizeof( drawVert_t ) * chunkVerts, h_low );
		surf->indexes = (int *)ri.Hunk_Alloc(
			sizeof( int ) * chunkIndexes, h_low );
		memcpy( surf->verts, verts, sizeof( drawVert_t ) * chunkVerts );
		memcpy( surf->indexes, indexes, sizeof( int ) * chunkIndexes );
		bs->surf = surf;
		bs->shader = meshShader;
		for ( v = 0; v < chunkVerts; v++ ) {
			int a;
			for ( a = 0; a < 3; a++ ) {
				if ( v == 0 || surf->verts[v].xyz[a] < surf->bounds[0][a] ) {
					surf->bounds[0][a] = surf->verts[v].xyz[a];
				}
				if ( v == 0 || surf->verts[v].xyz[a] > surf->bounds[1][a] ) {
					surf->bounds[1][a] = surf->verts[v].xyz[a];
				}
			}
		}
		VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
		VectorScale( bs->center, 0.5f, bs->center );
		bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
		VectorCopy( bs->center, surf->localOrigin );
		surf->radius = bs->radius;
		numChunks++;
	}
	ri.Free( remap );
	ri.Free( verts );
	ri.Free( indexes );
	if ( shadowCandidate && inst && meshMax[0] > meshMin[0] ) {
		PA_ShadowCandidate( inst, mesh, m, meshMin, meshMax );
	}
	return numChunks;
}

/* Terrain ground plane.  The .ter itself is patch geometry
   (header: 127, mins -8192 -8192 0, scale 8 8 8, grid 512x512,
   then a 512x512 byte grid, 5 texture refs, then patch
   vertex/index records) -- full patch decode deferred.  The
   baked whole-terrain colour map terrain/<map>.dds (2048 DXT5)
   over the .wld terrain extents (+-8192) at scene base height
   replaces the debug quad when present. */
static void PA_BakeGroundQuad( void ) {
	srfTriangles_t *surf;
	paBakedSurf_t *bs;
	float ext = 8192.0f, z;
	int i;
	image_t *img = NULL;
	shader_t *shader = pa_flatShader;
	const char *terName = PA_Wld_TerrainFileName();
	static const float corner[4][2] = {
		{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
	};
	static const int quadIdx[6] = { 0, 1, 2, 0, 2, 3 };
	if ( !pa_haveBounds ) {
		return;
	}
	/* scene base: tent/vegetation roots sit ~448-468; bakedMin is
	   dragged down by dock/surf/ocean instances, so use a fixed
	   offset below the median root height instead */
	z = 446.0f;
	if ( terName && terName[0] ) {
		/* terrain/<map>.dds is the height/shadow map, not colour;
		   colour is the .ter texture list tiled (sand first) */
		img = R_FindImageFileOld(
			"textures/terrain/shell/m0_sand_flat01.dds",
			qtrue, r_picmip->integer, qfalse, GL_REPEAT, GL_REPEAT );
		if ( img ) {
			shader = R_PA_CreateMaterialShader( "<pa_terrain>",
				img, NULL, NULL, qfalse, qfalse, qfalse, 3, 0.0f,
				0.0f, 0.0f, 0.0f, qfalse );
		}
	}
	PA_GrowSurfs();
	bs = &pa_surfs[pa_numSurfs++];
	surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
	memset( surf, 0, sizeof( *surf ) );
	surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
	surf->vitaVboSurfIdx = -1;
#endif
	surf->numVerts = 4;
	surf->numIndexes = 6;
	surf->verts = (drawVert_t *)ri.Hunk_Alloc( sizeof( drawVert_t ) * 4, h_low );
	surf->indexes = (int *)ri.Hunk_Alloc( sizeof( int ) * 6, h_low );
	for ( i = 0; i < 4; i++ ) {
		drawVert_t *dv = &surf->verts[i];
		memset( dv, 0, sizeof( *dv ) );
		dv->xyz[0] = corner[i][0] * ext;
		dv->xyz[1] = corner[i][1] * ext;
		dv->xyz[2] = z;
		dv->normal[2] = 1.0f;
		dv->st[0] = ( corner[i][0] * 0.5f + 0.5f ) * 16.0f;
		dv->st[1] = ( corner[i][1] * 0.5f + 0.5f ) * 16.0f;
		dv->color[0] = PA_Graded( 205 / 255.0f, 0 );
		dv->color[1] = PA_Graded( 205 / 255.0f, 1 );
		dv->color[2] = PA_Graded( 205 / 255.0f, 2 );
		dv->color[3] = 255;
		if ( !img ) {
			dv->color[0] = 70; dv->color[1] = 95; dv->color[2] = 60;
		}
	}
	memcpy( surf->indexes, quadIdx, sizeof( quadIdx ) );
	surf->bounds[0][0] = -ext; surf->bounds[0][1] = -ext;
	surf->bounds[0][2] = z;
	surf->bounds[1][0] = ext; surf->bounds[1][1] = ext;
	surf->bounds[1][2] = z;
	bs->surf = surf;
	bs->shader = shader;
	bs->center[0] = 0; bs->center[1] = 0; bs->center[2] = z;
	bs->radius = ext * 1.5f;
	VectorCopy( bs->center, surf->localOrigin );
	surf->radius = bs->radius;
	ri.Printf( PRINT_ALL, "PA_World: terrain plane z=%.1f ext=%.0f "
		"texture=%s\n", z, ext, img ? "sand tile" : "debug flat" );
}


/* ---- Pacific .ter patch terrain (TER_FORMAT.md) ----
   Header 36B, byte grid, texture list, then quadtree records
   interleaved with leaf meshes.  Leaf mesh found by counts
   triple (<=1536 indices, 289 verts, 2*indices bytes; clipped
   patches ship fewer indices -- dropping them was the visible
   terrain holes, 30 of 85 patches on Bataan); layer
   texture indices 16B before counts; vertex 36B: pos[3] local
   0..2048, uv[2]=pos/10, uv2[2]=pos/2048, color u32,
   blend u8[4] (layer1, layer2, 0, small).  World =
   mins + local*scale (tent z 58*8=464 matches placement). */
static unsigned int PA_Rd32( const byte *d, int off ) {
	return (unsigned int)d[off] | ( (unsigned int)d[off+1] << 8 ) |
		( (unsigned int)d[off+2] << 16 ) | ( (unsigned int)d[off+3] << 24 );
}
static float PA_RdF( const byte *d, int off ) {
	unsigned int u = PA_Rd32( d, off ); float f;
	memcpy( &f, &u, 4 ); return f;
}

static image_t *pa_insetImg[3];
static shader_t *pa_hillShader; /* terrain/<map>.dds hillshade */
static int pa_hillPatches;
static shader_t *pa_insetShader[3];
static float pa_insetExt[3][4];
static char pa_insetRef[3][MAX_QPATH];

/* Which inset multiplies this patch: highest-numbered inset
   whose extents contain the patch centre (i1 base, i2/i3 detail
   insets), else i1.  An inset with zero/degenerate extents
   (Bataan i3) is never selected.  -1 = no usable inset. */
static int PA_PickInset( float cx, float cy ) {
	int k, pick = -1;
	for ( k = 0; k < 3; k++ ) {
		if ( !pa_insetShader[k] ||
		     pa_insetExt[k][2] <= pa_insetExt[k][0] ||
		     pa_insetExt[k][3] <= pa_insetExt[k][1] ) {
			continue;
		}
		if ( k == 0 ) {
			pick = 0;
		} else if ( cx >= pa_insetExt[k][0] &&
			    cx <= pa_insetExt[k][2] &&
			    cy >= pa_insetExt[k][1] &&
			    cy <= pa_insetExt[k][3] ) {
			pick = k;
		}
	}
	return pick;
}
static int pa_insetPatches;
static int pa_patchInsetK;
static qboolean pa_patchHasInset;

static qboolean PA_BakeTerrain( void ) {
	const char *terName = PA_Wld_TerrainFileName();
	char path[MAX_QPATH];
	byte *d = NULL;
	int len, off, gridX, gridY, ntex, i, patches = 0, surfs0 = pa_numSurfs;
	float mins[3], scale[3];
	image_t *texImg[16];
	float texTile[16];
	shader_t *texOpaque[16], *texBlend[16];
	if ( !terName || !terName[0] ) return qfalse;
	Com_sprintf( path, sizeof( path ), "terrain/%s", terName );
	len = ri.FS_ReadFile( path, (void **)&d );
	if ( len < 36 || !d ) {
		ri.Printf( PRINT_ALL, "PA_World: no terrain %s\n", path );
		return qfalse;
	}
	if ( (int)PA_Rd32( d, 0 ) != 127 ) {
		ri.Printf( PRINT_ALL, "PA_World: terrain %s bad version %i\n",
			path, (int)PA_Rd32( d, 0 ) );
		ri.FS_FreeFile( d ); return qfalse;
	}
	for ( i = 0; i < 3; i++ ) {
		mins[i] = PA_RdF( d, 4 + i * 4 );
		scale[i] = PA_RdF( d, 16 + i * 4 );
	}
	gridX = (int)PA_Rd32( d, 28 ); gridY = (int)PA_Rd32( d, 32 );
	off = 36 + gridX * gridY;
	if ( gridX <= 0 || gridY <= 0 || off + 4 > len ) {
		ri.FS_FreeFile( d ); return qfalse;
	}
	ntex = (int)PA_Rd32( d, off ); off += 4;
	if ( ntex < 1 || ntex > 16 ) { ri.FS_FreeFile( d ); return qfalse; }
	for ( i = 0; i < ntex; i++ ) {
		int nl; char name[MAX_QPATH], ref[MAX_QPATH]; int j;
		if ( off + 4 > len ) { ri.FS_FreeFile( d ); return qfalse; }
		nl = (int)PA_Rd32( d, off ); off += 4;
		if ( nl < 1 || nl >= MAX_QPATH || off + nl + 7 > len ) {
			ri.FS_FreeFile( d ); return qfalse;
		}
		memcpy( name, d + off, nl ); name[nl] = '\0'; off += nl + 3;
		/* nameLen includes one trailing type byte after the name
		   (shell_start ships 0 there, MP maps ship 3/12/13...):
		   strip trailing non-printables or every MP terrain
		   texture misses and the ground renders white. */
		while ( nl > 0 && ( name[nl-1] < 32 || name[nl-1] > 126 ) ) {
			name[--nl] = '\0';
		}
		texTile[i] = PA_RdF( d, off ); off += 4;
		for ( j = 0; name[j]; j++ ) if ( name[j] == '\\' ) name[j] = '/';
		Com_sprintf( ref, sizeof( ref ), "textures/terrain/%s", name );
		texImg[i] = PA_FindTex( ref );
		{
			char sname[64];
			Com_sprintf( sname, sizeof( sname ), "<pa_ter_%i>", i );
			texOpaque[i] = R_PA_CreateLayerShader( sname, texImg[i], 0 );
			Com_sprintf( sname, sizeof( sname ), "<pa_terb_%i>", i );
			texBlend[i] = R_PA_CreateLayerShader( sname, texImg[i], 1 );
		}
		ri.Printf( PRINT_ALL, "PA_Terrain: tex[%i] %s tile=%.1f %s\n",
			i, ref, texTile[i], texImg[i] ? "ok" : "MISSING" );
	}
	/* Terrain lightmap insets (worldspawn terrain_lightmap_1/2,
	   extents in .wld GlobalWorldInfo): i1 whole terrain, i2
	   high-res camp inset.  Multiply pass at equal depth; when
	   present it carries sun+ambient+shadow, so base vertex
	   colour goes neutral (grade only) to avoid double-darkening
	   with the .ter shadow tint. */
	{
		char base[MAX_QPATH], ref[MAX_QPATH];
		const paWldGlobalLight_t *gl = PA_Wld_GlobalLight();
		int k;
		Q_strncpyz( base, terName, sizeof( base ) );
		{ char *dot = strrchr( base, '.' ); if ( dot ) *dot = '\0'; }
		for ( k = 0; k < 3; k++ ) {
			char sname[64];
			/* worldspawn names the insets (shell_tara_i1,
			   shell_guad_i2 -- not derivable from the
			   terrain file name); .tga in BSP, .dds on disk */
			ref[0] = '\0';
			{
				const char *es = ri.CM_EntityString();
				char key[32];
				Com_sprintf( key, sizeof( key ),
					"\"terrain_lightmap_%i\"", k + 1 );
				if ( es ) {
					const char *hit = strstr( es, key );
					if ( hit ) {
						hit = strchr( hit + strlen( key ), '"' );
						if ( hit ) {
							const char *end =
								strchr( hit + 1, '"' );
							if ( end && end - hit > 1 &&
							     end - hit < MAX_QPATH - 8 ) {
								char val[MAX_QPATH];
								char *dot;
								memcpy( val, hit + 1,
									end - hit - 1 );
								val[end - hit - 1] = '\0';
								/* MP worldspawn ships
								   backslash paths
								   (terrain\<map>_i1):
								   without this the
								   '/' test below
								   prepends terrain/
								   again and the inset
								   misses (Corregidor/
								   Bougainville/Bataan) */
								{
									int bi;
									for ( bi = 0; val[bi]; bi++ ) {
										if ( val[bi] == '\\' ) {
											val[bi] = '/';
										}
									}
								}
								dot = strrchr( val, '.' );
								if ( dot ) *dot = '\0';
								if ( strchr( val, '/' ) ) {
									Com_sprintf( ref,
										sizeof( ref ),
										"%s.dds", val );
								} else {
									Com_sprintf( ref,
										sizeof( ref ),
										"terrain/%s.dds", val );
								}
							}
						}
					}
				}
			}
			if ( !ref[0] ) {
				Com_sprintf( ref, sizeof( ref ),
					"terrain/%s_i%i.dds", base, k + 1 );
			}
			Q_strncpyz( pa_insetRef[k], ref,
				sizeof( pa_insetRef[k] ) );
			pa_insetImg[k] = PA_FindLightmap( ref );
			Com_sprintf( sname, sizeof( sname ), "<pa_ter_inset%i>", k + 1 );
			pa_insetShader[k] = pa_insetImg[k] ?
				R_PA_CreateLayerShader( sname, pa_insetImg[k], 4 ) : NULL;
			pa_insetExt[k][0] = gl->insetExtents[k][0];
			pa_insetExt[k][1] = gl->insetExtents[k][1];
			pa_insetExt[k][2] = gl->insetExtents[k][2];
			pa_insetExt[k][3] = gl->insetExtents[k][3];
			ri.Printf( PRINT_ALL, "PA_Terrain: inset%i %s %s %ix%i "
				"extents (%.0f %.0f)-(%.0f %.0f)\n", k + 1, ref,
				pa_insetImg[k] ? "ok" : "MISSING",
				pa_insetImg[k] ? pa_insetImg[k]->width : 0,
				pa_insetImg[k] ? pa_insetImg[k]->height : 0,
				pa_insetExt[k][0], pa_insetExt[k][1],
				pa_insetExt[k][2], pa_insetExt[k][3] );
		}
	}
	/* Terrain height/shadow texture terrain/<map>.dds (2048
	   DXT5 shell_start): hillshade, flat ground exactly
	   104/255, shaded slopes ~79, lit ~120 (measured).  Retail
	   terrain shaders sample it as the light stage (2x shadow
	   variants); GL1: decode, normalize by median so flat = 1.0
	   (camp unchanged), multiply pass over patches.  Insets
	   carry object shadows; this carries terrain self-shadow.
	   Gate: on MP maps terrain/<map>.dds IS terrain_lightmap_1
	   (Bataan: 512px, median 0, 62% near-black) -- multiplying
	   it again over the inset pass made the black peaks.  Only
	   a true shell-style hillshade (>=2048, median >= 50, not
	   the same file as a loaded inset) gets the extra pass. */
	pa_hillShader = NULL;
	pa_hillPatches = 0;
	if ( !r_pa_shadows || r_pa_shadows->integer ) {
		char base[MAX_QPATH], ref[MAX_QPATH];
		byte *pic = NULL;
		int w = 0, h = 0;
		Q_strncpyz( base, terName, sizeof( base ) );
		{ char *dot = strrchr( base, '.' ); if ( dot ) *dot = '\0'; }
		/* macro/hillshade is named for the map, not the
		   terrain file (guadalcanal reuses Shell_Tarawa.ter
		   but has its own shell_guadalcanal.dds) */
		Com_sprintf( ref, sizeof( ref ), "terrain/%s.dds",
			pa_guyMap );
		if ( !( R_LoadRawImage( ref, &pic, &w, &h ) && pic &&
			w > 0 ) ) {
			Com_sprintf( ref, sizeof( ref ),
				"terrain/%s.dds", base );
			R_LoadRawImage( ref, &pic, &w, &h );
		}
		if ( pic && w > 0 ) {
			int hist[256] = { 0 };
			int px, med = 104, acc = 0, k, sameAsInset = 0;
			for ( k = 0; k < 3; k++ ) {
				if ( pa_insetImg[k] &&
				     !Q_stricmp( ref, pa_insetRef[k] ) ) {
					sameAsInset = k + 1;
				}
			}
			float scale;
			image_t *img;
			char iname[MAX_QPATH];
			/* Desaturate first: tarawa's hillshade is a
			   red-dominant colour map (mean 215/148/144)
			   and per-channel multiply made pink ground.
			   It is a shadow/light stage; colour lives in
			   the insets/textures.  Median from luminance. */
			for ( px = 0; px < w * h; px++ ) {
				int lum = ( pic[px*4] * 54 +
					pic[px*4+1] * 182 +
					pic[px*4+2] * 19 ) >> 8;
				pic[px*4] = pic[px*4+1] = pic[px*4+2] =
					(byte)lum;
				hist[lum]++;
			}
			for ( px = 0; px < 256; px++ ) {
				acc += hist[px];
				if ( acc >= w * h / 2 ) { med = px; break; }
			}
			if ( sameAsInset || w < 2048 || h < 2048 ||
			     med < 50 ) {
				ri.Printf( PRINT_ALL,
					"PA_Terrain: hillshade %s %ix%i "
					"median %i GATED OFF (%s)\n",
					ref, w, h, med,
					sameAsInset ?
					"same file as inset lightmap" :
					"not a shell-style hillshade" );
				ri.Free( pic );
				pic = NULL;
			}
			if ( pic ) {
			if ( med < 16 ) med = 16;
			scale = 255.0f / med;
			/* night maps (makin median 16) would amplify
			   16x and erase self-shadow; authored flat
			   reference is 104 -> cap near it */
			if ( scale > 2.7f ) scale = 2.7f;
			for ( px = 0; px < w * h; px++ ) {
				int ch;
				for ( ch = 0; ch < 3; ch++ ) {
					float v = pic[px * 4 + ch] * scale;
					pic[px * 4 + ch] =
						(byte)( v > 255.0f ? 255 : v );
				}
				pic[px * 4 + 3] = 255;
			}
			Com_sprintf( iname, sizeof( iname ),
				"*pa_hill_%s", base );
			img = R_CreateImageOld( iname, pic, w, h, 1, 1,
				r_picmip->integer, qtrue, qtrue, 0,
				GL_CLAMP, GL_CLAMP );
			ri.Free( pic );
			pa_hillShader = R_PA_CreateLayerShader(
				"<pa_hillshade>", img, 7 );
			ri.Printf( PRINT_ALL, "PA_Terrain: hillshade %s "
				"%ix%i median %i scale %.2f\n",
				ref, w, h, med, scale );
			}
		} else {
			ri.Printf( PRINT_ALL,
				"PA_Terrain: hillshade %s MISSING\n", ref );
		}
	}
	/* scan leaf meshes */
	for ( off = 0; off + 12 + 4 + 289 * 36 <= len; off++ ) {
		int layers[4], pass, numIdx, idxBytes;
		const byte *idxp, *vertp;
		numIdx = (int)PA_Rd32( d, off );
		idxBytes = (int)PA_Rd32( d, off + 8 );
		if ( numIdx < 3 || numIdx > 1536 || numIdx % 3 != 0 ||
			 PA_Rd32( d, off + 4 ) != 289 ||
			 idxBytes != numIdx * 2 ||
			 off + 12 + idxBytes + 4 + 289 * 36 > len ) {
			continue;
		}
		if ( off < 16 ) continue;
		for ( i = 0; i < 4; i++ )
			layers[i] = (int)PA_Rd32( d, off - 16 + i * 4 );
		if ( layers[0] < 0 || layers[0] >= ntex ) continue;
		idxp = d + off + 12;
		vertp = idxp + idxBytes + 4;
		if ( PA_Rd32( d, off + 12 + idxBytes ) != 289 * 36 ) continue;
		/* validate indices/positions: byte-scan false hits
		   must not become geometry */
		{
			int vi, bad = 0;
			for ( vi = 0; vi < numIdx; vi++ ) {
				if ( ( idxp[vi*2] | ( idxp[vi*2+1] << 8 ) ) >= 289 ) {
					bad = 1; break;
				}
			}
			for ( vi = 0; !bad && vi < 289; vi++ ) {
				float px = PA_RdF( vertp + vi * 36, 0 );
				float py = PA_RdF( vertp + vi * 36, 4 );
				if ( !( px >= -1.0f && px <= 2049.0f &&
						py >= -1.0f && py <= 2049.0f ) ) {
					bad = 1;
				}
			}
			if ( bad ) continue;
		}
		patches++;
		/* height grid for water depth/shoreline (cell 128) */
		{
			int v;
			for ( v = 0; v < 289; v++ ) {
				const byte *vp = vertp + v * 36;
				float wx = mins[0] + PA_RdF( vp, 0 ) * scale[0];
				float wy = mins[1] + PA_RdF( vp, 4 ) * scale[1];
				float wz = mins[2] + PA_RdF( vp, 8 ) * scale[2];
				int gx = (int)( ( wx - PA_HG_MIN ) / PA_HG_CELL );
				int gy = (int)( ( wy - PA_HG_MIN ) / PA_HG_CELL );
				if ( gx >= 0 && gx < PA_HG_N &&
				     gy >= 0 && gy < PA_HG_N ) {
					int cell = gy * PA_HG_N + gx;
					int n = pa_terrainHValid[cell];
					pa_terrainH[cell] =
						( pa_terrainH[cell] * n + wz ) /
						( n + 1 );
					if ( n < 250 ) {
						pa_terrainHValid[cell] = n + 1;
					}
				}
			}
		}
		/* will this patch get an inset pass?  Vertex colour
		   goes neutral only then, else the .ter shadow tint
		   must stay (Airfield south half got neither). */
		{
			float pcx = 0, pcy = 0;
			int pv;
			for ( pv = 0; pv < 289; pv++ ) {
				pcx += mins[0] + PA_RdF( vertp + pv * 36, 0 ) * scale[0];
				pcy += mins[1] + PA_RdF( vertp + pv * 36, 4 ) * scale[1];
			}
			pcx /= 289; pcy /= 289;
			pa_patchInsetK = PA_PickInset( pcx, pcy );
			pa_patchHasInset = pa_patchInsetK >= 0;
		}
		for ( pass = 0; pass < 4; pass++ ) {
			int ti = layers[pass], v;
			srfTriangles_t *surf; paBakedSurf_t *bs;
			int anyAlpha = 0;
			if ( ti < 0 || ti >= ntex ) continue;
			for ( v = 0; v < 289; v++ ) {
				int a = pass == 0 ? 255 :
					vertp[v * 36 + ( pass == 3 ? 35 :
						32 + ( pass - 1 ) )];
				if ( a > 0 ) { anyAlpha = 1; break; }
			}
			if ( !anyAlpha ) continue;
			PA_GrowSurfs();
			bs = &pa_surfs[pa_numSurfs++];
			surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
			memset( surf, 0, sizeof( *surf ) );
			surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
			surf->vitaVboSurfIdx = -1;
#endif
			surf->numVerts = 289; surf->numIndexes = numIdx;
			surf->verts = (drawVert_t *)ri.Hunk_Alloc(
				sizeof( drawVert_t ) * 289, h_low );
			surf->indexes = (int *)ri.Hunk_Alloc(
				sizeof( int ) * numIdx, h_low );
			for ( v = 0; v < numIdx; v++ ) {
				surf->indexes[v] = idxp[v * 2] | ( idxp[v * 2 + 1] << 8 );
			}
			for ( v = 0; v < 289; v++ ) {
				const byte *vp = vertp + v * 36;
				drawVert_t *dv = &surf->verts[v];
				/* 102.4 was 10*scale[0] for shells only
				   (scale 10.24); Bataan scale 2 tiled
				   5x too dense (repeat 4.3-6.8u instead
				   of texTile 22-35u) */
				float tile = texTile[ti] > 0 ?
					10.0f * scale[0] / texTile[ti] : 1.0f;
				int a;
				memset( dv, 0, sizeof( *dv ) );
				for ( a = 0; a < 3; a++ ) {
					dv->xyz[a] = mins[a] + PA_RdF( vp, a * 4 ) * scale[a];
				}
				dv->normal[2] = 1.0f;
				dv->st[0] = PA_RdF( vp, 12 ) * tile;
				dv->st[1] = PA_RdF( vp, 16 ) * tile;
				dv->lightmap[0] = PA_RdF( vp, 20 );
				dv->lightmap[1] = PA_RdF( vp, 24 );
				/* vertex colour: .ter shadow tint, or neutral
				   when the inset lightmap pass will multiply
				   sun+ambient+shadow over this patch */
				if ( pa_patchHasInset ) {
					dv->color[0] = PA_Graded( 1.0f, 0 );
					dv->color[1] = PA_Graded( 1.0f, 1 );
					dv->color[2] = PA_Graded( 1.0f, 2 );
				} else {
					dv->color[0] = PA_Graded( vp[28] / 255.0f, 0 );
					dv->color[1] = PA_Graded( vp[29] / 255.0f, 1 );
					dv->color[2] = PA_Graded( vp[30] / 255.0f, 2 );
				}
				dv->color[3] = pass == 0 ? 255 : vp[pass == 3 ? 35 : 32 + ( pass - 1 )];
				if ( v == 0 ) {
					VectorCopy( dv->xyz, surf->bounds[0] );
					VectorCopy( dv->xyz, surf->bounds[1] );
				} else {
					for ( a = 0; a < 3; a++ ) {
						if ( dv->xyz[a] < surf->bounds[0][a] )
							surf->bounds[0][a] = dv->xyz[a];
						if ( dv->xyz[a] > surf->bounds[1][a] )
							surf->bounds[1][a] = dv->xyz[a];
					}
				}
			}
			bs->surf = surf;
			bs->shader = pass == 0 ? texOpaque[ti] : texBlend[ti];
			VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
			VectorScale( bs->center, 0.5f, bs->center );
			bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
			VectorCopy( bs->center, surf->localOrigin );
			surf->radius = bs->radius;
		}
		/* inset lightmap multiply pass (highest inset whose
		   extents contain the patch centre, else i1) */
		{
			float cx = 0, cy = 0;
			int k, v;
			for ( v = 0; v < 289; v++ ) {
				cx += mins[0] + PA_RdF( vertp + v * 36, 0 ) * scale[0];
				cy += mins[1] + PA_RdF( vertp + v * 36, 4 ) * scale[1];
			}
			cx /= 289; cy /= 289;
			k = PA_PickInset( cx, cy );
			if ( k >= 0 ) {
				srfTriangles_t *surf; paBakedSurf_t *bs;
				PA_GrowSurfs();
				bs = &pa_surfs[pa_numSurfs++];
				surf = (srfTriangles_t *)ri.Hunk_Alloc(
					sizeof( *surf ), h_low );
				memset( surf, 0, sizeof( *surf ) );
				surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
				surf->vitaVboSurfIdx = -1;
#endif
				surf->numVerts = 289; surf->numIndexes = numIdx;
				surf->verts = (drawVert_t *)ri.Hunk_Alloc(
					sizeof( drawVert_t ) * 289, h_low );
				surf->indexes = (int *)ri.Hunk_Alloc(
					sizeof( int ) * numIdx, h_low );
				for ( v = 0; v < numIdx; v++ ) {
					surf->indexes[v] = idxp[v * 2] |
						( idxp[v * 2 + 1] << 8 );
				}
				for ( v = 0; v < 289; v++ ) {
					const byte *vp = vertp + v * 36;
					drawVert_t *dv = &surf->verts[v];
					int a;
					memset( dv, 0, sizeof( *dv ) );
					for ( a = 0; a < 3; a++ ) {
						dv->xyz[a] = mins[a] +
							PA_RdF( vp, a * 4 ) * scale[a];
					}
					/* coplanar with base: mode 4 is
					   LEQUAL/no-write now; the old
					   z+1 + GL_EQUAL failed close-up */
					dv->normal[2] = 1.0f;
					dv->st[0] = ( dv->xyz[0] - pa_insetExt[k][0] ) /
						( pa_insetExt[k][2] - pa_insetExt[k][0] );
					/* image top = max Y (assumed; verify vs
					   palm/tent shadows in screenshot) */
					dv->st[1] = 1.0f - ( dv->xyz[1] -
						pa_insetExt[k][1] ) /
						( pa_insetExt[k][3] - pa_insetExt[k][1] );
					dv->color[0] = dv->color[1] =
						dv->color[2] = dv->color[3] = 255;
					if ( v == 0 ) {
						VectorCopy( dv->xyz, surf->bounds[0] );
						VectorCopy( dv->xyz, surf->bounds[1] );
					} else {
						for ( a = 0; a < 3; a++ ) {
							if ( dv->xyz[a] < surf->bounds[0][a] )
								surf->bounds[0][a] = dv->xyz[a];
							if ( dv->xyz[a] > surf->bounds[1][a] )
								surf->bounds[1][a] = dv->xyz[a];
						}
					}
				}
				bs->surf = surf;
				bs->shader = pa_insetShader[k];
				VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
				VectorScale( bs->center, 0.5f, bs->center );
				bs->radius = 0.5f * Distance( surf->bounds[0],
					surf->bounds[1] );
				VectorCopy( bs->center, surf->localOrigin );
				surf->radius = bs->radius;
				pa_insetPatches++;
			}
		}
		/* hillshade multiply pass over whole terrain extents */
		if ( pa_hillShader ) {
			srfTriangles_t *surf; paBakedSurf_t *bs;
			int v;
			PA_GrowSurfs();
			bs = &pa_surfs[pa_numSurfs++];
			surf = (srfTriangles_t *)ri.Hunk_Alloc(
				sizeof( *surf ), h_low );
			memset( surf, 0, sizeof( *surf ) );
			surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
			surf->vitaVboSurfIdx = -1;
#endif
			surf->numVerts = 289; surf->numIndexes = numIdx;
			surf->verts = (drawVert_t *)ri.Hunk_Alloc(
				sizeof( drawVert_t ) * 289, h_low );
			surf->indexes = (int *)ri.Hunk_Alloc(
				sizeof( int ) * numIdx, h_low );
			for ( v = 0; v < numIdx; v++ ) {
				surf->indexes[v] = idxp[v * 2] |
					( idxp[v * 2 + 1] << 8 );
			}
			for ( v = 0; v < 289; v++ ) {
				const byte *vp = vertp + v * 36;
				drawVert_t *dv = &surf->verts[v];
				int a;
				memset( dv, 0, sizeof( *dv ) );
				for ( a = 0; a < 3; a++ ) {
					dv->xyz[a] = mins[a] +
						PA_RdF( vp, a * 4 ) * scale[a];
				}
				dv->xyz[2] += 2.5f;
				dv->normal[2] = 1.0f;
				/* actual terrain extents (Bataan +-2048,
				   not +-8192), V flipped like insets */
				dv->st[0] = ( dv->xyz[0] - mins[0] ) /
					( 2048.0f * scale[0] );
				dv->st[1] = 1.0f - ( dv->xyz[1] - mins[1] ) /
					( 2048.0f * scale[1] );
				dv->color[0] = dv->color[1] =
					dv->color[2] = dv->color[3] = 255;
				if ( v == 0 ) {
					VectorCopy( dv->xyz, surf->bounds[0] );
					VectorCopy( dv->xyz, surf->bounds[1] );
				} else {
					for ( a = 0; a < 3; a++ ) {
						if ( dv->xyz[a] < surf->bounds[0][a] )
							surf->bounds[0][a] = dv->xyz[a];
						if ( dv->xyz[a] > surf->bounds[1][a] )
							surf->bounds[1][a] = dv->xyz[a];
					}
				}
			}
			bs->surf = surf;
			bs->shader = pa_hillShader;
			VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
			VectorScale( bs->center, 0.5f, bs->center );
			bs->radius = 0.5f * Distance( surf->bounds[0],
				surf->bounds[1] );
			VectorCopy( bs->center, surf->localOrigin );
			surf->radius = bs->radius;
			pa_hillPatches++;
		}
		off += 12 + idxBytes + 4 + 289 * 36 - 1;
	}
	ri.Printf( PRINT_ALL, "PA_Terrain: inset lightmap patches=%i\n",
		pa_insetPatches );
	ri.Printf( PRINT_ALL,
		"PA_World: terrain %s patches=%i surfaces=%i verts=%i "
		"mins=(%.0f %.0f %.0f) scale=(%.0f %.0f %.0f)\n",
		path, patches, pa_numSurfs - surfs0, patches * 289,
		mins[0], mins[1], mins[2], scale[0], scale[1], scale[2] );
	ri.FS_FreeFile( d );
	return patches > 0;
}

/* Ocean from WaterObjectDesc bounds.  Retail material
   shell_start_Ocean (metamaterial ocean, FFT type 2) authored
   params (xmat census): deep colour (0.090 0.137 0.110),
   transparency 1, wave angle 180, wave amplitude 0.01,
   TileRate (10 20 100 150)/(20 40).  Stages waves2 normal +
   shell_start_ocean mask + fresnel.  GL1 credible version:
   far plane (deep colour) + densified near-shore grid animated
   per frame in PA_WaterFrame (vertex waves shoreward, depth
   tint/alpha, specular glint layer) + foam ribbon along the
   terrain/water crossing.  Level = world_pos z (424 shell_start,
   = bounds mid 392..456, matches DUKW hull bottom). */
static srfTriangles_t *PA_WaterGridSurf( float x0, float x1,
		float y0, float y1, float z, int nx, int ny,
		shader_t *shader, qboolean nearGrid, int baseOff,
		const paWaterVol_t *vol ) {
	srfTriangles_t *surf; paBakedSurf_t *bs;
	int gx, gy, v = 0, idx = 0;
	PA_GrowSurfs();
	bs = &pa_surfs[pa_numSurfs++];
	surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
	memset( surf, 0, sizeof( *surf ) );
	surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
	surf->vitaVboSurfIdx = -1;
#endif
	surf->numVerts = ( nx + 1 ) * ( ny + 1 );
	surf->numIndexes = nx * ny * 6;
	surf->verts = (drawVert_t *)ri.Hunk_Alloc(
		sizeof( drawVert_t ) * surf->numVerts, h_low );
	surf->indexes = (int *)ri.Hunk_Alloc(
		sizeof( int ) * surf->numIndexes, h_low );
	for ( gy = 0; gy <= ny; gy++ ) {
		for ( gx = 0; gx <= nx; gx++, v++ ) {
			drawVert_t *dv = &surf->verts[v];
			float wx = x0 + ( x1 - x0 ) * gx / nx;
			float wy = y0 + ( y1 - y0 ) * gy / ny;
			memset( dv, 0, sizeof( *dv ) );
			dv->xyz[0] = wx; dv->xyz[1] = wy; dv->xyz[2] = z;
			dv->normal[2] = 1.0f;
			if ( vol->reflective ) {
				/* authored uv tiling over the volume:
				   Bataan_Ocean uv tiling (35 37 45 45),
				   diffuse takes the first pair */
				dv->st[0] = ( wx - vol->x0 ) /
					( vol->x1 - vol->x0 ) *
					vol->uvTiling[0];
				dv->st[1] = ( wy - vol->y0 ) /
					( vol->y1 - vol->y0 ) *
					vol->uvTiling[1];
			} else {
				dv->st[0] = wx / 384.0f;
				dv->st[1] = wy / 384.0f;
			}
			if ( vol->reflective ) {
				/* authored murky diffuse carries the
				   colour; vertex stays graded white */
				float col[3] = { 1.0f, 1.0f, 1.0f };
				PA_GradedRGB( col, dv->color );
				dv->color[3] = 255;
			} else if ( nearGrid && pa_waterBase ) {
				qboolean valid;
				float th = PA_TerrainHeightAt( wx, wy,
					&valid );
				float depth = valid ? z - th : 200.0f;
				float shore = depth / 70.0f;
				if ( shore < 0.0f ) shore = 0.0f;
				if ( shore > 1.0f ) shore = 1.0f;
				pa_waterBase[( baseOff + v ) * 3 + 0] = wx;
				pa_waterBase[( baseOff + v ) * 3 + 1] = wy;
				pa_waterBase[( baseOff + v ) * 3 + 2] = shore;
				/* xmat shallow -> deep by depth (deep
				   lifted x1.65 for GL1 LDR: authored
				   shell deep 0.090/0.137/0.110 reads
				   near-black without retail HDR/fresnel);
				   shallow alpha low so wet sand shows
				   through and the waterline softens.
				   Alpha scaled by authored transparency. */
				{
					float col[3];
					int ch;
					for ( ch = 0; ch < 3; ch++ ) {
						float sh = vol->shallow[ch];
						float dp = vol->deep[ch] * 1.65f;
						if ( sh <= 0.001f ) {
							/* authored shallow 0 =
							   fresnel-driven; use
							   lifted deep tinted
							   turquoise */
							sh = dp * 2.2f + 0.08f;
						}
						col[ch] = sh + ( dp - sh ) * shore;
					}
					PA_GradedRGB( col, dv->color );
				}
				dv->color[3] = (byte)(
					( 105 + 140 * shore ) * vol->transp );
			} else {
				float col[3];
				int ch;
				for ( ch = 0; ch < 3; ch++ ) {
					col[ch] = vol->deep[ch] * 1.65f;
				}
				PA_GradedRGB( col, dv->color );
				dv->color[3] = (byte)( 242 * vol->transp );
			}
		}
	}
	for ( gy = 0; gy < ny; gy++ ) {
		for ( gx = 0; gx < nx; gx++ ) {
			int a = gy * ( nx + 1 ) + gx;
			surf->indexes[idx++] = a;
			surf->indexes[idx++] = a + nx + 1;
			surf->indexes[idx++] = a + nx + 2;
			surf->indexes[idx++] = a;
			surf->indexes[idx++] = a + nx + 2;
			surf->indexes[idx++] = a + 1;
		}
	}
	surf->bounds[0][0] = x0; surf->bounds[0][1] = y0;
	surf->bounds[0][2] = z - 16;
	surf->bounds[1][0] = x1; surf->bounds[1][1] = y1;
	surf->bounds[1][2] = z + 16;
	bs->surf = surf; bs->shader = shader;
	VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
	VectorScale( bs->center, 0.5f, bs->center );
	bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
	VectorCopy( bs->center, surf->localOrigin );
	surf->radius = bs->radius;
	return surf;
}

/* Foam ribbon along the terrain=surface contour of one volume,
   orientation-free: marching-squares edge crossings on the
   height grid, each segment oriented by the terrain gradient
   (seaward -> landward), so Wake's island ring, Bougainville's
   south coast, Corregidor and Matanikau's riverbanks all foam
   on the correct side.  The old east-land row scan produced
   nothing on those maps.  Segments append into one surf;
   PA_WaterFrame moves verts along the gradient with the
   retail 3-sine wash (edge movement, not just alpha). */
#define PA_MAX_FOAM_SEGS 6000
static float *pa_foamSeg; /* per seg: cx, cy, gx, gy, z, phase */
static int pa_numFoamSegs;
static void PA_BakeFoamContour( const paWaterVol_t *vol ) {
	static const float offs[4] = { -140, -40, 60, 170 };
	static const float prof[4] = { 0.0f, 0.55f, 0.95f, 0.0f };
	int gx, gy, segs = 0, cap = 0;
	float *seg = NULL;
	int gx0 = (int)( ( vol->x0 - PA_HG_MIN ) / PA_HG_CELL ) - 1;
	int gx1 = (int)( ( vol->x1 - PA_HG_MIN ) / PA_HG_CELL ) + 1;
	int gy0 = (int)( ( vol->y0 - PA_HG_MIN ) / PA_HG_CELL ) - 1;
	int gy1 = (int)( ( vol->y1 - PA_HG_MIN ) / PA_HG_CELL ) + 1;
	if ( gx0 < 1 ) gx0 = 1;
	if ( gy0 < 1 ) gy0 = 1;
	if ( gx1 > PA_HG_N - 2 ) gx1 = PA_HG_N - 2;
	if ( gy1 > PA_HG_N - 2 ) gy1 = PA_HG_N - 2;
	for ( gy = gy0; gy <= gy1; gy++ ) {
		for ( gx = gx0; gx <= gx1; gx++ ) {
			/* cell corners (gx,gy)..(gx+1,gy+1) */
			float h[4];
			int c, cross = 0;
			float cx = 0, cy = 0;
			for ( c = 0; c < 4; c++ ) {
				int px = gx + ( c & 1 ), py = gy + ( c >> 1 );
				if ( !pa_terrainHValid[py * PA_HG_N + px] ) {
					h[c] = 1e30f;
				} else {
					h[c] = pa_terrainH[py * PA_HG_N + px];
				}
			}
			/* edges: 0-1, 1-3, 3-2, 2-0 */
			{
				static const int e[4][2] = {
					{0,1},{1,3},{3,2},{2,0} };
				static const float ex[4] = {0,1,1,0};
				static const float ey[4] = {0,0,1,1};
				int ei;
				for ( ei = 0; ei < 4; ei++ ) {
					float ha = h[e[ei][0]], hb = h[e[ei][1]];
					float t;
					if ( ha > 1e29f || hb > 1e29f ) continue;
					if ( ( ha < vol->z ) == ( hb < vol->z ) ) {
						continue;
					}
					t = ( vol->z - ha ) / ( hb - ha );
					cx += PA_HG_MIN + ( gx + ex[e[ei][0]] +
						( ex[e[ei][1]] - ex[e[ei][0]] ) * t )
						* PA_HG_CELL;
					cy += PA_HG_MIN + ( gy + ey[e[ei][0]] +
						( ey[e[ei][1]] - ey[e[ei][0]] ) * t )
						* PA_HG_CELL;
					cross++;
				}
			}
			if ( cross < 2 ) continue;
			cx /= cross; cy /= cross;
			if ( cx < vol->x0 - 200 || cx > vol->x1 + 200 ||
			     cy < vol->y0 - 200 || cy > vol->y1 + 200 ) {
				continue;
			}
			{
				/* gradient = landward direction */
				float hx0 = pa_terrainH[gy * PA_HG_N + gx - 1];
				float hx1 = pa_terrainH[gy * PA_HG_N + gx + 1];
				float hy0 = pa_terrainH[( gy - 1 ) * PA_HG_N + gx];
				float hy1 = pa_terrainH[( gy + 1 ) * PA_HG_N + gx];
				float vx = hx1 - hx0, vy = hy1 - hy0;
				float len = sqrtf( vx * vx + vy * vy );
				if ( len < 0.001f ) continue;
				vx /= len; vy /= len;
				if ( segs >= cap ) {
					float *grown;
					cap = cap ? cap * 2 : 1024;
					grown = (float *)ri.Malloc(
						cap * 6 * sizeof( float ) );
					if ( seg ) {
						memcpy( grown, seg,
							segs * 6 *
							sizeof( float ) );
						ri.Free( seg );
					}
					seg = grown;
				}
				seg[segs*6+0] = cx; seg[segs*6+1] = cy;
				seg[segs*6+2] = vx; seg[segs*6+3] = vy;
				seg[segs*6+4] = vol->z;
				seg[segs*6+5] = ( cx + cy ) * 0.004f;
				segs++;
				if ( segs >= PA_MAX_FOAM_SEGS ) break;
			}
		}
		if ( segs >= PA_MAX_FOAM_SEGS ) break;
	}
	ri.Printf( PRINT_ALL,
		"PA_World: foam contour %s segs=%i z=%.0f\n",
		vol->mat, segs, vol->z );
	if ( !segs ) { if ( seg ) ri.Free( seg ); return; }
	/* append to the shared segment list; surf built once
	   after all volumes (PA_FinishFoam) */
	{
		float *grown = (float *)ri.Malloc(
			( pa_numFoamSegs + segs ) * 6 * sizeof( float ) );
		if ( pa_foamSeg ) {
			memcpy( grown, pa_foamSeg,
				pa_numFoamSegs * 6 * sizeof( float ) );
			ri.Free( pa_foamSeg );
		}
		memcpy( grown + pa_numFoamSegs * 6, seg,
			segs * 6 * sizeof( float ) );
		pa_foamSeg = grown;
		pa_numFoamSegs += segs;
	}
	ri.Free( seg );
	(void)offs; (void)prof;
}

static void PA_FinishFoam( void ) {
	static const float offs[4] = { -140, -40, 60, 170 };
	static const float prof[4] = { 0.0f, 0.55f, 0.95f, 0.0f };
	int s0;
	if ( !pa_numFoamSegs ) return;
	if ( pa_foamBase ) ri.Free( pa_foamBase );
	pa_foamVerts = pa_numFoamSegs * 8;
	pa_foamBase = (float *)ri.Malloc(
		pa_foamVerts * 6 * sizeof( float ) );
	pa_numFoamChunks = 0;
	for ( s0 = 0; s0 < pa_numFoamSegs &&
	      pa_numFoamChunks < PA_MAX_FOAM_CHUNKS;
	      s0 += PA_FOAM_SEGS_PER_CHUNK ) {
		srfTriangles_t *surf; paBakedSurf_t *bs;
		int segs = pa_numFoamSegs - s0;
		int s, c, v = 0, idx = 0;
		vec3_t mn, mx;
		if ( segs > PA_FOAM_SEGS_PER_CHUNK )
			segs = PA_FOAM_SEGS_PER_CHUNK;
		PA_GrowSurfs();
		bs = &pa_surfs[pa_numSurfs++];
		surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
		memset( surf, 0, sizeof( *surf ) );
		surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
		surf->vitaVboSurfIdx = -1;
#endif
		/* each segment = quad strip 4 across x 2 along contour */
		surf->numVerts = segs * 8;
		surf->numIndexes = segs * 3 * 6;
		surf->verts = (drawVert_t *)ri.Hunk_Alloc(
			sizeof( drawVert_t ) * surf->numVerts, h_low );
		surf->indexes = (int *)ri.Hunk_Alloc(
			sizeof( int ) * surf->numIndexes, h_low );
		mn[0] = mn[1] = mn[2] = 1e30f;
		mx[0] = mx[1] = mx[2] = -1e30f;
		for ( s = s0; s < s0 + segs; s++ ) {
			float cx = pa_foamSeg[s*6+0], cy = pa_foamSeg[s*6+1];
			float vx = pa_foamSeg[s*6+2], vy = pa_foamSeg[s*6+3];
			float z = pa_foamSeg[s*6+4];
			float phase = pa_foamSeg[s*6+5];
			float tx = -vy, ty = vx;
			int side;
			for ( side = 0; side < 2; side++ ) {
				float along = side ? 64.0f : -64.0f;
				for ( c = 0; c < 4; c++, v++ ) {
					drawVert_t *dv = &surf->verts[v];
					int gv = s * 8 + v - ( s - s0 ) * 8;
					qboolean valid;
					float wx = cx + tx * along + vx * offs[c];
					float wy = cy + ty * along + vy * offs[c];
					float th = PA_TerrainHeightAt( wx, wy,
						&valid );
					memset( dv, 0, sizeof( *dv ) );
					dv->xyz[0] = wx; dv->xyz[1] = wy;
					dv->xyz[2] = ( valid && th + 5 > z + 3 ) ?
						th + 5 : z + 3;
					dv->normal[2] = 1.0f;
					dv->st[0] = ( offs[c] + 140 ) / 310.0f;
					dv->st[1] = ( cx * tx + cy * ty ) / 256.0f;
					dv->color[0] = dv->color[1] =
						dv->color[2] = 255;
					dv->color[3] = (byte)( prof[c] * 200 );
					pa_foamBase[gv*6+0] = wx;
					pa_foamBase[gv*6+1] = wy;
					pa_foamBase[gv*6+2] = vx;
					pa_foamBase[gv*6+3] = vy;
					pa_foamBase[gv*6+4] = prof[c];
					pa_foamBase[gv*6+5] = phase + c * 0.9f;
					if ( wx < mn[0] ) mn[0] = wx;
					if ( wy < mn[1] ) mn[1] = wy;
					if ( dv->xyz[2] < mn[2] ) mn[2] = dv->xyz[2];
					if ( wx > mx[0] ) mx[0] = wx;
					if ( wy > mx[1] ) mx[1] = wy;
					if ( dv->xyz[2] > mx[2] ) mx[2] = dv->xyz[2];
				}
			}
			for ( c = 0; c < 3; c++ ) {
				int a = ( s - s0 ) * 8 + c;
				surf->indexes[idx++] = a;
				surf->indexes[idx++] = a + 4;
				surf->indexes[idx++] = a + 5;
				surf->indexes[idx++] = a;
				surf->indexes[idx++] = a + 5;
				surf->indexes[idx++] = a + 1;
			}
		}
		VectorCopy( mn, surf->bounds[0] );
		VectorCopy( mx, surf->bounds[1] );
		bs->surf = surf;
		bs->shader = pa_surfFoamShader ? pa_surfFoamShader :
			R_PA_CreateLayerShader( "<pa_foam>", NULL, 5 );
		VectorAdd( mn, mx, bs->center );
		VectorScale( bs->center, 0.5f, bs->center );
		bs->radius = 0.5f * Distance( mn, mx );
		VectorCopy( bs->center, surf->localOrigin );
		surf->radius = bs->radius;
		pa_foamChunks[pa_numFoamChunks++] = surf;
	}
	ri.Printf( PRINT_ALL,
		"PA_World: foam ribbon segs=%i verts=%i chunks=%i\n",
		pa_numFoamSegs, pa_foamVerts, pa_numFoamChunks );
}

/* Resolve a volume's ocean xmat consts (deep/shallow colour,
   transparency, wave angle).  Defaults = shell_start_ocean
   census values so a missing xmat keeps the old look. */
static void PA_WaterVolMaterial( paWaterVol_t *vol,
		const char *matName ) {
	const paXMatDef_t *def;
	const paXMatConst_t *cst;
	int ch;
	vol->deep[0] = 0.090f; vol->deep[1] = 0.137f;
	vol->deep[2] = 0.110f;
	vol->shallow[0] = vol->shallow[1] = vol->shallow[2] = 0.0f;
	vol->transp = 1.0f;
	vol->waveDir[0] = 1.0f; vol->waveDir[1] = 0.0f;
	vol->reflective = qfalse;
	vol->diffuseTex[0] = vol->envTex[0] = '\0';
	vol->falloffTex[0] = vol->maskTex[0] = '\0';
	vol->uvTiling[0] = vol->uvTiling[1] = 20.0f;
	vol->uvTiling[2] = vol->uvTiling[3] = 20.0f;
	vol->uvSpeed[0] = vol->uvSpeed[1] = 0.0f;
	vol->uvSpeed[2] = vol->uvSpeed[3] = 0.0f;
	vol->uvTiling2[0] = vol->uvTiling2[1] = 0.0f;
	vol->uvSpeed2[0] = vol->uvSpeed2[1] = 0.0f;
	vol->waveAngle = 0.0f; vol->waveAmp = 0.0f;
	Q_strncpyz( vol->mat, matName, sizeof( vol->mat ) );
	if ( !matName[0] ) return;
	def = PA_XMat_Load( matName );
	if ( !def ) {
		ri.Printf( PRINT_ALL,
			"PA_World: water xmat %s MISSING, defaults\n",
			matName );
		return;
	}
	if ( !Q_stricmp( def->metamaterial, "reflective_water" ) ||
	     vol->type == 32 ) {
		/* Bataan_Ocean: reflective_water, murky diffuse /
		   environment env / muddy falloff / reflective mask,
		   uv tiling (35 37 45 45), uv speed
		   (.025 .025 .012 .015), tiling/speed2 (25 30 .05 .05),
		   angle 90, wave_amplitude 0.  No Deep/Shallow consts:
		   the old code fell back to shell-ocean teal + invented
		   foam/glint.  Flat authored plane instead. */
		int si;
		vol->reflective = qtrue;
		Q_strncpyz( vol->diffuseTex, def->diffuse,
			sizeof( vol->diffuseTex ) );
		Q_strncpyz( vol->envTex, def->env,
			sizeof( vol->envTex ) );
		Q_strncpyz( vol->maskTex, def->mask,
			sizeof( vol->maskTex ) );
		for ( si = 0; si < def->numStages; si++ ) {
			if ( def->stages[si].stageId == 3 ) {
				Q_strncpyz( vol->falloffTex,
					def->stages[si].texture,
					sizeof( vol->falloffTex ) );
			}
		}
		cst = PA_XMat_FindConst( def, "uv tiling / speed 2" );
		if ( cst ) {
			vol->uvTiling2[0] = cst->vector[0];
			vol->uvTiling2[1] = cst->vector[1];
			vol->uvSpeed2[0] = cst->vector[2];
			vol->uvSpeed2[1] = cst->vector[3];
		}
		/* exact: substring search would also match
		   "uv tiling / speed 2" */
		cst = NULL;
		for ( si = 0; si < def->numConsts; si++ ) {
			if ( !Q_stricmp( def->consts[si].description,
					"uv tiling" ) ) {
				cst = &def->consts[si];
			}
		}
		if ( cst && cst->vector[0] > 0.0f ) {
			for ( ch = 0; ch < 4; ch++ ) {
				vol->uvTiling[ch] = cst->vector[ch];
			}
		}
		cst = PA_XMat_FindConst( def, "uv speed" );
		if ( cst ) {
			for ( ch = 0; ch < 4; ch++ ) {
				vol->uvSpeed[ch] = cst->vector[ch];
			}
		}
		cst = PA_XMat_FindConst( def, "wave_amplitude" );
		if ( cst ) {
			vol->waveAngle = cst->vector[0];
			vol->waveAmp = cst->vector[2];
			{
				float a = vol->waveAngle *
					(float)M_PI / 180.0f;
				vol->waveDir[0] = -cosf( a );
				vol->waveDir[1] = -sinf( a );
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_World: water xmat %s REFLECTIVE meta=%s "
			"diffuse=%s env=%s falloff=%s mask=%s "
			"uvTiling %.0f %.0f %.0f %.0f uvSpeed "
			"%.3f %.3f %.3f %.3f tiling2 %.0f %.0f "
			"speed2 %.3f %.3f angle %.0f amp %g\n",
			matName, def->metamaterial, vol->diffuseTex,
			vol->envTex, vol->falloffTex, vol->maskTex,
			vol->uvTiling[0], vol->uvTiling[1],
			vol->uvTiling[2], vol->uvTiling[3],
			vol->uvSpeed[0], vol->uvSpeed[1],
			vol->uvSpeed[2], vol->uvSpeed[3],
			vol->uvTiling2[0], vol->uvTiling2[1],
			vol->uvSpeed2[0], vol->uvSpeed2[1],
			vol->waveAngle, vol->waveAmp );
		return;
	}
	Q_strncpyz( vol->envTex, def->env, sizeof( vol->envTex ) );
	cst = PA_XMat_FindConst( def, "Deep Color" );
	if ( cst ) for ( ch = 0; ch < 3; ch++ ) {
		vol->deep[ch] = cst->vector[ch];
	}
	cst = PA_XMat_FindConst( def, "Shallow Color" );
	if ( cst ) for ( ch = 0; ch < 3; ch++ ) {
		vol->shallow[ch] = cst->vector[ch];
	}
	cst = PA_XMat_FindConst( def, "Ocean base transparency" );
	if ( cst ) {
		vol->transp = cst->floatValue;
		if ( vol->transp <= 0.0f || vol->transp > 1.0f ) {
			vol->transp = 1.0f;
		}
	}
	cst = PA_XMat_FindConst( def, "Angle of the waves" );
	if ( cst ) {
		/* Authored angle = direction waves come FROM:
		   shell_start angle 180, ocean west of camp,
		   terrain crosses z=424 at x~1400-1600, camp
		   east -- shoreward travel is +x =
		   -(cos 180, sin 180).  Phase k.wx - omega*t
		   travels along +waveDir, so waveDir must be
		   -(cos a, sin a).  v.10 flipped to (cos,sin)
		   and John (video, shell beach) still saw
		   waves travelling seaward; geometry settles
		   the sign.  Foam wash already moves landward
		   along the terrain gradient. */
		float a = cst->vector[0] * (float)M_PI / 180.0f;
		vol->waveDir[0] = -cosf( a );
		vol->waveDir[1] = -sinf( a );
	}
	ri.Printf( PRINT_ALL,
		"PA_World: water xmat %s deep %.3f %.3f %.3f shallow "
		"%.3f %.3f %.3f transp %.2f waveDir %.2f %.2f\n",
		matName, vol->deep[0], vol->deep[1], vol->deep[2],
		vol->shallow[0], vol->shallow[1], vol->shallow[2],
		vol->transp, vol->waveDir[0], vol->waveDir[1] );
}

static void PA_BakeWater( const paWldInstance_t *instances, int num ) {
	int i, vi;
	image_t *wimg = PA_FindTex( "textures/ocean/waves2.tga" );
	/* collect + dedupe volumes (Airfield rivers ship ~3x) */
	pa_numVols = 0;
	for ( i = 0; i < num && pa_numVols < PA_MAX_WATER_VOLS; i++ ) {
		const paWldInstance_t *inst = &instances[i];
		paWaterVol_t *vol;
		float height;
		int dup = 0, j;
		if ( strcmp( inst->className, "WaterObjectDesc" ) ) continue;
		for ( j = 0; j < pa_numVols; j++ ) {
			paWaterVol_t *o = &pa_vols[j];
			if ( fabsf( o->x0 - inst->worldMin[0] ) < 1 &&
			     fabsf( o->x1 - inst->worldMax[0] ) < 1 &&
			     fabsf( o->y0 - inst->worldMin[1] ) < 1 &&
			     fabsf( o->y1 - inst->worldMax[1] ) < 1 &&
			     fabsf( o->z - inst->worldMax[2] ) < 64 ) {
				dup = 1; break;
			}
		}
		if ( dup ) continue;
		vol = &pa_vols[pa_numVols++];
		memset( vol, 0, sizeof( *vol ) );
		vol->x0 = inst->worldMin[0]; vol->x1 = inst->worldMax[0];
		vol->y0 = inst->worldMin[1]; vol->y1 = inst->worldMax[1];
		height = inst->worldMax[2] - inst->worldMin[2];
		vol->z = height >= 64.0f ? inst->worldMax[2] - 32.0f :
			0.5f * ( inst->worldMin[2] + inst->worldMax[2] );
		vol->type = inst->waterType;
		PA_WaterVolMaterial( vol, inst->material );
		ri.Printf( PRINT_ALL,
			"PA_World: water vol %s type=%i z=%.0f bounds "
			"(%.0f %.0f)-(%.0f %.0f) height=%.0f\n",
			vol->mat, vol->type, vol->z, vol->x0, vol->y0,
			vol->x1, vol->y1, height );
	}
	if ( pa_numVols ) pa_waterZ = pa_vols[0].z;
	/* near animated grid only for the largest volumes (Bridge
	   has ~50 river segments; far plane + foam for the rest) */
	for ( vi = 0; vi < pa_numVols; vi++ ) {
		paWaterVol_t *vol = &pa_vols[vi];
		float area = ( vol->x1 - vol->x0 ) * ( vol->y1 - vol->y0 );
		int bigger = 0, j;
		qboolean nearGrid;
		for ( j = 0; j < pa_numVols; j++ ) {
			float a2 = ( pa_vols[j].x1 - pa_vols[j].x0 ) *
				( pa_vols[j].y1 - pa_vols[j].y0 );
			if ( a2 > area ) bigger++;
		}
		nearGrid = bigger < 4;
		if ( vol->reflective ) {
			/* Flat authored plane (wave_amplitude 0):
			   murky diffuse scrolled at the authored uv
			   speed + fresnel env stage.  No waves2
			   detail, no near-grid vertex waves, no
			   glint, no foam contour -- suppressing the
			   invented ocean presentation for this
			   family; ocean/river volumes unchanged.
			   Falloff/mask stages are fresnel LUT /
			   reflection mask in retail; GL1 env stage
			   (ONE_MINUS_DOT) is the falloff stand-in. */
			image_t *diff = vol->diffuseTex[0] ?
				PA_FindTex( vol->diffuseTex ) : NULL;
			image_t *env = vol->envTex[0] ?
				PA_FindTex( vol->envTex ) : NULL;
			char sname[64];
			Com_sprintf( sname, sizeof( sname ),
				"<pa_reflwater_%i>", vi );
			PA_WaterGridSurf( vol->x0, vol->x1, vol->y0,
				vol->y1, vol->z, 8, 8,
				R_PA_CreateMaterialShader( sname, diff,
					NULL, env, qfalse, qfalse,
					qfalse, 3, env ? 0.35f : 0.0f,
					vol->uvSpeed[0], vol->uvSpeed[1],
					0.0f, qfalse ),
				qfalse, 0, vol );
			ri.Printf( PRINT_ALL,
				"PA_World: reflective water %s flat "
				"plane z=%.0f diffuse %s env %s\n",
				vol->mat, vol->z,
				diff ? "ok" : "MISSING",
				env ? "ok" : "MISSING" );
			continue;
		}
		{
			/* Ocean fresnel: authored reflect stage
			   at grazing angles (shell camera is low;
			   retail ocean is mostly sky reflection,
			   not a deep-colour sheet).  Env stage
			   ONE_MINUS_DOT is the fresnel term. */
			image_t *env = vol->envTex[0] ?
				PA_FindTex( vol->envTex ) : NULL;
			char sname[64];
			Com_sprintf( sname, sizeof( sname ),
				"<pa_ocean_%i>", vi );
			vol->envImg = env;
			PA_WaterGridSurf( vol->x0, vol->x1, vol->y0,
				vol->y1, vol->z, 24, 24,
				env ? R_PA_CreateMaterialShader(
					sname, NULL, NULL, env,
					qtrue, qfalse, qfalse, 3, 0.55f,
					0.0f, 0.0f, 0.0f, qfalse ) :
				R_PA_CreateLayerShader(
					"<pa_water>", NULL, 3 ),
				qfalse, 0, vol );
		}
		{
			srfTriangles_t *ws = PA_WaterGridSurf(
				vol->x0, vol->x1, vol->y0, vol->y1,
				vol->z + 2, 8, 8,
				R_PA_CreateLayerShader( "<pa_waves>",
					wimg, 2 ), qfalse, 0, vol );
			int v;
			for ( v = 0; v < ws->numVerts; v++ ) {
				ws->verts[v].color[3] = 42;
			}
		}
		if ( nearGrid ) {
			/* Animated grid over the volume clipped to
			   the baked scene (+3000 margin): the shell
			   ocean extends 19k west into empty deep
			   water nobody sees animated.  Cell grows so
			   verts stay ~12k (per-frame CPU waves). */
			float gx0 = vol->x0, gx1 = vol->x1;
			float gy0 = vol->y0, gy1 = vol->y1;
			float cell = 64.0f;
			int nx, ny;
			if ( pa_haveBounds ) {
				if ( gx0 < pa_bakedMin[0] - 3000.0f ) {
					gx0 = pa_bakedMin[0] - 3000.0f;
				}
				if ( gx1 > pa_bakedMax[0] + 3000.0f ) {
					gx1 = pa_bakedMax[0] + 3000.0f;
				}
				if ( gy0 < pa_bakedMin[1] - 3000.0f ) {
					gy0 = pa_bakedMin[1] - 3000.0f;
				}
				if ( gy1 > pa_bakedMax[1] + 3000.0f ) {
					gy1 = pa_bakedMax[1] + 3000.0f;
				}
			}
			if ( gx1 <= gx0 ) { gx0 = vol->x0; gx1 = vol->x1; }
			if ( gy1 <= gy0 ) { gy0 = vol->y0; gy1 = vol->y1; }
			while ( ( ( gx1 - gx0 ) / cell ) *
				( ( gy1 - gy0 ) / cell ) > 12000.0f ) {
				cell *= 1.5f;
			}
			nx = (int)( ( gx1 - gx0 ) / cell );
			ny = (int)( ( gy1 - gy0 ) / cell );
			int tx, ty, need = 0;
			if ( nx < 1 ) nx = 1;
			if ( ny < 1 ) ny = 1;
			if ( nx > 220 ) nx = 220;
			if ( ny > 220 ) ny = 220;
			for ( ty = 0; ty < ny; ty += 40 ) {
				int tny = ny - ty > 40 ? 40 : ny - ty;
				for ( tx = 0; tx < nx; tx += 40 ) {
					int tnx = nx - tx > 40 ? 40 : nx - tx;
					need += ( tnx + 1 ) * ( tny + 1 );
				}
			}
			if ( pa_waterVerts + need > pa_waterBaseCap ) {
				float *grown;
				pa_waterBaseCap = pa_waterVerts + need;
				grown = (float *)ri.Malloc(
					pa_waterBaseCap * 3 *
					sizeof( float ) );
				if ( pa_waterBase ) {
					memcpy( grown, pa_waterBase,
						pa_waterVerts * 3 *
						sizeof( float ) );
					ri.Free( pa_waterBase );
				}
				pa_waterBase = grown;
			}
			for ( ty = 0; ty < ny; ty += 40 ) {
				int tny = ny - ty > 40 ? 40 : ny - ty;
				float ty0 = gy0 + ( gy1 - gy0 )
					* ty / ny;
				float ty1 = gy0 + ( gy1 - gy0 )
					* ( ty + tny ) / ny;
				for ( tx = 0; tx < nx; tx += 40 ) {
					int tnx = nx - tx > 40 ? 40 : nx - tx;
					float tx0 = gx0 +
						( gx1 - gx0 ) * tx / nx;
					float tx1 = gx0 +
						( gx1 - gx0 ) *
						( tx + tnx ) / nx;
					int tileVerts = ( tnx + 1 ) *
						( tny + 1 );
					int base;
					srfTriangles_t *g;
					int v;
					if ( pa_numWaterTiles >=
					     PA_MAX_WATER_TILES ) break;
					base = pa_waterVerts;
					pa_waterTiles[pa_numWaterTiles].base =
						base;
					pa_waterTiles[pa_numWaterTiles].verts =
						tileVerts;
					pa_waterTiles[pa_numWaterTiles].z =
						vol->z;
					pa_waterTiles[pa_numWaterTiles].vol =
						vi;
					pa_waterTiles[pa_numWaterTiles].nearSurf =
						PA_WaterGridSurf( tx0, tx1,
						ty0, ty1, vol->z + 1, tnx, tny,
						vol->envImg ?
						R_PA_CreateMaterialShader(
							"<pa_ocean_near>",
							NULL, NULL,
							vol->envImg,
							qtrue, qfalse,
							qfalse, 3, 0.55f,
							0.0f, 0.0f, 0.0f,
							qfalse ) :
						R_PA_CreateLayerShader(
						"<pa_water_near>", NULL, 3 ),
						qtrue, base, vol );
					pa_waterTiles[pa_numWaterTiles].glintSurf =
						PA_WaterGridSurf( tx0, tx1,
						ty0, ty1, vol->z + 2.5f,
						tnx, tny,
						R_PA_CreateLayerShader(
						"<pa_water_glint>", wimg, 6 ),
						qtrue, base, vol );
					g = pa_waterTiles[pa_numWaterTiles]
						.glintSurf;
					for ( v = 0; v < g->numVerts; v++ ) {
						g->verts[v].color[0] =
							PA_Graded( 0.75f, 0 );
						g->verts[v].color[1] =
							PA_Graded( 0.85f, 1 );
						g->verts[v].color[2] =
							PA_Graded( 0.85f, 2 );
						g->verts[v].color[3] = 36;
					}
					pa_numWaterTiles++;
					pa_waterVerts += tileVerts;
				}
			}
			ri.Printf( PRINT_ALL,
				"PA_World: water near grid %s %ix%i "
				"cell %.0f tiles=%i verts=%i\n",
				vol->mat, nx, ny, cell,
				pa_numWaterTiles, pa_waterVerts );
		}
		PA_BakeFoamContour( vol );
	}
	PA_FinishFoam();
}

/* Per-frame ocean animation.  Retail ocean is an FFT heightfield
   (metamaterial ocean, FFT type 2, wave angle 180, amplitude
   0.01, TileRate (10 20 100 150)/(20 40)); GL1 has no FFT pass,
   so approximate the same spectrum analytically: 12 directional
   components clustered shoreward (+x) with Phillips-style
   amplitude falloff (~1/k^2, normalized), deep-water dispersion
   omega = sqrt(g*k) (g = 386 u/s^2 at ~39 u/m), Gerstner
   choppiness (horizontal displacement along each wavevector,
   sharpening crests), slope-vector specular glint against the
   authored sun azimuth, and crest-factor foam folded into the
   glint layer alpha.  Amplitude envelope unchanged from the
   previous 3-sine version (damped in shallows) so the waterline
   behaviour/screenshots stay comparable; what improves is
   directional spread, dispersion (short waves travel faster
   relative to swell), crest shape and glint breakup.
   r_pa_wateranim 2 = legacy 3-sine for A/B screenshots. */
typedef struct { float kx, ky, amp, omega, phase; } paWave_t;
static const paWave_t pa_waves[] = {
	/* kx, ky, amp (sum ~1.30, scaled by envelope), omega, phase */
	{ 0.0045f,  0.0012f, 0.34f, 0.00f, 0.0f },
	{ 0.0060f, -0.0025f, 0.26f, 0.00f, 1.7f },
	{ 0.0080f,  0.0035f, 0.20f, 0.00f, 4.1f },
	{ 0.0110f,  0.0010f, 0.16f, 0.00f, 2.3f },
	{ 0.0130f, -0.0050f, 0.12f, 0.00f, 5.5f },
	{ 0.0170f,  0.0060f, 0.09f, 0.00f, 0.9f },
	{ 0.0210f, -0.0020f, 0.07f, 0.00f, 3.4f },
	{ 0.0260f,  0.0090f, 0.05f, 0.00f, 2.0f },
	{ 0.0320f, -0.0110f, 0.035f, 0.00f, 4.8f },
	{ 0.0090f,  0.0080f, 0.06f, 0.00f, 1.2f },
	{ 0.0150f, -0.0100f, 0.05f, 0.00f, 5.9f },
	{ 0.0400f,  0.0040f, 0.025f, 0.00f, 0.4f },
};
#define PA_NUM_WAVES ( (int)( sizeof( pa_waves ) / sizeof( pa_waves[0] ) ) )
static float pa_waveOmega[PA_NUM_WAVES];
static float pa_waveDir[PA_NUM_WAVES][2];
static void PA_WaterFrame( void ) {
	float t;
	int v;
	if ( !pa_numWaterTiles || !r_pa_wateranim ||
	     !r_pa_wateranim->integer ) {
		return;
	}
	t = ri.Milliseconds() * 0.001f;
	{
		int tile;
		for ( tile = 0; tile < pa_numWaterTiles; tile++ ) {
		{
		const paWaterVol_t *vol =
			&pa_vols[pa_waterTiles[tile].vol];
		/* rotate into the authored wave frame (xmat wave
		   angle; shells shoreward +x, others per data) */
		float ca = vol->waveDir[0], sa = vol->waveDir[1];
		for ( v = 0; v < pa_waterTiles[tile].verts; v++ ) {
			int bv = pa_waterTiles[tile].base + v;
			float ox = pa_waterBase[bv * 3 + 0];
			float oy = pa_waterBase[bv * 3 + 1];
			float wx = ox * ca + oy * sa;
			float wy = -ox * sa + oy * ca;
			float shore = pa_waterBase[bv * 3 + 2];
			float amp = 1.5f + 4.5f * shore;
			float h = 0.0f, chopX = 0.0f, chopY = 0.0f;
			float slopeX = 0.0f, slopeY = 0.0f, glint, crest;
			drawVert_t *dv =
				&pa_waterTiles[tile].nearSurf->verts[v];
			drawVert_t *gv =
				&pa_waterTiles[tile].glintSurf->verts[v];
			if ( r_pa_wateranim->integer == 2 ) {
				/* legacy 3-sine A/B */
				float ph1 = wx * 0.011f + wy * 0.003f - t * 1.6f;
				float ph2 = wx * 0.023f - wy * 0.007f - t * 2.3f;
				float ph3 = wx * 0.005f + wy * 0.009f - t * 0.9f;
				h = amp * ( 0.55f * sinf( ph1 ) +
					0.30f * sinf( ph2 ) +
					0.45f * sinf( ph3 ) );
				slopeX = amp * ( 0.55f * 0.011f * cosf( ph1 ) +
					0.30f * 0.023f * cosf( ph2 ) +
					0.45f * 0.005f * cosf( ph3 ) );
				chopX = h * 0.35f;
			} else {
				int w;
				if ( !pa_waveOmega[0] ) {
					for ( w = 0; w < PA_NUM_WAVES; w++ ) {
						float k = sqrtf(
							pa_waves[w].kx * pa_waves[w].kx +
							pa_waves[w].ky * pa_waves[w].ky );
						pa_waveOmega[w] =
							sqrtf( 386.0f * k ) * 0.55f;
						pa_waveDir[w][0] = pa_waves[w].kx / k;
						pa_waveDir[w][1] = pa_waves[w].ky / k;
					}
				}
				for ( w = 0; w < PA_NUM_WAVES; w++ ) {
					const paWave_t *wv = &pa_waves[w];
					float ph = wv->kx * wx + wv->ky * wy
						- t * pa_waveOmega[w]
						+ wv->phase;
					float s = sinf( ph ), c = cosf( ph );
					float a = amp * wv->amp;
					h += a * s;
					/* Gerstner choppiness Q=0.55 */
					chopX += 0.55f * a * c * pa_waveDir[w][0];
					chopY += 0.55f * a * c * pa_waveDir[w][1];
					slopeX += a * wv->kx * c;
					slopeY += a * wv->ky * c;
				}
			}
			/* glint: slope facing the sun azimuth (pa_toSun
			   xy), plus crest foam where height peaks */
			glint = ( slopeX * pa_toSun[0] +
				slopeY * pa_toSun[1] ) * -14.0f;
			crest = h / ( amp * 1.30f + 0.001f );
			if ( crest > 0.55f ) {
				glint += ( crest - 0.55f ) * 0.45f * shore;
			}
			if ( glint < 0.0f ) glint = 0.0f;
			if ( glint > 1.0f ) glint = 1.0f;
			dv->xyz[2] = pa_waterTiles[tile].z + 1 + h;
			dv->xyz[0] = ox + chopX * ca - chopY * sa;
			dv->xyz[1] = oy + chopX * sa + chopY * ca;
			gv->xyz[2] = pa_waterTiles[tile].z + 2.5f + h;
			gv->xyz[0] = dv->xyz[0];
			gv->xyz[1] = dv->xyz[1];
			gv->color[3] = (byte)( ( 8 + 52 * glint ) *
				( 0.35f + 0.65f * shore ) );
		}
		}
		}
	}
	if ( pa_numFoamChunks && pa_foamBase ) {
		/* Retail wash: 3 sine layers (6.3/9.7/20.9s) move
		   the foam edge landward/back along the gradient;
		   alpha follows the same sum (combined ~0.68 at
		   crest).  Old code pulsed alpha only, edge fixed. */
		float wash = 0.0f;
		int li;
		for ( li = 0; li < 3; li++ ) {
			wash += sinf( t * 6.28318f /
				pa_foamPeriods[li] ) / 3.0f;
		}
		for ( v = 0; v < pa_foamVerts; v++ ) {
			srfTriangles_t *chunk = pa_foamChunks[
				v / ( PA_FOAM_SEGS_PER_CHUNK * 8 ) ];
			int lv = v % ( PA_FOAM_SEGS_PER_CHUNK * 8 );
			float bx = pa_foamBase[v*6+0];
			float by = pa_foamBase[v*6+1];
			float gx = pa_foamBase[v*6+2];
			float gy = pa_foamBase[v*6+3];
			float prof = pa_foamBase[v*6+4];
			float phase = pa_foamBase[v*6+5];
			float w2 = 0.0f;
			float move;
			for ( li = 0; li < 3; li++ ) {
				w2 += sinf( t * 6.28318f /
					pa_foamPeriods[li] - phase ) / 3.0f;
			}
			move = w2 * 55.0f;
			chunk->verts[lv].xyz[0] = bx + gx * move;
			chunk->verts[lv].xyz[1] = by + gy * move;
			chunk->verts[lv].color[3] = (byte)(
				prof * 255 * ( 0.68f + 0.32f * w2 ) );
		}
		(void)wash;
	}
	/* authored surf strip: retail samples the foam texture
	   3x with sine u-offsets (periods 6.3/9.7/20.9s, alpha
	   ~0.68 combined).  Chunks were duplicated per layer at
	   bake; offset each layer's u and breathe its alpha. */
	{
		int c;
		for ( c = 0; c < pa_numSurfChunks; c++ ) {
			srfTriangles_t *s = pa_surfChunks[c];
			int layer = pa_surfLayer[c];
			float ph = t * 6.28318f / pa_foamPeriods[layer];
			float du = -0.25f * sinf( ph );
			float alpha = 0.32f * ( 0.80f + 0.20f *
				sinf( ph - 1.2f ) );
			for ( v = 0; v < s->numVerts; v++ ) {
				if ( pa_surfBaseSt[c] ) {
					s->verts[v].st[0] =
						pa_surfBaseSt[c][v] + du;
				}
				s->verts[v].color[3] =
					(byte)( alpha * 255.0f );
			}
		}
	}
}

/* Bake a mesh honouring triangle groups (per-group material)
   and the bound Model's InitialPlacement.  Toggles:
   r_pa_trigroups 0 = one material for the whole mesh,
   r_pa_initialplacement 0 = file-space bake (pre-2026-12-15). */
static int PA_BakeMeshGroups( const paWldInstance_t *inst,
		const paGr2Model_t *model, const paGr2Mesh_t *mesh,
		const float mIn[16], const byte color[4],
		vec3_t instMin, vec3_t instMax ) {
	float m[16];
	int chunks = 0, gi;
	memcpy( m, mIn, sizeof( m ) );
	if ( fabsf( mesh->mins[0] ) > 2048.0f ||
	     fabsf( mesh->mins[1] ) > 2048.0f ) {
		ri.Printf( PRINT_DEVELOPER,
			"PA_World: far-centre mesh %s bounds "
			"(%.0f %.0f %.0f)-(%.0f %.0f %.0f) instT "
			"(%.0f %.0f %.0f) instOrigin (%.0f %.0f %.0f)\n",
			mesh->name, mesh->mins[0], mesh->mins[1],
			mesh->mins[2], mesh->maxs[0], mesh->maxs[1],
			mesh->maxs[2], mIn[12], mIn[13], mIn[14],
			inst ? inst->origin[0] : 0.0f,
			inst ? inst->origin[1] : 0.0f,
			inst ? inst->origin[2] : 0.0f );
	}
	if ( !r_pa_initialplacement || r_pa_initialplacement->integer ) {
		float ip[12];
		if ( PA_Gr2_MeshPlacementMatrix( model, mesh, ip ) ) {
			float ip16[16], out[16];
			int r, c, k;
			/* World-authored verts: Bataan beach_3 verts
			   already sit at world coords (bounds centre
			   ~(-2367,-5749,970)) and the Model
			   InitialPlacement translation is that same
			   spot, so composing placement on top
			   double-counted it and the shore strip
			   baked ~10k off-map.  When the mesh bounds
			   centre ~= placement translation (and that
			   translation is far from the origin, so
			   ordinary part offsets never qualify),
			   apply the placement INVERSE instead: verts
			   become local, instance matrix places them. */
			{
				float ctr[3], d[3], dist, tmag, rad;
				for ( k = 0; k < 3; k++ ) {
					ctr[k] = 0.5f * ( mesh->mins[k] +
						mesh->maxs[k] );
				}
				d[0] = ctr[0] - ip[3];
				d[1] = ctr[1] - ip[7];
				d[2] = ctr[2] - ip[11];
				/* XY only: placement z is 0 on the
				   beach (verts carry authored height
				   z=970), centre XY matches ipT XY
				   within 116u */
				dist = sqrtf( d[0]*d[0] + d[1]*d[1] );
				tmag = sqrtf( ip[3]*ip[3] + ip[7]*ip[7] );
				rad = 0.5f * sqrtf(
					( mesh->maxs[0] - mesh->mins[0] ) *
					( mesh->maxs[0] - mesh->mins[0] ) +
					( mesh->maxs[1] - mesh->mins[1] ) *
					( mesh->maxs[1] - mesh->mins[1] ) +
					( mesh->maxs[2] - mesh->mins[2] ) *
					( mesh->maxs[2] - mesh->mins[2] ) );
				if ( tmag > 1024.0f ) {
					ri.Printf( PRINT_DEVELOPER,
						"PA_World: placement candidate "
						"%s centre (%.0f %.0f %.0f) ipT "
						"(%.0f %.0f %.0f) dist %.0f rad "
						"%.0f instT (%.0f %.0f %.0f)\n",
						mesh->name, ctr[0], ctr[1],
						ctr[2], ip[3], ip[7], ip[11],
						dist, rad, mIn[12], mIn[13],
						mIn[14] );
				}
				/* Unit-scale guard: Corregidor desk_mp
				   meshes also centre on their placement
				   translation, but their IP linear part
				   carries a non-unit scale/shear and the
				   inverse blew a 62x120 desk up to
				   1680x2715.  Only invert a rigid
				   (rotation/identity) placement, which
				   is the beach_3 case. */
				{
					int rigid = 1, cc;
					for ( cc = 0; cc < 3; cc++ ) {
						float n = sqrtf(
							ip[cc]*ip[cc] +
							ip[4+cc]*ip[4+cc] +
							ip[8+cc]*ip[8+cc] );
						if ( n < 0.9f || n > 1.1f ) {
							rigid = 0;
						}
					}
					if ( !rigid ) {
						dist = 1e30f;
					}
				}
				/* Large-mesh gate: small furniture
				   (Corregidor desk_mp, rad 72) also
				   centres on its placement translation
				   but bakes correctly as-is; inverting
				   it exploded its bounds.  The
				   world-authored double-count is the
				   large shore-strip case (rad 1379). */
				if ( tmag > 1024.0f && rad > 256.0f &&
				     dist < 0.5f * rad ) {
					float a00 = ip[0], a01 = ip[1],
						a02 = ip[2], a10 = ip[4],
						a11 = ip[5], a12 = ip[6],
						a20 = ip[8], a21 = ip[9],
						a22 = ip[10];
					float det = a00 * ( a11*a22 - a12*a21 )
						- a01 * ( a10*a22 - a12*a20 )
						+ a02 * ( a10*a21 - a11*a20 );
					if ( det != 0.0f ) {
						float inv[12];
						inv[0] = ( a11*a22 - a12*a21 ) / det;
						inv[1] = ( a02*a21 - a01*a22 ) / det;
						inv[2] = ( a01*a12 - a02*a11 ) / det;
						inv[4] = ( a12*a20 - a10*a22 ) / det;
						inv[5] = ( a00*a22 - a02*a20 ) / det;
						inv[6] = ( a02*a10 - a00*a12 ) / det;
						inv[8] = ( a10*a21 - a11*a20 ) / det;
						inv[9] = ( a01*a20 - a00*a21 ) / det;
						inv[10] = ( a00*a11 - a01*a10 ) / det;
						inv[3] = -( inv[0]*ip[3] +
							inv[1]*ip[7] +
							inv[2]*ip[11] );
						inv[7] = -( inv[4]*ip[3] +
							inv[5]*ip[7] +
							inv[6]*ip[11] );
						inv[11] = -( inv[8]*ip[3] +
							inv[9]*ip[7] +
							inv[10]*ip[11] );
						memcpy( ip, inv, sizeof( ip ) );
						ri.Printf( PRINT_ALL,
							"PA_World: world-authored "
							"mesh %s centre "
							"(%.0f %.0f %.0f) ~= "
							"placement t, inverse "
							"applied (dist %.0f "
							"rad %.0f)\n",
							mesh->name, ctr[0],
							ctr[1], ctr[2],
							dist, rad );
					}
				}
			}
			memset( ip16, 0, sizeof( ip16 ) );
			for ( r = 0; r < 3; r++ )
				for ( c = 0; c < 3; c++ )
					ip16[c*4+r] = ip[r*4+c];
			ip16[12] = ip[3]; ip16[13] = ip[7];
			ip16[14] = ip[11]; ip16[15] = 1.0f;
			for ( c = 0; c < 4; c++ )
				for ( r = 0; r < 4; r++ ) {
					float sum = 0.0f;
					for ( k = 0; k < 4; k++ )
						sum += m[k*4+r] * ip16[c*4+k];
					out[c*4+r] = sum;
				}
			memcpy( m, out, sizeof( m ) );
		}
	}
	if ( mesh->numGroups <= 1 || !mesh->groups ||
			( r_pa_trigroups && !r_pa_trigroups->integer ) ) {
		int r;
		pa_lmOverrideTex = PA_LmOverrideForMesh( inst,
			mesh, NULL );
		if ( pa_lmOverrideTex ) pa_lmOverrideHits++;
		r = PA_BakeMesh( inst, mesh, m, color,
			PA_MeshShader( mesh ), instMin, instMax,
			0, -1, qtrue );
		pa_lmOverrideTex = NULL;
		return r;
	}
	for ( gi = 0; gi < mesh->numGroups; gi++ ) {
		const paGr2TriGroup_t *gr = &mesh->groups[gi];
		int bi;
		if ( gr->triCount <= 0 ) continue;
		bi = PA_Gr2_GroupBindingIndex( mesh, gr );
		pa_lmOverrideTex = PA_LmOverrideForMesh( inst, mesh,
			bi > 0 ? mesh->materialBindings[bi].name :
				NULL );
		if ( pa_lmOverrideTex ) pa_lmOverrideHits++;
		chunks += PA_BakeMesh( inst, mesh, m, color,
			PA_GroupShader( mesh, gr ), instMin, instMax,
			gr->triFirst, gr->triCount, gi == 0 );
		pa_lmOverrideTex = NULL;
	}
	return chunks;
}

/* Skybox (5 card meshes E/N/S/W/Top), baked scaled around the
   scene.  Not a .wld instance: worldspawn names it exactly
   ("sky_model" "models\SkyBoxes\airfield_skybox1.gr2" on MP maps,
   Shell_start_skybox on the shell); fall back to the
   models/skyboxes/<map>_skybox.gr2 convention when absent. */
static void PA_BakeSkybox( const char *mapName ) {
	char path[MAX_QPATH], base[MAX_QPATH];
	const char *slash = strrchr( mapName, '/' );
	const paGr2Model_t *model;
	float m[16], scale, extent;
	byte color[4] = { 255, 255, 255, 255 };
	vec3_t instMin, instMax;
	int i, chunks = 0;
	path[0] = '\0';
	{
		const char *ents = ri.CM_EntityString();
		const char *sky = ents ? strstr( ents, "\"sky_model\"" ) : NULL;
		if ( sky ) {
			const char *q1 = strchr( sky + 11, '"' );
			const char *q2 = q1 ? strchr( q1 + 1, '"' ) : NULL;
			if ( q1 && q2 && q2 > q1 + 1 &&
				 q2 - q1 - 1 < (int)sizeof( path ) ) {
				memcpy( path, q1 + 1, q2 - q1 - 1 );
				path[q2 - q1 - 1] = '\0';
				for ( i = 0; path[i]; i++ ) {
					if ( path[i] == '\\' ) path[i] = '/';
				}
			}
		}
	}
	if ( !path[0] ) {
		Q_strncpyz( base, slash ? slash + 1 : mapName, sizeof( base ) );
		{
			char *dot = strrchr( base, '.' );
			if ( dot ) *dot = '\0';
		}
		Com_sprintf( path, sizeof( path ),
			"models/skyboxes/%s_skybox.gr2", base );
	}
	model = PA_Gr2_LoadModel( path );
	if ( !model || model->failed || model->numMeshes <= 0 ) {
		ri.Printf( PRINT_ALL, "PA_World: no skybox %s\n", path );
		return;
	}
	extent = model->maxs[0] - model->mins[0];
	if ( model->maxs[1] - model->mins[1] > extent ) {
		extent = model->maxs[1] - model->mins[1];
	}
	if ( extent <= 0 ) extent = 1;
	/* Centre/scale on the baked scene, not the origin at a
	   fixed 15000: Wake/Gavutu span +-16000, so MP cameras
	   stood OUTSIDE the old +-7500 box and saw culled
	   backfaces = near-black sky.  Cover bounds + 4000
	   margin, floor below baked min. */
	{
		float need = 15000.0f, cx = 0.0f, cy = 0.0f;
		/* floor well below water/terrain horizon: cards
		   ending at scene base left a seam line where
		   sky met ocean at grazing angles (shells) */
		float floorZ = strstr( mapName, "dm/" ) ? -2000.0f : -1000.0f;
		/* authored sky_extent (half-extent, MP maps
		   6000..12000) / sky_altitude where present */
		{
			const char *ents = ri.CM_EntityString();
			const char *hit;
			float v;
			if ( ents && ( hit = strstr( ents,
					"\"sky_extent\"" ) ) &&
			     sscanf( hit + 12, " \" %f", &v ) == 1 &&
			     v > 1000.0f && v * 2.0f > need ) {
				need = v * 2.0f;
			}
			if ( ents && ( hit = strstr( ents,
					"\"sky_altitude\"" ) ) &&
			     sscanf( hit + 14, " \" %f", &v ) == 1 &&
			     v > -4000.0f && v < 8000.0f ) {
				/* altitude = card centre height;
				   floor follows from card height
				   (extent z ~ half xy) */
				float fz = v - need * 0.25f;
				if ( fz < floorZ ) floorZ = fz;
			}
		}
		if ( pa_haveBounds ) {
			float ex = pa_bakedMax[0] - pa_bakedMin[0];
			float ey = pa_bakedMax[1] - pa_bakedMin[1];
			float cover = ( ex > ey ? ex : ey ) + 8000.0f;
			if ( cover > need ) need = cover;
			cx = 0.5f * ( pa_bakedMin[0] + pa_bakedMax[0] );
			cy = 0.5f * ( pa_bakedMin[1] + pa_bakedMax[1] );
			if ( pa_bakedMin[2] - 2000.0f < floorZ ) {
				floorZ = pa_bakedMin[2] - 2000.0f;
			}
		}
		scale = need / extent;
		memset( m, 0, sizeof( m ) );
		m[0] = m[5] = m[10] = scale;
		m[12] = cx - 0.5f * ( model->mins[0] + model->maxs[0] ) * scale;
		m[13] = cy - 0.5f * ( model->mins[1] + model->maxs[1] ) * scale;
		m[14] = floorZ - model->mins[2] * scale;
	}
	m[15] = 1.0f;
	instMin[0] = instMin[1] = instMin[2] = 1e30f;
	instMax[0] = instMax[1] = instMax[2] = -1e30f;
	pa_fullbright = qtrue;
	for ( i = 0; i < model->numMeshes; i++ ) {
		const paGr2Mesh_t *mesh = &model->meshes[i];
		int isCol, isLod;
		if ( mesh->hull ||
				PA_MeshFiltered( mesh->name, &isCol, &isLod ) ) {
			continue;
		}
		chunks += PA_BakeMeshGroups( NULL, model, mesh, m, color,
			instMin, instMax );
	}
	pa_fullbright = qfalse;
	ri.Printf( PRINT_ALL, "PA_World: skybox %s meshes=%i chunks=%i "
		"scale=%.2f bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
		path, model->numMeshes, chunks, scale,
		instMin[0], instMin[1], instMin[2],
		instMax[0], instMax[1], instMax[2] );
}

/* Register baked DUKW surfs for per-frame float-anim posing:
   snapshot original world verts + instance matrix inverse. */
static void PA_DukwRegister( const paGr2Model_t *model,
		const float m[16], int surfStart, int surfEnd ) {
	int s;
	float a00 = m[0], a01 = m[1], a02 = m[2];
	float a10 = m[4], a11 = m[5], a12 = m[6];
	float a20 = m[8], a21 = m[9], a22 = m[10];
	float det = a00 * ( a11 * a22 - a12 * a21 )
		- a01 * ( a10 * a22 - a12 * a20 )
		+ a02 * ( a10 * a21 - a11 * a20 );
	float inv[9];
	if ( det == 0.0f ) {
		return;
	}
	inv[0] = ( a11 * a22 - a12 * a21 ) / det;
	inv[1] = ( a02 * a21 - a01 * a22 ) / det;
	inv[2] = ( a01 * a12 - a02 * a11 ) / det;
	inv[3] = ( a12 * a20 - a10 * a22 ) / det;
	inv[4] = ( a00 * a22 - a02 * a20 ) / det;
	inv[5] = ( a02 * a10 - a00 * a12 ) / det;
	inv[6] = ( a10 * a21 - a11 * a20 ) / det;
	inv[7] = ( a01 * a20 - a00 * a21 ) / det;
	inv[8] = ( a00 * a11 - a01 * a10 ) / det;
	for ( s = surfStart; s < surfEnd &&
			pa_numDukwSurfs < PA_MAX_DUKW_SURFS; s++ ) {
		paDukwSurf_t *ds = &pa_dukwSurfs[pa_numDukwSurfs++];
		int v;
		ds->surf = pa_surfs[s].surf;
		ds->model = model;
		memcpy( ds->instM, m, sizeof( ds->instM ) );
		memcpy( ds->invA, inv, sizeof( ds->invA ) );
		ds->orig = (float *)ri.Malloc(
			sizeof( float ) * 6 * ds->surf->numVerts );
		for ( v = 0; v < ds->surf->numVerts; v++ ) {
			memcpy( &ds->orig[v * 6],
				ds->surf->verts[v].xyz,
				3 * sizeof( float ) );
			memcpy( &ds->orig[v * 6 + 3],
				ds->surf->verts[v].normal,
				3 * sizeof( float ) );
		}
	}
	ri.Printf( PRINT_ALL,
		"PA_Dukw: float anim registered, %i surf(s), "
		"model %s bones %i\n",
		pa_numDukwSurfs, model->path, model->numBones );
}

static void PA_DukwFrame( void ) {
	static const paGr2Anim_t *animLight, *animHeavy;
	static float mats[256 * 12];
	const paGr2Anim_t *anim;
	const paGr2Model_t *model;
	int bone = -1, s, v, i;
	float t, maxDisp = 0.0f;
	static int lastLogMs;
	if ( !pa_numDukwSurfs ) {
		return;
	}
	if ( !r_pa_dukwbob || !r_pa_dukwbob->integer ) {
		if ( pa_dukwPosed ) {	/* restore static bake once */
			for ( s = 0; s < pa_numDukwSurfs; s++ ) {
				paDukwSurf_t *ds = &pa_dukwSurfs[s];
				for ( v = 0; v < ds->surf->numVerts; v++ ) {
					memcpy( ds->surf->verts[v].xyz,
						&ds->orig[v * 6],
						3 * sizeof( float ) );
					memcpy( ds->surf->verts[v].normal,
						&ds->orig[v * 6 + 3],
						3 * sizeof( float ) );
				}
			}
			pa_dukwPosed = qfalse;
		}
		return;
	}
	if ( !animLight ) {
		animLight = PA_Gr2_LoadAnim(
			"models/vehicles/DUKW/"
			"DUKW_shell_animFloat_light.gr2" );
		animHeavy = PA_Gr2_LoadAnim(
			"models/vehicles/DUKW/"
			"DUKW_shell_animFloat_heavy.gr2" );
		ri.Printf( PRINT_ALL,
			"PA_Dukw: animFloat light dur %.2f tracks %i "
			"failed %i, heavy dur %.2f failed %i\n",
			animLight->duration, animLight->numTracks,
			animLight->failed, animHeavy->duration,
			animHeavy->failed );
	}
	anim = ( r_pa_dukwbob->integer == 2 && !animHeavy->failed )
		? animHeavy : animLight;
	if ( anim->failed || anim->duration <= 0.0f ) {
		return;
	}
	model = pa_dukwSurfs[0].model;
	if ( model->numBones > 256 ) {
		return;
	}
	for ( i = 0; i < model->numBones; i++ ) {
		if ( !Q_stricmp( model->bones[i].name, "point_root" ) ) {
			bone = i;
			break;
		}
	}
	if ( bone < 0 ) {
		return;
	}
	t = ri.Milliseconds() * 0.001f;
	PA_Gr2_ComputeBoneMatrices( model, anim, t, qtrue, mats );
	{
		const float *sk = &mats[bone * 12];	/* 3x4 col-vector */
		for ( s = 0; s < pa_numDukwSurfs; s++ ) {
			paDukwSurf_t *ds = &pa_dukwSurfs[s];
			const float *m = ds->instM;
			const float *ia = ds->invA;
			for ( v = 0; v < ds->surf->numVerts; v++ ) {
				const float *o = &ds->orig[v * 6];
				float d[3], bind[3], posed[3], world[3];
				float nb[3], np[3], nw[3], len, disp;
				int a;
				/* world -> model bind (row-vector) */
				for ( a = 0; a < 3; a++ ) {
					d[a] = o[a] - m[12 + a];
				}
				bind[0] = d[0] * ia[0] + d[1] * ia[3]
					+ d[2] * ia[6];
				bind[1] = d[0] * ia[1] + d[1] * ia[4]
					+ d[2] * ia[7];
				bind[2] = d[0] * ia[2] + d[1] * ia[5]
					+ d[2] * ia[8];
				/* authored point_root pose */
				for ( a = 0; a < 3; a++ ) {
					posed[a] = sk[a * 4 + 0] * bind[0]
						+ sk[a * 4 + 1] * bind[1]
						+ sk[a * 4 + 2] * bind[2]
						+ sk[a * 4 + 3];
				}
				PA_TransformPoint( m, posed, world );
				memcpy( ds->surf->verts[v].xyz, world,
					3 * sizeof( float ) );
				disp = Distance( world, o );
				if ( disp > maxDisp ) maxDisp = disp;
				/* normal through the same rotations */
				nb[0] = o[3] * ia[0] + o[4] * ia[3]
					+ o[5] * ia[6];
				nb[1] = o[3] * ia[1] + o[4] * ia[4]
					+ o[5] * ia[7];
				nb[2] = o[3] * ia[2] + o[4] * ia[5]
					+ o[5] * ia[8];
				for ( a = 0; a < 3; a++ ) {
					np[a] = sk[a * 4 + 0] * nb[0]
						+ sk[a * 4 + 1] * nb[1]
						+ sk[a * 4 + 2] * nb[2];
				}
				PA_TransformNormal( m, np, nw );
				len = sqrtf( nw[0] * nw[0] + nw[1] * nw[1]
					+ nw[2] * nw[2] );
				if ( len > 0.0001f ) {
					nw[0] /= len; nw[1] /= len;
					nw[2] /= len;
				}
				memcpy( ds->surf->verts[v].normal, nw,
					3 * sizeof( float ) );
			}
		}
	}
	pa_dukwPosed = qtrue;
	if ( ri.Milliseconds() - lastLogMs > 5000 ) {
		lastLogMs = ri.Milliseconds();
		ri.Printf( PRINT_ALL,
			"PA_Dukw: t %.1f maxDisp %.2f units\n",
			t, maxDisp );
	}
}

static void PA_PreloadDynamic( const char *mapName );
static void PA_OccludeStaticProps( void );
static void PA_ShellStateReset( void );
static void PA_DynamicStateReset( void );
static void PA_MergeStaticSurfs( void );

void R_InitPAWorld( const char *mapName ) {
	int numInstances, i;
	/* Every map load flushes the hunk the shell ambient/guys/
	   fade surfaces live on.  Their init was hash-gated on the
	   shell entity string, so returning to the same shell map
	   after a match (Return to Base) reused stale hunk surf
	   pointers from before the match and crashed rendering
	   the shell.  Force a rebuild on every world load. */
	PA_ShellStateReset();
	PA_DynamicStateReset();
	const paWldInstance_t *instances;
	int bakedInstances = 0, skippedMissing = 0, colMeshes = 0, lodMeshes = 0;
	int hiddenBodies = 0, destroyedMeshes = 0, destroyedPrefabs = 0;
	int totalVerts = 0, totalIndexes = 0;
	float maxBoundsDev = 0.0f;
	int boundsOutside = 0;
	int boundsChecked = 0;

	{
		const char *slash = strrchr( mapName, '/' );
		char *dot;
		Q_strncpyz( pa_guyMap, slash ? slash + 1 : mapName,
			sizeof( pa_guyMap ) );
		dot = strrchr( pa_guyMap, '.' );
		if ( dot ) *dot = '\0';
	}
	if ( !r_pa_bodies ) {
		r_pa_bodies = ri.Cvar_Get( "r_pa_bodies", "1", CVAR_CHEAT );
	}
	if ( !r_pa_shadows ) {
		r_pa_shadows = ri.Cvar_Get( "r_pa_shadows", "1", 0 );
		r_drawshadows = ri.Cvar_Get( "r_drawshadows", "1", CVAR_ARCHIVE );
	}
	if ( !r_pa_trigroups ) {
		r_pa_trigroups = ri.Cvar_Get( "r_pa_trigroups", "1", 0 );
	}
	if ( !r_pa_initialplacement ) {
		r_pa_initialplacement = ri.Cvar_Get(
			"r_pa_initialplacement", "1", 0 );
	}
	pa_shadowCount = 0;
	pa_shadowDropped = 0;
	pa_numCand = 0;
	pa_waterZ = -99999.0f;
	if ( !r_pa_wateranim ) {
		r_pa_wateranim = ri.Cvar_Get( "r_pa_wateranim", "1", 0 );
	}
	if ( !r_pa_dukwbob ) {
		r_pa_dukwbob = ri.Cvar_Get( "r_pa_dukwbob", "1", 0 );
	}
	{
		int ds;
		for ( ds = 0; ds < pa_numDukwSurfs; ds++ ) {
			if ( pa_dukwSurfs[ds].orig ) {
				ri.Free( pa_dukwSurfs[ds].orig );
				pa_dukwSurfs[ds].orig = NULL;
			}
		}
		pa_numDukwSurfs = 0;
		pa_dukwPosed = qfalse;
	}
	pa_numSurfs = 0;
	pa_numFoamChunks = 0;
	pa_numWaterTiles = 0;
	pa_waterVerts = pa_foamVerts = 0;
	pa_numVols = 0;
	pa_numFoamSegs = 0;
	if ( pa_foamSeg ) { ri.Free( pa_foamSeg ); pa_foamSeg = NULL; }
	{
		int sc;
		for ( sc = 0; sc < pa_numSurfChunks; sc++ ) {
			if ( pa_surfBaseSt[sc] ) {
				ri.Free( pa_surfBaseSt[sc] );
				pa_surfBaseSt[sc] = NULL;
			}
		}
	}
	pa_numSurfChunks = 0;
	pa_surfFoamShader = NULL;
	memset( pa_terrainH, 0, sizeof( pa_terrainH ) );
	memset( pa_terrainHValid, 0, sizeof( pa_terrainHValid ) );
	pa_numMatShaders = 0;
	pa_texDiffuseOk = pa_texDiffuseMiss = 0;
	pa_texLightmapOk = pa_texLightmapMiss = 0;
	pa_matAssigned = pa_matFlat = 0;
	pa_haveBounds = qfalse;
	{
		/* Load hitches: the Gr2 model/anim cache was cleared
		   every map, re-decoding (incl. Oodle1) every model
		   on each load.  Retain it across maps (models are
		   immutable; guy/vm/body caches already hold model
		   pointers across maps, which the clear dangled).
		   r_pa_cachekeep 0 restores the old behaviour for
		   A/B load timing. */
		static cvar_t *r_pa_cachekeep;
		if ( !r_pa_cachekeep ) {
			r_pa_cachekeep = ri.Cvar_Get(
				"r_pa_cachekeep", "1", 0 );
		}
		if ( !r_pa_cachekeep->integer ) {
			PA_Gr2_ClearCache();
		}
		ri.Printf( PRINT_ALL,
			"PA_Load: map %s cachekeep=%i cachedModels=%i "
			"t=%i\n", mapName, r_pa_cachekeep->integer,
			PA_Gr2_CacheCount(), ri.Milliseconds() );
	}

	pa_lmOverrideTex = NULL;
	pa_lmOverrideHits = 0;
	pa_grade[0] = pa_grade[1] = pa_grade[2] = 1.0f;
	pa_gradeAdd[0] = pa_gradeAdd[1] = pa_gradeAdd[2] = 0.0f;
	pa_gradeSat = 1.0f;
	/* retail defaults; a map without PGlobalLight must not
	   inherit the previous map's sun */
	pa_ambient[0] = pa_ambient[1] = pa_ambient[2] = 0.294f;
	pa_sunColor[0] = 1.0f; pa_sunColor[1] = 1.0f;
	pa_sunColor[2] = 0.941f;
	pa_toSun[0] = -0.557f; pa_toSun[1] = 0.321f;
	pa_toSun[2] = 0.766f;
	pa_insetPatches = 0;
	pa_insetImg[0] = pa_insetImg[1] = pa_insetImg[2] = NULL;
	pa_insetShader[0] = pa_insetShader[1] = pa_insetShader[2] = NULL;
	memset( pa_insetRef, 0, sizeof( pa_insetRef ) );
	memset( pa_insetExt, 0, sizeof( pa_insetExt ) );
	numInstances = PA_Wld_LoadForMap( mapName );
	if ( numInstances <= 0 ) {
		ri.Cvar_SetValue( "pa_world_active", 0 );
		return;	/* AA map: no-op */
	}
	{
		/* external .xmat census once per session: parses
		   every materials/*.xmat into the cache pa_gr2's
		   external fallback reads (489 pak0, 577 merged) */
		static qboolean pa_xmatCensusDone;
		if ( !pa_xmatCensusDone ) {
			pa_xmatCensusDone = qtrue;
			PA_XMat_Census();
		}
	}
	{
		const paWldGlobalLight_t *gl = PA_Wld_GlobalLight();
		if ( gl->valid ) {
			int ch; float len;
			for ( ch = 0; ch < 3; ch++ ) {
				pa_ambient[ch] = gl->ambient[ch];
				pa_sunColor[ch] = gl->sunColor[ch];
				pa_toSun[ch] = -gl->sunDirection[ch];
			}
			len = sqrtf( pa_toSun[0] * pa_toSun[0] +
				pa_toSun[1] * pa_toSun[1] +
				pa_toSun[2] * pa_toSun[2] );
			if ( len > 0.001f ) {
				for ( ch = 0; ch < 3; ch++ ) pa_toSun[ch] /= len;
			}
		}
		/* postfx grade: maps/postfx_scripts/<map>_postfx.scr
		   (shell_start ships as shell_START_postfx.scr) */
		{
			char base[MAX_QPATH], path[MAX_QPATH];
			const char *slash = strrchr( mapName, '/' );
			char *buf = NULL;
			int len = 0, attempt;
			Q_strncpyz( base, slash ? slash + 1 : mapName,
				sizeof( base ) );
			{ char *dot = strrchr( base, '.' );
			  if ( dot ) *dot = '\0'; }
			for ( attempt = 0; attempt < 3 && len <= 0; attempt++ ) {
				char cand[MAX_QPATH];
				int i;
				Q_strncpyz( cand, base, sizeof( cand ) );
				if ( attempt == 1 ) {
					char *us = strrchr( cand, '_' );
					if ( us ) for ( i = 1; us[i]; i++ )
						if ( us[i] >= 'a' && us[i] <= 'z' )
							us[i] -= 'a' - 'A';
				} else if ( attempt == 2 ) {
					for ( i = 0; cand[i]; i++ )
						if ( cand[i] >= 'a' && cand[i] <= 'z' )
							cand[i] -= 'a' - 'A';
				}
				Com_sprintf( path, sizeof( path ),
					"maps/postfx_scripts/%s_postfx.scr", cand );
				len = ri.FS_ReadFile( path, (void **)&buf );
			}
			if ( len > 0 && buf ) {
				char *text = (char *)ri.Malloc( len + 1 );
				const char *mul;
				memcpy( text, buf, len ); text[len] = '\0';
				{
					const char *add = strstr( text,
						"postfx_cc_add" );
					const char *sat = strstr( text,
						"postfx_cc_sat" );
					float a[3], sv;
					if ( add && sscanf( add,
						"postfx_cc_add \" %f %f %f",
						&a[0], &a[1], &a[2] ) == 3 ) {
						/* authored adds are small
						   (+-0.055); retail applies
						   after cc_mul on HDR, fold
						   at half strength LDR */
						pa_gradeAdd[0] = a[0] * 0.5f;
						pa_gradeAdd[1] = a[1] * 0.5f;
						pa_gradeAdd[2] = a[2] * 0.5f;
					}
					if ( sat && sscanf( sat,
						"postfx_cc_sat \" %f",
						&sv ) == 1 && sv > 0.1f &&
					     sv < 2.0f ) {
						pa_gradeSat = sv;
					}
				}
				mul = strstr( text, "postfx_cc_mul" );
				if ( mul ) {
					float g[3];
					if ( sscanf( mul, "postfx_cc_mul \" %f %f %f",
							&g[0], &g[1], &g[2] ) == 3 ) {
						/* GL1 LDR adaptation: retail cc_mul
						   (~0.55) sits on >1 HDR lighting;
						   applied literally here it greys
						   sky/fog.  Keep sourced ratios,
						   normalize max channel to 1
						   (shell_start 1 0.87 0.87). */
						{
							float mx = g[0];
							if ( g[1] > mx ) mx = g[1];
							if ( g[2] > mx ) mx = g[2];
							if ( mx > 0.001f ) {
								pa_grade[0] = g[0] / mx;
								pa_grade[1] = g[1] / mx;
								pa_grade[2] = g[2] / mx;
							}
						}
					}
				}
				ri.Free( text );
				ri.FS_FreeFile( buf );
			}
		}
		/* BSP worldspawn global_light_* is the editor
		   authored sun; .wld PGlobalLight normally mirrors
		   it exactly, but Wake's .wld ships generic
		   0.2/0.8 grey where the BSP authors moonlight
		   233 242 255 / ambient 44 50 68.  Prefer BSP
		   colour/ambient when present (0..255). */
		{
			const char *es = ri.CM_EntityString();
			static const char *sunKeys[2] = {
				"\"global_light_color\"",
				"\"Global_light_color\"" };
			static const char *ambKeys[2] = {
				"\"global_light_ambientcolor\"",
				"\"Global_light_ambientcolor\"" };
			int ki;
			for ( ki = 0; es && ki < 2; ki++ ) {
				const char *hit = strstr( es, sunKeys[ki] );
				float v[3];
				if ( hit && sscanf( hit + strlen( sunKeys[ki] ),
						" \" %f %f %f", &v[0], &v[1],
						&v[2] ) == 3 &&
				     ( v[0] > 1.0f || v[1] > 1.0f ||
				       v[2] > 1.0f ) ) {
					pa_sunColor[0] = v[0] / 255.0f;
					pa_sunColor[1] = v[1] / 255.0f;
					pa_sunColor[2] = v[2] / 255.0f;
					break;
				}
			}
			for ( ki = 0; es && ki < 2; ki++ ) {
				const char *hit = strstr( es, ambKeys[ki] );
				float v[3];
				if ( hit && sscanf( hit + strlen( ambKeys[ki] ),
						" \" %f %f %f", &v[0], &v[1],
						&v[2] ) == 3 &&
				     ( v[0] > 1.0f || v[1] > 1.0f ||
				       v[2] > 1.0f ) ) {
					pa_ambient[0] = v[0] / 255.0f;
					pa_ambient[1] = v[1] / 255.0f;
					pa_ambient[2] = v[2] / 255.0f;
					break;
				}
			}
		}
		ri.Printf( PRINT_ALL, "PA_Light: ambient %.3f %.3f %.3f sun "
			"%.3f %.3f %.3f toSun %.3f %.3f %.3f grade %.3f %.3f %.3f "
			"add %.3f %.3f %.3f sat %.3f\n",
			pa_ambient[0], pa_ambient[1], pa_ambient[2],
			pa_sunColor[0], pa_sunColor[1], pa_sunColor[2],
			pa_toSun[0], pa_toSun[1], pa_toSun[2],
			pa_grade[0], pa_grade[1], pa_grade[2],
			pa_gradeAdd[0], pa_gradeAdd[1], pa_gradeAdd[2],
			pa_gradeSat );
	}
	instances = PA_Wld_GetInstances();
	pa_flatShader = tr.paFlatShader ? tr.paFlatShader : tr.defaultShader;

	for ( i = 0; i < numInstances; i++ ) {
		const paWldInstance_t *inst = &instances[i];
		const paGr2Model_t *model;
		float m[16];
		byte color[4];
		vec3_t instMin, instMax;
		int meshIdx, chunks = 0;
		int dukwSurfStart = -1;

		if ( !inst->model[0] ||
		     !strcmp( inst->className, "WaterObjectDesc" ) ) {
			continue;
		}
		if ( PA_DestroyedPrefabColocated( instances,
				numInstances, i ) ) {
			destroyedPrefabs++;
			ri.Printf( PRINT_ALL,
				"PA_World: destroyed prefab skipped %s "
				"(intact sibling co-located)\n",
				inst->model );
			continue;
		}
		model = PA_Gr2_LoadModel( inst->model );
		if ( !model || model->failed || model->numMeshes <= 0 ) {
			skippedMissing++;
			continue;
		}
		/* Body = mostly-skinned meshes (vertex bone weights) on a
		   large skeleton.  Measured shell_start: body 13/13 meshes
		   skinned, 120 bones; wind-sway bamboo 1/2, 23 bones;
		   beige rocks 2/33, 21 bones; tent/props/vehicles
		   unskinned.  Data-driven, no name list.  These .wld
		   prefabs are the editor representation of character
		   entities (uniqueid matches the BSP animate/actor);
		   retail draws the .hag character, never the prefab, so
		   never bake them (shell guys: PA_ShellGuysFrame). */
		if ( model->numSkinnedMeshes * 2 >= model->numMeshes &&
		     model->totalBones >= 40 ) {
			hiddenBodies++;
			ri.Printf( PRINT_ALL,
				"PA_World: body prefab skipped %s "
				"skinnedMeshes=%i/%i skeletons=%i bones=%i "
				"uniqueid=%i origin=(%.1f %.1f %.1f) "
				"worldBounds=(%.1f %.1f %.1f)-(%.1f %.1f %.1f) "
				"(character entity drawn dynamically)\n",
				inst->model, model->numSkinnedMeshes,
				model->numMeshes, model->numSkeletons,
				model->totalBones, inst->uniqueId,
				inst->origin[0], inst->origin[1],
				inst->origin[2],
				inst->worldMin[0], inst->worldMin[1],
				inst->worldMin[2], inst->worldMax[0],
				inst->worldMax[1], inst->worldMax[2] );
			continue;
		}
		PA_InstanceMatrix( inst, m );
		if ( Q_stristr( inst->model, "dukw_shell_water" ) ) {
			dukwSurfStart = pa_numSurfs;
		}
		PA_ModelTint( inst->model, color );
		instMin[0] = instMin[1] = instMin[2] = 1e30f;
		instMax[0] = instMax[1] = instMax[2] = -1e30f;
		pa_numCand = 0;
		for ( meshIdx = 0; meshIdx < model->numMeshes; meshIdx++ ) {
			const paGr2Mesh_t *mesh = &model->meshes[meshIdx];
			int isCol, isLod;
			if ( mesh->hull ) {
				colMeshes++;
				continue;
			}
			if ( PA_MeshFiltered( mesh->name, &isCol, &isLod ) ) {
				if ( isCol ) colMeshes++;
				if ( isLod ) lodMeshes++;
				continue;
			}
			if ( PA_MeshDestroyedState( model, mesh ) ) {
				destroyedMeshes++;
				continue;
			}
			{
				int surfsBefore = pa_numSurfs;
				byte meshColor[4];
				qboolean isSurf = PA_IsSurfMaterial( mesh );
				memcpy( meshColor, color, sizeof( meshColor ) );
				if ( isSurf ) {
					/* ocean_shore alpha const 0.45;
					   foam texture alpha modulates
					   on top, white-from-alpha in
					   PA_MeshShader */
					meshColor[0] = meshColor[1] =
						meshColor[2] = 255;
					meshColor[3] =
						(byte)( 0.45f * 255.0f );
				}
				chunks += PA_BakeMeshGroups( inst, model, mesh,
					m, meshColor, instMin, instMax );
				if ( isSurf ) {
					/* duplicate into the retail 3
					   sine foam layers */
					int s, layer;
					int n0 = pa_numSurfs;
					for ( s = surfsBefore; s < n0; s++ ) {
						for ( layer = 0; layer < 3;
						      layer++ ) {
							srfTriangles_t *src =
								pa_surfs[s].surf;
							srfTriangles_t *dst = src;
							int vv;
							if ( pa_numSurfChunks >=
							     PA_MAX_SURF_CHUNKS ) {
								break;
							}
							if ( layer > 0 ) {
								paBakedSurf_t *bs;
								PA_GrowSurfs();
								bs = &pa_surfs[pa_numSurfs++];
								dst = (srfTriangles_t *)
									ri.Hunk_Alloc(
									sizeof( *dst ),
									h_low );
								*dst = *src;
								dst->verts = (drawVert_t *)
									ri.Hunk_Alloc(
									sizeof( drawVert_t ) *
									src->numVerts, h_low );
								memcpy( dst->verts, src->verts,
									sizeof( drawVert_t ) *
									src->numVerts );
								dst->indexes = (int *)
									ri.Hunk_Alloc(
									sizeof( int ) *
									src->numIndexes, h_low );
								memcpy( dst->indexes,
									src->indexes,
									sizeof( int ) *
									src->numIndexes );
								bs->surf = dst;
								bs->shader =
									pa_surfs[s].shader;
								VectorCopy( pa_surfs[s].center,
									bs->center );
								bs->radius =
									pa_surfs[s].radius;
							}
							pa_surfLayer[pa_numSurfChunks] =
								layer;
							pa_surfBaseSt[pa_numSurfChunks] =
								(float *)ri.Malloc(
								dst->numVerts *
								sizeof( float ) );
							for ( vv = 0;
							      vv < dst->numVerts;
							      vv++ ) {
								pa_surfBaseSt[
									pa_numSurfChunks][vv] =
									dst->verts[vv].st[0];
							}
							pa_surfChunks[
								pa_numSurfChunks++] = dst;
						}
					}
				}
			}
			totalVerts += mesh->numVerts;
			totalIndexes += mesh->numIndices;
		}
		if ( chunks > 0 ) {
			/* Only prefabs/water carry authored world bounds;
			   oriented/non-oriented groups ship world_min/max
			   as 0 0 0, so deviation there is meaningless. */
			qboolean haveWldBounds =
				( inst->worldMin[0] || inst->worldMin[1] ||
				  inst->worldMin[2] || inst->worldMax[0] ||
				  inst->worldMax[1] || inst->worldMax[2] );
			float dev = haveWldBounds ? 0.0f : -1.0f;
			int a;
			bakedInstances++;
			PA_FlushMeshShadows( inst, instMin, instMax );
			if ( haveWldBounds ) {
				boundsChecked++;
				for ( a = 0; a < 3; a++ ) {
					float d0 = inst->worldMin[a] - instMin[a];
					float d1 = instMax[a] - inst->worldMax[a];
					if ( d0 > dev ) dev = d0;
					if ( d1 > dev ) dev = d1;
				}
				if ( dev > maxBoundsDev ) maxBoundsDev = dev;
				if ( dev > 64.0f ) boundsOutside++;
			}
			ri.Printf( PRINT_ALL,
				"PA_World: baked %s (%s) chunks=%i bakedBounds "
				"(%.0f %.0f %.0f)-(%.0f %.0f %.0f) wldBounds "
				"(%.0f %.0f %.0f)-(%.0f %.0f %.0f) dev=%.0f\n",
				inst->model, inst->className, chunks,
				instMin[0], instMin[1], instMin[2],
				instMax[0], instMax[1], instMax[2],
				inst->worldMin[0], inst->worldMin[1], inst->worldMin[2],
				inst->worldMax[0], inst->worldMax[1], inst->worldMax[2],
				dev );
		}
		if ( dukwSurfStart >= 0 && pa_numSurfs > dukwSurfStart ) {
			PA_DukwRegister( model, m, dukwSurfStart,
				pa_numSurfs );
		}
	}

	if ( pa_numSurfs > 0 && r_pa_debugground && r_pa_debugground->integer ) {
		if ( !PA_BakeTerrain() ) {
			PA_BakeGroundQuad();
		}
		PA_BakeWater( instances, numInstances );
	}
	PA_FlushDeferredShadows();
	ri.Printf( PRINT_ALL,
		"PA_World: %i instances, %i baked, %i missing-model skipped, "
		"%i surfaces, %i verts, %i indexes, COL filtered %i, "
		"LOD filtered %i, bodies hidden %i, destroyed meshes "
		"skipped %i, destroyed prefabs skipped %i, "
		"boundsChecked %i, boundsOutside>64: %i, "
		"maxBoundsDev %.0f\n",
		numInstances, bakedInstances, skippedMissing, pa_numSurfs,
		totalVerts, totalIndexes, colMeshes, lodMeshes, hiddenBodies,
		destroyedMeshes, destroyedPrefabs,
		boundsChecked, boundsOutside, maxBoundsDev );
	ri.Printf( PRINT_ALL, "PA_Shadow: projected shadows %i, "
		"hillshade patches %i (r_pa_shadows %i)\n",
		pa_shadowCount, pa_hillPatches,
		r_pa_shadows ? r_pa_shadows->integer : -1 );
	ri.Printf( PRINT_ALL,
		"PA_World: materials %i generated, %i flat fallback; "
		"diffuse textures %i ok %i missing (placeholder), "
		"lightmaps %i ok %i missing, lum overrides %i/%i applied\n",
		pa_matAssigned, pa_matFlat, pa_texDiffuseOk,
		pa_texDiffuseMiss, pa_texLightmapOk, pa_texLightmapMiss,
		pa_lmOverrideHits, PA_Wld_NumLightOverrides() );
	if ( pa_haveBounds ) {
		ri.Printf( PRINT_ALL,
			"PA_World: baked scene bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
			pa_bakedMin[0], pa_bakedMin[1], pa_bakedMin[2],
			pa_bakedMax[0], pa_bakedMax[1], pa_bakedMax[2] );
	}
	PA_OccludeStaticProps();
	PA_BakeSkybox( mapName );
	PA_MergeStaticSurfs();
	ri.Cvar_SetValue( "pa_world_active", pa_numSurfs > 0 ? 1 : 0 );
	PA_PreloadDynamic( mapName );
	ri.Printf( PRINT_ALL,
		"PA_Load: done %s surfs=%i cachedModels=%i t=%i\n",
		mapName, pa_numSurfs, PA_Gr2_CacheCount(),
		ri.Milliseconds() );
}

int R_PA_WorldActive( void ) {
	return pa_numSurfs > 0 && r_drawpaworld && r_drawpaworld->integer;
}

static void PA_ShellAmbient( void );
static void PA_MapFxFrame( void );
static void PA_ViewModelFrame( void );
static void PA_PlayerBodiesFrame( void );
static void PA_MgTurretFrame( void );
static void PA_SmokeFrame( void );
static void PA_ExplosivesFrame( void );

void R_AddPAWorldSurfaces( void ) {
	int i;
	if ( !pa_numSurfs || !r_drawpaworld || !r_drawpaworld->integer ) {
		return;
	}
	/* Expand visBounds by baked PA bounds (incl. sky cards at
	   +-7500) so SetFarClip's zFar covers them; BSP leaves
	   alone gave zFar ~farplane and clipped the sky to fog
	   colour.  Runs before R_SetupProjection. */
	if ( pa_haveBounds ) {
		int a;
		for ( a = 0; a < 3; a++ ) {
			if ( pa_bakedMin[a] < tr.viewParms.visBounds[0][a] ) {
				tr.viewParms.visBounds[0][a] = pa_bakedMin[a];
			}
			if ( pa_bakedMax[a] > tr.viewParms.visBounds[1][a] ) {
				tr.viewParms.visBounds[1][a] = pa_bakedMax[a];
			}
		}
	}
	PA_WaterFrame();
	PA_DukwFrame();
	tr.currentEntityNum = ENTITYNUM_WORLD;
	tr.shiftedEntityNum = tr.currentEntityNum << QSORT_ENTITYNUM_SHIFT;
	tr.shiftedIsStatic = 0;
	for ( i = 0; i < pa_numSurfs; i++ ) {
		paBakedSurf_t *bs = &pa_surfs[i];
		if ( R_CullPointAndRadius( bs->center, bs->radius ) != CULL_OUT ) {
			R_AddDrawSurf( (surfaceType_t *)bs->surf, bs->shader, 0 );
		}
	}
	PA_ShellAmbient();
	PA_MapFxFrame();
	PA_ViewModelFrame();
	PA_PlayerBodiesFrame();
	PA_MgTurretFrame();
	PA_SmokeFrame();
	PA_ExplosivesFrame();
}

static qboolean PA_ShellCamera( void );

/* r_pa_cam "x y z pitch yaw" cheat override, applied in RE_RenderScene
   after refdef copy.  Empty string = no override. */
void R_PA_ApplyCamOverride( void ) {
	float x, y, z, pitch, yaw;
	vec3_t angles, forward, right, up;
	if ( !r_pa_cam || !r_pa_cam->string[0] ) {
		/* No cheat override: the authored shell camera owns the
		   view on Pacific shell maps. */
		PA_ShellCamera();
		return;
	}
	if ( sscanf( r_pa_cam->string, "%f %f %f %f %f",
				 &x, &y, &z, &pitch, &yaw ) != 5 ) {
		return;
	}
	tr.refdef.vieworg[0] = x;
	tr.refdef.vieworg[1] = y;
	tr.refdef.vieworg[2] = z;
	angles[0] = pitch;
	angles[1] = yaw;
	angles[2] = 0;
	AngleVectors( angles, forward, right, up );
	VectorCopy( forward, tr.refdef.viewaxis[0] );
	VectorScale( right, -1.0f, tr.refdef.viewaxis[1] );
	VectorCopy( up, tr.refdef.viewaxis[2] );
}

/*
===========================================================================
Pacific shell camera (menu stops)

Clean-room reimplementation of the behaviour documented by the retail
shell scripts (shell/0_1_shell_camera.scr, 0_1_shell_hovermenu.scr)
and the .urc stuffcommands, without running Morpheus:

- Camera starts at singleplayer_cam_pos_0 looking at its target,
  then the hovermenu idle timer (which starts at its limit) sends it
  to camera_idle_pos: the resting menu view inside the tent.
- Root-menu clicks set ui_hovertarget to an authored stop entity
  (singleplayer_cam_pos_1 / multiplayer_cam_pos_0 / options_cam_pos_0
  / intelligence_cam_pos_0 / quit_cam_pos_0, hero stops likewise).
  We poll that cvar like hovermenu does, clear it on consume, and
  smooth-fly position + lookat point to the stop (smoothflytoentity).
- While no submenu slot is up, the idle timer counts 500 frames and
  returns the camera to camera_idle_pos (Back behaviour).  A config
  slot of ShellHero returns to singleplayer_cam_pos_1 instead.
- At rest the camera sways gently (cameraidle).
- 30-frame hover debounce between accepted target changes.

Stops/lookats are parsed from the BSP entity string by targetname,
so every shell variant (pearl/guadalcanal/makin/tarawa) works from
its own authored entities.  No func_shellcamera entity = inactive,
so Allied Assault maps are untouched.  r_pa_cam cheat still wins.
r_pa_shellcam 0 disables; r_pa_shellcam_idle sets the idle frame
count (0 = never return, for screenshot harnesses).
===========================================================================
*/

#define PA_SHELLCAM_MAX_ENTS 256

typedef struct {
	char name[64];
	char target[64];
	char classname[64];
	char model[128];	/* model / $mymodel (.hag) */
	vec3_t origin;
	vec3_t angles;
	qboolean hasOrigin;
} paShellEnt_t;

static paShellEnt_t pa_shellEnts[PA_SHELLCAM_MAX_ENTS];
static int pa_numShellEnts;
static qboolean pa_shellCamPresent;
static unsigned pa_shellEntHash;
static qboolean pa_shellCamInit;
static vec3_t pa_camPos, pa_camLook;
static vec3_t pa_camFromPos, pa_camFromLook;
static vec3_t pa_camToPos, pa_camToLook;
static vec3_t pa_camFromDir, pa_camToDir;
static float pa_camFlyAngle;	/* look-direction swing, radians */
static int pa_camFlyStart, pa_camFlyDur;
static qboolean pa_camFlying;
static char pa_camTargetName[64];
static int pa_camIdleFrames;
static int pa_camHoverCooldown;
static cvar_t *r_pa_shellcam;
static cvar_t *r_pa_shellcam_idle;
static cvar_t *r_pa_shellcam_speed;
static cvar_t *r_pa_jeepride;
static cvar_t *pa_uiHovertarget;
static cvar_t *pa_shellmenuSub;
static cvar_t *pa_shellmenuConfig;

static paShellEnt_t *PA_ShellFindEnt( const char *name ) {
	int i;
	if ( !name || !name[0] ) {
		return NULL;
	}
	for ( i = 0; i < pa_numShellEnts; i++ ) {
		if ( !Q_stricmp( pa_shellEnts[i].name, name ) ) {
			return &pa_shellEnts[i];
		}
	}
	return NULL;
}

/* Parse "{ "key" "value" ... }" entities; keep named origins. */
static void PA_ShellParseEnts( const char *ents ) {
	const char *p = ents;
	pa_numShellEnts = 0;
	pa_shellCamPresent = qfalse;
	while ( *p ) {
		paShellEnt_t ent;
		char classname[64] = "";
		if ( *p != '{' ) {
			p++;
			continue;
		}
		p++;
		memset( &ent, 0, sizeof( ent ) );
		while ( *p && *p != '}' ) {
			char key[64], value[128];
			while ( *p && *p != '"' && *p != '}' ) p++;
			if ( *p != '"' ) break;
			p++;
			{
				int n = 0;
				while ( *p && *p != '"' && n < (int)sizeof( key ) - 1 ) {
					key[n++] = *p++;
				}
				key[n] = 0;
				while ( *p && *p != '"' ) p++;
				if ( *p == '"' ) p++;
			}
			while ( *p && *p != '"' && *p != '}' ) p++;
			if ( *p != '"' ) break;
			p++;
			{
				int n = 0;
				while ( *p && *p != '"' && n < (int)sizeof( value ) - 1 ) {
					value[n++] = *p++;
				}
				value[n] = 0;
				while ( *p && *p != '"' ) p++;
				if ( *p == '"' ) p++;
			}
			if ( !Q_stricmp( key, "classname" ) ) {
				Q_strncpyz( classname, value, sizeof( classname ) );
				Q_strncpyz( ent.classname, value,
					sizeof( ent.classname ) );
			} else if ( !Q_stricmp( key, "$mymodel" ) ||
			            !Q_stricmp( key, "model" ) ) {
				Q_strncpyz( ent.model, value, sizeof( ent.model ) );
			} else if ( !Q_stricmp( key, "angles" ) ) {
				sscanf( value, "%f %f %f", &ent.angles[0],
					&ent.angles[1], &ent.angles[2] );
			} else if ( !Q_stricmp( key, "$targetname" ) ||
			            !Q_stricmp( key, "targetname" ) ) {
				Q_strncpyz( ent.name, value, sizeof( ent.name ) );
			} else if ( !Q_stricmp( key, "target" ) ) {
				Q_strncpyz( ent.target, value, sizeof( ent.target ) );
			} else if ( !Q_stricmp( key, "origin" ) ) {
				if ( sscanf( value, "%f %f %f", &ent.origin[0],
				             &ent.origin[1], &ent.origin[2] ) == 3 ) {
					ent.hasOrigin = qtrue;
				}
			}
		}
		while ( *p && *p != '}' ) p++;
		if ( *p == '}' ) p++;
		if ( !Q_stricmp( classname, "func_shellcamera" ) ) {
			pa_shellCamPresent = qtrue;
		}
		if ( ent.name[0] && ent.hasOrigin &&
		     pa_numShellEnts < PA_SHELLCAM_MAX_ENTS &&
		     !PA_ShellFindEnt( ent.name ) ) {
			pa_shellEnts[pa_numShellEnts++] = ent;
		}
	}
}

static qboolean PA_ShellStop( const char *name, vec3_t pos, vec3_t look ) {
	paShellEnt_t *ent = PA_ShellFindEnt( name );
	paShellEnt_t *lookEnt;
	if ( !ent ) {
		return qfalse;
	}
	VectorCopy( ent->origin, pos );
	lookEnt = PA_ShellFindEnt( ent->target );
	if ( lookEnt ) {
		VectorCopy( lookEnt->origin, look );
	} else {
		/* No lookat authored: look along -x from the stop. */
		VectorCopy( pos, look );
		look[0] -= 100.0f;
	}
	return qtrue;
}

static void PA_ShellFlyTo( const char *name, int now ) {
	vec3_t pos, look, delta;
	float dist;
	if ( !PA_ShellStop( name, pos, look ) ) {
		ri.Printf( PRINT_WARNING,
		           "PA_ShellCam: unknown hovertarget '%s', staying\n", name );
		return;
	}
	if ( !Q_stricmp( name, pa_camTargetName ) ) {
		/* already there or already flying there: a re-click
		   must not restart the flight and stall arrival */
		return;
	}
	VectorCopy( pa_camPos, pa_camFromPos );
	VectorCopy( pa_camLook, pa_camFromLook );
	VectorCopy( pos, pa_camToPos );
	VectorCopy( look, pa_camToLook );
	VectorSubtract( pos, pa_camPos, delta );
	dist = VectorLength( delta );
	/* Look swing drives duration too, not just travel distance:
	   intelligence_cam_pos_0 -> multiplayer_cam_pos_0 is only ~82u
	   of travel but a ~165 degree look flip, so a distance-only
	   duration whipped the view around in ~1s.  Retail
	   smoothflytoentity takes no duration argument (shell scripts
	   pass none, no cvar in the exe strings), so this pacing is
	   ours: ~800ms + 10ms/degree of swing, floored by the travel
	   term, scaled by r_pa_shellcam_speed (>1 = slower). */
	VectorSubtract( pa_camFromLook, pa_camFromPos, pa_camFromDir );
	if ( VectorNormalize( pa_camFromDir ) < 0.001f ) {
		VectorSet( pa_camFromDir, -1, 0, 0 );
	}
	VectorSubtract( pa_camToLook, pa_camToPos, pa_camToDir );
	if ( VectorNormalize( pa_camToDir ) < 0.001f ) {
		VectorCopy( pa_camFromDir, pa_camToDir );
	}
	{
		float dot = DotProduct( pa_camFromDir, pa_camToDir );
		float angleDeg, durDist, durAngle, scale;
		if ( dot < -1.0f ) dot = -1.0f;
		if ( dot > 1.0f ) dot = 1.0f;
		pa_camFlyAngle = acos( dot );
		angleDeg = pa_camFlyAngle * 180.0f / M_PI;
		durDist = 1100.0f + dist * 2.2f;
		durAngle = 800.0f + angleDeg * 10.0f;
		scale = r_pa_shellcam_speed ? r_pa_shellcam_speed->value : 1.0f;
		if ( scale < 0.25f ) scale = 0.25f;
		if ( scale > 4.0f ) scale = 4.0f;
		pa_camFlyDur = (int)( ( durDist > durAngle ? durDist : durAngle )
		                      * scale );
		if ( pa_camFlyDur > 4000 ) pa_camFlyDur = 4000;
		if ( pa_camFlyDur < 900 ) pa_camFlyDur = 900;
		pa_camFlyStart = now;
		pa_camFlying = qtrue;
		Q_strncpyz( pa_camTargetName, name, sizeof( pa_camTargetName ) );
		pa_camIdleFrames = 0;
		pa_camHoverCooldown = 30;
		ri.Printf( PRINT_ALL,
		           "PA_ShellCam: fly to %s (%.0f %.0f %.0f) look (%.0f %.0f %.0f) %.0fu %.0fdeg %ims\n",
		           name, pos[0], pos[1], pos[2], look[0], look[1], look[2],
		           dist, angleDeg, pa_camFlyDur );
	}
}

/* Quintic smootherstep: zero velocity AND acceleration at both
   ends, so menu flights ease in/out without the cubic's jerk. */
static float PA_SmoothStep( float t ) {
	if ( t < 0.0f ) t = 0.0f;
	if ( t > 1.0f ) t = 1.0f;
	return t * t * t * ( t * ( t * 6.0f - 15.0f ) + 10.0f );
}

/* Returns qtrue if the shell camera owns the view this frame. */
/* Parse BSP entities once per map (hash of entity string);
   shared by shell camera + shell ambient.  Returns qtrue when a
   func_shellcamera exists (Pacific shell map). */
static qboolean PA_ShellEnsureEnts( void ) {
	const char *ents;
	unsigned hash = 5381;
	int i;
	ents = ri.CM_EntityString();
	if ( !ents || !ents[0] ) {
		return qfalse;
	}
	for ( i = 0; ents[i]; i++ ) {
		hash = hash * 33 + (unsigned char)ents[i];
	}
	if ( hash != pa_shellEntHash ) {
		pa_shellEntHash = hash;
		PA_ShellParseEnts( ents );
		pa_shellCamInit = qfalse;
		PA_ShellStateReset();
		if ( pa_shellCamPresent ) {
			ri.Printf( PRINT_ALL,
			           "PA_ShellCam: func_shellcamera found, %i named entities\n",
			           pa_numShellEnts );
		}
	}
	return pa_shellCamPresent;
}

static qboolean PA_ShellCamera( void ) {
	int i, now;
	vec3_t pos, look, forward, right, up, angles;

	if ( !r_pa_shellcam ) {
		r_pa_shellcam = ri.Cvar_Get( "r_pa_shellcam", "1", 0 );
		/* Default 0: camera stays where the tour stopped
		   (John's ruling); >0 re-enables the idle return
		   to camera_idle_pos after that many frames.  The
		   boot fly-in is unaffected. */
		r_pa_shellcam_idle = ri.Cvar_Get( "r_pa_shellcam_idle", "0", 0 );
		r_pa_shellcam_speed = ri.Cvar_Get( "r_pa_shellcam_speed", "1", CVAR_ARCHIVE );
		/* Cut jeep ride restoration (easter egg, default OFF):
		   retail cut it 09.19.04 (local.firstTime forced 0,
		   Jeep_Drive_Sequence commented out, $player_jeep/
		   $driver/$start_jeep_path entities deleted from the
		   BSP).  Script constants that survive: drive speed
		   200 accel 35, off_jeep_walkto (2402.9 -1137.6
		   536.9), exit smoothfly via (2297 -726 478),
		   driver gag anims + shell_dia_01..04 say/facial.
		   Approximation: camera rides +y into camp at drive
		   speed to off_jeep_walkto, then normal idle fly.
		   No jeep/driver model or dialogue yet. */
		r_pa_jeepride = ri.Cvar_Get( "r_pa_jeepride", "0",
			CVAR_CHEAT );
		pa_uiHovertarget = ri.Cvar_Get( "ui_hovertarget", "", 0 );
		pa_shellmenuSub = ri.Cvar_Get( "shellmenu_sub", "", 0 );
		pa_shellmenuConfig = ri.Cvar_Get( "shellmenu_config", "", 0 );
	}
	if ( !r_pa_shellcam->integer || !R_PA_WorldActive() ) {
		return qfalse;
	}
	if ( !PA_ShellEnsureEnts() ) {
		return qfalse;
	}
	now = ri.Milliseconds();

	if ( !pa_shellCamInit ) {
		/* InitializeShellCamera: start at singleplayer_cam_pos_0;
		   hovermenu idle timer starts at its limit, so the first
		   poll immediately flies to camera_idle_pos. */
		if ( !PA_ShellStop( "singleplayer_cam_pos_0", pa_camPos, pa_camLook ) &&
		     !PA_ShellStop( "camera_idle_pos", pa_camPos, pa_camLook ) ) {
			return qfalse;
		}
		pa_camTargetName[0] = 0;
		pa_camFlying = qfalse;
		pa_camHoverCooldown = 0;
		pa_shellCamInit = qtrue;
		/* a hovertarget set on a previous map (or while the
		   shellcam was disabled) must not fire into this
		   map's intro fly */
		ri.Cvar_Set( "ui_hovertarget", "" );
		if ( r_pa_jeepride && r_pa_jeepride->integer ) {
			/* ride in from south of camp to the script's
			   off_jeep_walkto, looking forward (+y) */
			VectorSet( pa_camPos, 2402.9f, -2400.0f, 536.9f );
			VectorSet( pa_camLook, 2402.9f, -1137.6f, 536.9f );
			VectorCopy( pa_camPos, pa_camFromPos );
			VectorCopy( pa_camLook, pa_camFromLook );
			VectorSet( pa_camToPos, 2402.9f, -1137.6f, 536.9f );
			VectorSet( pa_camToLook, 2297.0f, -726.0f, 478.0f );
			VectorSubtract( pa_camFromLook, pa_camFromPos,
				pa_camFromDir );
			VectorNormalize( pa_camFromDir );
			VectorSubtract( pa_camToLook, pa_camToPos,
				pa_camToDir );
			VectorNormalize( pa_camToDir );
			pa_camFlyAngle = 0.3f;
			/* 1262u at drive speed 200 = 6.3s */
			pa_camFlyDur = 6300;
			pa_camFlyStart = now;
			pa_camFlying = qtrue;
			Q_strncpyz( pa_camTargetName, "jeepride",
				sizeof( pa_camTargetName ) );
			ri.Printf( PRINT_ALL,
				"PA_JeepRide: cut ride restored (gated) "
				"drive 200u/s to off_jeep_walkto, driver "
				"dialogue shell_dia_01..04 stubbed\n" );
		} else {
			PA_ShellFlyTo( "camera_idle_pos", now );
		}
	}

	if ( pa_camHoverCooldown > 0 ) {
		pa_camHoverCooldown--;
	}

	/* hovermenu poll: consume ui_hovertarget */
	if ( pa_uiHovertarget->string[0] && pa_camHoverCooldown == 0 ) {
		char name[64];
		Q_strncpyz( name, pa_uiHovertarget->string, sizeof( name ) );
		ri.Cvar_Set( "ui_hovertarget", "" );
		PA_ShellFlyTo( name, now );
	}

	/* Idle return while no submenu slot is up (Back behaviour). */
	if ( !pa_camFlying && r_pa_shellcam_idle->integer > 0 &&
	     Q_stricmp( pa_camTargetName, "camera_idle_pos" ) ) {
		const char *sub = pa_shellmenuSub->string;
		if ( !sub[0] || !Q_stricmp( sub, "0" ) ||
		     !Q_stricmp( sub, "back" ) ) {
			if ( ++pa_camIdleFrames > r_pa_shellcam_idle->integer ) {
				pa_camIdleFrames = 0;
				if ( !Q_stricmp( pa_shellmenuConfig->string, "ShellHero" ) ) {
					PA_ShellFlyTo( "singleplayer_cam_pos_1", now );
				} else {
					PA_ShellFlyTo( "camera_idle_pos", now );
				}
			}
		} else {
			pa_camIdleFrames = 0;
		}
	}

	if ( pa_camFlying ) {
		float t = (float)( now - pa_camFlyStart ) / (float)pa_camFlyDur;
		float s = PA_SmoothStep( t );
		vec3_t dir;
		for ( i = 0; i < 3; i++ ) {
			pa_camPos[i] = pa_camFromPos[i] +
				( pa_camToPos[i] - pa_camFromPos[i] ) * s;
		}
		/* Slerp the look direction instead of lerping the look
		   point: the authored look points sit at very different
		   ranges (57u vs 174u for intelligence/multiplayer), so
		   a lerped point sweeps past the camera and spikes the
		   angular rate mid-flight -- the whiplash.  Slerp keeps
		   the swing rate proportional to the ease curve. */
		if ( pa_camFlyAngle > 0.001f ) {
			float sinA = sin( pa_camFlyAngle );
			float a = sin( ( 1.0f - s ) * pa_camFlyAngle ) / sinA;
			float b = sin( s * pa_camFlyAngle ) / sinA;
			for ( i = 0; i < 3; i++ ) {
				dir[i] = pa_camFromDir[i] * a + pa_camToDir[i] * b;
			}
		} else {
			VectorCopy( pa_camToDir, dir );
		}
		VectorNormalize( dir );
		VectorMA( pa_camPos, 100.0f, dir, pa_camLook );
		if ( t >= 1.0f ) {
			pa_camFlying = qfalse;
			VectorCopy( pa_camToPos, pa_camPos );
			VectorCopy( pa_camToLook, pa_camLook );
			ri.Printf( PRINT_ALL, "PA_ShellCam: arrived %s\n",
			           pa_camTargetName );
		}
	}

	VectorCopy( pa_camPos, pos );
	VectorCopy( pa_camLook, look );

	/* cameraidle sway at rest: gentle breathing, not a tripod. */
	if ( !pa_camFlying ) {
		float t = now * 0.001f;
		pos[2] += sin( t * 0.9f ) * 1.2f;
		look[0] += sin( t * 0.53f ) * 2.0f;
		look[1] += sin( t * 0.71f + 1.7f ) * 2.0f;
		look[2] += sin( t * 0.9f + 0.6f ) * 1.0f;
	}

	VectorSubtract( look, pos, forward );
	if ( VectorNormalize( forward ) < 0.001f ) {
		return qfalse;
	}
	angles[0] = -asin( forward[2] ) * 180.0f / M_PI;
	angles[1] = atan2( forward[1], forward[0] ) * 180.0f / M_PI;
	angles[2] = 0;
	AngleVectors( angles, forward, right, up );
	VectorCopy( pos, tr.refdef.vieworg );
	VectorCopy( forward, tr.refdef.viewaxis[0] );
	VectorScale( right, -1.0f, tr.refdef.viewaxis[1] );
	VectorCopy( up, tr.refdef.viewaxis[2] );
	return qtrue;
}

/*
===========================================================================
Pacific shell ambient threads (planes + coffee steam)

Clean-room reimplementation of the non-character ambient threads
in the retail shell scripts, mirroring PA_ShellCamera/PA_ShellAudio
until Morpheus shell scripts execute; remove then to avoid doubles:

- shell/shell_global.scr::RunRandomPlanes: cycle plane routes
  right -> left -> middle (first route random 1-2), each
  $plane_startpoint* waitthread DoFlyBy_shell 2500, then
  wait randomint 10 + 25 between flybys.  DoFlyBy spawns the
  startpoint's $mymodel plane at its origin, speed 2500,
  maxturnspeed "30 20 20", node_proximity 3000, autopilot along
  the targeted info_splinepath chain, playsound Dauntless_By01
  on $shell_camera, deletes at destination.  Here: Catmull-Rom
  through the authored spline nodes at 2500 units/s (corner
  cutting ~ node_proximity), bank from turn rate, model from the
  $mymodel .hag's skelmodel.  Flyby sound bridged to the client
  audio starter via the pa_plane_flyby_seq cvar counter.
- Shell_Start.scr::CoffeeSteam: spawn models/fx/coffee_steam.tik
  at $tent gettagposition "tag_coffee".  The .tik originemitter:
  spawnrate 2, life 3, alpha 0.252 white, scale 0.004/scaley 0.002
  growing scalerate 0.08/scaleratey 0.06 (clamped 0.01..0.06
  both axes), accel 0 0 3, friction 0.5, angles crandom 24,
  avelocity crandom 6, fadein 1, fadedelay 1, model
  smoke_dyn_01.spr (smoke_dyn_01.xmat: alpha_blend 1, cull 3,
  stage0 trailingsmoke_alpha, stage2 smoke_trailingsmoke).
  Scale mapping (re-derived 2026-12-14 after the first pass made
  a desk-sized cloud): the inherited AA sprite path
  (tr_sprite.c RB_DrawSprite) sizes a sprite as
  half-extent = (texture_width/2) * ent.scale * spritescale,
  spritescale defaulting to 1.  Both smoke textures are
  128x128, so full puff width = 128*scale units: 1.28 units at
  scalemin, 7.68 at scalemax (50 units/m: a 2.6..15 cm wisp
  over the cup).  The first pass used full width = scale*1000
  (60 units at scalemax) plus an invented 7..10 u/s initial
  rise; the .tik carries no velocity (AA emitter default is
  zero), so motion is accel/friction only: terminal rise
  3/0.5 = 6 u/s, ~12 units over the 3 s life.  Here: billboard
  puffs with those parameters.

Gate: func_shellcamera + PA world, so Allied Assault is untouched.
r_pa_shellambient 0 disables.  r_pa_plane_route 1/2/3 forces a
route (screenshot harness), r_pa_plane_wait overrides the
25-35 s retail gap.  Character/NPC threads are PA_ShellGuysFrame
below, driven from the same ambient frame.
===========================================================================
*/

#define PA_AMB_MAX_NODES 16
#define PA_AMB_MAX_PLANE_SURFS 64
#define PA_AMB_MAX_STEAM 32
/* coffee_steam.tik constants, shared by draw + size-check log
   (SIZE_CHECKS.md contract: emitter line printed from the same
   constants the emitter draws with) */
#define PA_STEAM_TEX_PX 128.0f	/* smoke texture width/height */
#define PA_STEAM_SCALEMAX 0.06f
#define PA_STEAM_ACCEL_Z 3.0f
#define PA_STEAM_FRICTION 0.5f
#define PA_STEAM_LIFE 3.0f

typedef struct {
	srfTriangles_t *surf;
	shader_t *shader;
	float *srcPos;		/* expanded tri verts, model space */
	float *srcNrm;
	int cullMode;		/* embedded cull_mode of source mesh */
	float orient;		/* sum dot(faceN, vertN): winding sign */
	qboolean isProp;
	qboolean windingFixed;
	vec3_t propCenter;
	char meshName[64];
	const paGr2Model_t *skinModel;	/* for Granny skinning */
	const paGr2Mesh_t *skinMesh;
	int *skinVert;		/* source vertex per expanded vert */
	unsigned char *hideVert; /* VM gun: magazine/falseClipJO verts */
} paAmbSurf_t;

typedef struct {
	vec3_t pos, vel;
	float age, life, angle, avel, scale, scaleY;
	qboolean alive;
} paSteam_t;

static cvar_t *r_pa_shellambient;
static cvar_t *r_pa_plane_route;
static cvar_t *r_pa_plane_wait;
static cvar_t *pa_planeFlybySeq;
static unsigned pa_ambHash;
static qboolean pa_ambInit;
static int pa_ambLastMs;

/* plane */
static paAmbSurf_t pa_planeSurfs[PA_AMB_MAX_PLANE_SURFS];
static int pa_numPlaneSurfs;
static vec3_t pa_routeNodes[3][PA_AMB_MAX_NODES];
static int pa_routeNumNodes[3];
static float pa_routeLen[3];
static const char *pa_routeNames[3] = { "right", "left", "middle" };
static int pa_planeRoute;	/* 0 right, 1 left, 2 middle */
static float pa_planeDist;	/* arc length along route */
static qboolean pa_planeFlying;
static int pa_planeNextMs;
static int pa_planeLogMs;
static float pa_propAngle;
static vec3_t pa_planePos, pa_planeFwd;

/* steam */
static qboolean pa_steamOk;
static vec3_t pa_steamOrigin;
static shader_t *pa_steamShader;
static srfTriangles_t *pa_steamSurf;
static paSteam_t pa_steam[PA_AMB_MAX_STEAM];
static float pa_steamAccum;
static unsigned pa_ambRand;

static float PA_AmbRandf( void ) {
	pa_ambRand = pa_ambRand * 1664525u + 1013904223u;
	return (float)( ( pa_ambRand >> 8 ) & 0xffff ) / 65535.0f;
}

/* .hag -> .gr2: parse "path <dir>" + "skelmodel <file>" */
static qboolean PA_HagGr2Path( const char *hagPath, char *out, int outSize ) {
	char norm[MAX_QPATH];
	char *buf = NULL;
	int len, i;
	char dir[MAX_QPATH] = "";
	char skel[MAX_QPATH] = "";
	Q_strncpyz( norm, hagPath, sizeof( norm ) );
	for ( i = 0; norm[i]; i++ ) {
		if ( norm[i] == '\\' ) norm[i] = '/';
	}
	len = ri.FS_ReadFile( norm, (void **)&buf );
	if ( len <= 0 || !buf ) {
		/* fall back to same-name .gr2 */
		char *dot = strrchr( norm, '.' );
		if ( dot ) Q_strncpyz( dot, ".gr2", sizeof( norm ) - ( dot - norm ) );
		Q_strncpyz( out, norm, outSize );
		return qtrue;
	}
	{
		char *text = (char *)ri.Malloc( len + 1 );
		char *p;
		memcpy( text, buf, len );
		text[len] = '\0';
		p = strstr( text, "skelmodel" );
		if ( p ) sscanf( p, " skelmodel %127s", skel );
		p = strstr( text, "\n\tpath " );
		if ( !p ) p = strstr( text, "path " );
		if ( p ) sscanf( p, " path %127s", dir );
		ri.Free( text );
	}
	ri.FS_FreeFile( buf );
	if ( !skel[0] ) return qfalse;
	if ( strchr( skel, '/' ) || !dir[0] ) {
		Q_strncpyz( out, skel, outSize );
	} else {
		Com_sprintf( out, outSize, "%s/%s", dir, skel );
	}
	return qtrue;
}

static srfTriangles_t *PA_AmbNewSurf( int numVerts, int numIndexes ) {
	srfTriangles_t *surf = (srfTriangles_t *)ri.Hunk_Alloc(
		sizeof( *surf ), h_low );
	memset( surf, 0, sizeof( *surf ) );
	surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
	surf->vitaVboSurfIdx = -1;
#endif
	surf->numVerts = numVerts;
	surf->numIndexes = numIndexes;
	surf->verts = (drawVert_t *)ri.Hunk_Alloc(
		sizeof( drawVert_t ) * numVerts, h_low );
	surf->indexes = (int *)ri.Hunk_Alloc(
		sizeof( int ) * numIndexes, h_low );
	memset( surf->verts, 0, sizeof( drawVert_t ) * numVerts );
	surf->bounds[0][0] = surf->bounds[0][1] = surf->bounds[0][2] = -1e6f;
	surf->bounds[1][0] = surf->bounds[1][1] = surf->bounds[1][2] = 1e6f;
	surf->radius = 1e6f;
	return surf;
}

/* Build dynamic surfaces for a model: triangles expanded, chunked
   under tess caps; verts rewritten per frame from srcPos/srcNrm. */
static int PA_AmbBuildModel( const paGr2Model_t *model,
		paAmbSurf_t *surfs, int maxSurfs ) {
	int num = 0, mi;
	for ( mi = 0; mi < model->numMeshes && num < maxSurfs; mi++ ) {
		const paGr2Mesh_t *mesh = &model->meshes[mi];
		int isCol, isLod, tri;
		shader_t *shader;
		if ( mesh->hull || mesh->numVerts <= 0 ||
		     mesh->numIndices < 3 ||
		     PA_MeshFiltered( mesh->name, &isCol, &isLod ) ) {
			continue;
		}
		/* triangle groups: one shader per group range;
		   single-group meshes take the whole range */
		{
		int gi, numGroups = ( mesh->numGroups > 1 && mesh->groups &&
			( !r_pa_trigroups || r_pa_trigroups->integer ) ) ?
			mesh->numGroups : 1;
		for ( gi = 0; gi < numGroups && num < maxSurfs; gi++ ) {
		int triStart = 0, triEnd = mesh->numIndices;
		if ( numGroups > 1 ) {
			triStart = mesh->groups[gi].triFirst * 3;
			triEnd = triStart + mesh->groups[gi].triCount * 3;
			if ( triEnd > mesh->numIndices )
				triEnd = mesh->numIndices;
			shader = PA_GroupShader( mesh, &mesh->groups[gi] );
		} else {
			shader = PA_MeshShader( mesh );
		}
		for ( tri = triStart; tri + 2 < triEnd && num < maxSurfs; ) {
			int chunkTris = ( triEnd - tri ) / 3;
			paAmbSurf_t *as;
			int t, k;
			if ( chunkTris > 512 ) chunkTris = 512;
			as = &surfs[num];
			memset( as, 0, sizeof( *as ) );
			as->surf = PA_AmbNewSurf( chunkTris * 3, chunkTris * 3 );
			as->shader = shader;
			as->cullMode = mesh->cullMode;
			as->orient = 0.0f;
			as->srcPos = (float *)ri.Malloc(
				sizeof( float ) * chunkTris * 9 );
			as->srcNrm = (float *)ri.Malloc(
				sizeof( float ) * chunkTris * 9 );
			as->skinModel = model;
			as->skinMesh = mesh;
			as->skinVert = (int *)ri.Malloc(
				sizeof( int ) * chunkTris * 3 );
			Q_strncpyz( as->meshName, mesh->name,
				sizeof( as->meshName ) );
			as->isProp = ( strstr( mesh->name, "prop" ) ||
				strstr( mesh->name, "Prop" ) ) ? qtrue : qfalse;
			VectorClear( as->propCenter );
			for ( t = 0; t < chunkTris; t++ ) {
				for ( k = 0; k < 3; k++ ) {
					int vi = mesh->indices[tri + t * 3 + k];
					int o = ( t * 3 + k ) * 3;
					drawVert_t *dv =
						&as->surf->verts[t * 3 + k];
					if ( vi < 0 || vi >= mesh->numVerts ) vi = 0;
					as->skinVert[t * 3 + k] = vi;
					memcpy( &as->srcPos[o],
						&mesh->positions[vi * 3],
						sizeof( float ) * 3 );
					if ( mesh->normals ) {
						memcpy( &as->srcNrm[o],
							&mesh->normals[vi * 3],
							sizeof( float ) * 3 );
					} else {
						as->srcNrm[o] = 0;
						as->srcNrm[o+1] = 0;
						as->srcNrm[o+2] = 1;
					}
					if ( mesh->uvs ) {
						dv->st[0] = mesh->uvs[vi * 2];
						dv->st[1] = mesh->uvs[vi * 2 + 1];
					}
					if ( mesh->uv1s ) {
						dv->lightmap[0] = mesh->uv1s[vi * 2];
						dv->lightmap[1] =
							mesh->uv1s[vi * 2 + 1];
					} else {
						dv->lightmap[0] = dv->st[0];
						dv->lightmap[1] = dv->st[1];
					}
					as->surf->indexes[t * 3 + k] = t * 3 + k;
					VectorAdd( as->propCenter,
						&as->srcPos[o], as->propCenter );
				}
			}
			VectorScale( as->propCenter,
				1.0f / ( chunkTris * 3 ), as->propCenter );
			/* winding vs authored normals, model space: a
			   proper-rotation placement (world bake) renders
			   these correct with CT_BACK_SIDED and no index
			   swap, so this sign is the reference; a mirrored
			   placement or an opposite-wound mesh flips it */
			for ( t = 0; t < chunkTris; t++ ) {
				const float *pa = &as->srcPos[( t * 3 ) * 3];
				const float *pb = &as->srcPos[( t * 3 + 1 ) * 3];
				const float *pc = &as->srcPos[( t * 3 + 2 ) * 3];
				const float *na = &as->srcNrm[( t * 3 ) * 3];
				float e1[3], e2[3], fn[3];
				VectorSubtract( pb, pa, e1 );
				VectorSubtract( pc, pa, e2 );
				CrossProduct( e1, e2, fn );
				as->orient += DotProduct( fn, na );
			}
			tri += chunkTris * 3;
			num++;
		}
		}
		}
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: plane mesh %s verts=%i tris=%i "
			"bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f) prop=%i cull=%i\n",
			mesh->name, mesh->numVerts, mesh->numIndices / 3,
			mesh->mins[0], mesh->mins[1], mesh->mins[2],
			mesh->maxs[0], mesh->maxs[1], mesh->maxs[2],
			strstr( mesh->name, "prop" ) ? 1 : 0,
			mesh->cullMode );
	}
	return num;
}

static void PA_AmbInit( void ) {
	int r;
	pa_ambInit = qtrue;
	pa_ambRand = (unsigned)ri.Milliseconds() * 2654435761u + 1;
	pa_planeFlying = qfalse;
	pa_planeNextMs = ri.Milliseconds();	/* first plane immediate */
	pa_planeRoute = (int)( PA_AmbRandf() * 2.0f ); /* randomint 2 + 1 */
	if ( pa_planeRoute > 1 ) pa_planeRoute = 1;
	pa_numPlaneSurfs = 0;
	pa_steamOk = qfalse;
	memset( pa_steam, 0, sizeof( pa_steam ) );
	pa_steamAccum = 0;

	/* routes from $plane_startpoint{right,left,middle} chains */
	for ( r = 0; r < 3; r++ ) {
		char startName[64];
		paShellEnt_t *ent;
		int n = 0, guard;
		Com_sprintf( startName, sizeof( startName ),
			"plane_startpoint%s", pa_routeNames[r] );
		ent = PA_ShellFindEnt( startName );
		pa_routeNumNodes[r] = 0;
		pa_routeLen[r] = 0;
		if ( !ent ) {
			ri.Printf( PRINT_WARNING,
				"PA_ShellAmb: no $%s, route disabled\n",
				startName );
			continue;
		}
		VectorCopy( ent->origin, pa_routeNodes[r][n] ); n++;
		ri.Printf( PRINT_ALL, "PA_ShellAmb:   node %s (%.0f %.0f %.0f) target %s\n",
			ent->name, ent->origin[0], ent->origin[1], ent->origin[2], ent->target );
		for ( guard = 0; guard < PA_AMB_MAX_NODES && ent->target[0];
		      guard++ ) {
			paShellEnt_t *next = PA_ShellFindEnt( ent->target );
			if ( !next || n >= PA_AMB_MAX_NODES ) break;
			VectorCopy( next->origin, pa_routeNodes[r][n] ); n++;
			ri.Printf( PRINT_ALL, "PA_ShellAmb:   node %s (%.0f %.0f %.0f) target %s\n",
				next->name, next->origin[0], next->origin[1], next->origin[2], next->target );
			ent = next;
		}
		pa_routeNumNodes[r] = n;
		{
			int i;
			for ( i = 1; i < n; i++ ) {
				pa_routeLen[r] += Distance(
					pa_routeNodes[r][i],
					pa_routeNodes[r][i-1] );
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: route %s nodes=%i len=%.0f "
			"start (%.0f %.0f %.0f) end (%.0f %.0f %.0f)\n",
			pa_routeNames[r], n, pa_routeLen[r],
			pa_routeNodes[r][0][0], pa_routeNodes[r][0][1],
			pa_routeNodes[r][0][2],
			pa_routeNodes[r][n-1][0], pa_routeNodes[r][n-1][1],
			pa_routeNodes[r][n-1][2] );
		/* plane model from the first startpoint that has one */
		if ( !pa_numPlaneSurfs ) {
			paShellEnt_t *sp = PA_ShellFindEnt( startName );
			char gr2[MAX_QPATH];
			if ( sp && sp->model[0] &&
			     PA_HagGr2Path( sp->model, gr2, sizeof( gr2 ) ) ) {
				const paGr2Model_t *model =
					PA_Gr2_LoadModel( gr2 );
				if ( model && !model->failed ) {
					pa_numPlaneSurfs = PA_AmbBuildModel(
						model, pa_planeSurfs,
						PA_AMB_MAX_PLANE_SURFS );
					ri.Printf( PRINT_ALL,
						"PA_ShellAmb: plane %s -> %s "
						"meshes=%i surfs=%i bounds "
						"(%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
						sp->model, gr2, model->numMeshes,
						pa_numPlaneSurfs,
						model->mins[0], model->mins[1],
						model->mins[2], model->maxs[0],
						model->maxs[1], model->maxs[2] );
				} else {
					ri.Printf( PRINT_WARNING,
						"PA_ShellAmb: plane model %s "
						"failed to load\n", gr2 );
				}
			}
		}
	}

	/* coffee steam at $tent tag_coffee */
	{
		paShellEnt_t *tent = PA_ShellFindEnt( "tent" );
		char gr2[MAX_QPATH];
		if ( tent && tent->model[0] &&
		     PA_HagGr2Path( tent->model, gr2, sizeof( gr2 ) ) ) {
			const paGr2Model_t *model = PA_Gr2_LoadModel( gr2 );
			int b;
			if ( model && !model->failed ) {
				for ( b = 0; b < model->numBones; b++ ) {
					if ( !Q_stricmp( model->bones[b].name,
							"tag_coffee" ) ) {
						float yaw = tent->angles[1] *
							M_PI / 180.0f;
						float c = cosf( yaw );
						float s = sinf( yaw );
						const float *tp =
							model->bones[b].worldPos;
						pa_steamOrigin[0] = tent->origin[0]
							+ tp[0] * c - tp[1] * s;
						pa_steamOrigin[1] = tent->origin[1]
							+ tp[0] * s + tp[1] * c;
						pa_steamOrigin[2] = tent->origin[2]
							+ tp[2];
						pa_steamOk = qtrue;
						ri.Printf( PRINT_ALL,
							"PA_ShellAmb: coffee steam "
							"tag_coffee local "
							"(%.1f %.1f %.1f) tent "
							"(%.0f %.0f %.0f) yaw %.0f "
							"-> world (%.1f %.1f %.1f)\n",
							tp[0], tp[1], tp[2],
							tent->origin[0],
							tent->origin[1],
							tent->origin[2],
							tent->angles[1],
							pa_steamOrigin[0],
							pa_steamOrigin[1],
							pa_steamOrigin[2] );
						break;
					}
				}
				if ( !pa_steamOk ) {
					ri.Printf( PRINT_WARNING,
						"PA_ShellAmb: %s has %i bones, "
						"no tag_coffee; steam off\n",
						gr2, model->numBones );
				}
			}
		} else {
			ri.Printf( PRINT_WARNING,
				"PA_ShellAmb: no $tent entity; steam off\n" );
		}
	}
	if ( pa_steamOk ) {
		image_t *img = PA_FindTex(
			"textures/vfx/environmental/smoke_trailingsmoke.tga" );
		/* SIZE_CHECKS.md rendered-size contract: maxWidth =
		   full puff width at scalemax, maxRise = terminal
		   vz (accel/friction) x life, from draw constants */
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: emitter coffee_steam "
			"maxWidth=%.2f maxRise=%.1f\n",
			PA_STEAM_TEX_PX * PA_STEAM_SCALEMAX,
			PA_STEAM_ACCEL_Z / PA_STEAM_FRICTION
				* PA_STEAM_LIFE );
		pa_steamShader = R_PA_CreateLayerShader(
			"<pa_coffee_steam>", img, 3 );
		pa_steamSurf = PA_AmbNewSurf( PA_AMB_MAX_STEAM * 4,
			PA_AMB_MAX_STEAM * 6 );
		{
			int i;
			for ( i = 0; i < PA_AMB_MAX_STEAM; i++ ) {
				pa_steamSurf->indexes[i*6+0] = i*4+0;
				pa_steamSurf->indexes[i*6+1] = i*4+1;
				pa_steamSurf->indexes[i*6+2] = i*4+2;
				pa_steamSurf->indexes[i*6+3] = i*4+0;
				pa_steamSurf->indexes[i*6+4] = i*4+2;
				pa_steamSurf->indexes[i*6+5] = i*4+3;
			}
		}
	}
}

/* Catmull-Rom position/tangent at arc distance d along a route.
   Segment lengths are chord lengths (approximation is fine at
   flyby scale; retail autopilot + node_proximity 3000 also cuts
   corners rather than hitting every node). */
static void PA_RoutePoint( int route, float d, vec3_t pos, vec3_t fwd ) {
	int n = pa_routeNumNodes[route];
	int i;
	float acc = 0.0f;
	if ( n < 2 ) {
		VectorCopy( pa_routeNodes[route][0], pos );
		VectorSet( fwd, -1, 0, 0 );
		return;
	}
	for ( i = 1; i < n; i++ ) {
		float seg = Distance( pa_routeNodes[route][i],
			pa_routeNodes[route][i-1] );
		if ( d <= acc + seg || i == n - 1 ) {
			float t = seg > 0.0f ? ( d - acc ) / seg : 0.0f;
			const float *p0 = pa_routeNodes[route][i > 1 ? i-2 : 0];
			const float *p1 = pa_routeNodes[route][i-1];
			const float *p2 = pa_routeNodes[route][i];
			const float *p3 = pa_routeNodes[route][i+1 < n ? i+1 : n-1];
			int a;
			if ( t < 0.0f ) t = 0.0f;
			if ( t > 1.0f ) t = 1.0f;
			for ( a = 0; a < 3; a++ ) {
				float t2 = t * t, t3 = t2 * t;
				pos[a] = 0.5f * ( ( 2.0f * p1[a] ) +
					( -p0[a] + p2[a] ) * t +
					( 2.0f*p0[a] - 5.0f*p1[a] +
					  4.0f*p2[a] - p3[a] ) * t2 +
					( -p0[a] + 3.0f*p1[a] -
					  3.0f*p2[a] + p3[a] ) * t3 );
				fwd[a] = 0.5f * ( ( -p0[a] + p2[a] ) +
					2.0f * ( 2.0f*p0[a] - 5.0f*p1[a] +
						4.0f*p2[a] - p3[a] ) * t +
					3.0f * ( -p0[a] + 3.0f*p1[a] -
						3.0f*p2[a] + p3[a] ) * t2 );
			}
			if ( VectorNormalize( fwd ) < 0.001f ) {
				VectorSubtract( p2, p1, fwd );
				VectorNormalize( fwd );
			}
			return;
		}
		acc += seg;
	}
}

static void PA_AmbPlaneFrame( float dt, int now ) {
	vec3_t fwd, right, up, worldUp = { 0, 0, 1 };
	float roll;
	int si, v;
	if ( !pa_planeFlying ) {
		if ( now < pa_planeNextMs || !pa_numPlaneSurfs ) return;
		if ( r_pa_plane_route->integer >= 1 &&
		     r_pa_plane_route->integer <= 3 ) {
			pa_planeRoute = r_pa_plane_route->integer - 1;
		}
		if ( pa_routeNumNodes[pa_planeRoute] < 2 ) {
			pa_planeRoute = ( pa_planeRoute + 1 ) % 3;
			pa_planeNextMs = now + 1000;
			return;
		}
		pa_planeFlying = qtrue;
		pa_planeDist = 0.0f;
		pa_planeLogMs = now;
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: plane flyby route=%s speed=2500 "
			"len=%.0f\n", pa_routeNames[pa_planeRoute],
			pa_routeLen[pa_planeRoute] );
		/* Dauntless_By01 on $shell_camera: bridge to audio */
		ri.Cvar_SetValue( "pa_plane_flyby_seq",
			pa_planeFlybySeq->value + 1.0f );
	}
	pa_planeDist += 2500.0f * dt;
	pa_propAngle += dt * 25.0f;
	if ( pa_planeDist >= pa_routeLen[pa_planeRoute] ) {
		float waitSec = r_pa_plane_wait->value > 0.0f ?
			r_pa_plane_wait->value :
			25.0f + PA_AmbRandf() * 10.0f;
		pa_planeFlying = qfalse;
		pa_planeRoute = ( pa_planeRoute + 1 ) % 3;
		pa_planeNextMs = now + (int)( waitSec * 1000.0f );
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: plane done, next route=%s in %.0fs\n",
			pa_routeNames[pa_planeRoute], waitSec );
		return;
	}
	PA_RoutePoint( pa_planeRoute, pa_planeDist, pa_planePos, fwd );
	VectorCopy( fwd, pa_planeFwd );
	if ( now - pa_planeLogMs >= 2000 ) {
		pa_planeLogMs = now;
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: plane %s at (%.0f %.0f %.0f) "
			"dist %.0f/%.0f\n", pa_routeNames[pa_planeRoute],
			pa_planePos[0], pa_planePos[1], pa_planePos[2],
			pa_planeDist, pa_routeLen[pa_planeRoute] );
	}
	/* basis: model nose +X, span Y, up Z (hag setsize x longest);
	   bank into the turn from tangent change */
	{
		vec3_t ahead, aheadFwd;
		float yawNow = atan2f( fwd[1], fwd[0] );
		float yawAhead, dyaw;
		PA_RoutePoint( pa_planeRoute, pa_planeDist + 1500.0f,
			ahead, aheadFwd );
		yawAhead = atan2f( aheadFwd[1], aheadFwd[0] );
		dyaw = yawAhead - yawNow;
		while ( dyaw > M_PI ) dyaw -= 2.0f * M_PI;
		while ( dyaw < -M_PI ) dyaw += 2.0f * M_PI;
		roll = dyaw * 1.2f;
		if ( roll > 0.6f ) roll = 0.6f;
		if ( roll < -0.6f ) roll = -0.6f;
	}
	CrossProduct( fwd, worldUp, right );
	if ( VectorNormalize( right ) < 0.001f ) {
		VectorSet( right, 0, -1, 0 );
	}
	/* right here is -Y (span direction); model +Y is left */
	CrossProduct( right, fwd, up );
	VectorNormalize( up );
	{
		/* apply roll around fwd to right/up */
		float c = cosf( roll ), s = sinf( roll );
		vec3_t r2, u2;
		VectorScale( right, c, r2 );
		VectorMA( r2, s, up, r2 );
		VectorScale( up, c, u2 );
		VectorMA( u2, -s, right, u2 );
		VectorCopy( r2, right );
		VectorCopy( u2, up );
	}
	for ( si = 0; si < pa_numPlaneSurfs; si++ ) {
		paAmbSurf_t *as = &pa_planeSurfs[si];
		float pc = cosf( pa_propAngle ), ps = sinf( pa_propAngle );
		for ( v = 0; v < as->surf->numVerts; v++ ) {
			const float *sp = &as->srcPos[v * 3];
			const float *sn = &as->srcNrm[v * 3];
			drawVert_t *dv = &as->surf->verts[v];
			float lx = sp[0], ly = sp[1], lz = sp[2];
			float nx = sn[0], ny = sn[1], nz = sn[2];
			int ch;
			if ( as->isProp ) {
				/* spin around fuselage X through prop centre */
				float dy = ly - as->propCenter[1];
				float dz = lz - as->propCenter[2];
				ly = as->propCenter[1] + dy * pc - dz * ps;
				lz = as->propCenter[2] + dy * ps + dz * pc;
				dy = ny; dz = nz;
				ny = dy * pc - dz * ps;
				nz = dy * ps + dz * pc;
			}
			/* local +X nose -> fwd, +Y left -> -right, +Z -> up */
			dv->xyz[0] = pa_planePos[0] + fwd[0]*lx
				- right[0]*ly + up[0]*lz;
			dv->xyz[1] = pa_planePos[1] + fwd[1]*lx
				- right[1]*ly + up[1]*lz;
			dv->xyz[2] = pa_planePos[2] + fwd[2]*lx
				- right[2]*ly + up[2]*lz;
			dv->normal[0] = fwd[0]*nx - right[0]*ny + up[0]*nz;
			dv->normal[1] = fwd[1]*nx - right[1]*ny + up[1]*nz;
			dv->normal[2] = fwd[2]*nx - right[2]*ny + up[2]*nz;
			{
				float lit[3];
				PA_ObjectLight( dv->normal, 1.0f, 1.0f, lit );
				for ( ch = 0; ch < 3; ch++ ) {
					dv->color[ch] = PA_Graded( lit[ch], ch );
				}
			}
			dv->color[3] = 255;
		}
		VectorCopy( pa_planePos, as->surf->localOrigin );
		R_AddDrawSurf( (surfaceType_t *)as->surf, as->shader, 0 );
	}
}

static void PA_AmbSteamFrame( float dt ) {
	vec3_t fwd, right, up;
	int i, alive = 0;
	if ( !pa_steamOk || !pa_steamSurf ) return;
	/* spawnrate 2/s */
	pa_steamAccum += dt * 2.0f;
	while ( pa_steamAccum >= 1.0f ) {
		pa_steamAccum -= 1.0f;
		for ( i = 0; i < PA_AMB_MAX_STEAM; i++ ) {
			if ( !pa_steam[i].alive ) {
				paSteam_t *p = &pa_steam[i];
				p->alive = qtrue;
				p->age = 0.0f;
				p->life = PA_STEAM_LIFE;
				VectorCopy( pa_steamOrigin, p->pos );
				/* .tik has no velocity: AA emitter
				   default is zero, accel/friction
				   authored below do all the motion */
				VectorClear( p->vel );
				p->angle = ( PA_AmbRandf() * 2.0f - 1.0f )
					* 24.0f * M_PI / 180.0f;
				p->avel = ( PA_AmbRandf() * 2.0f - 1.0f )
					* 6.0f * M_PI / 180.0f;
				p->scale = 0.004f;
				p->scaleY = 0.002f;
				break;
			}
		}
	}
	VectorCopy( tr.refdef.viewaxis[0], fwd );
	VectorCopy( tr.refdef.viewaxis[2], up );
	CrossProduct( fwd, up, right );
	VectorNormalize( right );
	CrossProduct( right, fwd, up );
	VectorNormalize( up );
	for ( i = 0; i < PA_AMB_MAX_STEAM; i++ ) {
		paSteam_t *p = &pa_steam[i];
		float sizeX, sizeY, alpha, c, s;
		int k;
		static const float corner[4][2] = {
			{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
		};
		static const float uv[4][2] = {
			{ 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 }
		};
		if ( !p->alive ) {
			/* collapse dead puff to a point */
			for ( k = 0; k < 4; k++ ) {
				drawVert_t *dv = &pa_steamSurf->verts[i*4+k];
				VectorCopy( pa_steamOrigin, dv->xyz );
				dv->color[3] = 0;
			}
			continue;
		}
		p->age += dt;
		if ( p->age >= p->life ) {
			p->alive = qfalse;
			continue;
		}
		alive++;
		p->vel[2] += PA_STEAM_ACCEL_Z * dt;
		{
			float damp = 1.0f - PA_STEAM_FRICTION * dt;
			if ( damp < 0.0f ) damp = 0.0f;
			VectorScale( p->vel, damp, p->vel );
		}
		VectorMA( p->pos, dt, p->vel, p->pos );
		p->angle += p->avel * dt;
		p->scale += 0.08f * dt;			/* scalerate */
		p->scaleY += 0.06f * dt;		/* scaleratey */
		sizeX = p->scale;
		if ( sizeX < 0.01f ) sizeX = 0.01f;	/* scalemin */
		if ( sizeX > PA_STEAM_SCALEMAX ) sizeX = PA_STEAM_SCALEMAX;
		sizeY = p->scaleY;
		if ( sizeY < 0.01f ) sizeY = 0.01f;	/* scaleminy */
		if ( sizeY > PA_STEAM_SCALEMAX ) sizeY = PA_STEAM_SCALEMAX;
		/* AA sprite mapping: half-extent =
		   (128px texture / 2) * scale, spritescale 1.
		   Full width 1.28 -> 7.68 units: small wisp. */
		sizeX *= PA_STEAM_TEX_PX * 0.5f;
		sizeY *= PA_STEAM_TEX_PX * 0.5f;
		alpha = 0.252f;
		if ( p->age < 1.0f ) alpha *= p->age;	/* fadein 1 */
		if ( p->life - p->age < 1.0f ) {
			alpha *= p->life - p->age;	/* fadedelay 1 */
		}
		c = cosf( p->angle );
		s = sinf( p->angle );
		for ( k = 0; k < 4; k++ ) {
			drawVert_t *dv = &pa_steamSurf->verts[i*4+k];
			float lx = corner[k][0] * c - corner[k][1] * s;
			float ly = corner[k][0] * s + corner[k][1] * c;
			dv->xyz[0] = p->pos[0] + right[0]*lx*sizeX
				+ up[0]*ly*sizeY;
			dv->xyz[1] = p->pos[1] + right[1]*lx*sizeX
				+ up[1]*ly*sizeY;
			dv->xyz[2] = p->pos[2] + right[2]*lx*sizeX
				+ up[2]*ly*sizeY;
			dv->st[0] = uv[k][0];
			dv->st[1] = uv[k][1];
			dv->lightmap[0] = uv[k][0];
			dv->lightmap[1] = uv[k][1];
			dv->color[0] = PA_Graded( 1.0f, 0 );
			dv->color[1] = PA_Graded( 1.0f, 1 );
			dv->color[2] = PA_Graded( 1.0f, 2 );
			dv->color[3] = (byte)( alpha * 255.0f );
		}
	}
	(void)alive;
	VectorCopy( pa_steamOrigin, pa_steamSurf->localOrigin );
	R_AddDrawSurf( (surfaceType_t *)pa_steamSurf, pa_steamShader, 0 );
}

/* Shell fade-in: retail shell_run does fadeout .001 then
   fadein 3.5 0 0 0 1 after spawn.  GL1 partial: black quad in
   front of the shell camera, alpha 1 -> 0 over 3.5 s from first
   ambient frame.  r_pa_shellfade 0 disables (screenshot harness).
   postfx grade itself is already folded into vertex colours
   (pa_grade from postfx_cc_mul; cc_add/cc_sat not yet applied --
   census in WORLD_SCRIPT.md), g_mission is set by profile/UI
   code, not here. */
static cvar_t *r_pa_shellfade;
static int pa_fadeStartMs;
static srfTriangles_t *pa_fadeSurf;
static shader_t *pa_fadeShader;
static void PA_ShellFadeFrame( int now ) {
	float t, alpha;
	vec3_t fwd, right, up, center;
	int k;
	static const float corner[4][2] = {
		{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
	};
	if ( !r_pa_shellfade ) {
		r_pa_shellfade = ri.Cvar_Get( "r_pa_shellfade", "1", 0 );
		pa_fadeStartMs = now;
	}
	if ( !r_pa_shellfade->integer ) return;
	t = ( now - pa_fadeStartMs ) * 0.001f;
	if ( t >= 3.5f ) return;
	alpha = 1.0f - t / 3.5f;
	if ( !pa_fadeSurf ) {
		pa_fadeStartMs = now;
		pa_fadeShader = R_PA_CreateLayerShader(
			"<pa_shellfade>", NULL, 3 );
		pa_fadeSurf = PA_AmbNewSurf( 4, 6 );
		pa_fadeSurf->indexes[0] = 0; pa_fadeSurf->indexes[1] = 1;
		pa_fadeSurf->indexes[2] = 2; pa_fadeSurf->indexes[3] = 0;
		pa_fadeSurf->indexes[4] = 2; pa_fadeSurf->indexes[5] = 3;
		ri.Printf( PRINT_ALL,
			"PA_ShellFade: fadein 3.5s from black "
			"(r_pa_shellfade 0 disables)\n" );
	}
	VectorCopy( tr.refdef.viewaxis[0], fwd );
	VectorCopy( tr.refdef.viewaxis[2], up );
	CrossProduct( fwd, up, right );
	VectorNormalize( right );
	CrossProduct( right, fwd, up );
	VectorNormalize( up );
	VectorMA( tr.refdef.vieworg, 10.0f, fwd, center );
	for ( k = 0; k < 4; k++ ) {
		drawVert_t *dv = &pa_fadeSurf->verts[k];
		dv->xyz[0] = center[0] + right[0] * corner[k][0] * 20.0f
			+ up[0] * corner[k][1] * 20.0f;
		dv->xyz[1] = center[1] + right[1] * corner[k][0] * 20.0f
			+ up[1] * corner[k][1] * 20.0f;
		dv->xyz[2] = center[2] + right[2] * corner[k][0] * 20.0f
			+ up[2] * corner[k][1] * 20.0f;
		dv->color[0] = dv->color[1] = dv->color[2] = 0;
		dv->color[3] = (byte)( alpha * 255.0f );
	}
	VectorCopy( center, pa_fadeSurf->localOrigin );
	R_AddDrawSurf( (surfaceType_t *)pa_fadeSurf, pa_fadeShader, 0 );
}

static void PA_ShellGuysFrame( int now, float dt );

/* ---- Map smoke/fog emitters (v.09 item 25) ----
   Retail MP maps get their ambient smoke from global/mp_fx.scr
   (called by the map scripts): $battle_smoke* do_godray
   battlesmoke1*.tik, $low_fog low_fog1.tik, $smoke_fire
   fire_gmc_tko.tik, $smokepillar_grey smoke_pillar1_grey.tik,
   plus Bataan's $smoking_fire* small_smokeMP.tik.  Morpheus
   scripts do not run yet, so mirror those threads here from
   the BSP script_origin targetnames, with the .tik emitter
   constants (alpha/colour/scale/life/velocity).  Remove when
   Morpheus executes mp_fx.scr to avoid doubles.
   r_pa_mapfx 0 disables. */
#define PA_FX_MAX_EMITTERS 128
#define PA_FX_MAX_PARTS 512
/* RB_CheckOverflow drops at verts >= SHADER_MAX_VERTEXES (2048):
   a 512-quad surf is exactly 2048 verts and killed every MP map
   load in v.10 (ERR_DROP on first frame -> stuck load screen).
   Chunk particle surfs at 256 quads (1024 verts). */
#define PA_FX_CHUNK_PARTS 256
#define PA_FX_CHUNKS (PA_FX_MAX_PARTS / PA_FX_CHUNK_PARTS)
enum { PA_FX_BATTLE = 0, PA_FX_LOWFOG, PA_FX_COLUMN, PA_FX_FIRE };
typedef struct {
	vec3_t pos;
	int type;
	float accum;
} paFxEmitter_t;
typedef struct {
	vec3_t pos, vel;
	float age, life, size, grow, alpha, angle, avel;
	float color[3];
	int tex;	/* 0 smoke, 1 low fog */
	qboolean alive;
} paFxPart_t;
static paFxEmitter_t pa_fxEmitters[PA_FX_MAX_EMITTERS];
static int pa_fxNumEmitters;
static paFxPart_t pa_fxParts[PA_FX_MAX_PARTS];
static srfTriangles_t *pa_fxSurf[2][PA_FX_CHUNKS];
static shader_t *pa_fxShader[2];
static unsigned pa_fxHash;
static int pa_fxLastMs;
static cvar_t *r_pa_mapfx;

static int PA_FxTypeForName( const char *name ) {
	if ( !Q_stricmpn( name, "battle_smoke", 12 ) &&
	     !Q_stristr( name, "_old" ) ) return PA_FX_BATTLE;
	if ( !Q_stricmp( name, "low_fog" ) ) return PA_FX_LOWFOG;
	if ( !Q_stricmp( name, "smoke_fire" ) ||
	     !Q_stricmp( name, "smoking_fire" ) ||
	     !Q_stricmp( name, "smoking_fire_column" ) ||
	     !Q_stricmp( name, "smoking_plane" ) ||
	     !Q_stricmp( name, "small_oil_fire" ) ||
	     !Q_stricmp( name, "camp_fire1" ) ) return PA_FX_FIRE;
	if ( !Q_stricmpn( name, "smokepillar", 11 ) ||
	     !Q_stricmp( name, "smoke_pillar_black" ) ||
	     !Q_stricmp( name, "smokeFire_bridge" ) ||
	     !Q_stricmp( name, "railcart_smoke1" ) ) return PA_FX_COLUMN;
	return -1;
}

static void PA_FxSpawn( const paFxEmitter_t *em, float ageFrac ) {
	int i;
	for ( i = 0; i < PA_FX_MAX_PARTS; i++ ) {
		paFxPart_t *p = &pa_fxParts[i];
		float r1 = PA_AmbRandf(), r2 = PA_AmbRandf();
		float r3 = PA_AmbRandf(), r4 = PA_AmbRandf();
		if ( p->alive ) continue;
		memset( p, 0, sizeof( *p ) );
		p->alive = qtrue;
		p->angle = r4 * 6.28318f;
		p->avel = ( r3 - 0.5f ) * 0.1f;
		VectorCopy( em->pos, p->pos );
		switch ( em->type ) {
		case PA_FX_BATTLE:
			/* battlesmoke1: count 15, alpha 0.455 (light
			   variant 0.15), colour 1 .989 .886, scale
			   .5 scalerate 1 lockscale 5, life 25,
			   offsetalongaxis ~+-1000 xy */
			p->pos[0] += ( r1 - 0.5f ) * 1400.0f;
			p->pos[1] += ( r2 - 0.5f ) * 1400.0f;
			p->pos[2] += r3 * 120.0f;
			p->vel[0] = ( r1 - 0.5f ) * 12.0f;
			p->vel[1] = ( r2 - 0.5f ) * 12.0f;
			p->vel[2] = 4.0f + r3 * 4.0f;
			p->life = 25.0f;
			p->size = 48.0f;	/* 128 * scale .5 */
			p->grow = 48.0f;	/* scalerate 1 */
			p->alpha = 0.30f;
			p->color[0] = 1.0f; p->color[1] = 0.989f;
			p->color[2] = 0.886f;
			break;
		case PA_FX_LOWFOG:
			/* low_fog1: count 25, alpha .25, life 25,
			   offset +-400, no velocity */
			p->pos[0] += ( r1 - 0.5f ) * 800.0f;
			p->pos[1] += ( r2 - 0.5f ) * 800.0f;
			p->pos[2] += r3 * 40.0f;
			p->life = 25.0f;
			p->size = 320.0f;
			p->grow = 8.0f;
			p->alpha = 0.25f;
			p->color[0] = 1.0f; p->color[1] = 0.989f;
			p->color[2] = 0.886f;
			p->tex = 1;
			break;
		case PA_FX_FIRE:
			/* fire_gmc/small_smokeMP smoke: alpha .4-.8,
			   grey-brown, rise 12..200 by variant; use
			   column rise 60, scale .5 grow 1, life 7 */
			p->pos[0] += ( r1 - 0.5f ) * 60.0f;
			p->pos[1] += ( r2 - 0.5f ) * 60.0f;
			p->vel[2] = 55.0f + r3 * 45.0f;
			p->vel[0] = 6.0f;
			p->life = 7.0f;
			p->size = 32.0f;
			p->grow = 64.0f;
			p->alpha = 0.40f;
			p->color[0] = 0.45f; p->color[1] = 0.40f;
			p->color[2] = 0.34f;
			break;
		default:	/* PA_FX_COLUMN smoke_pillar1_grey */
			p->pos[0] += ( r1 - 0.5f ) * 60.0f;
			p->pos[1] += ( r2 - 0.5f ) * 60.0f;
			p->vel[2] = 15.0f + r3 * 10.0f;
			p->vel[0] = 2.0f;
			p->life = 7.5f;
			p->size = 32.0f;
			p->grow = 32.0f;
			p->alpha = 0.35f;
			p->color[0] = p->color[1] = 0.333f;
			p->color[2] = 0.344f;
			break;
		}
		if ( ageFrac > 0.0f ) {
			/* prewarm: originspawn count is live at
			   map start in retail, not after a life */
			p->age = ageFrac * p->life;
			VectorMA( p->pos, p->age, p->vel, p->pos );
			p->size += p->grow * p->age;
		}
		return;
	}
}

static void PA_FxInit( const char *ents ) {
	const char *p = ents;
	int i, counts[4] = { 0, 0, 0, 0 };
	pa_fxNumEmitters = 0;
	memset( pa_fxParts, 0, sizeof( pa_fxParts ) );
	while ( *p && pa_fxNumEmitters < PA_FX_MAX_EMITTERS ) {
		char name[64] = "";
		vec3_t origin;
		qboolean hasOrigin = qfalse;
		const char *blockEnd;
		if ( *p != '{' ) { p++; continue; }
		blockEnd = strchr( p, '}' );
		if ( !blockEnd ) break;
		/* scan key/value pairs inside the block */
		{
			const char *q = p;
			while ( q < blockEnd ) {
				char key[64], value[128];
				int n;
				while ( q < blockEnd && *q != '"' ) q++;
				if ( q >= blockEnd ) break;
				q++; n = 0;
				while ( q < blockEnd && *q != '"' &&
						n < (int)sizeof( key ) - 1 ) {
					key[n++] = *q++;
				}
				key[n] = 0;
				if ( q < blockEnd ) q++; /* key close */
				while ( q < blockEnd && *q != '"' ) q++;
				if ( q >= blockEnd ) break;
				q++; n = 0;	/* value open */
				while ( q < blockEnd && *q != '"' &&
						n < (int)sizeof( value ) - 1 ) {
					value[n++] = *q++;
				}
				value[n] = 0;
				if ( q < blockEnd ) q++; /* value close */
				if ( !Q_stricmp( key, "targetname" ) ||
				     !Q_stricmp( key, "$targetname" ) ) {
					Q_strncpyz( name, value,
						sizeof( name ) );
				} else if ( !Q_stricmp( key, "origin" ) ) {
					if ( sscanf( value, "%f %f %f",
						&origin[0], &origin[1],
						&origin[2] ) == 3 ) {
						hasOrigin = qtrue;
					}
				}
			}
		}
		p = blockEnd + 1;
		if ( !name[0] || !hasOrigin ) continue;
		i = PA_FxTypeForName( name );
		if ( i < 0 ) continue;
		VectorCopy( origin, pa_fxEmitters[pa_fxNumEmitters].pos );
		pa_fxEmitters[pa_fxNumEmitters].type = i;
		pa_fxEmitters[pa_fxNumEmitters].accum = 0;
		pa_fxNumEmitters++;
		counts[i]++;
	}
	if ( !pa_fxNumEmitters ) return;
	if ( !pa_fxSurf[0][0] ) {
		image_t *smoke = PA_FindTex(
			"textures/vfx/environmental/smoke_trailingsmoke.tga" );
		image_t *fog = PA_FindTex(
			"textures/vfx/tko/low_fog1.tga" );
		int t, k;
		pa_fxShader[0] = R_PA_CreateLayerShader(
			"<pa_mapfx_smoke>", smoke, 3 );
		pa_fxShader[1] = R_PA_CreateLayerShader(
			"<pa_mapfx_fog>", fog ? fog : smoke, 3 );
		for ( t = 0; t < 2; t++ ) {
			int c;
			for ( c = 0; c < PA_FX_CHUNKS; c++ ) {
				pa_fxSurf[t][c] = PA_AmbNewSurf(
					PA_FX_CHUNK_PARTS * 4,
					PA_FX_CHUNK_PARTS * 6 );
				for ( k = 0; k < PA_FX_CHUNK_PARTS; k++ ) {
					pa_fxSurf[t][c]->indexes[k*6+0] = k*4+0;
					pa_fxSurf[t][c]->indexes[k*6+1] = k*4+1;
					pa_fxSurf[t][c]->indexes[k*6+2] = k*4+2;
					pa_fxSurf[t][c]->indexes[k*6+3] = k*4+0;
					pa_fxSurf[t][c]->indexes[k*6+4] = k*4+2;
					pa_fxSurf[t][c]->indexes[k*6+5] = k*4+3;
				}
			}
		}
	}
	/* prewarm to steady state (capped: battle-smoke origins
	   number in the dozens on Wake, retail count 15 each is
	   mostly off-screen godray sheets; cap total parts) */
	{
		int e, budget = PA_FX_MAX_PARTS;
		for ( e = 0; e < pa_fxNumEmitters && budget > 0; e++ ) {
			int want = pa_fxEmitters[e].type == PA_FX_BATTLE ? 6 :
				pa_fxEmitters[e].type == PA_FX_LOWFOG ? 12 : 16;
			int k;
			for ( k = 0; k < want && budget > 0; k++, budget-- ) {
				PA_FxSpawn( &pa_fxEmitters[e],
					PA_AmbRandf() * 0.9f );
			}
		}
	}
	ri.Printf( PRINT_ALL,
		"PA_MapFx: emitters=%i battle=%i lowfog=%i column=%i "
		"fire=%i (mp_fx.scr mirror, r_pa_mapfx 0 disables)\n",
		pa_fxNumEmitters, counts[0], counts[1], counts[2],
		counts[3] );
}

static void PA_MapFxFrame( void ) {
	const char *ents;
	unsigned hash = 5381;
	int i, now;
	float dt;
	vec3_t fwd, right, up;
	if ( !r_pa_mapfx ) {
		r_pa_mapfx = ri.Cvar_Get( "r_pa_mapfx", "1", 0 );
	}
	if ( !r_pa_mapfx->integer || !R_PA_WorldActive() ) return;
	ents = ri.CM_EntityString();
	if ( !ents || !ents[0] ) return;
	for ( i = 0; ents[i]; i++ ) {
		hash = hash * 33 + (unsigned char)ents[i];
	}
	now = ri.Milliseconds();
	if ( hash != pa_fxHash ) {
		pa_fxHash = hash;
		PA_FxInit( ents );
		pa_fxLastMs = now;
	}
	if ( !pa_fxNumEmitters || !pa_fxSurf[0][0] ) return;
	dt = ( now - pa_fxLastMs ) * 0.001f;
	pa_fxLastMs = now;
	if ( dt < 0.0f ) dt = 0.0f;
	if ( dt > 0.25f ) dt = 0.25f;
	/* respawn at authored rates, capped by part pool */
	for ( i = 0; i < pa_fxNumEmitters; i++ ) {
		paFxEmitter_t *em = &pa_fxEmitters[i];
		float rate = em->type == PA_FX_BATTLE ? 0.25f :
			em->type == PA_FX_LOWFOG ? 0.5f : 2.5f;
		em->accum += dt * rate;
		while ( em->accum >= 1.0f ) {
			em->accum -= 1.0f;
			PA_FxSpawn( em, 0.0f );
		}
	}
	VectorCopy( tr.refdef.viewaxis[0], fwd );
	VectorCopy( tr.refdef.viewaxis[2], up );
	CrossProduct( fwd, up, right );
	VectorNormalize( right );
	CrossProduct( right, fwd, up );
	VectorNormalize( up );
	{
		int slot[2] = { 0, 0 };
		static const float corner[4][2] = {
			{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
		};
		static const float uv[4][2] = {
			{ 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 }
		};
		for ( i = 0; i < PA_FX_MAX_PARTS; i++ ) {
			paFxPart_t *pt = &pa_fxParts[i];
			float alpha, size, c, s;
			int k, base;
			if ( !pt->alive ) continue;
			pt->age += dt;
			if ( pt->age >= pt->life ) {
				pt->alive = qfalse;
				continue;
			}
			VectorMA( pt->pos, dt, pt->vel, pt->pos );
			pt->size += pt->grow * dt;
			if ( pt->size > 384.0f ) pt->size = 384.0f;
			pt->angle += pt->avel * dt;
			alpha = pt->alpha;
			if ( pt->age < 2.0f ) alpha *= pt->age * 0.5f;
			if ( pt->life - pt->age < 2.0f ) {
				alpha *= ( pt->life - pt->age ) * 0.5f;
			}
			size = pt->size * 0.5f;
			c = cosf( pt->angle );
			s = sinf( pt->angle );
			base = slot[pt->tex]++;
			for ( k = 0; k < 4; k++ ) {
				drawVert_t *dv =
					&pa_fxSurf[pt->tex][base / PA_FX_CHUNK_PARTS]
						->verts[(base % PA_FX_CHUNK_PARTS)*4+k];
				float lx = corner[k][0] * c -
					corner[k][1] * s;
				float ly = corner[k][0] * s +
					corner[k][1] * c;
				dv->xyz[0] = pt->pos[0] + right[0]*lx*size
					+ up[0]*ly*size;
				dv->xyz[1] = pt->pos[1] + right[1]*lx*size
					+ up[1]*ly*size;
				dv->xyz[2] = pt->pos[2] + right[2]*lx*size
					+ up[2]*ly*size;
				dv->st[0] = uv[k][0];
				dv->st[1] = uv[k][1];
				dv->lightmap[0] = uv[k][0];
				dv->lightmap[1] = uv[k][1];
				dv->color[0] = PA_Graded( pt->color[0], 0 );
				dv->color[1] = PA_Graded( pt->color[1], 1 );
				dv->color[2] = PA_Graded( pt->color[2], 2 );
				dv->color[3] = (byte)( alpha * 255.0f );
			}
		}
		for ( i = 0; i < 2; i++ ) {
			int k, c;
			/* collapse unused slots */
			for ( k = slot[i]; k < PA_FX_MAX_PARTS; k++ ) {
				int v;
				for ( v = 0; v < 4; v++ ) {
					drawVert_t *dv =
						&pa_fxSurf[i][k / PA_FX_CHUNK_PARTS]
							->verts[(k % PA_FX_CHUNK_PARTS)*4+v];
					VectorCopy( tr.refdef.vieworg,
						dv->xyz );
					dv->color[3] = 0;
				}
			}
			for ( c = 0; c < PA_FX_CHUNKS; c++ ) {
				if ( slot[i] > c * PA_FX_CHUNK_PARTS ) {
					VectorCopy( tr.refdef.vieworg,
						pa_fxSurf[i][c]->localOrigin );
					R_AddDrawSurf(
						(surfaceType_t *)pa_fxSurf[i][c],
						pa_fxShader[i], 0 );
				}
			}
		}
	}
}

static void PA_ShellAmbient( void ) {
	int now;
	float dt;
	if ( !r_pa_shellambient ) {
		r_pa_shellambient = ri.Cvar_Get( "r_pa_shellambient", "1", 0 );
		r_pa_plane_route = ri.Cvar_Get( "r_pa_plane_route", "0",
			CVAR_CHEAT );
		r_pa_plane_wait = ri.Cvar_Get( "r_pa_plane_wait", "0",
			CVAR_CHEAT );
		pa_planeFlybySeq = ri.Cvar_Get( "pa_plane_flyby_seq", "0", 0 );
	}
	if ( !r_pa_shellambient->integer || !R_PA_WorldActive() ) {
		return;
	}
	if ( !PA_ShellEnsureEnts() ) {
		return;
	}
	now = ri.Milliseconds();
	if ( !pa_ambInit || pa_ambHash != pa_shellEntHash ) {
		pa_ambHash = pa_shellEntHash;
		PA_AmbInit();
		pa_ambLastMs = now;
	}
	dt = ( now - pa_ambLastMs ) * 0.001f;
	pa_ambLastMs = now;
	if ( dt < 0.0f ) dt = 0.0f;
	if ( dt > 0.25f ) dt = 0.25f;	/* hitches: don't teleport */
	PA_AmbPlaneFrame( dt, now );
	PA_AmbSteamFrame( dt );
	PA_ShellGuysFrame( now, dt );
	PA_ShellFadeFrame( now );
}


/*
===========================================================================
Pacific shell guys (menu NPCs), retail-matched from data.

Clean-room reimplementation of the shell NPC threads in the retail
maps/shell_*.scr scripts, mirroring PA_ShellCamera/PA_ShellAmbient
until Morpheus shell scripts execute; remove then to avoid doubles.
Stock truth is derived from the patched-retail data (no retail
reference frames in the sandbox):

- Who/where/facing: BSP animate/actor entities ($willy/$jimmy/
  $frank/$mp1..$mp4) with their .hag model, origin and angles.  The
  .wld GrannyPrefab body instances at the same spots (uniqueid ==
  entity uniqueid) are the editor representation of those entities;
  the bake skips them and the guys are drawn here, skinned.
- Model/textures: the entity .hag resolved through its $include
  chain and $defines (allied_cases.hi defaults: MediumHBT body,
  $character$ head, M1 helmet submodel, material diffuse overrides
  LOD0_body/arm/head/eye/gear).  initShellCharacter (shell_global
  .scr) hidejoint JO_helmet + every prop joint, so most guys draw
  body+head only; the makin guards and tarawa frank are not
  initShellCharacter'd in their scripts and keep helmet/gear.
- Animation: the script thread per guy (laydownreadingcycle,
  writinglettercycle, situpcycle, lookingAtCards idles/reactions/
  transitions, scrubbinghelmetcycle, polishriflecycle, guard
  cycles, praycycle, sadguycycle, sippingcoffeecycle,
  pickingfeetcycle, cleanglassescycle, sleepcycles, card thrower,
  guadalcanal walker) resolved through the retail action tree
  models/characters/animation/shell_animations.hat (random weighted
  / sequence groups, rate), played full-body with a short crossfade
  between leaves (retail transitions are pop/smooth per .hat; the
  0.25 s blend is ours).
- Props: InitNPCs attachmodel lines (magazine/paperpad JO_gun,
  pen/cards/coffee cup JO_prop, helmet-for-polishing JO_prop,
  carbine/glasses JO_gun, card deck JO_gun + single card JO_prop
  during throws), attached at the posed joint like the third-person
  weapon.  Makin guards carry their actor gun (M1 Carbine).
- r_pa_bodies (Menu Models, archived) defaults ON like retail;
  0 hides the guys.  Dialogue/lip/facial and table-knock sounds
  remain stubs (no shell dialogue runs until Morpheus does).
===========================================================================
*/

#define PA_GUY_MAX 8
#define PA_GUY_MAX_PARTS 4
#define PA_GUY_PART_SURFS 64
#define PA_GUY_MAX_PROPS 3
#define PA_GUY_PROP_SURFS 32
#define PA_GUY_QUEUE 24

enum { PA_GUY_CYCLE = 0, PA_GUY_CARD, PA_GUY_THROW, PA_GUY_WALKER };

typedef struct {
	const char *map, *name, *alias;
	int kind, card;
	qboolean hideGear;	/* initShellCharacter in the script */
	const char *prop[PA_GUY_MAX_PROPS];
	const char *bone[PA_GUY_MAX_PROPS];
} paGuyDef_t;

static const paGuyDef_t pa_guyDefs[] = {
	/* maps/shell_start.scr InitNPCs + runWilly/runJimmy/runFrank/
	   RunMP1/RunMP2 */
	{ "shell_start", "willy", "laydownreadingcycle", PA_GUY_CYCLE, 0,
	  qtrue, { "models/Shell/Common/Shell_Magazine.gr2" },
	  { "JO_gun" } },
	{ "shell_start", "jimmy", "writinglettercycle", PA_GUY_CYCLE, 0,
	  qtrue, { "models/Shell/Common/Shell_PaperPad.gr2",
		   "models/Shell/Common/Shell_Pen.gr2" },
	  { "JO_gun", "JO_prop" } },
	{ "shell_start", "frank", "situpcycle", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_start", "mp1", NULL, PA_GUY_CARD, 1,
	  qtrue, { "models/Shell/Common/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	{ "shell_start", "mp2", NULL, PA_GUY_CARD, 2,
	  qtrue, { "models/Shell/Common/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	/* maps/shell_makin.scr: guards keep props (initShellCharacter
	   commented out, "we want these guys to have props") */
	{ "shell_makin", "willy", "sitandreadCenterfoldcycle",
	  PA_GUY_CYCLE, 0, qtrue,
	  { "models/Shell/Common/Shell_Magazine.gr2" }, { "JO_gun" } },
	{ "shell_makin", "jimmy", "scrubbinghelmetcycle", PA_GUY_CYCLE,
	  0, qtrue,
	  { "models/shell/common/Shell_helmet_for_polishing.gr2" },
	  { "JO_prop" } },
	{ "shell_makin", "frank", "polishriflecycle", PA_GUY_CYCLE, 0,
	  qtrue, { "models/weapons/m1_carbine/m1_carbine.gr2" },
	  { "JO_gun" } },
	{ "shell_makin", "mp1", "shell_guard_cycle1", PA_GUY_CYCLE, 0,
	  qfalse, { "models/weapons/m1_carbine/m1_carbine.gr2" },
	  { "JO_gun" } },
	{ "shell_makin", "mp2", "shell_guard_cycle2", PA_GUY_CYCLE, 0,
	  qfalse, { "models/weapons/m1_carbine/m1_carbine.gr2" },
	  { "JO_gun" } },
	/* maps/shell_guadalcanal.scr (no frank entity/thread) */
	{ "shell_guadalcanal", "willy", "pickingfeetcycle",
	  PA_GUY_CYCLE, 0, qtrue, { NULL }, { NULL } },
	{ "shell_guadalcanal", "jimmy", "cleanglassescycle",
	  PA_GUY_CYCLE, 0, qtrue,
	  { "models/props/glasses/Glasses.gr2" }, { "JO_gun" } },
	{ "shell_guadalcanal", "mp1", NULL, PA_GUY_CARD, 1, qtrue,
	  { "models/mission1/manmade/shell/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	{ "shell_guadalcanal", "mp2", NULL, PA_GUY_CARD, 2, qtrue,
	  { "models/mission1/manmade/shell/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	{ "shell_guadalcanal", "mp3", NULL, PA_GUY_CARD, 3, qtrue,
	  { "models/mission1/manmade/shell/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	{ "shell_guadalcanal", "mp4", "shell_slow_walkF", PA_GUY_WALKER,
	  0, qtrue, { "models/weapons/m1_carbine/m1_carbine.gr2" },
	  { "JO_backpack" } },
	/* maps/shell_tarawa.scr: frank not initShellCharacter'd */
	{ "shell_tarawa", "willy", "praycycle", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_tarawa", "jimmy", "sadguycycle", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_tarawa", "frank", "sippingcoffeecycle", PA_GUY_CYCLE,
	  0, qfalse, { "models/props/coffee_cup/Coffee_Cup.gr2" },
	  { "JO_prop" } },
	{ "shell_tarawa", "mp1", NULL, PA_GUY_CARD, 1, qtrue,
	  { "models/Shell/Common/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	{ "shell_tarawa", "mp2", NULL, PA_GUY_CARD, 2, qtrue,
	  { "models/Shell/Common/Shell_PlayingCards.gr2" },
	  { "JO_prop" } },
	/* maps/shell_pearl.scr: willy=Jimmy hag sleeping, mp3 throws
	   cards at the hat (deck JO_gun, single card JO_prop while
	   throwing per shell_animations.hat server events) */
	{ "shell_pearl", "willy", "sleepcycle01", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_pearl", "frank", "sleepcycle03", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_pearl", "mp1",
	  "Shell_0_30_sleepingAtTableHeadInArms_idle_01", PA_GUY_CYCLE,
	  0, qtrue, { NULL }, { NULL } },
	{ "shell_pearl", "mp2",
	  "Shell_0_32_sleepingAtTableHeadBack_idle", PA_GUY_CYCLE, 0,
	  qtrue, { NULL }, { NULL } },
	{ "shell_pearl", "mp3", NULL, PA_GUY_THROW, 0, qtrue,
	  { "models/Shell/Common/Shell_CardToss_Deck.gr2",
	    "models/Shell/Common/Shell_CardToss_Single.gr2" },
	  { "JO_gun", "JO_prop" } },
};

/* ---- retail .hat action tree (shell_animations.hat) ---- */
#define PA_HAT_MAX 192
#define PA_HAT_CHILDREN 32
typedef struct {
	char name[96];
	char file[MAX_QPATH];	/* leaf only */
	float rate;
	qboolean loop;
	int kind;		/* 0 leaf, 1 random, 2 sequence */
	char child[PA_HAT_CHILDREN][96];
	float weight[PA_HAT_CHILDREN];
	int numChild;
	const paGr2Anim_t *anim;
} paHatAnim_t;
static paHatAnim_t pa_hat[PA_HAT_MAX];
static int pa_numHat;
static qboolean pa_hatInit;

static paHatAnim_t *PA_HatFind( const char *name ) {
	int i;
	for ( i = 0; i < pa_numHat; i++ ) {
		if ( !Q_stricmp( pa_hat[i].name, name ) ) {
			return &pa_hat[i];
		}
	}
	return NULL;
}

static char *PA_GuyTrim( char *s ) {
	char *e;
	while ( *s == ' ' || *s == '\t' || *s == '\r' ) s++;
	e = s + strlen( s );
	while ( e > s && ( e[-1] == ' ' || e[-1] == '\t' ||
			e[-1] == '\r' || e[-1] == '\n' ) ) {
		*--e = '\0';
	}
	return s;
}

static void PA_HatParse( void ) {
	char *buf = NULL, *text, *line, *save = NULL;
	int len, depth = 0, skipDepth = -1;
	qboolean inAnims = qfalse;
	char path[MAX_QPATH] = "";
	paHatAnim_t *group = NULL;
	pa_hatInit = qtrue;
	len = ri.FS_ReadFile(
		"models/characters/animation/shell_animations.hat",
		(void **)&buf );
	if ( len <= 0 || !buf ) {
		ri.Printf( PRINT_WARNING,
			"PA_Guys: shell_animations.hat missing\n" );
		return;
	}
	text = (char *)ri.Malloc( len + 1 );
	memcpy( text, buf, len );
	text[len] = '\0';
	ri.FS_FreeFile( buf );
	for ( line = strtok_r( text, "\n", &save ); line;
	      line = strtok_r( NULL, "\n", &save ) ) {
		char *comment = strstr( line, "//" );
		char *s, tok[8][MAX_QPATH];
		int nt = 0;
		char *p;
		if ( comment ) *comment = '\0';
		s = PA_GuyTrim( line );
		if ( !s[0] ) continue;
		/* tokenise (max 8, enough for headers/children) */
		p = s;
		while ( *p && nt < 8 ) {
			int n = 0;
			while ( *p == ' ' || *p == '\t' ) p++;
			if ( !*p ) break;
			while ( *p && *p != ' ' && *p != '\t' &&
				n < MAX_QPATH - 1 ) {
				tok[nt][n++] = *p++;
			}
			tok[nt][n] = '\0';
			while ( *p && *p != ' ' && *p != '\t' ) p++;
			nt++;
		}
		if ( !nt ) continue;
		if ( !Q_stricmp( tok[0], "{" ) ) {
			depth++;
			continue;
		}
		if ( !Q_stricmp( tok[0], "}" ) ) {
			depth--;
			if ( skipDepth >= 0 && depth < skipDepth ) {
				skipDepth = -1;
			}
			if ( depth < 1 ) {
				inAnims = qfalse;
				group = NULL;
			} else if ( depth == 1 ) {
				group = NULL;
			}
			continue;
		}
		if ( skipDepth >= 0 ) continue;
		if ( !Q_stricmp( tok[0], "animations" ) ) {
			inAnims = qtrue;
			continue;
		}
		if ( !Q_stricmp( tok[0], "transitions" ) ) {
			skipDepth = depth + 1;
			continue;
		}
		if ( !inAnims ) continue;
		if ( depth == 1 && !Q_stricmp( tok[0], "$path" ) &&
		     nt >= 2 ) {
			Q_strncpyz( path, tok[1], sizeof( path ) );
			/* retail omits the trailing slash once
			   (5_3_Gag_Assets, the walker cycle) */
			if ( path[0] &&
			     path[strlen( path ) - 1] != '/' ) {
				Q_strcat( path, sizeof( path ), "/" );
			}
			continue;
		}
		if ( depth == 2 && group ) {
			/* group child: name [weight w] */
			if ( group->numChild < PA_HAT_CHILDREN ) {
				int ci = group->numChild++;
				Q_strncpyz( group->child[ci], tok[0],
					sizeof( group->child[ci] ) );
				group->weight[ci] = 1.0f;
				if ( nt >= 3 &&
				     !Q_stricmp( tok[1], "weight" ) ) {
					group->weight[ci] = atof( tok[2] );
				}
			}
			continue;
		}
		if ( depth != 1 || nt < 2 ) continue;
		if ( Q_stristr( tok[1], ".gr2" ) ) {
			paHatAnim_t *a;
			int i;
			if ( pa_numHat >= PA_HAT_MAX ) continue;
			a = &pa_hat[pa_numHat++];
			memset( a, 0, sizeof( *a ) );
			Q_strncpyz( a->name, tok[0], sizeof( a->name ) );
			if ( strchr( tok[1], '/' ) ) {
				Q_strncpyz( a->file, tok[1],
					sizeof( a->file ) );
			} else {
				Com_sprintf( a->file, sizeof( a->file ),
					"%s%s", path, tok[1] );
			}
			a->rate = 1.0f;
			for ( i = 2; i < nt; i++ ) {
				if ( !Q_stricmp( tok[i], "loop" ) ) {
					a->loop = qtrue;
				} else if ( !Q_stricmp( tok[i], "rate" ) &&
					    i + 1 < nt ) {
					a->rate = atof( tok[++i] );
				}
			}
			if ( a->rate <= 0.0f ) a->rate = 1.0f;
			group = NULL;
		} else if ( !Q_stricmp( tok[1], "random" ) ||
			    !Q_stricmp( tok[1], "sequence" ) ) {
			paHatAnim_t *a;
			int i;
			if ( pa_numHat >= PA_HAT_MAX ) continue;
			a = &pa_hat[pa_numHat++];
			memset( a, 0, sizeof( *a ) );
			Q_strncpyz( a->name, tok[0], sizeof( a->name ) );
			a->kind = !Q_stricmp( tok[1], "random" ) ? 1 : 2;
			a->rate = 1.0f;
			for ( i = 2; i < nt; i++ ) {
				if ( !Q_stricmp( tok[i], "loop" ) ) {
					a->loop = qtrue;
				} else if ( !Q_stricmp( tok[i], "rate" ) &&
					    i + 1 < nt ) {
					a->rate = atof( tok[++i] );
				}
			}
			if ( a->rate <= 0.0f ) a->rate = 1.0f;
			group = a;
		}
		/* a "{" block after a leaf (client/server events) is
		   skipped by depth: children land at depth 2 with
		   group==NULL and are ignored */
	}
	ri.Free( text );
	ri.Printf( PRINT_ALL, "PA_Guys: shell_animations.hat %i aliases\n",
		pa_numHat );
}

/* ---- retail .hag character definition (defaults via $include) ---- */
#define PA_HAG_MAX_MATS 16
typedef struct {
	char skel[MAX_QPATH];
	char subs[3][MAX_QPATH];
	int numSubs;
	struct { char name[64]; char tex[MAX_QPATH]; }
		mats[PA_HAG_MAX_MATS];
	int numMats;
} paHagDef_t;

typedef struct {
	char name[32], value[64];
} paDefine_t;

static void PA_GuySubstitute( const char *in, const paDefine_t *defs,
		int numDefs, char *out, int outSize ) {
	int i;
	Q_strncpyz( out, in, outSize );
	for ( i = 0; i < numDefs; i++ ) {
		char pat[40], tmp[MAX_QPATH];
		char *hit;
		Com_sprintf( pat, sizeof( pat ), "$%s$", defs[i].name );
		while ( ( hit = Q_stristr( out, pat ) ) != NULL ) {
			int pre = (int)( hit - out );
			Com_sprintf( tmp, sizeof( tmp ), "%.*s%s%s",
				pre, out, defs[i].value,
				hit + strlen( pat ) );
			Q_strncpyz( out, tmp, outSize );
		}
	}
}

/* join path + rel, resolving "." and ".." components */
static void PA_GuyJoin( const char *path, const char *rel,
		char *out, int outSize ) {
	char joined[MAX_QPATH], parts[24][64];
	int np = 0, i;
	char *save = NULL, *tok;
	if ( !path[0] || rel[0] == '/' ) {
		Q_strncpyz( joined, rel, sizeof( joined ) );
	} else {
		Com_sprintf( joined, sizeof( joined ), "%s/%s",
			path, rel );
	}
	for ( tok = strtok_r( joined, "/", &save ); tok;
	      tok = strtok_r( NULL, "/", &save ) ) {
		if ( !strcmp( tok, "." ) ) continue;
		if ( !strcmp( tok, ".." ) ) {
			if ( np > 0 ) np--;
			continue;
		}
		if ( np < 24 ) {
			Q_strncpyz( parts[np++], tok, 64 );
		}
	}
	out[0] = '\0';
	for ( i = 0; i < np; i++ ) {
		if ( i ) Q_strcat( out, outSize, "/" );
		Q_strcat( out, outSize, parts[i] );
	}
}

static unsigned pa_hagSeed;
static void PA_HagParseFile( const char *hagPath, paHagDef_t *def,
		paDefine_t *defs, int *numDefs, int depth ) {
	char *buf = NULL, *text, *line, *save = NULL;
	int len, brace = 0, skipDepth = -1;
	qboolean pendingSkip = qfalse;
	char path[MAX_QPATH] = "";
	if ( depth > 4 ) return;
	len = ri.FS_ReadFile( hagPath, (void **)&buf );
	if ( len <= 0 || !buf ) {
		ri.Printf( PRINT_WARNING, "PA_Guys: hag %s missing\n",
			hagPath );
		return;
	}
	text = (char *)ri.Malloc( len + 1 );
	memcpy( text, buf, len );
	text[len] = '\0';
	ri.FS_FreeFile( buf );
	for ( line = strtok_r( text, "\n", &save ); line;
	      line = strtok_r( NULL, "\n", &save ) ) {
		char *comment = strstr( line, "//" );
		char *s, tok[6][MAX_QPATH];
		int nt = 0;
		char *p;
		if ( comment ) *comment = '\0';
		s = PA_GuyTrim( line );
		if ( !s[0] ) continue;
		p = s;
		while ( *p && nt < 6 ) {
			int n = 0;
			while ( *p == ' ' || *p == '\t' ) p++;
			if ( !*p ) break;
			while ( *p && *p != ' ' && *p != '\t' &&
				n < MAX_QPATH - 1 ) {
				tok[nt][n++] = *p++;
			}
			tok[nt][n] = '\0';
			while ( *p && *p != ' ' && *p != '\t' ) p++;
			nt++;
		}
		if ( !nt ) continue;
		if ( !Q_stricmp( tok[0], "{" ) ) {
			brace++;
			if ( pendingSkip ) {
				skipDepth = brace;
				pendingSkip = qfalse;
			}
			continue;
		}
		if ( !Q_stricmp( tok[0], "}" ) ) {
			if ( skipDepth >= 0 && brace <= skipDepth ) {
				skipDepth = -1;
			}
			brace--;
			continue;
		}
		if ( skipDepth >= 0 ) continue;
		/* case/server/init/props blocks are not the defaults:
		   cinematic hags select no case, so allied_cases.hi
		   top-level defaults are the retail model */
		if ( !Q_stricmp( tok[0], "case" ) ||
		     !Q_stricmp( tok[0], "server" ) ||
		     !Q_stricmp( tok[0], "client" ) ||
		     !Q_stricmp( tok[0], "init" ) ||
		     !Q_stricmp( tok[0], "props" ) ||
		     !Q_stricmp( tok[0], "prop_sets" ) ) {
			pendingSkip = qtrue;
			continue;
		}
		if ( !Q_stricmp( tok[0], "$define" ) && nt >= 3 ) {
			int i;
			/* $define name a^b^c: uniform/gear variants.
			   First-alternative made every guy identical;
			   pick deterministically per guy (seed from
			   name+origin) so the squad varies but is
			   stable across frames/loads. */
			if ( strchr( tok[2], '^' ) ) {
				char *alts[8];
				int na = 0;
				char *p = tok[2];
				unsigned h = pa_hagSeed;
				const char *q;
				alts[na++] = p;
				for ( ; *p && na < 8; p++ ) {
					if ( *p == '^' ) {
						*p = '\0';
						alts[na++] = p + 1;
					}
				}
				for ( q = tok[1]; *q; q++ ) {
					h = h * 33 + (unsigned char)*q;
				}
				if ( alts[h % na] != tok[2] ) {
					char tmp[MAX_QPATH];
					Q_strncpyz( tmp, alts[h % na],
						sizeof( tmp ) );
					Q_strncpyz( tok[2], tmp,
						sizeof( tok[2] ) );
				}
			}
			for ( i = 0; i < *numDefs; i++ ) {
				if ( !Q_stricmp( defs[i].name, tok[1] ) ) {
					break;
				}
			}
			if ( i == *numDefs && *numDefs < 16 ) {
				(*numDefs)++;
			}
			if ( i < 16 ) {
				Q_strncpyz( defs[i].name, tok[1],
					sizeof( defs[i].name ) );
				Q_strncpyz( defs[i].value, tok[2],
					sizeof( defs[i].value ) );
			}
			continue;
		}
		if ( !Q_stricmp( tok[0], "$include" ) && nt >= 2 ) {
			char inc[MAX_QPATH];
			PA_GuySubstitute( tok[1], defs, *numDefs,
				inc, sizeof( inc ) );
			PA_HagParseFile( inc, def, defs, numDefs,
				depth + 1 );
			continue;
		}
		if ( !Q_stricmp( tok[0], "path" ) && nt >= 2 ) {
			PA_GuySubstitute( tok[1], defs, *numDefs,
				path, sizeof( path ) );
			continue;
		}
		if ( !Q_stricmp( tok[0], "skelmodel" ) && nt >= 2 ) {
			char sub[MAX_QPATH];
			PA_GuySubstitute( tok[1], defs, *numDefs,
				sub, sizeof( sub ) );
			PA_GuyJoin( path, sub, def->skel,
				sizeof( def->skel ) );
			continue;
		}
		if ( !Q_stricmp( tok[0], "submodel" ) && nt >= 3 ) {
			char sub[MAX_QPATH];
			int slot = atoi( tok[2] );
			if ( slot < 0 || slot > 2 ) continue;
			PA_GuySubstitute( tok[1], defs, *numDefs,
				sub, sizeof( sub ) );
			PA_GuyJoin( path, sub, def->subs[slot],
				sizeof( def->subs[slot] ) );
			if ( slot + 1 > def->numSubs ) {
				def->numSubs = slot + 1;
			}
			continue;
		}
		if ( !Q_stricmp( tok[0], "material" ) && nt >= 4 &&
		     !Q_stricmp( tok[2], "diffuse" ) ) {
			char sub[MAX_QPATH];
			int i;
			PA_GuySubstitute( tok[3], defs, *numDefs,
				sub, sizeof( sub ) );
			for ( i = 0; i < def->numMats; i++ ) {
				if ( !Q_stricmp( def->mats[i].name,
						tok[1] ) ) {
					break;
				}
			}
			if ( i == def->numMats &&
			     def->numMats < PA_HAG_MAX_MATS ) {
				def->numMats++;
			}
			if ( i < PA_HAG_MAX_MATS ) {
				Q_strncpyz( def->mats[i].name, tok[1],
					sizeof( def->mats[i].name ) );
				PA_GuyJoin( path, sub, def->mats[i].tex,
					sizeof( def->mats[i].tex ) );
			}
			continue;
		}
	}
	ri.Free( text );
}

/* ---- guy instances ---- */
typedef struct {
	paAmbSurf_t surfs[PA_GUY_PART_SURFS];
	int numSurfs;
	const paGr2Model_t *model;
	int headBone;
} paGuyPart_t;

typedef struct {
	paAmbSurf_t surfs[PA_GUY_PROP_SURFS];
	int numSurfs;
	const paGr2Model_t *model;
	int bone;		/* in body model */
	qboolean throwOnly;	/* pearl single card */
} paGuyProp_t;

typedef struct {
	const paGuyDef_t *def;
	char hag[MAX_QPATH];
	vec3_t origin;
	float yaw;
	paGuyPart_t parts[PA_GUY_MAX_PARTS];
	int numParts;
	paGuyProp_t props[PA_GUY_MAX_PROPS];
	int numProps;
	unsigned rand;
	/* playback */
	paHatAnim_t *queue[PA_GUY_QUEUE];
	float queueRate[PA_GUY_QUEUE];
	int qLen, qPos;
	paHatAnim_t *cur, *prev;
	float curRate, prevRate, prevFrozen;
	int curStartMs, curEndMs, blendStartMs;
	/* card program */
	int cardIdle, cardPhase, cardNextMs;
	/* walker */
	int walkState, walkNextMs;
	vec3_t walkFrom, walkTo, walkPos;
	float walkYaw;
	/* lighting/shadow (2026-12-17): sun visibility raycast
	   against baked geometry (tent canvas occludes like the
	   retail shadowmap), posed XY bounds for the dynamic
	   contact/projected shadow decal */
	float sunVis;		/* 0 occluded .. 1 full sun */
	vec3_t sunVisPos;	/* position sunVis was sampled at */
	qboolean sunVisValid;
	vec3_t posedMin, posedMax;
	srfTriangles_t *shadowSurf;
	qboolean posedLogged;
	qboolean built, failed;
} paGuy_t;

static paGuy_t pa_guys[PA_GUY_MAX];
static int pa_numGuys;
static unsigned pa_guysHash;
static qboolean pa_guysInit;
static cvar_t *r_pa_guyanim;

/* Shell ambient/guys/fade/steam surfaces are hunk-allocated
   per map; drop every cached pointer and init flag so the
   next shell frame rebuilds them on the current hunk.
   Called on every PA world load and on shell-entity change:
   hash-gating alone let Return to Base to the same shell
   map reuse pre-match hunk pointers and crash to desktop. */
static void PA_ShellStateReset( void ) {
	int i;
	for ( i = 0; i < pa_numPlaneSurfs; i++ ) {
		if ( pa_planeSurfs[i].srcPos ) ri.Free( pa_planeSurfs[i].srcPos );
		if ( pa_planeSurfs[i].srcNrm ) ri.Free( pa_planeSurfs[i].srcNrm );
		if ( pa_planeSurfs[i].skinVert ) ri.Free( pa_planeSurfs[i].skinVert );
	}
	memset( pa_planeSurfs, 0, sizeof( pa_planeSurfs ) );
	pa_numPlaneSurfs = 0;
	pa_planeFlying = qfalse;
	pa_ambInit = qfalse;
	pa_guysInit = qfalse;
	pa_fadeSurf = NULL;
	pa_fadeShader = NULL;
	pa_steamSurf = NULL;
	pa_steamShader = NULL;
	pa_steamOk = qfalse;
}

static float PA_GuyRandf( paGuy_t *g ) {
	g->rand = g->rand * 1664525u + 1013904223u;
	return (float)( ( g->rand >> 8 ) & 0xffff ) / 65535.0f;
}
static int PA_GuyRandInt( paGuy_t *g, int n ) {
	return (int)( PA_GuyRandf( g ) * n ) % n;
}

static const paGr2Anim_t *PA_HatAnimLoad( paHatAnim_t *a ) {
	if ( !a->anim ) {
		a->anim = PA_Gr2_LoadAnim( a->file );
		if ( !a->anim || a->anim->failed ) {
			ri.Printf( PRINT_WARNING,
				"PA_Guys: anim %s (%s) failed\n",
				a->name, a->file );
		} else {
			ri.Printf( PRINT_ALL,
				"PA_Guys: anim %s dur %.2f tracks %i\n",
				a->name, a->anim->duration,
				a->anim->numTracks );
		}
	}
	return a->anim;
}

/* Expand an alias into the guy queue: leaf -> itself, sequence ->
   children in order, random -> one weighted child (expanded). */
static void PA_GuyExpand( paGuy_t *g, paHatAnim_t *a, float rate ) {
	int i;
	if ( !a || g->qLen >= PA_GUY_QUEUE ) return;
	rate *= a->rate;
	if ( a->kind == 0 ) {
		g->queue[g->qLen] = a;
		g->queueRate[g->qLen] = rate;
		g->qLen++;
		return;
	}
	if ( a->kind == 2 ) {
		for ( i = 0; i < a->numChild; i++ ) {
			PA_GuyExpand( g, PA_HatFind( a->child[i] ), rate );
		}
		return;
	}
	/* random weighted pick */
	{
		float total = 0.0f, pick;
		for ( i = 0; i < a->numChild; i++ ) {
			total += a->weight[i] > 0 ? a->weight[i] : 1.0f;
		}
		pick = PA_GuyRandf( g ) * total;
		for ( i = 0; i < a->numChild; i++ ) {
			pick -= a->weight[i] > 0 ? a->weight[i] : 1.0f;
			if ( pick <= 0.0f ) break;
		}
		if ( i >= a->numChild ) i = a->numChild - 1;
		PA_GuyExpand( g, PA_HatFind( a->child[i] ), rate );
	}
}

static void PA_GuyPlayLeaf( paGuy_t *g, paHatAnim_t *leaf,
		float rate, int now ) {
	const paGr2Anim_t *anim = leaf ? PA_HatAnimLoad( leaf ) : NULL;
	float dur = ( anim && !anim->failed && anim->duration > 0 )
		? anim->duration / rate : 2.0f;
	if ( g->cur && leaf == g->cur && rate == g->curRate ) {
		/* same leaf again (loop idle): keep phase, extend */
		g->curEndMs += (int)( dur * 1000.0f );
		if ( g->curEndMs < now ) g->curEndMs = now + 100;
		return;
	}
	if ( g->cur ) {
		g->prev = g->cur;
		g->prevRate = g->curRate;
		g->prevFrozen = ( now - g->curStartMs ) * 0.001f
			* g->curRate;
		g->blendStartMs = now;
	}
	g->cur = leaf;
	g->curRate = rate;
	g->curStartMs = now;
	g->curEndMs = now + (int)( dur * 1000.0f );
	ri.Printf( PRINT_DEVELOPER, "PA_Guys: %s -> %s (%.2fs)\n",
		g->def->name, leaf ? leaf->name : "?", dur );
}

static void PA_GuyRefill( paGuy_t *g, int now ) {
	g->qLen = 0;
	g->qPos = 0;
	if ( g->def->kind == PA_GUY_THROW ) {
		/* RunMP3: 1/10 look-then-throw, 1/10 throw, 1/10
		   throw-succeed, breathe idle between every one */
		int r = PA_GuyRandInt( g, 10 );
		const char *throwName = r == 0
			? "Shell_Pearl_CardThrower_LookThenThrow"
			: r == 1 ? "Shell_Pearl_CardThrower_ThrowCard"
			: r == 2
			? "Shell_Pearl_CardThrower_ThrowCardSucceed"
			: NULL;
		if ( throwName ) {
			PA_GuyExpand( g, PA_HatFind( throwName ), 1.0f );
		}
		PA_GuyExpand( g, PA_HatFind(
			"Shell_Pearl_CardThrower_Breathe_Idle" ), 1.0f );
	} else if ( g->def->kind == PA_GUY_WALKER ) {
		PA_GuyExpand( g, PA_HatFind( g->def->alias ), 1.0f );
	} else {
		PA_GuyExpand( g, PA_HatFind( g->def->alias ), 1.0f );
	}
	if ( !g->qLen ) {
		PA_GuyExpand( g, PA_HatFind( "idleA" ), 1.0f );
	}
	(void)now;
}

/* Card players (RunMP1/2/3): idle, wait randomint2+2, 50%
   reaction, 50% transition to a random idle.  Phases:
   0 idle-wait, 1 reaction, 2 transition. */
static void PA_GuyCardStep( paGuy_t *g, int now ) {
	char name[96];
	if ( g->cardPhase == 0 ) {
		if ( now < g->cardNextMs ) return;
		if ( PA_GuyRandInt( g, 2 ) == 0 ) {
			Com_sprintf( name, sizeof( name ),
				"lookingAtCardsReactionsPlayer%i",
				g->cardIdle );
			g->qLen = 0; g->qPos = 0;
			PA_GuyExpand( g, PA_HatFind( name ), 1.0f );
			if ( g->qLen ) {
				PA_GuyPlayLeaf( g, g->queue[0],
					g->queueRate[0], now );
				g->cardPhase = 1;
				return;
			}
		}
		g->cardPhase = 1;
		/* fall through to transition check */
	}
	if ( g->cardPhase == 1 ) {
		if ( now < g->curEndMs ) return;
		if ( PA_GuyRandInt( g, 2 ) == 0 ) {
			int next = PA_GuyRandInt( g, 3 ) + 1;
			if ( next != g->cardIdle ) {
				Com_sprintf( name, sizeof( name ),
					"Shell_0_20_trans_idle0%i_to_idle0%i",
					g->cardIdle, next );
				g->qLen = 0; g->qPos = 0;
				PA_GuyExpand( g, PA_HatFind( name ),
					1.0f );
				g->cardIdle = next;
				if ( g->qLen ) {
					PA_GuyPlayLeaf( g, g->queue[0],
						g->queueRate[0], now );
					g->cardPhase = 2;
					return;
				}
			} else {
				g->cardIdle = next;
			}
		}
		g->cardPhase = 2;
	}
	if ( g->cardPhase == 2 ) {
		if ( now < g->curEndMs ) return;
		Com_sprintf( name, sizeof( name ),
			"lookingAtCardsIdlesPlayer%i", g->cardIdle );
		g->qLen = 0; g->qPos = 0;
		PA_GuyExpand( g, PA_HatFind( name ), 1.0f );
		if ( g->qLen ) {
			PA_GuyPlayLeaf( g, g->queue[0],
				g->queueRate[0], now );
		}
		/* wait (randomint 2 + 2) concurrent with the idle,
		   then waittill animdone before reacting */
		g->cardNextMs = now + ( PA_GuyRandInt( g, 2 ) + 2 )
			* 1000;
		if ( g->cardNextMs < g->curEndMs ) {
			g->cardNextMs = g->curEndMs;
		}
		g->cardPhase = 0;
	}
}

static void PA_GuyAdvance( paGuy_t *g, int now ) {
	if ( g->def->kind == PA_GUY_CARD ) {
		PA_GuyCardStep( g, now );
		return;
	}
	if ( g->cur && now < g->curEndMs ) return;
	if ( g->qPos >= g->qLen ) {
		PA_GuyRefill( g, now );
	}
	if ( g->qPos < g->qLen ) {
		PA_GuyPlayLeaf( g, g->queue[g->qPos],
			g->queueRate[g->qPos], now );
		g->qPos++;
	}
}

/* Guadalcanal walker (startWalkers): mostly walking
   startpoint<->endpoint, 1/10 pee at peepoint, 1/10 hidden
   10-30 s.  Walk speed from the cycle root motion. */
static qboolean PA_GuyWalkerFrame( paGuy_t *g, int now, float dt ) {
	paShellEnt_t *start = PA_ShellFindEnt( "startpoint" );
	paShellEnt_t *end = PA_ShellFindEnt( "endpoint" );
	paShellEnt_t *pee = PA_ShellFindEnt( "peepoint" );
	if ( !start || !end ) return qfalse;
	if ( g->walkState == 0 ) {	/* hidden, roll next */
		int r;
		if ( now < g->walkNextMs ) return qfalse;
		r = PA_GuyRandInt( g, 10 );
		if ( r == 5 ) {
			ri.Printf( PRINT_ALL,
				"PA_Guys: walker hidden roll %i\n", r );
			g->walkNextMs = now
				+ ( PA_GuyRandInt( g, 20 ) + 10 ) * 1000;
			return qfalse;
		}
		if ( r == 0 && pee ) {
			VectorCopy( start->origin, g->walkFrom );
			VectorCopy( pee->origin, g->walkTo );
			g->walkState = 3;	/* to peepoint */
		} else if ( r > 5 ) {
			VectorCopy( start->origin, g->walkFrom );
			VectorCopy( end->origin, g->walkTo );
			g->walkState = 1;
		} else {
			VectorCopy( end->origin, g->walkFrom );
			VectorCopy( start->origin, g->walkTo );
			g->walkState = 1;
		}
		VectorCopy( g->walkFrom, g->walkPos );
		ri.Printf( PRINT_ALL,
			"PA_Guys: walker roll %i walk (%.0f %.0f) -> "
			"(%.0f %.0f) state %i\n", r,
			g->walkFrom[0], g->walkFrom[1],
			g->walkTo[0], g->walkTo[1], g->walkState );
		g->qLen = 0; g->qPos = 0;
		PA_GuyRefill( g, now );
		if ( g->qLen ) {
			PA_GuyPlayLeaf( g, g->queue[0],
				g->queueRate[0], now );
			g->qPos = 1;
		}
	}
	if ( g->walkState == 2 ) {	/* peeing */
		if ( now < g->walkNextMs ) return qtrue;
		VectorCopy( g->walkPos, g->walkFrom );
		VectorCopy( start->origin, g->walkTo );
		g->walkState = 1;
		g->qLen = 0; g->qPos = 0;
		PA_GuyRefill( g, now );
		if ( g->qLen ) {
			PA_GuyPlayLeaf( g, g->queue[0],
				g->queueRate[0], now );
			g->qPos = 1;
		}
	}
	/* walking (state 1 or 3) */
	{
		vec3_t delta;
		float dist, speed = 60.0f, step;
		const paGr2Anim_t *anim = g->cur
			? PA_HatAnimLoad( g->cur ) : NULL;
		if ( anim && !anim->failed ) {
			float rs = PA_Gr2_AnimRootSpeed( anim );
			if ( rs > 1.0f ) speed = rs * g->curRate;
		}
		VectorSubtract( g->walkTo, g->walkPos, delta );
		delta[2] = 0;
		dist = VectorLength( delta );
		step = speed * dt;
		if ( dist <= step || dist < 1.0f ) {
			VectorCopy( g->walkTo, g->walkPos );
			if ( g->walkState == 3 ) {
				/* wait 2, pee anim, wait 9 */
				g->walkState = 2;
				g->walkNextMs = now + 11000;
				g->qLen = 0; g->qPos = 0;
				PA_GuyExpand( g, PA_HatFind(
					"shell_guadal_pee" ), 1.0f );
				if ( g->qLen ) {
					PA_GuyPlayLeaf( g, g->queue[0],
						g->queueRate[0], now );
					g->qPos = 1;
				}
				return qtrue;
			}
			g->walkState = 0;
			g->walkNextMs = now;
			return qfalse;
		}
		g->walkYaw = atan2f( delta[1], delta[0] )
			* 180.0f / M_PI;
		VectorMA( g->walkPos, step / dist, delta, g->walkPos );
		g->walkPos[2] += ( g->walkTo[2] - g->walkPos[2] )
			* ( step / dist );
		/* loop the walk cycle */
		if ( g->cur && now >= g->curEndMs ) {
			g->curEndMs = now + 100;
			PA_GuyPlayLeaf( g, g->cur, g->curRate, now );
		}
		return qtrue;
	}
}

static shader_t *PA_GuyMatShader( const paHagDef_t *def,
		const char *meshName ) {
	int i, best = -1, bestLen = 0;
	image_t *img;
	char name[64];
	for ( i = 0; i < def->numMats; i++ ) {
		if ( Q_stristr( meshName, def->mats[i].name ) &&
		     (int)strlen( def->mats[i].name ) > bestLen ) {
			best = i;
			bestLen = strlen( def->mats[i].name );
		}
	}
	if ( best < 0 ) return NULL;
	img = PA_FindTex( def->mats[best].tex );
	if ( !img ) {
		ri.Printf( PRINT_WARNING,
			"PA_Guys: material %s texture missing %s\n",
			def->mats[best].name, def->mats[best].tex );
		return NULL;
	}
	Com_sprintf( name, sizeof( name ), "<pa_guy_%s>",
		def->mats[best].name );
	return R_PA_CreateMaterialShader( name, img, NULL, NULL,
		qfalse, qfalse, qfalse, 0, 0.0f, 0.0f, 0.0f, 0.0f,
		qfalse );
}

/* Hags without material overrides (shellguard) get the allied
   defaults by mesh suffix, same table as the MP bodies. */
static shader_t *PA_GuyFallbackShader( const char *meshName ) {
	static const struct { const char *suffix, *tex; } tab[] = {
		{ "_body", "models/characters/allied/textures/uniforms/"
			"allied_lod0_body_hbt_brownfaded.tga" },
		{ "_arm", "models/characters/allied/textures/arms/"
			"medium_lod0_arm_clean.tga" },
		{ "_gear", "models/characters/allied/textures/gear/"
			"allied_lod0_gear_m1_dry.tga" },
		{ "_head", "models/characters/allied/textures/faces/"
			"marineA_lod0_head_normal.tga" },
	};
	int i;
	for ( i = 0; i < 4; i++ ) {
		if ( Q_stristr( meshName, tab[i].suffix ) ) {
			image_t *img = PA_FindTex( tab[i].tex );
			if ( img ) {
				return R_PA_CreateMaterialShader(
					"<pa_guy_fb>", img, NULL, NULL, qfalse,
					qfalse, qfalse, 0, 0.0f, 0.0f,
					0.0f, 0.0f, qfalse );
			}
		}
	}
	return NULL;
}

static void PA_GuyBuildPart( paGuy_t *g, const paHagDef_t *def,
		const char *modelPath, qboolean isHelmet ) {
	paGuyPart_t *part;
	const paGr2Model_t *model;
	int si, bi;
	if ( g->numParts >= PA_GUY_MAX_PARTS || !modelPath[0] ) return;
	if ( isHelmet && g->def->hideGear ) return;
	model = PA_Gr2_LoadModel( modelPath );
	if ( !model || model->failed ) {
		ri.Printf( PRINT_WARNING, "PA_Guys: %s part %s failed\n",
			g->def->name, modelPath );
		return;
	}
	part = &g->parts[g->numParts];
	memset( part, 0, sizeof( *part ) );
	part->model = model;
	part->headBone = -1;
	for ( bi = 0; bi < model->numBones; bi++ ) {
		if ( !Q_stricmp( model->bones[bi].name, "JO_head" ) ) {
			part->headBone = bi;
			break;
		}
	}
	part->numSurfs = PA_AmbBuildModel( model, part->surfs,
		PA_GUY_PART_SURFS );
	for ( si = 0; si < part->numSurfs; si++ ) {
		shader_t *sh = PA_GuyMatShader( def,
			part->surfs[si].meshName );
		if ( !sh && !def->numMats ) {
			sh = PA_GuyFallbackShader(
				part->surfs[si].meshName );
		}
		if ( sh ) part->surfs[si].shader = sh;
		ri.Printf( PRINT_ALL,
			"PA_Guys: %s part %s mesh %s shader %s\n",
			g->def->name, modelPath,
			part->surfs[si].meshName,
			sh ? "hag-material" : "embedded" );
	}
	ri.Printf( PRINT_ALL,
		"PA_Guys: %s part %s meshes=%i surfs=%i bones=%i "
		"bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
		g->def->name, modelPath, model->numMeshes,
		part->numSurfs, model->numBones,
		model->mins[0], model->mins[1], model->mins[2],
		model->maxs[0], model->maxs[1], model->maxs[2] );
	g->numParts++;
}

static void PA_GuyBuild( paGuy_t *g, paShellEnt_t *ent ) {
	paHagDef_t def;
	paDefine_t defs[16];
	int numDefs = 0, i;
	memset( &def, 0, sizeof( def ) );
	{
		unsigned h = 5381;
		const char *q;
		for ( q = g->def->name; *q; q++ ) {
			h = h * 33 + (unsigned char)*q;
		}
		h ^= (unsigned)( ent->origin[0] * 4 ) * 2654435761u;
		h ^= (unsigned)( ent->origin[1] * 4 ) * 40503u;
		pa_hagSeed = h;
	}
	PA_HagParseFile( ent->model, &def, defs, &numDefs, 0 );
	ri.Printf( PRINT_ALL,
		"PA_Guys: %s hag %s skel %s subs %i mats %i "
		"origin (%.0f %.0f %.0f) yaw %.0f alias %s\n",
		g->def->name, ent->model, def.skel, def.numSubs,
		def.numMats, ent->origin[0], ent->origin[1],
		ent->origin[2], ent->angles[1],
		g->def->alias ? g->def->alias : "(card)" );
	if ( !def.skel[0] ) {
		g->failed = qtrue;
		return;
	}
	PA_GuyBuildPart( g, &def, def.skel, qfalse );
	for ( i = 0; i < def.numSubs; i++ ) {
		/* submodel slot 1 is the helmet in allied_cases.hi */
		PA_GuyBuildPart( g, &def, def.subs[i], i == 1 );
	}
	if ( !g->numParts ) {
		g->failed = qtrue;
		return;
	}
	for ( i = 0; i < PA_GUY_MAX_PROPS; i++ ) {
		paGuyProp_t *prop;
		const paGr2Model_t *model;
		int bi;
		if ( !g->def->prop[i] ) continue;
		model = PA_Gr2_LoadModel( g->def->prop[i] );
		if ( !model || model->failed ) {
			ri.Printf( PRINT_WARNING,
				"PA_Guys: %s prop %s failed\n",
				g->def->name, g->def->prop[i] );
			continue;
		}
		prop = &g->props[g->numProps];
		memset( prop, 0, sizeof( *prop ) );
		prop->model = model;
		prop->bone = -1;
		prop->throwOnly = Q_stristr( g->def->prop[i],
			"CardToss_Single" ) ? qtrue : qfalse;
		for ( bi = 0; bi < g->parts[0].model->numBones; bi++ ) {
			if ( !Q_stricmp( g->parts[0].model->bones[bi].name,
					g->def->bone[i] ) ) {
				prop->bone = bi;
				break;
			}
		}
		if ( prop->bone < 0 ) {
			/* holster/back joint naming varies by
			   skeleton; log candidates once and take
			   the first back/sling/holster joint.
			   Retail guadalcanal script: $mp4 holster. */
			static const char *cand[] = {
				"JO_backpack", "JO_back", "JO_holster", "JO_sling",
				"JO_weapon", "Bip01 Spine2", NULL };
			int ci;
			for ( ci = 0; cand[ci] && prop->bone < 0; ci++ ) {
				for ( bi = 0;
				      bi < g->parts[0].model->numBones;
				      bi++ ) {
					if ( !Q_stricmp(
						g->parts[0].model->bones[bi].name,
						cand[ci] ) ) {
						prop->bone = bi;
						ri.Printf( PRINT_ALL,
							"PA_Guys: %s prop bone "
							"fallback %s\n",
							g->def->name, cand[ci] );
						break;
					}
				}
			}
			if ( prop->bone < 0 ) {
				for ( bi = 0;
				      bi < g->parts[0].model->numBones;
				      bi++ ) {
					const char *bn =
						g->parts[0].model->bones[bi].name;
					if ( Q_stristr( bn, "back" ) ||
					     Q_stristr( bn, "holster" ) ||
					     Q_stristr( bn, "sling" ) ||
					     Q_stristr( bn, "spine" ) ||
					     Q_stristr( bn, "chest" ) ||
					     Q_stristr( bn, "torso" ) ) {
						ri.Printf( PRINT_ALL,
							"PA_Guys: %s candidate "
							"holster bone %s\n",
							g->def->name, bn );
					}
				}
			}
		}
		prop->numSurfs = PA_AmbBuildModel( model, prop->surfs,
			PA_GUY_PROP_SURFS );
		ri.Printf( PRINT_ALL,
			"PA_Guys: %s prop %s bone %s (%i) surfs=%i "
			"bounds (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
			g->def->name, g->def->prop[i], g->def->bone[i],
			prop->bone, prop->numSurfs,
			model->mins[0], model->mins[1], model->mins[2],
			model->maxs[0], model->maxs[1], model->maxs[2] );
		g->numProps++;
	}
	g->built = qtrue;
}

/* Sun visibility for a dynamic model: raycast from the guy
   toward the authored sun against the baked static geometry.
   Retail characters receive the dynamic shadowmap (tent canvas
   occludes the sun; makin "sun" is moonlight at full colour, so
   unoccluded guys glowed against the lightmapped tent).  One
   ray per guy, resampled when he moves >24u (walker); sphere
   reject per baked surf keeps it cheap.  Skybox/water/surf
   sheets are huge-radius and skipped; transparent sorts never
   occlude.  Returns 1 = full sun, 0 = occluded. */
static float PA_SunVisibilityEx( const vec3_t origin,
		int excludeSurf, float lift ) {
	vec3_t start;
	int si;
	if ( pa_toSun[2] < 0.03f ) {
		return 0.0f;	/* sun/moon below horizon */
	}
	VectorCopy( origin, start );
	start[2] += lift;
	for ( si = 0; si < pa_numSurfs; si++ ) {
		if ( si == excludeSurf ) continue;
		paBakedSurf_t *bs = &pa_surfs[si];
		srfTriangles_t *surf = bs->surf;
		vec3_t oc;
		float tca, d2;
		int ti;
		if ( !surf || bs->radius > 2000.0f ) continue;
		if ( bs->shader && bs->shader->sort >= SS_BLEND0 ) {
			continue;
		}
		VectorSubtract( bs->center, start, oc );
		tca = DotProduct( oc, pa_toSun );
		if ( tca < -bs->radius || tca > 4000.0f ) continue;
		d2 = DotProduct( oc, oc ) - tca * tca;
		if ( d2 > bs->radius * bs->radius ) continue;
		for ( ti = 0; ti + 2 < surf->numIndexes; ti += 3 ) {
			const float *a = surf->verts[surf->indexes[ti]].xyz;
			const float *b = surf->verts[surf->indexes[ti+1]].xyz;
			const float *c = surf->verts[surf->indexes[ti+2]].xyz;
			vec3_t e1, e2, p, tv, q;
			float det, inv, u, v, t;
			VectorSubtract( b, a, e1 );
			VectorSubtract( c, a, e2 );
			CrossProduct( pa_toSun, e2, p );
			det = DotProduct( e1, p );
			if ( det > -0.0001f && det < 0.0001f ) continue;
			inv = 1.0f / det;
			VectorSubtract( start, a, tv );
			u = DotProduct( tv, p ) * inv;
			if ( u < 0.0f || u > 1.0f ) continue;
			CrossProduct( tv, e1, q );
			v = DotProduct( pa_toSun, q ) * inv;
			if ( v < 0.0f || u + v > 1.0f ) continue;
			t = DotProduct( e2, q ) * inv;
			if ( t > 4.0f && t < 4000.0f ) {
				return 0.0f;
			}
		}
	}
	return 1.0f;
}

static float PA_SunVisibility( const vec3_t origin ) {
	return PA_SunVisibilityEx( origin, -1, 45.0f );
}

/* Static interior props baked full-sun (sunScale=1) glowed
   inside tents/buildings.  Post-bake pass: small opaque surfs
   whose centre cannot see the sun get their vertex colours
   scaled by the occluded/full lighting ratio for their
   average normal (same 0.10/0.82 factors as the guys).
   Lightmapped surfs already carry interior light in the
   lightmap; their vertex colour is neutral, so scaling it
   would double-darken -- detected by near-uniform bright
   vertex colour is unreliable, so only surfs whose shader
   has no lightmap stage are touched (sort < blend and the
   mat-shader key check is unavailable here; use vertex
   colour variance: lightmapped bake writes constant 1.12
   graded, object-lit writes per-vertex variation). */
static void PA_OccludeStaticProps( void ) {
	int si, occluded = 0, tested = 0;
	if ( pa_toSun[2] < 0.03f ) return;
	for ( si = 0; si < pa_numSurfs; si++ ) {
		paBakedSurf_t *bs = &pa_surfs[si];
		srfTriangles_t *surf = bs->surf;
		vec3_t nrm = { 0, 0, 0 };
		float litFull[3], litOcc[3], ratio[3];
		int v, ch, vary = 0;
		byte c0[3];
		if ( !surf || bs->radius > 500.0f ||
		     surf->numVerts < 3 ) {
			continue;
		}
		if ( bs->shader && bs->shader->sort >= SS_BLEND0 ) {
			continue;
		}
		if ( bs->shader && ( strstr( bs->shader->name, "pa_ter" ) ||
		     strstr( bs->shader->name, "pa_water" ) ||
		     strstr( bs->shader->name, "pa_foam" ) ||
		     strstr( bs->shader->name, "pa_surf" ) ||
		     strstr( bs->shader->name, "pa_hill" ) ) ) {
			continue; /* terrain/water carry own shading */
		}
		c0[0] = surf->verts[0].color[0];
		c0[1] = surf->verts[0].color[1];
		c0[2] = surf->verts[0].color[2];
		for ( v = 0; v < surf->numVerts; v++ ) {
			VectorAdd( nrm, surf->verts[v].normal, nrm );
			if ( abs( surf->verts[v].color[0] - c0[0] ) > 6 ||
			     abs( surf->verts[v].color[1] - c0[1] ) > 6 ||
			     abs( surf->verts[v].color[2] - c0[2] ) > 6 ) {
				vary = 1;
			}
		}
		if ( !vary ) continue; /* lightmapped/flat: skip */
		tested++;
		if ( PA_SunVisibilityEx( bs->center, si, 4.0f ) > 0.5f ) {
			continue;
		}
		occluded++;
		if ( VectorNormalize( nrm ) < 0.001f ) {
			VectorSet( nrm, 0, 0, 1 );
		}
		PA_ObjectLight( nrm, 1.0f, 1.0f, litFull );
		PA_ObjectLight( nrm, 0.10f, 0.82f, litOcc );
		for ( ch = 0; ch < 3; ch++ ) {
			ratio[ch] = litFull[ch] > 0.001f ?
				litOcc[ch] / litFull[ch] : 1.0f;
			if ( ratio[ch] < 0.40f ) ratio[ch] = 0.40f;
			if ( ratio[ch] > 1.0f ) ratio[ch] = 1.0f;
		}
		for ( v = 0; v < surf->numVerts; v++ ) {
			for ( ch = 0; ch < 3; ch++ ) {
				surf->verts[v].color[ch] = (byte)(
					surf->verts[v].color[ch] *
					ratio[ch] );
			}
		}
	}
	ri.Printf( PRINT_ALL,
		"PA_World: interior occlusion tested=%i occluded=%i\n",
		tested, occluded );
}

/* ---- Static surf merge (perf, 2026-12-18) ----
   Foliage maps bake one surf per instance/mesh/group: thousands of
   small alpha-test cards, each a drawSurf -> sort entry, tess copy
   and state-checked draw call per frame (20fps on a 7800XT: CPU
   bound, not fill).  Pack opaque/see-through baked surfs sharing a
   shader within a 1024u spatial cell into tess-cap chunks.  Same
   verts/colours/indexes, same shader: pixel-identical, culling
   granularity becomes the cell.  Blend sorts (water/foam/shadow
   decals: draw order matters), terrain/water/foam/surf/hill
   shaders, big surfs (sky/terrain), and surfs referenced by the
   DUKW bob / surf-foam animation are never merged.
   r_pa_merge 0 restores the unmerged bake for A/B. */
static cvar_t *r_pa_merge;
static cvar_t *r_pa_merge_cell;
typedef struct {
	int idx;
	int cellX, cellY;
} paMergeItem_t;
static int PA_MergeCmp( const void *a, const void *b ) {
	const paMergeItem_t *ia = (const paMergeItem_t *)a;
	const paMergeItem_t *ib = (const paMergeItem_t *)b;
	shader_t *sa = pa_surfs[ia->idx].shader;
	shader_t *sb = pa_surfs[ib->idx].shader;
	if ( sa != sb ) return sa < sb ? -1 : 1;
	if ( ia->cellX != ib->cellX ) return ia->cellX - ib->cellX;
	if ( ia->cellY != ib->cellY ) return ia->cellY - ib->cellY;
	return ia->idx - ib->idx;
}
static qboolean PA_MergeEligible( paBakedSurf_t *bs ) {
	int i;
	if ( !bs->surf || !bs->shader ) return qfalse;
	if ( bs->shader->sort >= SS_BLEND0 ) return qfalse;
	/* only small surfs (foliage cards/props): merging big
	   surfs loses more to coarser culling than it saves in
	   draw calls (measured: 1024 cell, all surfs: +49% tris
	   in view on Bougainville spawn) */
	if ( bs->radius > 384.0f ) return qfalse;
	if ( bs->surf->numVerts > 512 ) return qfalse;
	if ( bs->surf->numVerts >= SHADER_MAX_VERTEXES - 1 ) return qfalse;
	if ( strstr( bs->shader->name, "pa_ter" ) ||
	     strstr( bs->shader->name, "pa_water" ) ||
	     strstr( bs->shader->name, "pa_foam" ) ||
	     strstr( bs->shader->name, "pa_surf" ) ||
	     strstr( bs->shader->name, "pa_hill" ) ) return qfalse;
	for ( i = 0; i < pa_numDukwSurfs; i++ ) {
		if ( pa_dukwSurfs[i].surf == bs->surf ) return qfalse;
	}
	for ( i = 0; i < pa_numSurfChunks; i++ ) {
		if ( pa_surfChunks[i] == bs->surf ) return qfalse;
	}
	return qtrue;
}
static void PA_MergeStaticSurfs( void ) {
	paMergeItem_t *items;
	paBakedSurf_t *out;
	byte *merged;
	int i, nItems = 0, nOut = 0, nMerged = 0;
	int before = pa_numSurfs;
	float cell = 384.0f;
	if ( !r_pa_merge ) {
		r_pa_merge = ri.Cvar_Get( "r_pa_merge", "1", 0 );
		r_pa_merge_cell = ri.Cvar_Get( "r_pa_merge_cell", "384", 0 );
	}
	if ( !r_pa_merge->integer || pa_numSurfs < 2 ) return;
	if ( r_pa_merge_cell && r_pa_merge_cell->value >= 64.0f ) {
		cell = r_pa_merge_cell->value;
	}
	items = (paMergeItem_t *)ri.Malloc( sizeof( *items ) * pa_numSurfs );
	merged = (byte *)ri.Malloc( pa_numSurfs );
	memset( merged, 0, pa_numSurfs );
	for ( i = 0; i < pa_numSurfs; i++ ) {
		if ( PA_MergeEligible( &pa_surfs[i] ) ) {
			items[nItems].idx = i;
			items[nItems].cellX = (int)floorf( pa_surfs[i].center[0] / cell );
			items[nItems].cellY = (int)floorf( pa_surfs[i].center[1] / cell );
			nItems++;
		}
	}
	qsort( items, nItems, sizeof( *items ), PA_MergeCmp );
	out = (paBakedSurf_t *)ri.Malloc( sizeof( *out ) * pa_numSurfs );
	/* unmerged surfs keep their relative order first (blend draw
	   order vs opaque is by shader sort anyway) */
	for ( i = 0; i < pa_numSurfs; i++ ) {
		if ( !PA_MergeEligible( &pa_surfs[i] ) ) {
			out[nOut++] = pa_surfs[i];
		}
	}
	i = 0;
	while ( i < nItems ) {
		int j = i, verts = 0, indexes = 0, count = 0;
		srfTriangles_t *surf;
		paBakedSurf_t *bs;
		int vOff = 0, iOff = 0, v;
		while ( j < nItems &&
		        pa_surfs[items[j].idx].shader == pa_surfs[items[i].idx].shader &&
		        items[j].cellX == items[i].cellX &&
		        items[j].cellY == items[i].cellY &&
		        verts + pa_surfs[items[j].idx].surf->numVerts < SHADER_MAX_VERTEXES &&
		        indexes + pa_surfs[items[j].idx].surf->numIndexes < SHADER_MAX_INDEXES ) {
			verts += pa_surfs[items[j].idx].surf->numVerts;
			indexes += pa_surfs[items[j].idx].surf->numIndexes;
			j++; count++;
		}
		if ( count == 1 ) {
			out[nOut++] = pa_surfs[items[i].idx];
			i = j;
			continue;
		}
		surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
		memset( surf, 0, sizeof( *surf ) );
		surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
		surf->vitaVboSurfIdx = -1;
#endif
		surf->numVerts = verts;
		surf->numIndexes = indexes;
		surf->verts = (drawVert_t *)ri.Hunk_Alloc(
			sizeof( drawVert_t ) * verts, h_low );
		surf->indexes = (int *)ri.Hunk_Alloc(
			sizeof( int ) * indexes, h_low );
		bs = &out[nOut++];
		bs->surf = surf;
		bs->shader = pa_surfs[items[i].idx].shader;
		for ( ; i < j; i++ ) {
			srfTriangles_t *src = pa_surfs[items[i].idx].surf;
			int k;
			memcpy( surf->verts + vOff, src->verts,
				sizeof( drawVert_t ) * src->numVerts );
			for ( k = 0; k < src->numIndexes; k++ ) {
				surf->indexes[iOff + k] = src->indexes[k] + vOff;
			}
			vOff += src->numVerts;
			iOff += src->numIndexes;
			merged[items[i].idx] = 1;
			nMerged++;
		}
		for ( v = 0; v < verts; v++ ) {
			int a;
			for ( a = 0; a < 3; a++ ) {
				if ( v == 0 || surf->verts[v].xyz[a] < surf->bounds[0][a] )
					surf->bounds[0][a] = surf->verts[v].xyz[a];
				if ( v == 0 || surf->verts[v].xyz[a] > surf->bounds[1][a] )
					surf->bounds[1][a] = surf->verts[v].xyz[a];
			}
		}
		VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
		VectorScale( bs->center, 0.5f, bs->center );
		bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
		VectorCopy( bs->center, surf->localOrigin );
		surf->radius = bs->radius;
	}
	ri.Free( pa_surfs );
	pa_surfs = out;
	pa_numSurfs = nOut;
	pa_maxSurfs = before;
	ri.Free( items );
	ri.Free( merged );
	ri.Printf( PRINT_ALL,
		"PA_Merge: surfs %i -> %i (%i merged, cell %.0f)\n",
		before, nOut, nMerged, cell );
}

static float PA_GuySunVis( paGuy_t *g, const vec3_t origin ) {
	if ( !g->sunVisValid ||
	     Distance( origin, g->sunVisPos ) > 24.0f ) {
		g->sunVis = PA_SunVisibility( origin );
		VectorCopy( origin, g->sunVisPos );
		g->sunVisValid = qtrue;
		ri.Printf( PRINT_ALL,
			"PA_Guys: %s sunVis %.0f at (%.0f %.0f %.0f)\n",
			g->def->name, g->sunVis,
			origin[0], origin[1], origin[2] );
	}
	return g->sunVis;
}

static void PA_GuyLightVert( paGuy_t *g, drawVert_t *dv ) {
	float lit[3];
	int ch;
	/* Same hemisphere+wrap as baked props; sun occluded by
	   the tent via the visibility raycast (small residual =
	   canvas translucency/bounce), ambient a touch lower
	   indoors.  No retail light-probe oracle exists in the
	   sandbox; balance tuned against the lightmapped tent
	   in screenshots, makin night is the binding case. */
	float sunScale = 0.10f + 0.90f * g->sunVis;
	float ambScale = 0.82f + 0.18f * g->sunVis;
	PA_ObjectLight( dv->normal, sunScale, ambScale, lit );
	for ( ch = 0; ch < 3; ch++ ) {
		dv->color[ch] = PA_Graded( lit[ch], ch );
	}
	dv->color[3] = 255;
}

/* Dynamic guy shadow: soft radial decal under the posed
   footprint, elongated/offset along the sun azimuth when the
   guy is sunlit (projected), faint contact-only when occluded
   (retail shadowmap would still ground him).  Mode-8 layer
   shader like the static projected shadows; r_pa_shadows 0
   disables both. */
static shader_t *pa_guyShadowShader;
static void PA_GuyShadowDraw( paGuy_t *g, const vec3_t origin ) {
	float sunLum, alpha, extX, extY, cx, cy, z;
	vec3_t dir;
	float elong, off;
	int i;
	static const float corner[4][2] = {
		{ -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 }
	};
	if ( ( r_pa_shadows && !r_pa_shadows->integer ) ||
	     ( r_drawshadows && !r_drawshadows->integer ) ) return;
	if ( !pa_guyShadowShader ) {
		byte *pic = (byte *)ri.Malloc( 128 * 128 * 4 );
		image_t *img;
		int x, y;
		for ( y = 0; y < 128; y++ ) {
			for ( x = 0; x < 128; x++ ) {
				float dx = ( x - 63.5f ) / 63.5f;
				float dy = ( y - 63.5f ) / 63.5f;
				float r2 = dx * dx + dy * dy;
				float a = r2 >= 1.0f ? 0.0f :
					( 1.0f - r2 ) * ( 1.0f - r2 );
				byte *dst = &pic[( y * 128 + x ) * 4];
				dst[0] = 10; dst[1] = 10; dst[2] = 13;
				dst[3] = (byte)( a * 255.0f );
			}
		}
		img = R_CreateImageOld( "*pa_guy_shadow", pic, 128, 128,
			1, 1, 0, qtrue, qtrue, 0, GL_CLAMP, GL_CLAMP );
		ri.Free( pic );
		pa_guyShadowShader = R_PA_CreateLayerShader(
			"<pa_guy_shadow>", img, 8 );
	}
	if ( !g->shadowSurf ) {
		g->shadowSurf = PA_AmbNewSurf( 4, 6 );
		g->shadowSurf->indexes[0] = 0;
		g->shadowSurf->indexes[1] = 1;
		g->shadowSurf->indexes[2] = 2;
		g->shadowSurf->indexes[3] = 0;
		g->shadowSurf->indexes[4] = 2;
		g->shadowSurf->indexes[5] = 3;
	}
	sunLum = 0.299f * pa_sunColor[0] + 0.587f * pa_sunColor[1] +
		0.114f * pa_sunColor[2];
	/* contact base always; sunlit guys cast a real shadow,
	   scaled by sun elevation like the static masks */
	alpha = 46.0f + g->sunVis * 105.0f * sunLum *
		( 0.30f + 0.70f * ( pa_toSun[2] > 0.0f ?
			pa_toSun[2] : 0.0f ) );
	if ( alpha > 150.0f ) alpha = 150.0f;
	extX = ( g->posedMax[0] - g->posedMin[0] ) * 0.5f + 10.0f;
	extY = ( g->posedMax[1] - g->posedMin[1] ) * 0.5f + 10.0f;
	if ( extX < 22.0f ) extX = 22.0f;
	if ( extY < 22.0f ) extY = 22.0f;
	if ( extX > 95.0f ) extX = 95.0f;
	if ( extY > 95.0f ) extY = 95.0f;
	cx = ( g->posedMin[0] + g->posedMax[0] ) * 0.5f;
	cy = ( g->posedMin[1] + g->posedMax[1] ) * 0.5f;
	/* shadow falls away from the sun, longer at low sun */
	VectorSet( dir, -pa_toSun[0], -pa_toSun[1], 0 );
	if ( VectorNormalize( dir ) < 0.001f ) {
		VectorSet( dir, 1, 0, 0 );
	}
	elong = 1.0f + g->sunVis *
		( pa_toSun[2] > 0.15f ? ( 1.0f - pa_toSun[2] ) : 0.85f );
	off = g->sunVis * 26.0f *
		( pa_toSun[2] > 0.15f ?
			( 1.0f - pa_toSun[2] ) / pa_toSun[2] : 2.0f );
	if ( off > 70.0f ) off = 70.0f;
	z = origin[2] + 1.6f;
	for ( i = 0; i < 4; i++ ) {
		drawVert_t *dv = &g->shadowSurf->verts[i];
		float lx = corner[i][0] * extX;
		float ly = corner[i][1] * extY;
		float along = lx * dir[0] + ly * dir[1];
		float side = -lx * dir[1] + ly * dir[0];
		memset( dv, 0, sizeof( *dv ) );
		dv->xyz[0] = cx + dir[0] * ( along * elong + off ) -
			dir[1] * side;
		dv->xyz[1] = cy + dir[1] * ( along * elong + off ) +
			dir[0] * side;
		dv->xyz[2] = z;
		dv->normal[2] = 1.0f;
		dv->st[0] = corner[i][0] * 0.5f + 0.5f;
		dv->st[1] = corner[i][1] * 0.5f + 0.5f;
		dv->color[0] = dv->color[1] = dv->color[2] = 255;
		dv->color[3] = (byte)alpha;
	}
	VectorCopy( origin, g->shadowSurf->localOrigin );
	R_AddDrawSurf( (surfaceType_t *)g->shadowSurf,
		pa_guyShadowShader, 0 );
}

static void PA_GuyDraw( paGuy_t *g, int now ) {
	static float mats[1024 * 12];
	paGr2AnimLayer_t layers[2];
	int numLayers = 0, pi, si, v, ch;
	vec3_t fwd, left, up = { 0, 0, 1 }, origin;
	float yaw = ( g->def->kind == PA_GUY_WALKER
		? g->walkYaw : g->yaw ) * M_PI / 180.0f;
	qboolean animated = qfalse;
	const paGr2Model_t *matsModel = NULL;
	if ( g->def->kind == PA_GUY_WALKER ) {
		VectorCopy( g->walkPos, origin );
	} else {
		VectorCopy( g->origin, origin );
	}
	VectorSet( fwd, cosf( yaw ), sinf( yaw ), 0 );
	VectorSet( left, -sinf( yaw ), cosf( yaw ), 0 );
	PA_GuySunVis( g, origin );
	VectorSet( g->posedMin, 1e30f, 1e30f, 1e30f );
	VectorSet( g->posedMax, -1e30f, -1e30f, -1e30f );
	if ( r_pa_guyanim && r_pa_guyanim->integer && g->cur ) {
		const paGr2Anim_t *anim = PA_HatAnimLoad( g->cur );
		float bf = 1.0f;
		if ( g->prev && now - g->blendStartMs < 250 ) {
			bf = ( now - g->blendStartMs ) / 250.0f;
			bf = bf * bf * ( 3.0f - 2.0f * bf );
		}
		if ( bf < 1.0f && g->prev ) {
			const paGr2Anim_t *pa = PA_HatAnimLoad( g->prev );
			if ( pa && !pa->failed ) {
				layers[numLayers].anim = pa;
				layers[numLayers].time = g->prevFrozen;
				layers[numLayers].loop = qfalse;
				layers[numLayers].weight = 1.0f - bf;
				layers[numLayers].mask = NULL;
				layers[numLayers].accumulate = qfalse;
				numLayers++;
			}
		}
		if ( anim && !anim->failed ) {
			layers[numLayers].anim = anim;
			layers[numLayers].time = ( now - g->curStartMs )
				* 0.001f * g->curRate;
			/* card idles hold their last frame until the
			   script reacts (waittill animdone) */
			layers[numLayers].loop =
				g->def->kind == PA_GUY_CARD
				? qfalse : qtrue;
			layers[numLayers].weight = bf;
			layers[numLayers].mask = NULL;
			layers[numLayers].accumulate = qfalse;
			numLayers++;
			animated = qtrue;
		}
	}
	for ( pi = 0; pi < g->numParts; pi++ ) {
		paGuyPart_t *part = &g->parts[pi];
		if ( animated && part->model != matsModel &&
		     part->model->numBones <= 1024 ) {
			PA_Gr2_ComputeBoneMatricesBlended( part->model,
				layers, numLayers, NULL, 0, mats );
			matsModel = part->model;
		}
		for ( si = 0; si < part->numSurfs; si++ ) {
			paAmbSurf_t *as = &part->surfs[si];
			if ( g->def->hideGear &&
			     Q_stristr( as->meshName, "_gear" ) ) {
				continue;	/* hidejoint prop bones */
			}
			for ( v = 0; v < as->surf->numVerts; v++ ) {
				const float *sp = &as->srcPos[v * 3];
				const float *sn = &as->srcNrm[v * 3];
				float posedPos[3], posedNrm[3];
				drawVert_t *dv = &as->surf->verts[v];
				if ( animated && matsModel &&
				     as->skinModel == matsModel ) {
					if ( as->skinMesh &&
					     !as->skinMesh->boneIndices &&
					     part->headBone >= 0 ) {
						/* rigid part (helmet):
						   follow JO_head */
						const float *m = &mats[
							part->headBone * 12];
						int r2;
						for ( r2 = 0; r2 < 3; r2++ ) {
							posedPos[r2] =
							  m[r2*4+0]*sp[0] +
							  m[r2*4+1]*sp[1] +
							  m[r2*4+2]*sp[2] +
							  m[r2*4+3];
							posedNrm[r2] =
							  m[r2*4+0]*sn[0] +
							  m[r2*4+1]*sn[1] +
							  m[r2*4+2]*sn[2];
						}
					} else {
						PA_Gr2_SkinVertex(
							as->skinMesh,
							as->skinVert[v],
							mats, sp, sn,
							posedPos, posedNrm );
					}
					sp = posedPos;
					sn = posedNrm;
				}
				for ( ch = 0; ch < 3; ch++ ) {
					dv->xyz[ch] = origin[ch]
						+ fwd[ch] * sp[0]
						+ left[ch] * sp[1]
						+ up[ch] * sp[2];
					dv->normal[ch] = fwd[ch] * sn[0]
						+ left[ch] * sn[1]
						+ up[ch] * sn[2];
				}
				VectorNormalize( dv->normal );
				PA_GuyLightVert( g, dv );
				for ( ch = 0; ch < 3; ch++ ) {
					if ( dv->xyz[ch] < g->posedMin[ch] )
						g->posedMin[ch] = dv->xyz[ch];
					if ( dv->xyz[ch] > g->posedMax[ch] )
						g->posedMax[ch] = dv->xyz[ch];
				}
			}
			VectorCopy( origin, as->surf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)as->surf,
				as->shader, 0 );
		}
	}
	/* props at the posed joint, third-person-weapon placement:
	   prop game coords x fwd = joint native Z, y left = native
	   X, z up = native Y (cyclic), winding swapped only when
	   the joint mirrors or the mesh winds opposite its normals */
	for ( pi = 0; pi < g->numProps; pi++ ) {
		paGuyProp_t *prop = &g->props[pi];
		const paGr2Model_t *bm = g->parts[0].model;
		const paGr2Bone_t *gb;
		vec3_t gunOrigin, gunAxis[3];
		float det;
		vec3_t cr;
		if ( prop->bone < 0 ) continue;
		if ( prop->throwOnly && !( g->cur &&
		     Q_stristr( g->cur->name, "CardThrower_" ) &&
		     !Q_stristr( g->cur->name, "Idle" ) ) ) {
			continue;
		}
		if ( animated && bm != matsModel &&
		     bm->numBones <= 1024 ) {
			PA_Gr2_ComputeBoneMatricesBlended( bm, layers,
				numLayers, NULL, 0, mats );
			matsModel = bm;
		}
		gb = &bm->bones[prop->bone];
		if ( animated && matsModel == bm ) {
			const float *m = &mats[prop->bone * 12];
			int a, r2;
			for ( r2 = 0; r2 < 3; r2++ ) {
				gunOrigin[r2] = m[r2*4+0]*gb->worldPos[0]
					+ m[r2*4+1]*gb->worldPos[1]
					+ m[r2*4+2]*gb->worldPos[2]
					+ m[r2*4+3];
			}
			for ( a = 0; a < 3; a++ ) {
				for ( r2 = 0; r2 < 3; r2++ ) {
					gunAxis[a][r2] =
					  m[r2*4+0]*gb->worldAxis[a][0] +
					  m[r2*4+1]*gb->worldAxis[a][1] +
					  m[r2*4+2]*gb->worldAxis[a][2];
				}
				VectorNormalize( gunAxis[a] );
			}
		} else {
			VectorCopy( gb->worldPos, gunOrigin );
			for ( ch = 0; ch < 3; ch++ ) {
				VectorCopy( gb->worldAxis[ch],
					gunAxis[ch] );
				VectorNormalize( gunAxis[ch] );
			}
		}
		CrossProduct( gunAxis[1], gunAxis[2], cr );
		det = DotProduct( gunAxis[0], cr );
		for ( si = 0; si < prop->numSurfs; si++ ) {
			paAmbSurf_t *as = &prop->surfs[si];
			for ( v = 0; v < as->surf->numVerts; v++ ) {
				const float *sp = &as->srcPos[v * 3];
				const float *sn = &as->srcNrm[v * 3];
				float pp[3], pn[3];
				drawVert_t *dv = &as->surf->verts[v];
				int r2;
				for ( r2 = 0; r2 < 3; r2++ ) {
					pp[r2] = gunOrigin[r2]
					  + gunAxis[2][r2] * sp[0]
					  + gunAxis[0][r2] * sp[1]
					  + gunAxis[1][r2] * sp[2];
					pn[r2] = gunAxis[2][r2] * sn[0]
					  + gunAxis[0][r2] * sn[1]
					  + gunAxis[1][r2] * sn[2];
				}
				for ( ch = 0; ch < 3; ch++ ) {
					dv->xyz[ch] = origin[ch]
						+ fwd[ch] * pp[0]
						+ left[ch] * pp[1]
						+ up[ch] * pp[2];
					dv->normal[ch] = fwd[ch] * pn[0]
						+ left[ch] * pn[1]
						+ up[ch] * pn[2];
				}
				VectorNormalize( dv->normal );
				PA_GuyLightVert( g, dv );
			}
			/* winding: swap once per surf when needed */
			if ( !as->windingFixed ) {
				qboolean swap = ( det < 0.0f ) !=
					( as->orient < 0.0f );
				if ( swap ) {
					int t2;
					for ( t2 = 0; t2 + 2 <
					      as->surf->numIndexes;
					      t2 += 3 ) {
						int tmp =
						  as->surf->indexes[t2+1];
						as->surf->indexes[t2+1] =
						  as->surf->indexes[t2+2];
						as->surf->indexes[t2+2] = tmp;
					}
				}
				as->windingFixed = qtrue; /* swap applied */
			}
			VectorCopy( origin, as->surf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)as->surf,
				as->shader, 0 );
		}
	}
	if ( !g->posedLogged ) {
		g->posedLogged = qtrue;
		ri.Printf( PRINT_ALL,
			"PA_Guys: %s posed bounds (%.1f %.1f %.1f)-"
			"(%.1f %.1f %.1f) origin (%.1f %.1f %.1f) "
			"terrainZ %.1f\n",
			g->def->name,
			g->posedMin[0], g->posedMin[1], g->posedMin[2],
			g->posedMax[0], g->posedMax[1], g->posedMax[2],
			origin[0], origin[1], origin[2],
			PA_TerrainHeightAt( origin[0], origin[1], NULL ) );
	}
	PA_GuyShadowDraw( g, origin );
}

static void PA_GuysInit( void ) {
	int i, d;
	pa_guysInit = qtrue;
	pa_guyShadowShader = NULL;	/* image may not survive map/vid restart */
	pa_guysHash = pa_shellEntHash;
	/* free the previous map's expanded-vert buffers (surfs
	   themselves are hunk, like the plane) */
	for ( i = 0; i < pa_numGuys; i++ ) {
		int pi, si;
		for ( pi = 0; pi < pa_guys[i].numParts; pi++ ) {
			for ( si = 0; si < pa_guys[i].parts[pi].numSurfs;
			      si++ ) {
				paAmbSurf_t *as =
					&pa_guys[i].parts[pi].surfs[si];
				if ( as->srcPos ) ri.Free( as->srcPos );
				if ( as->srcNrm ) ri.Free( as->srcNrm );
				if ( as->skinVert ) ri.Free( as->skinVert );
			}
		}
		for ( pi = 0; pi < pa_guys[i].numProps; pi++ ) {
			for ( si = 0; si < pa_guys[i].props[pi].numSurfs;
			      si++ ) {
				paAmbSurf_t *as =
					&pa_guys[i].props[pi].surfs[si];
				if ( as->srcPos ) ri.Free( as->srcPos );
				if ( as->srcNrm ) ri.Free( as->srcNrm );
				if ( as->skinVert ) ri.Free( as->skinVert );
			}
		}
	}
	pa_numGuys = 0;
	memset( pa_guys, 0, sizeof( pa_guys ) );
	if ( !pa_hatInit ) PA_HatParse();
	for ( d = 0; d < (int)( sizeof( pa_guyDefs ) /
			sizeof( pa_guyDefs[0] ) ); d++ ) {
		paShellEnt_t *ent;
		paGuy_t *g;
		if ( Q_stricmp( pa_guyDefs[d].map, pa_guyMap ) ) {
			continue;
		}
		ent = PA_ShellFindEnt( pa_guyDefs[d].name );
		if ( !ent || !ent->model[0] ) {
			ri.Printf( PRINT_WARNING,
				"PA_Guys: %s $%s entity/model missing\n",
				pa_guyMap, pa_guyDefs[d].name );
			continue;
		}
		if ( pa_numGuys >= PA_GUY_MAX ) break;
		g = &pa_guys[pa_numGuys++];
		g->def = &pa_guyDefs[d];
		Q_strncpyz( g->hag, ent->model, sizeof( g->hag ) );
		VectorCopy( ent->origin, g->origin );
		VectorCopy( ent->origin, g->walkPos );
		g->yaw = ent->angles[1];
		g->walkYaw = g->yaw;
		g->rand = 12345u + pa_numGuys * 2654435761u
			+ (unsigned)ri.Milliseconds();
		g->cardIdle = g->def->card;
		g->cardPhase = 2;
		PA_GuyBuild( g, ent );
	}
	/* any other hag character entity we do not drive? */
	for ( i = 0; i < pa_numShellEnts; i++ ) {
		paShellEnt_t *ent = &pa_shellEnts[i];
		int k;
		qboolean known = qfalse;
		if ( !Q_stristr( ent->model, ".hag" ) ) continue;
		if ( Q_stricmp( ent->classname, "animate" ) &&
		     Q_stricmp( ent->classname, "actor" ) ) {
			continue;
		}
		for ( k = 0; k < pa_numGuys; k++ ) {
			if ( !Q_stricmp( pa_guys[k].def->name,
					ent->name ) ) {
				known = qtrue;
			}
		}
		if ( !known ) {
			ri.Printf( PRINT_WARNING,
				"PA_Guys: undriven character $%s %s %s "
				"at (%.0f %.0f %.0f)\n",
				ent->name, ent->classname, ent->model,
				ent->origin[0], ent->origin[1],
				ent->origin[2] );
		}
	}
	ri.Printf( PRINT_ALL, "PA_Guys: %s %i guys\n",
		pa_guyMap, pa_numGuys );
}

static void PA_ShellGuysFrame( int now, float dt ) {
	int i;
	if ( !r_pa_guyanim ) {
		r_pa_guyanim = ri.Cvar_Get( "r_pa_guyanim", "1", 0 );
	}
	if ( !r_pa_bodies || !r_pa_bodies->integer ) {
		return;	/* Menu Models off */
	}
	if ( !pa_guysInit || pa_guysHash != pa_shellEntHash ) {
		PA_GuysInit();
	}
	for ( i = 0; i < pa_numGuys; i++ ) {
		paGuy_t *g = &pa_guys[i];
		if ( !g->built || g->failed ) continue;
		if ( g->def->kind == PA_GUY_WALKER ) {
			if ( !PA_GuyWalkerFrame( g, now, dt ) ) {
				continue;
			}
		} else {
			PA_GuyAdvance( g, now );
		}
		PA_GuyDraw( g, now );
	}
}

/*===========================================================================
Pacific Assault first-person viewmodel (FFA tonight, static first).

Census (WEAPONS.md): retail viewmodel = arms animation .gr2 files
(models/characters/player/arms/US_Garand/US_Garand_idle.gr2 etc,
animation-only, 0 meshes) driving a skinned weapon .gr2
(models/weapons/US_Garand/US_Garand.gr2, 4 meshes) via the .hag
definition (models/weapons/US_Garand.hag, TIKI-syntax).  No skinning
yet (characters last), so draw the weapon mesh in bind pose,
camera-relative, like the shell plane dynamic surfaces.  Gate:
PA world + no func_shellcamera (not a shell menu) + pa_viewmodel_on
bridge cvar (cgame sets it when alive; default 1 so a listen-server
FFA spawn shows it even before cgame writes).  r_pa_viewmodel 0 off.

Placement is derived from the data, not eyeballed (2026-12-14):
weapon_mapping.xml AnimPrefix us_garand -> fps_anims_rifle.hag
us_garand_idle -> arms/US_Garand/US_Garand_idle.gr2.  That file's
skeleton local transforms equal its single animation frame
(verified track-by-track), so JO_gun/JO_eyes world transforms are
the authored idle pose.  JO_eyes is the FPS camera reference
(aim_idle puts JO_gun centred on it, sights up); the weapon root
attaches at JO_gun with JO_gun's orientation, scale 1.0
(american_army_fps.hag setup scale 1.0; UnitsPerMeter 100 ->
0.5 game units/cm in the loader).  Idle offset JO_gun-JO_eyes =
fwd 5.30 / right 3.76 / down 9.63 game units, barrel pitched
down 1.65 deg.  r_pa_vm_fwd/right/down are additive tweaks
(default 0).  Recoil kick: pa_vm_kick_seq bridge (fgame bumps
on fire) -> brief back/up offset.
===========================================================================*/
#define PA_VM_MAX_SURFS 64
typedef struct paVmCache_s {
	paAmbSurf_t surfs[PA_VM_MAX_SURFS];
	int numSurfs;
	/* FPS arms: player_arms.gr2 skinned once by this gun's arms
	   idle skeleton pose, verts stored relative to JO_eyes */
	paAmbSurf_t armSurfs[PA_VM_MAX_SURFS];
	int numArmSurfs;
	/* fire/reload/aim arms anims (retail fps_anims sets):
	   animArmSurfs keep bind-pose srcPos for per-frame skinning.
	   Alias exceptions (fps_anims_*.hag, not filename-derived):
	   axe/sword fire = _melee, grenade fire = _throw and
	   charge = _pull, satchel charge/fire = _charge/_throw
	   with corpsman_equip pullout, mine equip = corpsman_equip
	   and fire = engineer_toss, Model97 aim_fire = _fire,
	   Colt/Nambu reload2, bolt guns
	   rechamber, segmented reload_single/reload_end. */
	paAmbSurf_t animArmSurfs[PA_VM_MAX_SURFS];
	int numAnimArmSurfs;
	const paGr2Model_t *armModel, *poseModel;
	const paGr2Anim_t *animFire, *animReload, *animAimIdle, *animAimFire;
	const paGr2Anim_t *animReload2, *animReloadSingle, *animReloadEnd;
	const paGr2Anim_t *animPullout, *animPutaway, *animCharge;
	const paGr2Anim_t *animRechamber, *animAimRechamber;
	const paGr2Anim_t *animMelee; /* fps *_melee (bash) */
	float fireRate, chargeRate, reloadRate, rechamberRate;
	int gunBone, eyesBone, propBone;
	float muzzleX;	/* weapon bounds max x (barrel tip, local) */
	vec3_t muzzle;	/* tag_barrel bone pos, weapon local game axes */
	vec3_t eject;	/* tag_eject bone pos, weapon local */
	/* reload clip/drum/shell model (anims_*.hag framed
	   attachmodel): drawn at the posed JO_prop (JO_gun for
	   Garand/Arisaka/JPN44/Riot) during reload.  Was
	   missing on every gun, FP and TP. */
	paAmbSurf_t clipSurfs[PA_VM_MAX_SURFS];
	int numClipSurfs;
	paAmbSurf_t clipSurfsNE[PA_VM_MAX_SURFS];
	int numClipSurfsNE;
	/* US45 extra moon clips (empty_right / full_right) */
	paAmbSurf_t clipSurfs2[16], clipSurfs3[16];
	int numClipSurfs2, numClipSurfs3;
	int clipJoint;	/* 0 JO_prop, 1 JO_gun */
	/* weapon-mesh reload anims (slide/magazine/cylinder
	   motion; the gun mesh was rigid bind pose) */
	const paGr2Model_t *gunModel;
	const paGr2Anim_t *gunAnimReload, *gunAnimReloadSingle;
	const paGr2Anim_t *gunAnimReloadEnd, *gunAnimEmptyIdle;
	vec3_t bulletSpawn, bulletL, bulletR; /* weapon-local */
	int magVerts;	/* magazine/falseClipJO-weighted verts */
	/* Retail fire entry tagdlight/tagspawn tag_barrel
	   (bug 24): per-gun flash colour/radius/life and
	   muzzle-smoke count/life/alpha, parsed from the
	   weapon .hag in PA_VmLoad.  Defaults = old generic. */
	float flashColor[3], flashRadius, flashLife;
	int flashCount;
	int smokeCount;
	float smokeLife, smokeAlpha, smokeColor[3];
	qboolean init, failed;
	vec3_t offset;	/* JO_gun-JO_eyes, game axes fwd/left/up */
	vec3_t axis[3];	/* JO_gun local X/Y/Z in game axes */
	float det;	/* det of mesh->camera rotation (sign) */
	float cfMin, cfMax;	/* authored depth range rel camera */
} paVmCache_t;
static paVmCache_t pa_vmCache[PA_NUM_WEAPONS];
static int pa_vmCur = -1;
static cvar_t *r_pa_viewmodel, *r_pa_vm_fwd, *r_pa_vm_right;
static cvar_t *r_pa_vm_down, *pa_viewmodel_on;
static cvar_t *pa_vm_kick_seq, *r_pa_vm_force, *pa_weapon_index;
static cvar_t *r_pa_vm_fovscale, *r_pa_vm_depthscale;
static cvar_t *r_pa_arms;
static cvar_t *r_pa_vm_brightness;
static float pa_vmKickSeqSeen, pa_vmKickT;
static cvar_t *pa_vm_reload_seq, *pa_vm_reload_dur_active;
static cvar_t *pa_aim_frac, *pa_vm_kick_mag, *r_pa_vm_anim;
static cvar_t *pa_aim_fov;
static float pa_vmReloadSeqSeen, pa_vmReloadT, pa_vmReloadDurCur;
static cvar_t *pa_vm_reload_kind, *pa_vm_reload_need;
static cvar_t *pa_vm_reload_empty, *pa_vm_clip;
static cvar_t *pa_vm_charge_seq, *pa_vm_charge_on;
static float pa_vmChargeSeqSeen, pa_vmChargeT;
static cvar_t *pa_vm_bash_seq, *pa_mg_on;
static float pa_vmBashSeqSeen, pa_vmBashT;
static int pa_vmBashIdx = -1;
static int pa_vmKickIdx = -1, pa_vmReloadIdx = -1, pa_vmChargeIdx = -1;
static int pa_vmReloadKindCur, pa_vmReloadNeedCur, pa_vmReloadEmptyCur;
/* weapon switch sequence: putaway(old) then pullout(new),
   visual only (server switch is instant); fire/reload/
   charge cancels it */
static int pa_vmSwitchFrom = -1;
static float pa_vmSwitchT;
static int pa_vmDrawIdx = -1;
static vec3_t pa_vmPropOffset;	/* posed JO_prop rel JO_eyes */
static const float *pa_vmGunMats; /* FP gun pose, frame-local */
static qboolean pa_vmHideMag;
static const float *pa_tpGunMats;
static qboolean pa_tpHideMag;
static vec3_t pa_vmPropAxis[3];
static qboolean pa_vmPropOk;
static float pa_vmPutDur;

/* viewmodel mesh path from the retail .hag (setup path+skelmodel);
   grenade/satchel .hag files are $include stubs, so follow the
   include chain (depth-capped) until setup is found */
static qboolean PA_VmModelPathFile( const char *hagPath, char *dir,
	char *skel, int depth ) {
	char *buf = NULL, *p;
	if ( depth > 3 || ri.FS_ReadFile( hagPath, (void **)&buf ) == -1 || !buf ) {
		return qfalse;
	}
	for ( p = buf; *p; p++ ) {
		if ( ( p == buf || p[-1] == '\n' ) ) {
			char *q = p;
			while ( *q == ' ' || *q == '\t' ) q++;
			if ( !Q_strncmp( q, "$include ", 9 ) ) {
				char inc[MAX_QPATH] = "";
				sscanf( q + 9, "%s", inc );
				if ( inc[0] ) {
					PA_VmModelPathFile( inc, dir, skel, depth + 1 );
				}
			} else if ( !Q_strncmp( q, "path ", 5 ) && !dir[0] ) {
				sscanf( q + 5, "%s", dir );
			} else if ( !Q_strncmp( q, "skelmodel ", 10 ) && !skel[0] ) {
				sscanf( q + 10, "%s", skel );
			}
		}
	}
	ri.FS_FreeFile( buf );
	return dir[0] && skel[0];
}
static qboolean PA_VmModelPath( int idx, char *out, int outSize ) {
	char hagPath[MAX_QPATH], dir[MAX_QPATH] = "", skel[MAX_QPATH] = "";
	PA_WeaponHagPath( idx, hagPath, sizeof( hagPath ) );
	if ( !PA_VmModelPathFile( hagPath, dir, skel, 0 ) ) {
		return qfalse;
	}
	Com_sprintf( out, outSize, "%s/%s", dir, skel );
	return qtrue;
}

/* Reload attach models + framed attach/swap/remove timing
   and magazine hidejoint windows from retail anims_*.hag
   (audit 2026-12-18 bug 17; remove/hide audit 2026-12-20
   slice 3).  Frames are 30fps authored:
   - Mag guns attach the EMPTY clip at attachFrame, swap to
     the full clip at swapFrame, and REMOVE it at
     removeFrame (inserted); the gun's own magazine joint
     is hidden hideFrom..hideTo.  The old code had neither:
     the hand clip lingered to reload end (BAR 55->118f,
     Model96 97->156f, Thompson 71->113f) while a duplicate
     magazine stayed in the gun the whole reload.
   - Nambu empty reload never swaps (full clip reload2).
   - Springfield transfers JO_gun -> bulletSpawn at 80,
     removed 110.  US45: empty moon clip(s) in hand
     29..36 of the dump (right one only when need>3),
     full_left in hand then into bulletJO_L, second clip
     (need>3) in hand 45..71 then bulletJO_R; falseClipJO
     hidden until frame 62 (one) / 104 (two).
   - Segmented (Riot/SpringSniper): shell/round only
     during each single phase, removed at phase exit. */
#define PA_CLIP_JOINT_PROP 0
#define PA_CLIP_JOINT_GUN 1
#define PA_CLIP_JOINT_BULLETSPAWN 2
#define PA_CLIP_JOINT_BULLETL 3
#define PA_CLIP_JOINT_BULLETR 4
static const struct {
	const char *empty, *notEmpty;
	const char *extraEmpty, *extraFull; /* US45 only */
	int joint;          /* PA_CLIP_JOINT_* */
	int attachFrame;    /* 30fps framed attachmodel */
	int swapFrame;      /* empty->full swap, -1 none */
	int removeFrame;    /* removeattachedmodel, -1 exit */
	int hideFrom, hideTo; /* hidejoint magazine window */
} pa_clipModels[PA_NUM_WEAPONS] = {
	{ "models/weapons/us_colt45/us_colt45_clip.gr2",
	  "models/weapons/us_colt45/us_colt45_clip_notempty.gr2",
	  NULL, NULL, 0, 0, 20, 71, 0, 70 },
	{ "models/weapons/us45/us45_clip_empty_left.gr2",
	  "models/weapons/us45/us45_clip_full_left.gr2",
	  "models/weapons/us45/us45_clip_empty_right.gr2",
	  "models/weapons/us45/us45_clip_full_right.gr2",
	  0, 29, -1, -1, -1, -1 },
	{ "models/weapons/nambu_pistol/nambu_pistol_clip.gr2",
	  "models/weapons/nambu_pistol/nambu_pistol_clip_notempty.gr2",
	  NULL, NULL, 0, 11, -1, 54, 11, 52 },
	{ "models/weapons/us_garand/us_garand_clip.gr2", NULL,
	  NULL, NULL, 1, 10, -1, 75, -1, -1 },
	{ "models/weapons/m1_carbine/m1_carbine_clip.gr2",
	  "models/weapons/m1_carbine/m1_carbine_clip_notempty.gr2",
	  NULL, NULL, 0, 9, 15, 37, 9, 35 },
	{ "models/weapons/arisaka/arisaka_clip.gr2", NULL,
	  NULL, NULL, 1, 38, -1, 110, -1, -1 },
	{ "models/weapons/us_springfieldsniper/us_springfieldsniper_clip.gr2",
	  NULL, NULL, NULL, 1, 10, -1, -1, -1, -1 },
	{ "models/weapons/arisaka/arisaka_clip.gr2", NULL,
	  NULL, NULL, 1, 38, -1, 100, -1, -1 },
	{ "models/weapons/jpn_44/jpn_44_clip.gr2", NULL,
	  NULL, NULL, 1, 53, -1, 115, -1, -1 },
	{ "models/weapons/arisaka/arisaka_clip.gr2", NULL,
	  NULL, NULL, 1, 38, -1, 95, -1, -1 },
	{ "models/weapons/thompson/thompson_drum.gr2",
	  "models/weapons/thompson/thompson_drum_notempty.gr2",
	  NULL, NULL, 0, 23, 35, 71, 23, 70 },
	{ "models/weapons/thompson/thompson30_clip.gr2",
	  "models/weapons/thompson/thompson30_clip_notempty.gr2",
	  NULL, NULL, 0, 23, 35, 71, 23, 70 },
	{ "models/weapons/reising/reising_clip.gr2",
	  "models/weapons/reising/reising_clip_notempty.gr2",
	  NULL, NULL, 0, 16, 30, 66, 16, 66 },
	{ "models/weapons/smgtype100/smgtype100_clip.gr2",
	  "models/weapons/smgtype100/smgtype100_clip_notempty.gr2",
	  NULL, NULL, 0, 17, 30, 52, 17, 50 },
	{ "models/weapons/us_johnson/us_johnson_clip.gr2",
	  "models/weapons/us_johnson/us_johnson_clip_notempty.gr2",
	  NULL, NULL, 0, 25, 35, 66, 25, 64 },
	{ "models/weapons/us_bar/us_bar_clip.gr2",
	  "models/weapons/us_bar/us_bar_clip_notempty.gr2",
	  NULL, NULL, 0, 19, 30, 55, 20, 55 },
	{ "models/weapons/jpn_model96lmg/jpn_model96lmg_clip.gr2",
	  "models/weapons/jpn_model96lmg/jpn_model96lmg_clip_notempty.gr2",
	  NULL, NULL, 0, 37, 50, 97, 37, 95 },
	{ "models/weapons/us_riot/us_riot_shell.gr2", NULL,
	  NULL, NULL, 1, 5, -1, -1, -1, -1 },
};
/* Clip models in hand / in gun at reload age `age`:
   slot 0 empty, 1 not-empty/full, 2 US45 empty_right,
   3 US45 full_right.  Returns count (0..3). */
typedef struct { int slot, joint; } paClipDraw_t;
static int PA_ClipDrawList( int idx, float age, int need,
		qboolean clipEmpty, paClipDraw_t *out ) {
	const paWeaponEntry_t *we = &pa_weapons[idx];
	float frame = age * 30.0f;
	int n = 0;
	if ( idx >= 18 || !pa_clipModels[idx].empty ) return 0;
	if ( we->reloadKind == PA_RELOAD_SEGMENTED ) {
		float segStart = we->reloadDur;
		float segEnd = segStart + we->reloadSeg
			* ( need > 0 ? need : 1 );
		/* Riot segments run at rate 1.5: frame in seg time */
		float rate = idx == 17 ? 1.5f : 1.0f;
		if ( age < segStart || age >= segEnd ) return 0;
		frame = ( age - segStart ) * 30.0f * rate;
		frame -= (int)( frame / ( we->reloadSeg * 30.0f * rate ) )
			* ( we->reloadSeg * 30.0f * rate );
		if ( frame < pa_clipModels[idx].attachFrame ) return 0;
		out[n].slot = 0;
		out[n++].joint = pa_clipModels[idx].joint;
		return n;
	}
	if ( we->reloadKind == PA_RELOAD_REVOLVER ) {
		if ( age < we->reloadDur ) {
			/* dump: empties in hand 29..36 */
			if ( frame >= 29.0f && frame < 36.0f ) {
				out[n].slot = 0;
				out[n++].joint = PA_CLIP_JOINT_PROP;
				if ( need > 3 ) {
					out[n].slot = 2;
					out[n++].joint = PA_CLIP_JOINT_PROP;
				}
			}
			return n;
		}
		frame = ( age - we->reloadDur ) * 30.0f;
		if ( need > 3 ) { /* reload_two */
			if ( frame < 28.0f ) {
				out[n].slot = 1;
				out[n++].joint = PA_CLIP_JOINT_PROP;
			}
			if ( frame >= 28.0f ) {
				out[n].slot = 1;
				out[n++].joint = PA_CLIP_JOINT_BULLETL;
			}
			if ( frame >= 45.0f && frame < 71.0f ) {
				out[n].slot = 1;
				out[n++].joint = PA_CLIP_JOINT_PROP;
			}
			if ( frame >= 71.0f ) {
				out[n].slot = 3;
				out[n++].joint = PA_CLIP_JOINT_BULLETR;
			}
		} else { /* reload_one */
			if ( frame < 29.0f ) {
				out[n].slot = 1;
				out[n++].joint = PA_CLIP_JOINT_PROP;
			}
			if ( frame >= 28.0f ) {
				out[n].slot = 1;
				out[n++].joint = PA_CLIP_JOINT_BULLETL;
			}
		}
		return n;
	}
	if ( frame < pa_clipModels[idx].attachFrame ) return 0;
	if ( pa_clipModels[idx].removeFrame >= 0
	     && frame >= pa_clipModels[idx].removeFrame ) {
		return 0;
	}
	if ( idx == 5 ) { /* Springfield JO_gun -> bulletSpawn */
		out[n].slot = 0;
		out[n++].joint = frame < 80.0f
			? PA_CLIP_JOINT_GUN
			: PA_CLIP_JOINT_BULLETSPAWN;
		return n;
	}
	out[n].joint = pa_clipModels[idx].joint;
	if ( !clipEmpty && pa_clipModels[idx].notEmpty ) {
		out[n].slot = 1;
	} else if ( clipEmpty && pa_clipModels[idx].swapFrame >= 0
	     && frame >= pa_clipModels[idx].swapFrame
	     && pa_clipModels[idx].notEmpty ) {
		out[n].slot = 1;
	} else {
		out[n].slot = 0;
	}
	return n + 1;
}
/* Authored hidejoint magazine (falseClipJO on US45):
   the gun's own magazine is out while the hand clip is. */
static qboolean PA_MagHiddenAt( int idx, float age, int need ) {
	const paWeaponEntry_t *we;
	float frame;
	if ( idx >= 18 ) return qfalse;
	we = &pa_weapons[idx];
	if ( we->reloadKind == PA_RELOAD_REVOLVER ) {
		if ( age < we->reloadDur ) return qtrue;
		frame = ( age - we->reloadDur ) * 30.0f;
		return frame < ( need > 3 ? 104.0f : 62.0f );
	}
	if ( pa_clipModels[idx].hideFrom < 0 ) return qfalse;
	frame = age * 30.0f;
	return frame >= pa_clipModels[idx].hideFrom
		&& frame < pa_clipModels[idx].hideTo;
}

/* Weapon-mesh anim + time for a reload at `age`, shared
   FP/TP.  Full reloads scale the gun anim to the server
   duration (Colt/Nambu reload2 is shorter than the empty
   gun anim); segmented/revolver phases play 1:1. */
static const paGr2Anim_t *PA_GunReloadAnimAt( paVmCache_t *vm,
		int idx, float age, int need, qboolean clipEmpty,
		float *outT );
static const paGr2Anim_t *PA_GunReloadAnimAt( paVmCache_t *vm,
		int idx, float age, int need, qboolean clipEmpty,
		float *outT ) {
	const paWeaponEntry_t *we = &pa_weapons[idx];
	const paGr2Anim_t *anim = NULL;
	float t = age;
	if ( idx >= 18 || !vm->gunModel ) return NULL;
	if ( we->reloadKind == PA_RELOAD_SEGMENTED ) {
		if ( age < we->reloadDur ) {
			anim = vm->gunAnimReload;
			t = anim && !anim->failed && we->reloadDur > 0
				? age * anim->duration / we->reloadDur
				: age;
		} else if ( age < we->reloadDur
				+ we->reloadSeg * ( need > 0 ? need : 1 ) ) {
			float segT = age - we->reloadDur;
			segT -= (int)( segT / we->reloadSeg )
				* we->reloadSeg;
			anim = vm->gunAnimReloadSingle;
			t = segT;
		} else {
			anim = vm->gunAnimReloadEnd;
			t = age - we->reloadDur
				- we->reloadSeg * ( need > 0 ? need : 1 );
		}
	} else if ( we->reloadKind == PA_RELOAD_REVOLVER ) {
		if ( age < we->reloadDur ) {
			/* US45 gun dump anim is 2.10s vs 1.40s arms */
			anim = vm->gunAnimReload;
			t = anim && !anim->failed && we->reloadDur > 0
				? age * anim->duration / we->reloadDur
				: age;
		} else {
			anim = need > 3 ? vm->gunAnimReloadEnd
				: vm->gunAnimReloadSingle;
			t = age - we->reloadDur;
		}
	} else {
		float total = PA_ReloadTotalDur( idx, need,
			clipEmpty ? 1 : 0 );
		anim = vm->gunAnimReload;
		if ( anim && !anim->failed && total > 0.0f ) {
			t = age * anim->duration / total;
		}
	}
	if ( !anim || anim->failed ) return NULL;
	if ( t < 0.0f ) t = 0.0f;
	if ( t > anim->duration ) t = anim->duration;
	*outT = t;
	return anim;
}
static paAmbSurf_t *PA_ClipSurfsFor( paVmCache_t *vm, int slot,
		int *num ) {
	switch ( slot ) {
	case 1: *num = vm->numClipSurfsNE; return vm->clipSurfsNE;
	case 2: *num = vm->numClipSurfs2; return vm->clipSurfs2;
	case 3: *num = vm->numClipSurfs3; return vm->clipSurfs3;
	default: *num = vm->numClipSurfs; return vm->clipSurfs;
	}
}

/* ---- bug 24: retail per-gun muzzle flash/smoke ---- */
static void PA_ParseFireFxFile( const char *hagPath, int depth,
		paVmCache_t *vm, int *seenDlight ) {
	char *buf = NULL, *p;
	if ( depth > 3
	     || ri.FS_ReadFile( hagPath, (void **)&buf ) == -1
	     || !buf ) {
		return;
	}
	for ( p = buf; *p; p++ ) {
		char *q = p;
		if ( p != buf && p[-1] != '\n' ) continue;
		while ( *q == ' ' || *q == '\t' ) q++;
		if ( !Q_strncmp( q, "$include ", 9 ) ) {
			char inc[MAX_QPATH] = "";
			sscanf( q + 9, "%s", inc );
			if ( inc[0] ) {
				PA_ParseFireFxFile( inc, depth + 1, vm,
					seenDlight );
			}
		} else if ( !Q_strncmp( q, "entry tagdlight tag_barrel", 26 )
		            && *seenDlight == 1 ) {
			*seenDlight = 2; /* aim_fire set: stop */
		} else if ( !Q_strncmp( q, "entry tagdlight tag_barrel", 26 )
		            && !*seenDlight ) {
			/* fire + aim_fire duplicate the set; first wins */
			*seenDlight = 1;
			sscanf( q + 26, "%f %f %f %f %f",
				&vm->flashColor[0], &vm->flashColor[1],
				&vm->flashColor[2], &vm->flashRadius,
				&vm->flashLife );
		} else if ( !Q_strncmp( q, "entry tagspawn tag_barrel", 25 )
		            && *seenDlight == 1 ) {
			/* one tagspawn block: scan to closing paren */
			char *open = strchr( q, '(' );
			char *close = open ? strchr( open, ')' ) : NULL;
			char block[1024];
			char model[MAX_QPATH] = "";
			int count = 1;
			float alpha = -1, life = -1, col[3] = { -1, -1, -1 };
			char *t;
			if ( !open || !close
			     || close - open > (int)sizeof( block ) - 1 ) {
				continue;
			}
			memcpy( block, open, close - open );
			block[close - open] = '\0';
			if ( ( t = strstr( block, "model " ) ) != NULL ) {
				sscanf( t + 6, "%s", model );
			}
			if ( ( t = strstr( block, "count " ) ) != NULL ) {
				sscanf( t + 6, "%i", &count );
			}
			if ( ( t = strstr( block, "alpha " ) ) != NULL ) {
				sscanf( t + 6, "%f", &alpha );
			}
			if ( ( t = strstr( block, "life " ) ) != NULL ) {
				sscanf( t + 5, "%f", &life );
			}
			if ( ( t = strstr( block, "color " ) ) != NULL ) {
				sscanf( t + 6, "%f %f %f",
					&col[0], &col[1], &col[2] );
			}
			if ( Q_stristr( model, "smoke" ) ) {
				if ( vm->smokeCount <= 0
				     || life > vm->smokeLife ) {
					vm->smokeCount = count;
					if ( life > 0 ) vm->smokeLife = life;
					if ( alpha >= 0 ) {
						vm->smokeAlpha = alpha;
					}
					if ( col[0] >= 0 ) {
						memcpy( vm->smokeColor, col,
							sizeof( col ) );
					}
				}
			} else if ( model[0] ) {
				vm->flashCount += count;
				if ( life > 0
				     && life < vm->flashLife ) {
					/* sprite life, not dlight */
				}
			}
		}
	}
	ri.FS_FreeFile( buf );
}
static void PA_ParseFireFx( int idx, paVmCache_t *vm ) {
	char hagPath[MAX_QPATH];
	int seen = 0;
	VectorSet( vm->flashColor, 0.65f, 0.6f, 0.45f );
	vm->flashRadius = 150.0f;
	vm->flashLife = 0.11f;
	vm->flashCount = 0;
	vm->smokeCount = 0;
	vm->smokeLife = 0.3f;
	vm->smokeAlpha = 0.2f;
	VectorSet( vm->smokeColor, 0.5f, 0.5f, 0.5f );
	PA_WeaponHagPath( idx, hagPath, sizeof( hagPath ) );
	PA_ParseFireFxFile( hagPath, 0, vm, &seen );
	ri.Printf( PRINT_ALL,
		"PA_FireFx[%i] %s dlight %.2f %.2f %.2f r%.0f life%.2f "
		"flashSprites %i smoke x%i life%.2f alpha%.2f\n",
		idx, pa_weapons[idx].hag,
		vm->flashColor[0], vm->flashColor[1],
		vm->flashColor[2], vm->flashRadius, vm->flashLife,
		vm->flashCount, vm->smokeCount, vm->smokeLife,
		vm->smokeAlpha );
}

/* World-space muzzle smoke pool (TP guns, MG, mortar):
   FP smoke stays in the viewmodel pool. */
#define PA_SMOKE_POOL 128
static struct {
	vec3_t pos, vel;
	float born, life, alpha, size;
	float color[3];
} pa_smokePool[PA_SMOKE_POOL];
static int pa_smokeNext;
static void PA_SpawnMuzzleSmoke( const vec3_t pos,
		const vec3_t vel, float life, float alpha,
		float size, const float color[3] ) {
	int i = pa_smokeNext;
	pa_smokeNext = ( pa_smokeNext + 1 ) % PA_SMOKE_POOL;
	VectorCopy( pos, pa_smokePool[i].pos );
	VectorCopy( vel, pa_smokePool[i].vel );
	pa_smokePool[i].born = ri.Milliseconds() * 0.001f;
	pa_smokePool[i].life = life;
	pa_smokePool[i].alpha = alpha;
	pa_smokePool[i].size = size;
	pa_smokePool[i].color[0] = color[0];
	pa_smokePool[i].color[1] = color[1];
	pa_smokePool[i].color[2] = color[2];
}
static void PA_SmokeFrame( void ) {
	static srfTriangles_t *surfPool[PA_SMOKE_POOL];
	srfTriangles_t *surf;
	static shader_t *shader;
	float nowS = ri.Milliseconds() * 0.001f;
	int i, q, ch;
	if ( !surfPool[0] ) {
		image_t *img = PA_FindTex(
			"textures/vfx/environmental/alphas/"
			"dust_smoke_dyn02.dds" );
		for ( i = 0; i < PA_SMOKE_POOL; i++ ) {
			surfPool[i] = PA_AmbNewSurf( 4, 6 );
			surfPool[i]->indexes[0] = 0;
			surfPool[i]->indexes[1] = 1;
			surfPool[i]->indexes[2] = 2;
			surfPool[i]->indexes[3] = 0;
			surfPool[i]->indexes[4] = 2;
			surfPool[i]->indexes[5] = 3;
		}
		shader = img
			? R_PA_CreateMaterialShader( "<pa_smoke>",
				img, NULL, NULL, qtrue, qfalse,
				qtrue, 3, 0.0f, 0.0f, 0.0f, 0.0f,
				qfalse )
			: pa_flatShader;
	}
	for ( i = 0; i < PA_SMOKE_POOL; i++ ) {
		float age = nowS - pa_smokePool[i].born;
		vec3_t pos;
		float size, a;
		if ( pa_smokePool[i].life <= 0 || age < 0
		     || age > pa_smokePool[i].life ) {
			continue;
		}
		for ( ch = 0; ch < 3; ch++ ) {
			pos[ch] = pa_smokePool[i].pos[ch]
				+ pa_smokePool[i].vel[ch] * age;
		}
		surf = surfPool[i];
		pos[2] += 12.0f * age;
		size = pa_smokePool[i].size + age * 14.0f;
		a = pa_smokePool[i].alpha
			* ( 1.0f - age / pa_smokePool[i].life );
		for ( q = 0; q < 4; q++ ) {
			drawVert_t *dv = &surf->verts[q];
			float sx = ( q & 1 ) ? 1.0f : -1.0f;
			float sy = ( q & 2 ) ? 1.0f : -1.0f;
			for ( ch = 0; ch < 3; ch++ ) {
				dv->xyz[ch] = pos[ch]
					+ tr.refdef.viewaxis[1][ch]
						* sx * size
					+ tr.refdef.viewaxis[2][ch]
						* sy * size;
				dv->normal[ch] =
					tr.refdef.viewaxis[0][ch];
				dv->color[ch] = (byte)(
					pa_smokePool[i].color[ch]
					* 400.0f > 255.0f ? 255.0f
					: pa_smokePool[i].color[ch]
						* 400.0f );
			}
			dv->st[0] = ( q & 1 ) ? 1.0f : 0.0f;
			dv->st[1] = ( q & 2 ) ? 1.0f : 0.0f;
			dv->color[3] = (byte)( a * 255.0f );
		}
		VectorCopy( pos, surf->localOrigin );
		R_AddDrawSurf( (surfaceType_t *)surf, shader, 0 );
	}
}
static paVmCache_t *PA_VmLoad( int idx ) {
	paVmCache_t *vm = &pa_vmCache[idx];
	const paGr2Model_t *model, *arms;
	const paGr2Bone_t *gun = NULL, *eyes = NULL;
	char modelPath[MAX_QPATH];
	int bi, s2, t2;
	if ( vm->init ) {
		return vm->failed ? NULL : vm;
	}
	vm->init = qtrue;
	/* fallback pose = Garand derivation, replaced below when the
	   gun's own arms idle carries JO_gun/JO_eyes */
	VectorSet( vm->offset, 5.30f, -3.76f, -9.63f );
	VectorSet( vm->axis[0], 0, 1, 0 );
	VectorSet( vm->axis[1], 0, 0, 1 );
	VectorSet( vm->axis[2], 1, 0, 0 );
	if ( !PA_VmModelPath( idx, modelPath, sizeof( modelPath ) ) ) {
		ri.Printf( PRINT_WARNING, "PA_ViewModel[%i]: no path/skelmodel in %s\n",
			idx, pa_weapons[idx].hag );
		vm->failed = qtrue;
		return NULL;
	}
	model = PA_Gr2_LoadModel( modelPath );
	if ( !model || model->failed ) {
		ri.Printf( PRINT_WARNING, "PA_ViewModel[%i]: %s failed\n", idx, modelPath );
		vm->failed = qtrue;
		return NULL;
	}
	vm->gunModel = model;
	vm->numSurfs = PA_AmbBuildModel( model, vm->surfs, PA_VM_MAX_SURFS );
	/* magazine/falseClipJO verts (hidejoint during reload)
	   + bulletSpawn/bulletJO_L/R weapon-local positions */
	{
		int bi4, si4, v4;
		for ( bi4 = 0; bi4 < model->numBones; bi4++ ) {
			const char *bn = model->bones[bi4].name;
			if ( !Q_stricmp( bn, "bulletSpawn" ) ) {
				VectorCopy( model->bones[bi4].worldPos,
					vm->bulletSpawn );
			} else if ( !Q_stricmp( bn, "bulletJO_L" ) ) {
				VectorCopy( model->bones[bi4].worldPos,
					vm->bulletL );
			} else if ( !Q_stricmp( bn, "bulletJO_R" ) ) {
				VectorCopy( model->bones[bi4].worldPos,
					vm->bulletR );
			}
		}
		vm->magVerts = 0;
		for ( si4 = 0; si4 < vm->numSurfs; si4++ ) {
			paAmbSurf_t *as = &vm->surfs[si4];
			const paGr2Mesh_t *mesh = as->skinMesh;
			as->hideVert = (unsigned char *)ri.Malloc(
				as->surf->numVerts );
			memset( as->hideVert, 0, as->surf->numVerts );
			/* Thompson30 stick mag is its own mesh,
			   verts not magazine-weighted */
			if ( Q_stristr( as->meshName, "stickMag" )
			     || Q_stristr( as->meshName, "magazine" ) ) {
				memset( as->hideVert, 1,
					as->surf->numVerts );
				vm->magVerts += as->surf->numVerts;
				continue;
			}
			if ( !mesh || !mesh->skinned
			     || !mesh->boneWeights
			     || !mesh->boneIndices
			     || !mesh->boneBindingNames ) {
				continue;
			}
			for ( v4 = 0; v4 < as->surf->numVerts; v4++ ) {
				int sv = as->skinVert[v4], k4, best = -1;
				int bestW = -1;
				if ( sv < 0 || sv >= mesh->numVerts ) {
					continue;
				}
				for ( k4 = 0; k4 < 4; k4++ ) {
					int w = mesh->boneWeights[sv*4+k4];
					if ( w > bestW ) {
						bestW = w;
						best = mesh->boneIndices[sv*4+k4];
					}
				}
				if ( best >= 0
				     && best < mesh->numBoneBindings
				     && ( !Q_stricmp(
						mesh->boneBindingNames[best],
						"magazine" )
				          || !Q_stricmp(
						mesh->boneBindingNames[best],
						"falseClipJO" ) ) ) {
					as->hideVert[v4] = 1;
					vm->magVerts++;
				}
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_ViewModel[%i]: magVerts %i bulletSpawn "
			"(%.1f %.1f %.1f) bulletL (%.1f %.1f %.1f) "
			"bulletR (%.1f %.1f %.1f)\n", idx,
			vm->magVerts, vm->bulletSpawn[0],
			vm->bulletSpawn[1], vm->bulletSpawn[2],
			vm->bulletL[0], vm->bulletL[1], vm->bulletL[2],
			vm->bulletR[0], vm->bulletR[1], vm->bulletR[2] );
	}
	ri.Printf( PRINT_ALL,
		"PA_ViewModel[%i]: %s meshes=%i surfs=%i bounds (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
		idx, modelPath, model->numMeshes, vm->numSurfs,
		model->mins[0], model->mins[1], model->mins[2],
		model->maxs[0], model->maxs[1], model->maxs[2] );
	if ( !vm->numSurfs ) {
		vm->failed = qtrue;
		return NULL;
	}
	PA_ParseFireFx( idx, vm );
	arms = PA_Gr2_LoadModel( pa_weapons[idx].armsIdle );
	if ( arms && !arms->failed ) {
		for ( bi = 0; bi < arms->numBones; bi++ ) {
			if ( !Q_stricmp( arms->bones[bi].name, "JO_gun" ) ) {
				gun = &arms->bones[bi];
			} else if ( !Q_stricmp( arms->bones[bi].name, "JO_eyes" ) ) {
				eyes = &arms->bones[bi];
			}
		}
	}
	if ( gun && eyes ) {
		VectorSubtract( gun->worldPos, eyes->worldPos, vm->offset );
		memcpy( vm->axis, gun->worldAxis, sizeof( vm->axis ) );
		ri.Printf( PRINT_ALL,
			"PA_ViewModel[%i]: JO_gun-JO_eyes offset fwd %.2f left %.2f up %.2f, barrel axis (%.3f %.3f %.3f)\n",
			idx, vm->offset[0], vm->offset[1], vm->offset[2],
			vm->axis[2][0], vm->axis[2][1], vm->axis[2][2] );
	} else {
		ri.Printf( PRINT_WARNING,
			"PA_ViewModel[%i]: JO_gun/JO_eyes not in %s, Garand pose fallback\n",
			idx, pa_weapons[idx].armsIdle );
	}
	/* Winding (2026-12-14, user: half the guns inside out):
	   mesh coords are game axes (fwd/left/up) and the placement
	   dv = axis[2]*sp[0] + axis[0]*sp[1] + axis[1]*sp[2] is a
	   cyclic permutation of the JO_gun axes, so its determinant
	   is det(axis[0],axis[1],axis[2]).  Garand/BAR JO_gun is a
	   proper rotation (det +1, same as the world bake, which
	   renders PA meshes correct with CT_BACK_SIDED and no swap)
	   -- the previous unconditional swap therefore turned every
	   backface-culled mesh inside out, while cull_mode 3
	   two-sided meshes looked fine ("half of them").  Swap only
	   when this gun's JO_gun actually mirrors (det < 0), or a
	   mesh's own winding disagrees with its authored normals
	   (orient < 0; measured positive on every Garand mesh,
	   cull_mode 0 -- CCW from outside, GL front face). */
	{
		vec3_t cr;
		CrossProduct( vm->axis[1], vm->axis[2], cr );
		vm->det = DotProduct( vm->axis[0], cr );
	}
	vm->cfMin = vm->offset[0] + model->mins[0];
	vm->cfMax = vm->offset[0] + model->maxs[0];
	ri.Printf( PRINT_ALL,
		"PA_ViewModel[%i]: det %.3f depth %.1f..%.1f\n",
		idx, vm->det, vm->cfMin, vm->cfMax );
	for ( s2 = 0; s2 < vm->numSurfs; s2++ ) {
		srfTriangles_t *sf = vm->surfs[s2].surf;
		qboolean swap = ( vm->det < 0.0f ) !=
			( vm->surfs[s2].orient < 0.0f );
		ri.Printf( PRINT_DEVELOPER,
			"PA_ViewModel[%i] surf %i cull=%i orient=%.1f swap=%i\n",
			idx, s2, vm->surfs[s2].cullMode,
			vm->surfs[s2].orient, swap );
		if ( !swap ) {
			continue;
		}
		for ( t2 = 0; t2 + 2 < sf->numIndexes; t2 += 3 ) {
			int tmp = sf->indexes[t2 + 1];
			sf->indexes[t2 + 1] = sf->indexes[t2 + 2];
			sf->indexes[t2 + 2] = tmp;
		}
	}
	/* FPS arms (american_army_fps.hag: player_arms.gr2, scale
	   1.0).  Skin once with this gun's arms-idle skeleton locals
	   (authored pose), store relative to JO_eyes so the draw
	   path is camera-relative like the weapon. */
	if ( gun && eyes ) {
		const paGr2Model_t *armModel = PA_Gr2_LoadModel(
			"models/characters/player/arms/player_arms.gr2" );
		if ( armModel && !armModel->failed &&
				armModel->numBones <= 1024 ) {
			static float armMats[1024 * 12];
			int as2, av;
			vm->numArmSurfs = PA_AmbBuildModel( armModel,
				vm->armSurfs, PA_VM_MAX_SURFS );
			{
				int keep = 0, si3;
				for ( si3 = 0; si3 < vm->numArmSurfs; si3++ ) {
					if ( Q_stristr(
							vm->armSurfs[si3].meshName,
							"longSleeve" ) ) {
						continue;
					}
					if ( keep != si3 ) {
						vm->armSurfs[keep] =
							vm->armSurfs[si3];
					}
					keep++;
				}
				vm->numArmSurfs = keep;
			}
			PA_Gr2_BoneMatricesFromPose( armModel, arms,
				armMats );
			for ( as2 = 0; as2 < vm->numArmSurfs; as2++ ) {
				paAmbSurf_t *as = &vm->armSurfs[as2];
				image_t *img = NULL;
				/* skin/sleeve overrides ONLY as fallback:
				   player_arms meshes carry the authored FPS
				   atlas (usarms_pw_ru_clean_c, skin+sleeve in
				   one texture); body-arm/uniform textures
				   have a different UV layout and read as
				   solid-pink forearms + dark sleeve band
				   (user report 2026-12-15). */
				if ( as->skinMesh &&
				     !as->skinMesh->diffuseTex[0] &&
				     ( Q_stristr( as->meshName, "skin" ) ||
						Q_stristr( as->meshName,
							"_arm" ) ) ) {
					img = PA_FindTex( "models/characters/allied/textures/arms/verylight_lod0_arm_clean.tga" );
				} else if ( as->skinMesh &&
				     !as->skinMesh->diffuseTex[0] &&
				     Q_stristr( as->meshName, "sleeve" ) ) {
					img = PA_FindTex( "models/characters/allied/textures/uniforms/allied_lod0_body_hbt_greenfaded.tga" );
				}
				if ( img ) {
					as->shader =
						R_PA_CreateMaterialShader(
						"<pa_arms>", img, NULL, NULL,
						qfalse, qfalse, qfalse, 0,
						0.0f, 0.0f, 0.0f, 0.0f,
						qfalse );
				}
				/* placement is a proper rotation, so
				   swap only on authored-winding sign */
				if ( as->orient < 0.0f ) {
					int t2;
					for ( t2 = 0; t2 + 2 <
							as->surf->numIndexes;
							t2 += 3 ) {
						int tmp = as->surf->indexes[t2 + 1];
						as->surf->indexes[t2 + 1] =
							as->surf->indexes[t2 + 2];
						as->surf->indexes[t2 + 2] = tmp;
					}
				}
				for ( av = 0; av < as->surf->numVerts;
						av++ ) {
					float pp[3], pn[3];
					PA_Gr2_SkinVertex( as->skinMesh,
						as->skinVert[av], armMats,
						&as->srcPos[av * 3],
						&as->srcNrm[av * 3], pp, pn );
					as->srcPos[av*3+0] = pp[0] -
						eyes->worldPos[0];
					as->srcPos[av*3+1] = pp[1] -
						eyes->worldPos[1];
					as->srcPos[av*3+2] = pp[2] -
						eyes->worldPos[2];
					memcpy( &as->srcNrm[av * 3], pn,
						sizeof( pn ) );
				}
				ri.Printf( PRINT_ALL,
					"PA_ViewModel[%i]: arms surf %i "
					"mesh %s verts %i orient %.1f\n",
					idx, as2, as->meshName,
					as->surf->numVerts, as->orient );
			}
		} else {
			ri.Printf( PRINT_WARNING,
				"PA_ViewModel[%i]: player_arms.gr2 "
				"failed, no arms\n", idx );
		}
	}
	vm->muzzleX = model->maxs[0];
	/* exact barrel tip: retail fire entry tagspawn
	   tag_barrel; the flash used bounds max-x at gun-origin
	   height, off the barrel axis on every gun */
	VectorSet( vm->muzzle, model->maxs[0], 0, 0 );
	VectorSet( vm->eject, model->maxs[0] * 0.4f, 0, 2 );
	{
		int bi2;
		for ( bi2 = 0; bi2 < model->numBones; bi2++ ) {
			if ( !Q_stricmp( model->bones[bi2].name,
			                 "tag_barrel" )
			     || !Q_stricmp( model->bones[bi2].name,
			                    "tag_barrel_fx" ) ) {
				VectorCopy( model->bones[bi2].worldPos,
				            vm->muzzle );
			} else if ( !Q_stricmp( model->bones[bi2].name,
			                        "tag_eject" ) ) {
				VectorCopy( model->bones[bi2].worldPos,
				            vm->eject );
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_ViewModel[%i]: tag_barrel (%.1f %.1f %.1f) "
			"tag_eject (%.1f %.1f %.1f) boundsX %.1f\n",
			idx, vm->muzzle[0], vm->muzzle[1], vm->muzzle[2],
			vm->eject[0], vm->eject[1], vm->eject[2],
			vm->muzzleX );
	}
	/* reload clip model surfs */
	if ( idx < 18 && pa_clipModels[idx].empty ) {
		const paGr2Model_t *cm = PA_Gr2_LoadModel(
			pa_clipModels[idx].empty );
		vm->clipJoint = pa_clipModels[idx].joint;
		if ( cm && !cm->failed ) {
			vm->numClipSurfs = PA_AmbBuildModel(
				cm, vm->clipSurfs, PA_VM_MAX_SURFS );
		}
		if ( pa_clipModels[idx].notEmpty ) {
			cm = PA_Gr2_LoadModel(
				pa_clipModels[idx].notEmpty );
			if ( cm && !cm->failed ) {
				vm->numClipSurfsNE = PA_AmbBuildModel(
					cm, vm->clipSurfsNE,
					PA_VM_MAX_SURFS );
			}
		}
		if ( pa_clipModels[idx].extraEmpty ) {
			cm = PA_Gr2_LoadModel(
				pa_clipModels[idx].extraEmpty );
			if ( cm && !cm->failed ) {
				vm->numClipSurfs2 = PA_AmbBuildModel(
					cm, vm->clipSurfs2, 16 );
			}
		}
		if ( pa_clipModels[idx].extraFull ) {
			cm = PA_Gr2_LoadModel(
				pa_clipModels[idx].extraFull );
			if ( cm && !cm->failed ) {
				vm->numClipSurfs3 = PA_AmbBuildModel(
					cm, vm->clipSurfs3, 16 );
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_ViewModel[%i]: reload clip surfs %i/%i/%i/%i "
			"joint %s\n", idx, vm->numClipSurfs,
			vm->numClipSurfsNE, vm->numClipSurfs2,
			vm->numClipSurfs3,
			vm->clipJoint ? "JO_gun" : "JO_prop" );
	}
	/* weapon-mesh reload/empty anims: <model>_reload.gr2
	   beside the gun mesh (Reising/Riot author none;
	   Thompson30 reuses the Thompson set).  Skinning the
	   gun by these gives slide rack / magazine drop /
	   cylinder swing; bind pose alone read as stretched,
	   frozen parts against the moving arms. */
	if ( idx < 18 ) {
		char gbase[MAX_QPATH], gpath[MAX_QPATH];
		int glen = (int)strlen( modelPath );
		Q_strncpyz( gbase, modelPath, sizeof( gbase ) );
		if ( glen > 4
		     && !Q_stricmp( gbase + glen - 4, ".gr2" ) ) {
			gbase[glen - 4] = '\0';
		}
		Com_sprintf( gpath, sizeof( gpath ),
			"%s_reload.gr2", gbase );
		vm->gunAnimReload = PA_Gr2_LoadAnim( gpath );
		if ( ( !vm->gunAnimReload
		       || vm->gunAnimReload->failed ) && idx == 11 ) {
			vm->gunAnimReload = PA_Gr2_LoadAnim(
				"models/weapons/thompson/thompson_reload.gr2" );
		}
		Com_sprintf( gpath, sizeof( gpath ),
			"%s_reload_single.gr2", gbase );
		vm->gunAnimReloadSingle = PA_Gr2_LoadAnim( gpath );
		Com_sprintf( gpath, sizeof( gpath ),
			"%s_reload_end.gr2", gbase );
		vm->gunAnimReloadEnd = PA_Gr2_LoadAnim( gpath );
		Com_sprintf( gpath, sizeof( gpath ),
			"%s_empty_idle.gr2", gbase );
		vm->gunAnimEmptyIdle = PA_Gr2_LoadAnim( gpath );
		ri.Printf( PRINT_ALL,
			"PA_ViewModel[%i]: gun anims reload %.3fs "
			"single %.3fs end %.3fs empty_idle %.3fs\n",
			idx,
			vm->gunAnimReload && !vm->gunAnimReload->failed
				? vm->gunAnimReload->duration : -1.0f,
			vm->gunAnimReloadSingle
				&& !vm->gunAnimReloadSingle->failed
				? vm->gunAnimReloadSingle->duration : -1.0f,
			vm->gunAnimReloadEnd
				&& !vm->gunAnimReloadEnd->failed
				? vm->gunAnimReloadEnd->duration : -1.0f,
			vm->gunAnimEmptyIdle
				&& !vm->gunAnimEmptyIdle->failed
				? vm->gunAnimEmptyIdle->duration : -1.0f );
	}
	/* arms anims via the fps_anims_*.hag alias table (see
	   paVmCache_t): most are <prefix>_<alias>.gr2, the
	   exceptions below are where retail alias != filename
	   derivation and the old code silently got no anim. */
	{
		char base[MAX_QPATH], path[MAX_QPATH];
		const char *idle = pa_weapons[idx].armsIdle;
		int len = (int)strlen( idle );
		vm->gunBone = vm->eyesBone = vm->propBone = -1;
		vm->fireRate = vm->chargeRate = 1.0f;
		vm->reloadRate = vm->rechamberRate = 1.0f;
		if ( gun && eyes ) {
			int bi3;
			vm->gunBone = (int)( gun - arms->bones );
			vm->eyesBone = (int)( eyes - arms->bones );
			vm->poseModel = arms;
			for ( bi3 = 0; bi3 < arms->numBones; bi3++ ) {
				if ( !Q_stricmp( arms->bones[bi3].name,
				                 "JO_prop" ) ) {
					vm->propBone = bi3;
					break;
				}
			}
		}
		if ( len > 9 && !Q_stricmp( idle + len - 9, "_idle.gr2" ) ) {
			const char *fireSuf = "_fire", *reloadSuf = "_reload";
			const char *aimFireSuf = "_aim_fire";
			const char *pullSuf = "_pullout", *putSuf = "_putaway";
			Q_strncpyz( base, idle, sizeof( base ) );
			base[len - 9] = '\0';
			if ( idx == 18 || idx == 19 ) {
				fireSuf = "_melee";	/* axe/sword */
				reloadSuf = NULL;
			} else if ( idx >= 20 && idx <= 23 ) {
				fireSuf = "_throw";	/* grenade/satchel */
				if ( idx <= 22 ) {
					reloadSuf = "_pullout";
					vm->fireRate = 1.5f;
					vm->chargeRate = idx == 21 ? 1.0f : 1.5f;
				}
			}
			if ( idx == 1 ) reloadSuf = "_reload_dump_one";
			if ( idx == 9 ) aimFireSuf = "_fire"; /* Model97 */
			if ( idx == 17 ) vm->reloadRate = 1.5f; /* Riot */
			if ( idx == 5 || idx == 6 || idx == 7 ) {
				vm->rechamberRate = 1.25f;
			}
			#define PA_VM_ANIM(field, suffix) do { \
				if ( suffix ) { \
					Com_sprintf( path, sizeof( path ), \
						"%s%s.gr2", base, suffix ); \
					vm->field = PA_Gr2_LoadAnim( path ); \
				} } while ( 0 )
			#define PA_VM_ANIM_ABS(field, fullpath) do { \
				vm->field = PA_Gr2_LoadAnim( fullpath ); \
				} while ( 0 )
			PA_VM_ANIM( animFire, fireSuf );
			PA_VM_ANIM( animMelee, "_melee" );
			PA_VM_ANIM( animReload, reloadSuf );
			if ( idx < 18 ) {
				PA_VM_ANIM( animAimIdle, "_aim_idle" );
				PA_VM_ANIM( animAimFire, aimFireSuf );
			}
			PA_VM_ANIM( animPullout, pullSuf );
			PA_VM_ANIM( animPutaway, putSuf );
			if ( idx == 0 || idx == 2 ) {
				PA_VM_ANIM( animReload2, "_reload2" );
			}
			/* idle_empty/fire_last are weapon-mesh anims
			   (us_colt45_empty_idle/fire_last in the
			   weapon .hag), not arms anims; the gun
			   mesh is not skinned per frame yet, so
			   slide-lock stays deferred. */
			if ( idx == 1 ) {
				PA_VM_ANIM( animReloadSingle, "_reload_one" );
				PA_VM_ANIM( animReloadEnd, "_reload_two" );
			} else if ( idx == 6 || idx == 17 ) {
				PA_VM_ANIM( animReloadSingle, "_reload_single" );
				PA_VM_ANIM( animReloadEnd, "_reload_end" );
			}
			if ( idx >= 5 && idx <= 9 ) {
				PA_VM_ANIM( animRechamber, "_rechamber" );
				PA_VM_ANIM( animAimRechamber,
					( idx == 5 || idx == 7 || idx == 8 )
						? "_aim_rechamber" : "_rechamber" );
			}
			if ( idx >= 20 && idx <= 22 ) {
				PA_VM_ANIM( animCharge, "_pull" );
			} else if ( idx == 23 ) {
				PA_VM_ANIM( animCharge, "_charge" );
			}
			if ( idx >= 23 ) {
				/* satchel/mine equip is the corpsman
				   set; mine fire is the engineer toss */
				PA_VM_ANIM_ABS( animPullout,
					"models/characters/player/1stperson/corpsman/corpsman_equip.gr2" );
				PA_VM_ANIM_ABS( animPutaway,
					"models/characters/player/1stperson/corpsman/corpsman_unequip.gr2" );
				PA_VM_ANIM_ABS( animReload,
					"models/characters/player/1stperson/corpsman/corpsman_equip.gr2" );
				if ( idx >= 24 ) {
					PA_VM_ANIM_ABS( animFire,
						"models/characters/player/1stperson/engineer/engineer_toss.gr2" );
					PA_VM_ANIM_ABS( animCharge,
						"models/characters/player/1stperson/corpsman/corpsman_equip.gr2" );
				}
			}
			#undef PA_VM_ANIM
			#undef PA_VM_ANIM_ABS
			ri.Printf( PRINT_ALL,
				"PA_ViewModel[%i]: anims fire %.3fs reload %.3fs "
				"aim_idle %.3fs aim_fire %.3fs pullout %.3fs "
				"charge %.3fs rechamber %.3fs muzzleX %.1f\n", idx,
				vm->animFire && !vm->animFire->failed ? vm->animFire->duration : -1.0f,
				vm->animReload && !vm->animReload->failed ? vm->animReload->duration : -1.0f,
				vm->animAimIdle && !vm->animAimIdle->failed ? vm->animAimIdle->duration : -1.0f,
				vm->animAimFire && !vm->animAimFire->failed ? vm->animAimFire->duration : -1.0f,
				vm->animPullout && !vm->animPullout->failed ? vm->animPullout->duration : -1.0f,
				vm->animCharge && !vm->animCharge->failed ? vm->animCharge->duration : -1.0f,
				vm->animRechamber && !vm->animRechamber->failed ? vm->animRechamber->duration : -1.0f,
				vm->muzzleX );
		}
		if ( vm->numArmSurfs && gun && eyes ) {
			const paGr2Model_t *armModel = PA_Gr2_LoadModel(
				"models/characters/player/arms/player_arms.gr2" );
			if ( armModel && !armModel->failed ) {
				int keep = 0, si3;
				vm->armModel = armModel;
				vm->numAnimArmSurfs = PA_AmbBuildModel(
					armModel, vm->animArmSurfs, PA_VM_MAX_SURFS );
				for ( si3 = 0; si3 < vm->numAnimArmSurfs; si3++ ) {
					if ( Q_stristr( vm->animArmSurfs[si3].meshName,
							"longSleeve" ) ) {
						continue;
					}
					if ( keep != si3 ) {
						vm->animArmSurfs[keep] =
							vm->animArmSurfs[si3];
					}
					keep++;
				}
				vm->numAnimArmSurfs = keep;
				if ( vm->numAnimArmSurfs != vm->numArmSurfs ) {
					ri.Printf( PRINT_WARNING,
						"PA_ViewModel[%i]: anim arms surfs %i != idle %i, anim off\n",
						idx, vm->numAnimArmSurfs, vm->numArmSurfs );
					vm->numAnimArmSurfs = 0;
				}
			}
		}
	}
	return vm;
}

/* Viewmodel vertex light, derived from retail data: the
   .wld GlobalLight ambient + sun colour/direction (Airfield
   ambient 0.157 0.122 0.149, sun 0.525 0.545 0.569) times
   max(dot(normal,toSun),0), then the map postfx grade in
   PA_Graded.  No fill floor and no weapon-only scale: the
   previous 0.34 floor + 0.55 weapon scale were eyeballed,
   and the whitish Garand was the invented env sheen in
   PA_MeshShader, not diffuse lighting (diffuse mean
   78/63/59, specular 0, env = sunset_cubemap).  Normal-map
   perturbation of the diffuse term is the remaining GL1
   approximation. */
/* Smoothed sun visibility at the eye (PA_SunVisibility raycast,
   resampled after moving 24u like the shell guys): indoors the
   gun kept full sun through the roof. */
static float pa_vmSunVis = 1.0f;
static vec3_t pa_vmSunVisPos;
static qboolean pa_vmSunVisValid;
static void PA_VmUpdateSunVis( void ) {
	vec3_t delta;
	float target;
	VectorSubtract( tr.refdef.vieworg, pa_vmSunVisPos, delta );
	if ( pa_vmSunVisValid
	     && DotProduct( delta, delta ) < 24.0f * 24.0f ) {
		return;
	}
	VectorCopy( tr.refdef.vieworg, pa_vmSunVisPos );
	pa_vmSunVisValid = qtrue;
	target = PA_SunVisibilityEx( tr.refdef.vieworg, -1, 0.0f );
	pa_vmSunVis += ( target - pa_vmSunVis ) * 0.35f;
	if ( Q_fabs( target - pa_vmSunVis ) < 0.02f ) {
		pa_vmSunVis = target;
	}
}

static void PA_VmLight( const vec3_t normal, byte color[4],
		float scale ) {
	float d = DotProduct( normal, pa_toSun );
	float bright = ( r_pa_vm_brightness ?
		r_pa_vm_brightness->value : 1.0f ) * scale;
	/* occluded-interior factors match the shell guys */
	float sunScale = 0.10f + 0.90f * pa_vmSunVis;
	float ambScale = 0.82f + 0.18f * pa_vmSunVis;
	int ch;
	if ( d < 0.0f ) d = 0.0f;
	if ( bright < 0.1f ) bright = 0.1f;
	if ( bright > 2.0f ) bright = 2.0f;
	for ( ch = 0; ch < 3; ch++ ) {
		float lit = pa_ambient[ch] * ambScale
			+ pa_sunColor[ch] * d * sunScale;
		color[ch] = PA_Graded( lit * bright, ch );
	}
	color[3] = 255;
}

/* Exact retail first-person projection, derived not eyeballed
   (2026-12-15, user: pose should be in the data).  Retail
   mohpa.exe cvar defaults, xref-verified in the registration
   code: r_first_person_fov_x "70.0", r_first_person_fov_y
   "56.0" (70/56 is the 4:3 pair), r_first_person_z_far
   "1000.0", r_first_person_z_near "0.5" (or "2.5" on one
   renderer generation).  The rig sits at the authored
   JO_eyes/JO_gun transform, scale 1, in that projection.
   We draw inside the main refdef instead of a second pass,
   so map each authored camera-space vert (cf,cr,cu) to the
   main-pass vert with identical NDC:
     cf' = r_znear + (cf - 0.5) * 0.02  (depth-compressed:
           retail's FP pass has its own z_near/z_far and clears
           depth, so the gun never clips into a building; with
           authored depth in the main pass the barrel vanished
           into walls within ~35u.  Compression keeps the rig
           inside r_znear..r_znear+0.8, in front of any wall the
           eye can reach, monotonic so arms/gun self-sort is
           unchanged.  NDC identical either way.)
     cr' = cr * (cf'/cf) * tan(mainFovX/2)/tan(vmFovX/2)
     cu' = cu * (cf'/cf) * tan(mainFovY/2)/tan(vmFovY/2)
   vmFovY is the retail 56; vmFovX follows the viewport
   aspect (70 at 4:3).  ADS: vmFov eases to the authored
   aimedfov (pa_aim_fov bridge, horizontal) with pa_aim_frac,
   so the rig grows exactly as the retail pass would.
   Verts nearer than retail z_near (buttstock/elbows behind
   JO_eyes) are clipped by dropping their triangles, as
   retail's near plane does.  r_pa_vm_fovscale/depthscale
   remain as override multipliers; 1 = exact retail. */
static float paVmTanRatioX = 1.0f, paVmTanRatioY = 1.0f;
static float paVmLastK = 1.0f; /* PA_VmProject xy scale (muzzle flash) */
#define PA_VM_ZNEAR 0.5f
static qboolean PA_VmProject( float cf, float cr, float cu,
		float *ocf, float *ocr, float *ocu ) {
	float ds = r_pa_vm_depthscale ? r_pa_vm_depthscale->value : 1.0f;
	float fs = r_pa_vm_fovscale ? r_pa_vm_fovscale->value : 1.0f;
	float cf2, k;
	if ( ds < 0.05f ) ds = 0.05f;
	if ( ds > 2.0f ) ds = 2.0f;
	if ( fs < 0.05f ) fs = 0.05f;
	if ( fs > 2.0f ) fs = 2.0f;
	cf2 = ( r_znear ? r_znear->value : 4.0f )
		+ ( cf - PA_VM_ZNEAR ) * ds * 0.02f;
	if ( cf2 < 0.1f ) cf2 = 0.1f;
	if ( cf2 > ( r_znear ? r_znear->value : 4.0f ) + 0.8f ) {
		cf2 = ( r_znear ? r_znear->value : 4.0f ) + 0.8f;
	}
	k = ( cf > PA_VM_ZNEAR ? cf2 / cf : 1.0f ) * fs;
	paVmLastK = k;
	*ocf = cf2;
	*ocr = cr * k * paVmTanRatioX;
	*ocu = cu * k * paVmTanRatioY;
	return cf >= PA_VM_ZNEAR;
}

static void PA_ViewModelFrame( void ) {
	vec3_t fwd, right, up, origin;
	vec3_t gunAxis[3];
	vec3_t vmOffset, vmAxis[3];
	float kick = 0.0f, kickScale = 1.0f, aimFrac = 0.0f;
	float fireAge = 99.0f;
	const paGr2Anim_t *vmAnim = NULL;
	float vmAnimT = 0.0f, vmAnimBlend = 1.0f;
	static float vmMats[1024 * 12];
	vec3_t vmEyesPosed = { 0, 0, 0 };
	qboolean vmAnimOk = qfalse;
	int si, v, now, a, idx;
	paVmCache_t *vm;
	if ( !r_pa_viewmodel ) {
		r_pa_viewmodel = ri.Cvar_Get( "r_pa_viewmodel", "1", 0 );
		r_pa_vm_fwd = ri.Cvar_Get( "r_pa_vm_fwd", "0", 0 );
		r_pa_vm_right = ri.Cvar_Get( "r_pa_vm_right", "0", 0 );
		r_pa_vm_down = ri.Cvar_Get( "r_pa_vm_down", "0", 0 );
		pa_viewmodel_on = ri.Cvar_Get( "pa_viewmodel_on", "1", 0 );
		pa_vm_kick_seq = ri.Cvar_Get( "pa_vm_kick_seq", "0", 0 );
		r_pa_vm_force = ri.Cvar_Get( "r_pa_vm_force", "0", CVAR_CHEAT );
		pa_weapon_index = ri.Cvar_Get( "pa_weapon_index", "3", 0 );
		/* Exact retail projection (see PA_VmProject):
		   fovscale/depthscale are override multipliers,
		   1 = authored JO_eyes pose at retail 70/56 FOV. */
		r_pa_vm_fovscale = ri.Cvar_Get( "r_pa_vm_fovscale", "1", 0 );
		r_pa_vm_depthscale = ri.Cvar_Get( "r_pa_vm_depthscale",
			"1", 0 );
		pa_aim_fov = ri.Cvar_Get( "pa_aim_fov", "0", 0 );
		r_pa_arms = ri.Cvar_Get( "r_pa_arms", "1", 0 );
		/* viewmodel light scale on top of the authored
		   GlobalLight ambient/sun; 1 = retail values.
		   Override only -- the Garand wash was the
		   invented env sheen, fixed in PA_MeshShader. */
		r_pa_vm_brightness = ri.Cvar_Get(
			"r_pa_vm_brightness", "1", 0 );
		pa_vm_reload_seq = ri.Cvar_Get( "pa_vm_reload_seq", "0", 0 );
		pa_vm_reload_dur_active = ri.Cvar_Get(
			"pa_vm_reload_dur_active", "0", 0 );
		pa_vm_reload_kind = ri.Cvar_Get( "pa_vm_reload_kind", "0", 0 );
		pa_vm_reload_need = ri.Cvar_Get( "pa_vm_reload_need", "0", 0 );
		pa_vm_reload_empty = ri.Cvar_Get( "pa_vm_reload_empty", "0", 0 );
		pa_vm_clip = ri.Cvar_Get( "pa_vm_clip", "0", 0 );
		pa_vm_charge_seq = ri.Cvar_Get( "pa_vm_charge_seq", "0", 0 );
		pa_vm_bash_seq = ri.Cvar_Get( "pa_vm_bash_seq", "0", 0 );
		pa_mg_on = ri.Cvar_Get( "pa_mg_on", "0", 0 );
		pa_vm_charge_on = ri.Cvar_Get( "pa_vm_charge_on", "0", 0 );
		pa_aim_frac = ri.Cvar_Get( "pa_aim_frac", "0", 0 );
		pa_vm_kick_mag = ri.Cvar_Get( "pa_vm_kick_mag", "0", 0 );
		r_pa_vm_anim = ri.Cvar_Get( "r_pa_vm_anim", "1", 0 );
		pa_vmKickSeqSeen = pa_vm_kick_seq->value;
		pa_vmReloadSeqSeen = pa_vm_reload_seq->value;
		pa_vmChargeSeqSeen = pa_vm_charge_seq->value;
		pa_vmBashSeqSeen = pa_vm_bash_seq->value;
	}
	if ( !r_pa_viewmodel->integer ||
	     ( !pa_viewmodel_on->integer && !r_pa_vm_force->integer ) ||
	     !R_PA_WorldActive() ) {
		return;
	}
	/* mounted on a map MG: hands are on the gun, no FP
	   personal weapon */
	if ( pa_mg_on && pa_mg_on->integer
	     && !r_pa_vm_force->integer ) {
		return;
	}
	/* shell menus have func_shellcamera; MP/SP maps do not */
	if ( PA_ShellEnsureEnts() && pa_shellCamPresent ) {
		return;
	}
	PA_VmUpdateSunVis();
	idx = pa_weapon_index->integer;
	if ( idx < 0 || idx >= PA_NUM_WEAPONS ) {
		idx = PA_DEFAULT_WEAPON;
	}
	now = ri.Milliseconds();
	if ( idx != pa_vmCur ) {
		/* switch: putaway the old gun, pullout the new one.
		   First show (spawn) is pullout only.  A reload in
		   progress is cancelled server-side by the switch,
		   so drop its anim here too. */
		pa_vmSwitchFrom = pa_vmCur;
		pa_vmSwitchT = now * 0.001f;
		pa_vmReloadDurCur = 0.0f;
		pa_vmCur = idx;
		ri.Printf( PRINT_ALL, "PA_ViewModel: showing [%i] %s\n",
			idx, pa_weapons[idx].hag );
	}
	if ( pa_vm_kick_seq->value != pa_vmKickSeqSeen ) {
		pa_vmKickSeqSeen = pa_vm_kick_seq->value;
		pa_vmKickT = now * 0.001f;
		pa_vmKickIdx = idx;
		pa_vmSwitchFrom = -2; /* fire cancels switch seq */
		if ( pa_vmReloadDurCur > 0
		     && pa_vmKickT > pa_vmReloadT ) {
			pa_vmReloadDurCur = 0.0f; /* early-out fire */
		}
	}
	if ( pa_vm_bash_seq->value != pa_vmBashSeqSeen ) {
		pa_vmBashSeqSeen = pa_vm_bash_seq->value;
		pa_vmBashT = now * 0.001f;
		pa_vmBashIdx = idx;
		pa_vmSwitchFrom = -2;
		ri.Printf( PRINT_ALL,
			"PA_ViewModel: bash anim start [%i]\n", idx );
	}
	if ( pa_vm_charge_seq->value != pa_vmChargeSeqSeen ) {
		pa_vmChargeSeqSeen = pa_vm_charge_seq->value;
		pa_vmChargeT = now * 0.001f;
		pa_vmChargeIdx = idx;
		pa_vmSwitchFrom = -2;
	}
	if ( pa_vm_reload_seq->value != pa_vmReloadSeqSeen ) {
		pa_vmReloadSeqSeen = pa_vm_reload_seq->value;
		pa_vmReloadT = now * 0.001f;
		pa_vmReloadDurCur = pa_vm_reload_dur_active->value;
		pa_vmReloadIdx = idx;
		pa_vmReloadKindCur = pa_vm_reload_kind->integer;
		pa_vmReloadNeedCur = pa_vm_reload_need->integer;
		pa_vmReloadEmptyCur = pa_vm_reload_empty->integer;
		pa_vmSwitchFrom = -2;
		ri.Printf( PRINT_ALL,
			"PA_ViewModel: reload anim start [%i] dur %.2fs kind %i need %i empty %i\n",
			idx, pa_vmReloadDurCur, pa_vmReloadKindCur,
			pa_vmReloadNeedCur, pa_vmReloadEmptyCur );
	}
	/* switch sequence may still be showing the old gun */
	{
		int drawIdx = idx;
		float switchAge = now * 0.001f - pa_vmSwitchT;
		paVmCache_t *prevVm = NULL;
		float putDur = 0.0f;
		if ( pa_vmSwitchFrom >= 0 ) {
			prevVm = PA_VmLoad( pa_vmSwitchFrom );
			if ( prevVm && prevVm->animPutaway
			     && !prevVm->animPutaway->failed ) {
				putDur = prevVm->animPutaway->duration;
			}
			if ( switchAge < putDur ) {
				drawIdx = pa_vmSwitchFrom;
			}
		}
		vm = PA_VmLoad( drawIdx );
		if ( !vm ) {
			return;
		}
		/* stash for the anim selection below */
		pa_vmDrawIdx = drawIdx;
		pa_vmPutDur = putDur;
	}
	{
		float age = now * 0.001f - pa_vmKickT;
		fireAge = age;
		if ( age >= 0.0f && age < 0.18f ) {
			kick = 1.0f - age / 0.18f;
		}
		/* kick translation scaled by authored viewkick pitch
		   (pistol 1.2, rifle 2.5, shotgun 8.5) */
		kickScale = pa_vm_kick_mag->value / 2.5f;
		if ( kickScale < 0.4f ) kickScale = 0.4f;
		if ( kickScale > 2.5f ) kickScale = 2.5f;
	}
	aimFrac = pa_aim_frac->value;
	if ( aimFrac < 0.0f ) aimFrac = 0.0f;
	if ( aimFrac > 1.0f ) aimFrac = 1.0f;
	/* retail first-person FOV for this frame (PA_VmProject):
	   hip fov_y 56, ADS eases to authored aimedfov */
	{
		float aspect = tr.refdef.height > 0
			? (float)tr.refdef.width / tr.refdef.height : 1.333f;
		float vmFovY = 56.0f, vmFovX;
		float eased = aimFrac * aimFrac * ( 3.0f - 2.0f * aimFrac );
		if ( pa_aim_fov && pa_aim_fov->value > 10.0f && eased > 0.0f ) {
			float aimY = 2.0f * atanf( tanf( pa_aim_fov->value
				* (float)M_PI / 360.0f ) / aspect )
				* 180.0f / (float)M_PI;
			vmFovY += ( aimY - vmFovY ) * eased;
		}
		vmFovX = 2.0f * atanf( tanf( vmFovY * (float)M_PI / 360.0f )
			* aspect ) * 180.0f / (float)M_PI;
		paVmTanRatioX = tanf( tr.refdef.fov_x * (float)M_PI / 360.0f )
			/ tanf( vmFovX * (float)M_PI / 360.0f );
		paVmTanRatioY = tanf( tr.refdef.fov_y * (float)M_PI / 360.0f )
			/ tanf( vmFovY * (float)M_PI / 360.0f );
	}
	/* anim state: switch putaway/pullout > reload (segmented
	   phases) > charge hold > fire/fire_last + rechamber >
	   aim_idle blend > idle_empty > idle */
	VectorCopy( vm->offset, vmOffset );
	memcpy( vmAxis, vm->axis, sizeof( vmAxis ) );
	if ( r_pa_vm_anim->integer && vm->numAnimArmSurfs
	     && vm->armModel && vm->poseModel && vm->gunBone >= 0 ) {
		float reloadAge = now * 0.001f - pa_vmReloadT;
		float switchAge = now * 0.001f - pa_vmSwitchT;
		const paWeaponEntry_t *we = &pa_weapons[pa_vmDrawIdx];
		if ( pa_vmDrawIdx != idx && vm->animPutaway
		     && !vm->animPutaway->failed ) {
			vmAnim = vm->animPutaway;
			vmAnimT = switchAge;
		} else if ( pa_vmSwitchFrom >= -1
		            && switchAge >= pa_vmPutDur
		            && vm->animPullout
		            && !vm->animPullout->failed
		            && switchAge - pa_vmPutDur
		               < vm->animPullout->duration
		            && pa_vmReloadDurCur <= 0.0f
		            && !( pa_vmKickIdx == idx
		                  && fireAge < 1.0f ) ) {
			vmAnim = vm->animPullout;
			vmAnimT = switchAge - pa_vmPutDur;
		} else if ( pa_vmReloadDurCur > 0 && reloadAge >= 0
		     && reloadAge < pa_vmReloadDurCur
		     && pa_vmReloadIdx == idx ) {
			if ( pa_vmReloadKindCur == PA_RELOAD_SEGMENTED
			     && vm->animReloadSingle
			     && !vm->animReloadSingle->failed ) {
				float t = reloadAge;
				if ( t < we->reloadDur ) {
					vmAnim = vm->animReload;
					vmAnimT = t * vm->reloadRate;
				} else if ( t < we->reloadDur
					+ we->reloadSeg
					  * pa_vmReloadNeedCur ) {
					float segT = t - we->reloadDur;
					segT -= (int)( segT / we->reloadSeg )
					        * we->reloadSeg;
					vmAnim = vm->animReloadSingle;
					vmAnimT = segT * vm->reloadRate;
				} else if ( vm->animReloadEnd
				            && !vm->animReloadEnd->failed ) {
					vmAnim = vm->animReloadEnd;
					vmAnimT = ( t - we->reloadDur
						- we->reloadSeg
						  * pa_vmReloadNeedCur )
						* vm->reloadRate;
				}
			} else if ( pa_vmReloadKindCur == PA_RELOAD_REVOLVER ) {
				if ( reloadAge < we->reloadDur ) {
					vmAnim = vm->animReload;
					vmAnimT = reloadAge;
				} else if ( pa_vmReloadNeedCur > 3 ) {
					vmAnim = vm->animReloadEnd;
					vmAnimT = reloadAge - we->reloadDur;
				} else {
					vmAnim = vm->animReloadSingle;
					vmAnimT = reloadAge - we->reloadDur;
				}
			} else {
				vmAnim = ( !pa_vmReloadEmptyCur
				           && vm->animReload2
				           && !vm->animReload2->failed )
					? vm->animReload2 : vm->animReload;
				if ( vmAnim && !vmAnim->failed ) {
					/* scale anim to server duration */
					vmAnimT = reloadAge
						* vmAnim->duration
						/ pa_vmReloadDurCur;
				}
			}
			if ( vmAnim && vmAnim->failed ) {
				vmAnim = NULL;
			}
		} else if ( pa_vmBashIdx == idx && vm->animMelee
		            && !vm->animMelee->failed
		            && now * 0.001f - pa_vmBashT
		               < vm->animMelee->duration ) {
			/* right-click bash: fps *_melee arms anim */
			vmAnim = vm->animMelee;
			vmAnimT = now * 0.001f - pa_vmBashT;
		} else if ( pa_vm_charge_on->integer
		            && pa_vmChargeIdx == idx
		            && vm->animCharge && !vm->animCharge->failed ) {
			/* grenade pull / satchel charge: play to the
			   end and hold while charging */
			vmAnim = vm->animCharge;
			vmAnimT = ( now * 0.001f - pa_vmChargeT )
			          * vm->chargeRate;
			if ( vmAnimT > vmAnim->duration ) {
				vmAnimT = vmAnim->duration;
			}
		} else if ( pa_vmKickIdx == idx && vm->animFire
		            && !vm->animFire->failed ) {
			float fireDur = vm->animFire->duration
			                / vm->fireRate;
			const paGr2Anim_t *fireAnim = vm->animFire;
			if ( aimFrac > 0.5f && vm->animAimFire
			            && !vm->animAimFire->failed ) {
				fireAnim = vm->animAimFire;
				fireDur = fireAnim->duration;
			}
			if ( fireAge < fireDur ) {
				vmAnim = fireAnim;
				vmAnimT = fireAge * vm->fireRate;
			} else if ( pa_vm_clip->integer > 0
			            && vm->animRechamber
			            && !vm->animRechamber->failed ) {
				/* bolt guns: rechamber after the shot
				   (aim variant while scoped/ADS) */
				const paGr2Anim_t *reAnim =
					( aimFrac > 0.5f
					  && vm->animAimRechamber
					  && !vm->animAimRechamber->failed )
					? vm->animAimRechamber
					: vm->animRechamber;
				float reAge = fireAge - fireDur;
				if ( reAge < reAnim->duration
				             / vm->rechamberRate ) {
					vmAnim = reAnim;
					vmAnimT = reAge
					          * vm->rechamberRate;
				}
			}
		}
		if ( !vmAnim && aimFrac > 0.01f && vm->animAimIdle
		     && !vm->animAimIdle->failed ) {
			vmAnim = vm->animAimIdle;
			vmAnimT = 0.0f;
			vmAnimBlend = aimFrac;
		}
	}
	if ( vmAnim ) {
		/* posed JO_gun/JO_eyes from the arms anim skeleton */
		static float poseMats[1024 * 12];
		const paGr2Bone_t *gb = &vm->poseModel->bones[vm->gunBone];
		const paGr2Bone_t *eb = &vm->poseModel->bones[vm->eyesBone];
		vec3_t gunPosed, eyesPosed, posedOffset, posedAxis[3];
		int a2, r2;
		PA_Gr2_ComputeBoneMatrices( vm->poseModel, vmAnim,
			vmAnimT, qfalse, poseMats );
		PA_Gr2_ComputeBoneMatrices( vm->armModel, vmAnim,
			vmAnimT, qfalse, vmMats );
		for ( r2 = 0; r2 < 3; r2++ ) {
			const float *mg = &poseMats[vm->gunBone * 12];
			const float *me = &poseMats[vm->eyesBone * 12];
			gunPosed[r2] = mg[r2*4+0] * gb->worldPos[0]
				+ mg[r2*4+1] * gb->worldPos[1]
				+ mg[r2*4+2] * gb->worldPos[2] + mg[r2*4+3];
			eyesPosed[r2] = me[r2*4+0] * eb->worldPos[0]
				+ me[r2*4+1] * eb->worldPos[1]
				+ me[r2*4+2] * eb->worldPos[2] + me[r2*4+3];
		}
		VectorCopy( eyesPosed, vmEyesPosed );
		VectorSubtract( gunPosed, eyesPosed, posedOffset );
		for ( a2 = 0; a2 < 3; a2++ ) {
			const float *mg = &poseMats[vm->gunBone * 12];
			for ( r2 = 0; r2 < 3; r2++ ) {
				posedAxis[a2][r2] = mg[r2*4+0] * gb->worldAxis[a2][0]
					+ mg[r2*4+1] * gb->worldAxis[a2][1]
					+ mg[r2*4+2] * gb->worldAxis[a2][2];
			}
			VectorNormalize( posedAxis[a2] );
		}
		for ( a2 = 0; a2 < 3; a2++ ) {
			vmOffset[a2] = vm->offset[a2]
				+ ( posedOffset[a2] - vm->offset[a2] ) * vmAnimBlend;
			for ( r2 = 0; r2 < 3; r2++ ) {
				vmAxis[a2][r2] = vm->axis[a2][r2]
					+ ( posedAxis[a2][r2] - vm->axis[a2][r2] )
					  * vmAnimBlend;
			}
			VectorNormalize( vmAxis[a2] );
		}
		vmAnimOk = qtrue;
		/* posed JO_prop for the reload clip model */
		pa_vmPropOk = qfalse;
		if ( vm->propBone >= 0 ) {
			const paGr2Bone_t *pb =
				&vm->poseModel->bones[vm->propBone];
			const float *mp = &poseMats[vm->propBone * 12];
			vec3_t propPosed;
			for ( r2 = 0; r2 < 3; r2++ ) {
				propPosed[r2] = mp[r2*4+0] * pb->worldPos[0]
					+ mp[r2*4+1] * pb->worldPos[1]
					+ mp[r2*4+2] * pb->worldPos[2]
					+ mp[r2*4+3];
			}
			VectorSubtract( propPosed, eyesPosed,
			                pa_vmPropOffset );
			for ( a2 = 0; a2 < 3; a2++ ) {
				for ( r2 = 0; r2 < 3; r2++ ) {
					pa_vmPropAxis[a2][r2] =
						mp[r2*4+0] * pb->worldAxis[a2][0]
						+ mp[r2*4+1] * pb->worldAxis[a2][1]
						+ mp[r2*4+2] * pb->worldAxis[a2][2];
				}
				VectorNormalize( pa_vmPropAxis[a2] );
			}
			pa_vmPropOk = qtrue;
		}
	}
	VectorCopy( tr.refdef.viewaxis[0], fwd );
	VectorCopy( tr.refdef.viewaxis[2], up );
	CrossProduct( fwd, up, right );
	VectorNormalize( right );
	CrossProduct( right, fwd, up );
	VectorNormalize( up );
	/* JO_gun origin relative to the JO_eyes camera reference;
	   offset is game axes (fwd/left/up), tweaks additive */
	VectorCopy( tr.refdef.vieworg, origin );
	VectorMA( origin, vmOffset[0] + r_pa_vm_fwd->value
		- kick * 1.6f * kickScale, fwd, origin );
	VectorMA( origin, -( vmOffset[1] ) + r_pa_vm_right->value,
		right, origin );
	VectorMA( origin, vmOffset[2] - r_pa_vm_down->value
		+ kick * 0.7f * kickScale, up, origin );
	/* JO_gun local axes (native X/Y/Z, in game fwd/left/up
	   components) -> world.  Weapon mesh game coords are
	   x=fwd (native Z), y=left (native X), z=up (native Y),
	   scale 1.0, origin at the weapon root -- no centring. */
	for ( a = 0; a < 3; a++ ) {
		int ch;
		for ( ch = 0; ch < 3; ch++ ) {
			gunAxis[a][ch] = fwd[ch] * vmAxis[a][0]
				- right[ch] * vmAxis[a][1]
				+ up[ch] * vmAxis[a][2];
		}
	}
	/* weapon-mesh pose: reload anim (slide/mag/cylinder)
	   or empty_idle slide-lock hold; magazine joint
	   hidden in its authored window */
	{
		static float gunMats[1024 * 12];
		const paGr2Anim_t *gunAnim = NULL;
		float gunAnimT = 0.0f;
		qboolean hideMag = qfalse;
		float reloadAge = now * 0.001f - pa_vmReloadT;
		if ( pa_vmReloadDurCur > 0 && pa_vmReloadIdx == idx
		     && reloadAge >= 0
		     && reloadAge < pa_vmReloadDurCur ) {
			gunAnim = PA_GunReloadAnimAt( vm, idx,
				reloadAge, pa_vmReloadNeedCur,
				pa_vmReloadEmptyCur ? qtrue : qfalse,
				&gunAnimT );
			hideMag = PA_MagHiddenAt( idx, reloadAge,
				pa_vmReloadNeedCur );
		} else if ( pa_vm_clip && pa_vm_clip->integer == 0
		     && vm->gunAnimEmptyIdle
		     && !vm->gunAnimEmptyIdle->failed ) {
			gunAnim = vm->gunAnimEmptyIdle;
			gunAnimT = gunAnim->duration;
		}
		if ( gunAnim && vm->gunModel
		     && vm->gunModel->numBones <= 1024 ) {
			PA_Gr2_ComputeBoneMatrices( vm->gunModel,
				gunAnim, gunAnimT, qfalse, gunMats );
		} else {
			gunAnim = NULL;
		}
		pa_vmGunMats = gunAnim ? gunMats : NULL;
		pa_vmHideMag = hideMag;
	}
	for ( si = 0; si < vm->numSurfs; si++ ) {
		paAmbSurf_t *as = &vm->surfs[si];
		static float vmVertCf[8192];
		for ( v = 0; v < as->surf->numVerts; v++ ) {
			float posedPos[3], posedNrm[3];
			const float *sp = &as->srcPos[v * 3];
			const float *sn0 = &as->srcNrm[v * 3];
			if ( pa_vmGunMats && as->skinMesh ) {
				PA_Gr2_SkinVertex( as->skinMesh,
					as->skinVert[v], pa_vmGunMats,
					sp, sn0, posedPos, posedNrm );
				sp = posedPos;
				sn0 = posedNrm;
			}
			drawVert_t *dv = &as->surf->verts[v];
			int ch;
			for ( ch = 0; ch < 3; ch++ ) {
				dv->xyz[ch] = origin[ch]
					+ gunAxis[2][ch] * sp[0]
					+ gunAxis[0][ch] * sp[1]
					+ gunAxis[1][ch] * sp[2];
			}
			/* exact retail projection (PA_VmProject) */
			{
				vec3_t rel;
				float cf, cr, cu;
				int ch2;
				VectorSubtract( dv->xyz, tr.refdef.vieworg, rel );
				if ( v < 8192 ) {
					vmVertCf[v] = DotProduct( rel, fwd );
				}
				PA_VmProject( DotProduct( rel, fwd ),
					DotProduct( rel, right ),
					DotProduct( rel, up ), &cf, &cr, &cu );
				for ( ch2 = 0; ch2 < 3; ch2++ ) {
					dv->xyz[ch2] = tr.refdef.vieworg[ch2]
						+ fwd[ch2] * cf + right[ch2] * cr
						+ up[ch2] * cu;
				}
			}
			/* authored normal through the same rotation
			   (was flat fwd: env sheen washed BAR white) */
			{
				const float *sn = sn0;
				int ch3;
				for ( ch3 = 0; ch3 < 3; ch3++ ) {
					dv->normal[ch3] =
						gunAxis[2][ch3] * sn[0] +
						gunAxis[0][ch3] * sn[1] +
						gunAxis[1][ch3] * sn[2];
				}
				VectorNormalize( dv->normal );
			}
			PA_VmLight( dv->normal, dv->color, 1.0f );
		}
		/* retail z_near clip: drop tris crossing it
		   (buttstock behind JO_eyes) */
		{
			int t2;
			for ( t2 = 0; t2 + 2 < as->surf->numIndexes; t2 += 3 ) {
				int i0 = as->surf->indexes[t2];
				int i1 = as->surf->indexes[t2 + 1];
				int i2 = as->surf->indexes[t2 + 2];
				if ( i0 < 8192 && i1 < 8192 && i2 < 8192 &&
				     ( vmVertCf[i0] < PA_VM_ZNEAR ||
				       vmVertCf[i1] < PA_VM_ZNEAR ||
				       vmVertCf[i2] < PA_VM_ZNEAR ||
			       ( pa_vmHideMag && as->hideVert &&
			         ( as->hideVert[i0] ||
			           as->hideVert[i1] ||
			           as->hideVert[i2] ) ) ) ) {
					int k2;
					for ( k2 = 0; k2 < 3; k2++ ) {
						VectorCopy( tr.refdef.vieworg,
							as->surf->verts[as->surf->indexes[t2 + k2]].xyz );
					}
				}
			}
		}
		VectorCopy( origin, as->surf->localOrigin );
		R_AddDrawSurf( (surfaceType_t *)as->surf, as->shader, 0 );
	}
	/* Reload clip/drum/shell models at their posed joints
	   (anims_*.hag attach/remove windows, PA_ClipDrawList) */
	if ( pa_vmReloadDurCur > 0 && pa_vmReloadIdx == idx ) {
		float reloadAge = now * 0.001f - pa_vmReloadT;
		paClipDraw_t draws[4];
		int numDraws = PA_ClipDrawList( idx, reloadAge,
			pa_vmReloadNeedCur,
			pa_vmReloadEmptyCur ? qtrue : qfalse, draws );
		int di;
		for ( di = 0; di < numDraws; di++ ) {
			int numClip = 0;
			paAmbSurf_t *clipSurfs = PA_ClipSurfsFor( vm,
				draws[di].slot, &numClip );
			vec3_t clipOrigin, clipAxis[3];
			int a3, si3;
			if ( !numClip ) continue;
			if ( draws[di].joint != PA_CLIP_JOINT_PROP
			     || !pa_vmPropOk ) {
				const float *off = NULL;
				VectorCopy( origin, clipOrigin );
				memcpy( clipAxis, gunAxis,
				        sizeof( clipAxis ) );
				if ( draws[di].joint
				     == PA_CLIP_JOINT_BULLETSPAWN ) {
					off = vm->bulletSpawn;
				} else if ( draws[di].joint
				     == PA_CLIP_JOINT_BULLETL ) {
					off = vm->bulletL;
				} else if ( draws[di].joint
				     == PA_CLIP_JOINT_BULLETR ) {
					off = vm->bulletR;
				}
				if ( off ) {
					int ch;
					for ( ch = 0; ch < 3; ch++ ) {
						clipOrigin[ch] +=
							gunAxis[2][ch] * off[0]
							+ gunAxis[0][ch] * off[1]
							+ gunAxis[1][ch] * off[2];
					}
				}
			} else {
				VectorCopy( tr.refdef.vieworg, clipOrigin );
				VectorMA( clipOrigin,
					pa_vmPropOffset[0]
						+ r_pa_vm_fwd->value
						- kick * 1.6f * kickScale,
					fwd, clipOrigin );
				VectorMA( clipOrigin,
					-( pa_vmPropOffset[1] )
						+ r_pa_vm_right->value,
					right, clipOrigin );
				VectorMA( clipOrigin,
					pa_vmPropOffset[2]
						- r_pa_vm_down->value
						+ kick * 0.7f * kickScale,
					up, clipOrigin );
				for ( a3 = 0; a3 < 3; a3++ ) {
					int ch;
					for ( ch = 0; ch < 3; ch++ ) {
						clipAxis[a3][ch] =
							fwd[ch]
							* pa_vmPropAxis[a3][0]
							- right[ch]
							* pa_vmPropAxis[a3][1]
							+ up[ch]
							* pa_vmPropAxis[a3][2];
					}
				}
			}
			for ( si3 = 0; si3 < numClip; si3++ ) {
				paAmbSurf_t *as = &clipSurfs[si3];
				for ( v = 0; v < as->surf->numVerts; v++ ) {
					const float *sp = &as->srcPos[v * 3];
					const float *sn = &as->srcNrm[v * 3];
					drawVert_t *dv = &as->surf->verts[v];
					vec3_t rel;
					float cf, cr, cu;
					int ch;
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] = clipOrigin[ch]
							+ clipAxis[2][ch] * sp[0]
							+ clipAxis[0][ch] * sp[1]
							+ clipAxis[1][ch] * sp[2];
						dv->normal[ch] =
							clipAxis[2][ch] * sn[0]
							+ clipAxis[0][ch] * sn[1]
							+ clipAxis[1][ch] * sn[2];
					}
					VectorNormalize( dv->normal );
					VectorSubtract( dv->xyz,
						tr.refdef.vieworg, rel );
					PA_VmProject(
						DotProduct( rel, fwd ),
						DotProduct( rel, right ),
						DotProduct( rel, up ),
						&cf, &cr, &cu );
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] =
							tr.refdef.vieworg[ch]
							+ fwd[ch] * cf
							+ right[ch] * cr
							+ up[ch] * cu;
					}
					PA_VmLight( dv->normal, dv->color,
					            1.0f );
				}
				VectorCopy( clipOrigin,
				            as->surf->localOrigin );
				R_AddDrawSurf( (surfaceType_t *)as->surf,
				               as->shader, 0 );
			}
		}
	}
	/* Muzzle flash: retail fire anim entry tagspawn tag_barrel
	   (muzzle_hotspot_2sd sprite, life 0.03) + tagdlight never
	   executed in the PA path -- no flash at all.  Crossed
	   additive quads at the barrel tip (bounds max x) for 60ms,
	   size from authored viewkick magnitude.  r_pa_muzzleflash 0
	   disables. */
	{
		static srfTriangles_t *pa_mgFlashSurf;
		static shader_t *flashShader;
		static cvar_t *r_pa_muzzleflash;
		if ( !r_pa_muzzleflash ) {
			r_pa_muzzleflash = ri.Cvar_Get( "r_pa_muzzleflash", "1", 0 );
		}
		if ( r_pa_muzzleflash->integer && idx < 18
		     && fireAge >= 0.0f
		     && fireAge < 0.06f && pa_vm_kick_mag->value > 0.0f ) {
			vec3_t tip, rel;
			float cf, cr, cu;
			/* retail tagdlight radius + flash sprite
			   count scale the quad (Riot/Nambu r250,
			   Johnson/Springfield many sprites) */
			float size = ( 1.5f
				+ vm->flashRadius * 0.008f
				+ ( vm->flashCount > 0
					? sqrtf( (float)vm->flashCount )
						* 0.45f : 0.6f )
				+ pa_vm_kick_mag->value * 0.5f )
			             * ( 1.0f - fireAge / 0.06f * 0.5f );
			int q, ch;
			if ( !pa_mgFlashSurf ) {
				image_t *img = PA_FindTex(
					"textures/vfx/weapons/muzzle_hotpoint.dds" );
				pa_mgFlashSurf = PA_AmbNewSurf( 8, 12 );
				for ( q = 0; q < 2; q++ ) {
					pa_mgFlashSurf->indexes[q*6+0] = q*4+0;
					pa_mgFlashSurf->indexes[q*6+1] = q*4+1;
					pa_mgFlashSurf->indexes[q*6+2] = q*4+2;
					pa_mgFlashSurf->indexes[q*6+3] = q*4+0;
					pa_mgFlashSurf->indexes[q*6+4] = q*4+2;
					pa_mgFlashSurf->indexes[q*6+5] = q*4+3;
				}
				flashShader = img
					? R_PA_CreateMaterialShader( "<pa_muzzleflash>",
						img, NULL, NULL, qtrue, qfalse, qtrue, 3,
						0.0f, 0.0f, 0.0f, 0.0f, qfalse )
					: pa_flatShader;
				ri.Printf( PRINT_ALL,
					"PA_ViewModel: muzzle flash shader %s\n",
					img ? "muzzle_hotpoint" : "flat fallback" );
			}
			/* exact barrel tip: tag_barrel bone through
			   the same transform + projection as the gun
			   verts (was bounds max-x at origin height,
			   off-axis on every gun) */
			for ( ch = 0; ch < 3; ch++ ) {
				tip[ch] = origin[ch]
					+ gunAxis[2][ch] * vm->muzzle[0]
					+ gunAxis[0][ch] * vm->muzzle[1]
					+ gunAxis[1][ch] * vm->muzzle[2];
			}
			VectorSubtract( tip, tr.refdef.vieworg, rel );
			PA_VmProject( DotProduct( rel, fwd ),
				DotProduct( rel, right ), DotProduct( rel, up ),
				&cf, &cr, &cu );
			size *= paVmLastK; /* compressed depth: angular size */
			for ( ch = 0; ch < 3; ch++ ) {
				tip[ch] = tr.refdef.vieworg[ch] + fwd[ch] * cf
					+ right[ch] * cr + up[ch] * cu;
			}
			for ( q = 0; q < 8; q++ ) {
				drawVert_t *dv = &pa_mgFlashSurf->verts[q];
				float sx = ( q & 1 ) ? 1.0f : -1.0f;
				float sy = ( q & 2 ) ? 1.0f : -1.0f;
				/* quad 0 in right/up, quad 1 in fwd/up */
				for ( ch = 0; ch < 3; ch++ ) {
					dv->xyz[ch] = tip[ch]
						+ ( q < 4 ? right[ch] : fwd[ch] )
						  * sx * size
						+ up[ch] * sy * size;
					dv->normal[ch] = fwd[ch];
					dv->color[ch] = 255;
				}
				dv->st[0] = ( q & 1 ) ? 1.0f : 0.0f;
				dv->st[1] = ( q & 2 ) ? 1.0f : 0.0f;
				dv->color[0] = (byte)( vm->flashColor[0]
					* 392.0f > 255.0f ? 255.0f
					: vm->flashColor[0] * 392.0f );
				dv->color[1] = (byte)( vm->flashColor[1]
					* 392.0f > 255.0f ? 255.0f
					: vm->flashColor[1] * 392.0f );
				dv->color[2] = (byte)( vm->flashColor[2]
					* 392.0f > 255.0f ? 255.0f
					: vm->flashColor[2] * 392.0f );
				dv->color[3] = (byte)( 255.0f
					* ( 1.0f - fireAge / 0.06f ) );
			}
			VectorCopy( tip, pa_mgFlashSurf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)pa_mgFlashSurf,
				flashShader, 0 );
		}
	}
	/* Fire effects (retail fire entry tagspawn): shell
	   eject at tag_eject + muzzle smoke at tag_barrel were
	   missing entirely; only the flash quad existed.
	   Small world-space pool: brass casing quad with
	   gravity/bounce-less fall (authored velocity 70,
	   accel -800, life 2) and a smoke sprite (life 0.3,
	   authored alpha ~0.2) drifting up/forward. */
	{
		static struct { vec3_t pos, vel; float born, life;
			float alpha; int kind; } fx[64];
		static int fxNext;
		static float fxKickSeen = -1.0f;
		static srfTriangles_t *fxSurfPool[64];
		srfTriangles_t *fxSurf;
		static shader_t *fxSmokeShader, *fxShellShader;
		float nowS = now * 0.001f;
		int fi;
		if ( pa_vm_kick_seq->value != fxKickSeen && idx < 18 ) {
			vec3_t ep, mp;
			int ch;
			fxKickSeen = pa_vm_kick_seq->value;
			for ( ch = 0; ch < 3; ch++ ) {
				ep[ch] = origin[ch]
					+ gunAxis[2][ch] * vm->eject[0]
					+ gunAxis[0][ch] * vm->eject[1]
					+ gunAxis[1][ch] * vm->eject[2];
				mp[ch] = origin[ch]
					+ gunAxis[2][ch] * vm->muzzle[0]
					+ gunAxis[0][ch] * vm->muzzle[1]
					+ gunAxis[1][ch] * vm->muzzle[2];
			}
			/* shell casing */
			VectorCopy( ep, fx[fxNext].pos );
			for ( ch = 0; ch < 3; ch++ ) {
				fx[fxNext].vel[ch] = right[ch] * 55.0f
					+ up[ch] * 65.0f + fwd[ch] * 10.0f;
			}
			fx[fxNext].born = nowS;
			fx[fxNext].life = 1.2f;
			fx[fxNext].kind = 0;
			fxNext = ( fxNext + 1 ) & 63;
			/* muzzle smoke: authored count/life/alpha
			   (Garand x1 0.3s a.198, Springfield x3
			   0.5s a.6, Riot x4 1s a.4) */
			{
				int nSmoke = vm->smokeCount > 0
					? vm->smokeCount : 1;
				int ns;
				if ( nSmoke > 4 ) nSmoke = 4;
				for ( ns = 0; ns < nSmoke; ns++ ) {
					VectorCopy( mp, fx[fxNext].pos );
					for ( ch = 0; ch < 3; ch++ ) {
						fx[fxNext].vel[ch] =
							fwd[ch] * ( 25.0f
								+ ns * 12.0f )
							+ up[ch] * ( 14.0f
								+ ns * 6.0f )
							+ right[ch]
								* ( ns - 1 )
								* 7.0f;
					}
					fx[fxNext].born = nowS;
					fx[fxNext].life = vm->smokeLife;
					fx[fxNext].alpha = vm->smokeAlpha;
					fx[fxNext].kind = 1;
					fxNext = ( fxNext + 1 ) & 63;
				}
			}
		}
		if ( idx >= 18 ) {
			fxKickSeen = pa_vm_kick_seq->value;
		}
		if ( !fxSurfPool[0] ) {
			image_t *img = PA_FindTex(
				"textures/vfx/environmental/alphas/"
				"dust_smoke_dyn02.dds" );
			for ( fi = 0; fi < 64; fi++ ) {
				fxSurfPool[fi] = PA_AmbNewSurf( 4, 6 );
				fxSurfPool[fi]->indexes[0] = 0;
				fxSurfPool[fi]->indexes[1] = 1;
				fxSurfPool[fi]->indexes[2] = 2;
				fxSurfPool[fi]->indexes[3] = 0;
				fxSurfPool[fi]->indexes[4] = 2;
				fxSurfPool[fi]->indexes[5] = 3;
			}
			fxSmokeShader = img
				? R_PA_CreateMaterialShader( "<pa_muzzlesmoke>",
					img, NULL, NULL, qtrue, qfalse,
					qtrue, 3, 0.0f, 0.0f, 0.0f, 0.0f,
					qfalse )
				: pa_flatShader;
			fxShellShader = pa_flatShader;
			ri.Printf( PRINT_ALL,
				"PA_ViewModel: fire fx smoke %s\n",
				img ? "dust_smoke_dyn02" : "flat fallback" );
		}
		for ( fi = 0; fi < 64; fi++ ) {
			float age = nowS - fx[fi].born;
			vec3_t pos;
			float size;
			int q, ch;
			if ( fx[fi].life <= 0 || age < 0
			     || age > fx[fi].life ) {
				continue;
			}
			for ( ch = 0; ch < 3; ch++ ) {
				pos[ch] = fx[fi].pos[ch]
					+ fx[fi].vel[ch] * age;
			}
			fxSurf = fxSurfPool[fi];
			if ( fx[fi].kind == 0 ) {
				pos[2] -= 400.0f * age * age;
				size = 0.55f;
			} else {
				size = 2.0f + age * 14.0f;
			}
			for ( q = 0; q < 4; q++ ) {
				drawVert_t *dv = &fxSurf->verts[q];
				float sx = ( q & 1 ) ? 1.0f : -1.0f;
				float sy = ( q & 2 ) ? 1.0f : -1.0f;
				for ( ch = 0; ch < 3; ch++ ) {
					dv->xyz[ch] = pos[ch]
						+ right[ch] * sx * size
						+ up[ch] * sy * size;
					dv->normal[ch] = fwd[ch];
				}
				dv->st[0] = ( q & 1 ) ? 1.0f : 0.0f;
				dv->st[1] = ( q & 2 ) ? 1.0f : 0.0f;
				if ( fx[fi].kind == 0 ) {
					dv->color[0] = 210;
					dv->color[1] = 160;
					dv->color[2] = 60;
					dv->color[3] = 255;
				} else {
					float a = ( fx[fi].alpha > 0 ? fx[fi].alpha : 0.35f )
						* ( 1.0f - age / fx[fi].life );
					dv->color[0] = dv->color[1]
						= dv->color[2] = 200;
					dv->color[3] = (byte)( a * 255.0f );
				}
			}
			VectorCopy( pos, fxSurf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)fxSurf,
				fx[fi].kind ? fxSmokeShader
				            : fxShellShader, 0 );
		}
	}
	/* FPS arms: srcPos already JO_eyes-relative game axes
	   (fwd/left/up), skinned at load.  Same exact retail
	   projection and kick as the weapon so hands stay
	   registered on the gun.  r_pa_arms 0 disables. */
	if ( r_pa_arms && r_pa_arms->integer ) {
		vec3_t armOrigin;
		VectorCopy( tr.refdef.vieworg, armOrigin );
		VectorMA( armOrigin, r_pa_vm_fwd->value
			- kick * 1.6f * kickScale, fwd, armOrigin );
		VectorMA( armOrigin, r_pa_vm_right->value, right,
			armOrigin );
		VectorMA( armOrigin, -r_pa_vm_down->value
			+ kick * 0.7f * kickScale, up, armOrigin );
		for ( si = 0; si < vm->numArmSurfs; si++ ) {
			paAmbSurf_t *as = &vm->armSurfs[si];
			static float armFwd[1536];
			for ( v = 0; v < as->surf->numVerts; v++ ) {
				const float *sp = &as->srcPos[v * 3];
				const float *sn = &as->srcNrm[v * 3];
				float posedPos[3], posedNrm[3];
				drawVert_t *dv = &as->surf->verts[v];
				vec3_t rel;
				if ( vmAnimOk && si < vm->numAnimArmSurfs ) {
					/* skin bind pose by the fire/reload/aim
					   anim; posedPos is JO_eyes-relative
					   like the idle srcPos (anim skeleton
					   root = idle skeleton root) */
					paAmbSurf_t *bs = &vm->animArmSurfs[si];
					PA_Gr2_SkinVertex( bs->skinMesh,
						bs->skinVert[v], vmMats,
						&bs->srcPos[v * 3], &bs->srcNrm[v * 3],
						posedPos, posedNrm );
					posedPos[0] -= vmEyesPosed[0];
					posedPos[1] -= vmEyesPosed[1];
					posedPos[2] -= vmEyesPosed[2];
					if ( vmAnimBlend < 1.0f ) {
						int b2;
						for ( b2 = 0; b2 < 3; b2++ ) {
							posedPos[b2] = sp[b2]
								+ ( posedPos[b2] - sp[b2] )
								  * vmAnimBlend;
							posedNrm[b2] = sn[b2]
								+ ( posedNrm[b2] - sn[b2] )
								  * vmAnimBlend;
						}
					}
					sp = posedPos;
					sn = posedNrm;
				}
				{
					float cf, cr, cu;
					int ch;
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] = armOrigin[ch]
							+ fwd[ch] * sp[0]
							- right[ch] * sp[1]
							+ up[ch] * sp[2];
						dv->normal[ch] = fwd[ch] * sn[0]
							- right[ch] * sn[1]
							+ up[ch] * sn[2];
					}
					VectorNormalize( dv->normal );
					VectorSubtract( dv->xyz, tr.refdef.vieworg, rel );
					if ( v < 1536 ) {
						armFwd[v] = DotProduct( rel, fwd );
					}
					PA_VmProject( DotProduct( rel, fwd ),
						DotProduct( rel, right ),
						DotProduct( rel, up ), &cf, &cr, &cu );
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] = tr.refdef.vieworg[ch]
							+ fwd[ch] * cf
							+ right[ch] * cr
							+ up[ch] * cu;
					}
				}
				PA_VmLight( dv->normal, dv->color, 1.0f );
			}
			/* retail z_near clip: elbows/cuff behind
			   JO_eyes are out of view in retail too */
			{
				int t2;
				for ( t2 = 0; t2 + 2 < as->surf->numVerts;
						t2 += 3 ) {
					if ( armFwd[t2] < PA_VM_ZNEAR ||
						armFwd[t2+1] < PA_VM_ZNEAR ||
						armFwd[t2+2] < PA_VM_ZNEAR ) {
						int k2;
						for ( k2 = 0; k2 < 3; k2++ ) {
							VectorCopy(
								tr.refdef.vieworg,
								as->surf->verts[t2+k2].xyz );
						}
					}
				}
			}
			VectorCopy( armOrigin, as->surf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)as->surf,
				as->shader, 0 );
		}
	}
}


/* Thrown/placed PA explosives ('PG' markers from cgame): draw
   the weapon's retail .gr2 mesh at the entity origin, tumbling
   in flight (landmines upright).  Was invisible: the Projectile
   entity has no .tik model.  Surf pool clones like tp weapons. */
#define PA_PG_POOL 16
static paAmbSurf_t pa_pgPool[PA_PG_POOL][PA_VM_MAX_SURFS];
static int pa_pgPoolWeapon[PA_PG_POOL];
static qboolean pa_pgPoolInit;
static void PA_ExplosivesFrame( void ) {
	int i, slot = 0, now;
	static int lastDrawn = -1;
	if ( !R_PA_WorldActive() ) {
		return;
	}
	if ( PA_ShellEnsureEnts() && pa_shellCamPresent ) {
		return;
	}
	if ( !pa_pgPoolInit ) {
		int s3;
		pa_pgPoolInit = qtrue;
		for ( s3 = 0; s3 < PA_PG_POOL; s3++ ) {
			pa_pgPoolWeapon[s3] = -1;
		}
	}
	now = ri.Milliseconds();
	for ( i = 0; i < tr.refdef.num_entities && slot < PA_PG_POOL; i++ ) {
		refEntity_t *e = &tr.refdef.entities[i].e;
		paVmCache_t *vm;
		vec3_t fwd, left, up = { 0, 0, 1 };
		float yaw, pitch = 0.0f, cp, sp2;
		int widx, si, v, ch;
		if ( e->reType != RT_PORTALSURFACE ||
		     e->shaderRGBA[0] != 'P' || e->shaderRGBA[1] != 'G' ) {
			continue;
		}
		widx = e->skinNum - 1;
		if ( widx < 20 || widx >= PA_NUM_WEAPONS ) {
			continue;
		}
		vm = PA_VmLoad( widx );
		if ( !vm ) {
			continue;
		}
		yaw = atan2f( e->axis[0][1], e->axis[0][0] );
		VectorSet( fwd, cosf( yaw ), sinf( yaw ), 0 );
		VectorSet( left, -sinf( yaw ), cosf( yaw ), 0 );
		if ( widx < 24 ) { /* grenade/satchel tumble, mines upright */
			pitch = now * 0.001f * 9.0f + e->entityNumber * 1.7f;
		}
		cp = cosf( pitch );
		sp2 = sinf( pitch );
		for ( si = 0; si < vm->numSurfs; si++ ) {
			paAmbSurf_t *src = &vm->surfs[si];
			paAmbSurf_t *as = &pa_pgPool[slot][si];
			if ( pa_pgPoolWeapon[slot] != widx || !as->surf ) {
				*as = *src;
				as->surf = PA_AmbNewSurf( src->surf->numVerts,
					src->surf->numIndexes );
				memcpy( as->surf->verts, src->surf->verts,
					sizeof( drawVert_t ) * src->surf->numVerts );
				memcpy( as->surf->indexes, src->surf->indexes,
					sizeof( int ) * src->surf->numIndexes );
			}
			for ( v = 0; v < as->surf->numVerts; v++ ) {
				const float *sp = &as->srcPos[v * 3];
				const float *sn = &as->srcNrm[v * 3];
				drawVert_t *dv = &as->surf->verts[v];
				float px = sp[0] * cp - sp[2] * sp2;
				float pz = sp[0] * sp2 + sp[2] * cp;
				float nx = sn[0] * cp - sn[2] * sp2;
				float nz = sn[0] * sp2 + sn[2] * cp;
				float d;
				for ( ch = 0; ch < 3; ch++ ) {
					dv->xyz[ch] = e->origin[ch]
						+ fwd[ch] * px + left[ch] * sp[1]
						+ up[ch] * pz;
					dv->normal[ch] = fwd[ch] * nx
						+ left[ch] * sn[1] + up[ch] * nz;
				}
				VectorNormalize( dv->normal );
				{
					float lit[3];
					PA_ObjectLight( dv->normal, 1.0f, 1.0f, lit );
					for ( ch = 0; ch < 3; ch++ )
						dv->color[ch] = PA_Graded( lit[ch], ch );
				}
				dv->color[3] = 255;
			}
			VectorCopy( e->origin, as->surf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)as->surf,
				as->shader, 0 );
		}
		pa_pgPoolWeapon[slot] = widx;
		slot++;
	}
	if ( slot != lastDrawn ) {
		lastDrawn = slot;
		ri.Printf( PRINT_ALL, "PA_ExplosiveMesh: drawing %i\n", slot );
	}
}

/*===========================================================================
Pacific Assault player/bot bodies (FFA, Granny-skinned + animated).

Retail PA player bodies are .hag/Granny: allied_marine1_mp.hag /
axis_marineinfantry_MP.hag (pak5) select body+head+helmet submodels
via allied_cases.hi / axis_cases.hi with material overrides (the
.gr2 meshes themselves carry BLANK_MATERIAL, diffuse only on eyes).
Skinning/animation (2026-12-14): the three submodels are skinned
per frame (pa_gr2 bone matrices from .hag-selected anims:
anims_rifle.hag mrsai_Aim_Idle / mrsaf_AimRun / mrsai_Aim_Shoot,
anims_shared.hag xxsxx_Death_FinalShot) at each player entity's
origin/yaw.  State from entity motion: speed (origin delta) ->
run loop, else idle loop, dead -> death once and hold.  Fire:
server holds EF_PA_FIRING for the 0.367s mrsai_Aim_Shoot duration
after each actual PA shot (refreshed per shot, so auto fire keeps
it up); cgame packs it into marker shaderRGBA[3] bit1 (bit0 dead).
Priority dead > fire > run/idle; fire loops while the flag is held
and plays from its rising edge.  r_pa_bodyanim_force 2 still forces
it for screenshots.
r_pa_bodyanim 0 = old bind-pose T-pose fallback;
r_pa_bodyanim_force -1 auto, 0 idle, 1 run, 2 fire, 3 death
(verification/screenshot harness).  Feet at origin, ~94 units
tall -- matches setsize "-16 -16 0" "16 16 92".  cgame publishes marker
refEntities ('PB' in shaderRGBA, team [2], dead/firing bits [3])
for players
whose .tik body does not exist; see CG_PA_PlayerBodyMarker.
Dead players play the death anim (bind-pose fallback pitches
back onto the ground).  Team colours: Allied
green HBT vs Axis marine infantry + headband, plus a vertex tint.
r_pa_playerbodies 0 disables.  Winding: model coords are game
axes (x fwd, y left, z up), placement is a proper yaw rotation,
so no index swap (weapon-viewer finding, same as viewmodel).
===========================================================================*/
#define PA_BODY_MAX_SURFS 48
#define PA_BODY_POOL 24
typedef struct {
	paAmbSurf_t tmpl[PA_BODY_MAX_SURFS];
	const paGr2Model_t *models[3];
	int numSurfs;
	qboolean init, failed;
} paBodyTeam_t;
/* anim states (r_pa_bodyanim_force values 0-3 kept; 4 crouch
   idle, 5 prone idle, 6 reload, 7 jump fall) */
enum { PA_ANIM_IDLE = 0, PA_ANIM_RUN, PA_ANIM_FIRE, PA_ANIM_DEATH };
/* TP anims load on demand by basename from the retail
   3rdperson set (anims_*.hag aliases); misses are remembered
   so a bad name costs one lookup, then falls back. */
#define PA_BODY_ANIM_CACHE 160
typedef struct {
	char name[64];
	const paGr2Anim_t *anim;
	qboolean tried;
} paBodyAnimCache_t;
static paBodyAnimCache_t pa_bodyAnimCache[PA_BODY_ANIM_CACHE];
static int pa_bodyAnimCacheNum;
static const paGr2Anim_t *PA_BodyAnim( const char *name ) {
	char path[MAX_QPATH];
	int i;
	if ( !name ) return NULL;
	for ( i = 0; i < pa_bodyAnimCacheNum; i++ ) {
		if ( !Q_stricmp( pa_bodyAnimCache[i].name, name ) ) {
			return pa_bodyAnimCache[i].anim;
		}
	}
	if ( pa_bodyAnimCacheNum >= PA_BODY_ANIM_CACHE ) return NULL;
	i = pa_bodyAnimCacheNum++;
	Q_strncpyz( pa_bodyAnimCache[i].name, name,
		sizeof( pa_bodyAnimCache[i].name ) );
	pa_bodyAnimCache[i].tried = qtrue;
	if ( name[0] == '/' ) {
		pa_bodyAnimCache[i].anim = PA_Gr2_LoadAnim( name + 1 );
	} else {
		Com_sprintf( path, sizeof( path ),
			"models/characters/player/3rdperson/%s.gr2", name );
		pa_bodyAnimCache[i].anim = PA_Gr2_LoadAnim( path );
	}
	if ( !pa_bodyAnimCache[i].anim
	     || pa_bodyAnimCache[i].anim->failed ) {
		ri.Printf( PRINT_WARNING,
			"PA_BodyAnim: %s failed, fallback anim\n", name );
		pa_bodyAnimCache[i].anim = NULL;
	} else {
		ri.Printf( PRINT_ALL, "PA_BodyAnim: %s %.3fs\n", name,
			pa_bodyAnimCache[i].anim->duration );
	}
	return pa_bodyAnimCache[i].anim;
}
#define PA_BODY_DEATH_ANIM "/models/characters/animation/AI/xxsxx_Death_FinalShot.gr2"
/* anims_shared.hag directional death set; index is the
   server-packed variant (hit loc/dir/stance/speed).  Was
   one generic finalshot for every death. */
static const char *pa_deathAnims[15] = {
	"/models/characters/animation/AI/xxsxx_Death_FinalShot.gr2",
	"/models/characters/animation/AI/xxxxx_death_hit_back01.gr2",
	"/models/characters/animation/AI/xxsxx_death_chest01.gr2",
	"/models/characters/animation/AI/xxsxx_death_head01.gr2",
	"/models/characters/animation/AI/xxsxx_Death_LeftArm.gr2",
	"/models/characters/animation/AI/xxsxx_Death_RightArm.gr2",
	"/models/characters/animation/AI/xxsxx_Death_LeftLeg.gr2",
	"/models/characters/animation/AI/xxsxx_Death_RightLeg.gr2",
	"/models/characters/animation/AI/xxsxx_Death_Crotch.gr2",
	"/models/characters/animation/AI/xxsxx_death_chest02.gr2",
	"/models/characters/animation/AI/xxxxx_shot_running_2_back.gr2",
	"/models/characters/animation/AI/xxxxx_shot_running_2_belly.gr2",
	"/models/characters/animation/AI/xrcdx_CrouchAim_Death_Head_01.gr2",
	"/models/characters/animation/AI/xrcdx_CrouchAim_Death_Chest_01.gr2",
	"/models/characters/animation/AI/xmpdx_proneaim_death_chest_01.gr2",
};
/* Per weapon-class TP sets from anims_*.hag:
   m[class][stance]..., stance s/c/p, loco direction f/b/l/r.
   idle/fire/charge/equip indexed stand/crouch/prone,
   move[stance][dir] dir 0 fwd 1 back 2 left 3 right. */
typedef struct {
	const char *idle[3];
	const char *move[3][4];
	const char *fire[3];
	const char *charge[3];
	const char *equip[3];
	const char *jumpFall, *jumpTake;
	float fireRate, chargeRate;
} paTpClass_t;
static const paTpClass_t pa_tpClasses[5] = {
	{ /* PA_TP_RIFLE */
		{ "mrsai_Aim_Idle", "mrcai_Aim_Idle", "mrpai_Aim_Idle" },
		{ { "mrsaf_AimRun", "mrsab_AimRun",
		    "mrsal_AimRun", "mrsar_AimRun" },
		  { "mrcaf_Crouch_Run_Aim", "mrcab_Crouch_Run_Aim",
		    "mrcal_Crouch_Run_Aim", "mrcar_Crouch_Run_Aim" },
		  { "mrpxf_crawl", "mrpxb_crawl",
		    "mrpxl_crawl", "mrpxr_crawl" } },
		{ "mrsai_Aim_Shoot", "mrcai_Crouch_Aim_Shoot",
		  "mrpai_Aim_Shoot" },
		{ NULL, NULL, NULL },
		{ "mrsax_Aim_Equip", "mrcax_Aim_Equip", "mrpax_Aim_Equip" },
		"mrjax_Jump_Fall", "mrjax_Jump_Take_Off", 1.0f, 1.0f },
	{ /* PA_TP_SMG */
		{ "mmsai_Aim_Idle", "mmcai_Aim_Idle", "mmpxi_aim_idle" },
		{ { "mmsaf_AimRun", "mmsab_AimRun",
		    "mmsal_AimRun", "mmsar_AimRun" },
		  { "mmcaf_Crouch_Run_Aim", "mmcab_Crouch_Run_Aim",
		    "mmcal_Crouch_Run_Aim", "mmcar_Crouch_Run_Aim" },
		  { "mmpxf_crawl", "mmpxb_crawl",
		    "mmpxl_crawl", "mmpxr_crawl" } },
		{ "mmsai_Aim_Shoot", "mmcai_Crouch_Aim_Shoot",
		  "mmpxi_aim_shoot" },
		{ NULL, NULL, NULL },
		{ "mmsax_Aim_Equip", "mmcax_Aim_Equip", "mmpax_Aim_Equip" },
		"mmjxx_Jump_Fall", "mmjxx_Jump_Take_Off", 1.0f, 1.0f },
	{ /* PA_TP_PISTOL */
		{ "mpsai_Aim_Idle", "mpcai_Aim_Idle", "mppai_aim_idle" },
		{ { "mpsaf_AimRun", "mpsab_AimRun",
		    "mpsal_AimRun", "mpsar_AimRun" },
		  { "mpcaf_Crouch_Run_Aim", "mpcab_Crouch_Run_Aim",
		    "mpcal_Crouch_Run_Aim", "mpcar_Crouch_Run_Aim" },
		  { "mppxf_crawl", "mppxb_crawl",
		    "mppxl_crawl", "mppxr_crawl" } },
		{ "mpsai_Aim_shoot", "mpcai_Aim_shoot",
		  "mppai_Aim_shoot" },
		{ NULL, NULL, NULL },
		{ "mpsax_Aim_Equip", "mpcax_Aim_Equip", "mpcax_Aim_Equip" },
		"mpjxx_Jump_Fall", "mpjxx_Jump_Take_Off", 1.0f, 1.0f },
	{ /* PA_TP_GRENADE */
		{ "mgsxi_Idle", "mgcxi_Idle", "mgpxi_Prone_Idle" },
		{ { "mgsxf_run", "mgsxb_run", "mgsxl_run", "mgsxr_run" },
		  { "mgcxf_Run", "mgcxb_Run", "mgcxl_Run", "mgcxr_Run" },
		  { "mgpxf_Prone_Forward", "mgpxb_Prone_Backward",
		    "mgpxl_Prone_Left", "mgpxr_Prone_Right" } },
		{ "mgsxx_Throw", "mgcxx_Throw", "mgpxx_Throw" },
		{ "mgsxx_Pull_Pin", "mgcxx_Pull_Pin", "mgpxx_Pull_Pin" },
		{ "mgsxx_Equip", "mgcxx_Equip", "mgpxx_Equip" },
		"mgjxx_Jump_Fall", "mgjxx_Jump_Take_Off", 1.5f, 1.5f },
	{ /* PA_TP_MISC (axe/sword/satchel/mine) */
		{ "mxsxi_CS_idle", "mxcxi_CS_Idle", "mxpxi_CS_Prone_Idle" },
		{ { "mxsxf_CS_Run", "mxsxb_CS_Run",
		    "mxsxl_CS_Run", "mxsxr_CS_Run" },
		  { "mxcxf_CS_Run", "mxcxb_CS_Run",
		    "mxcxl_CS_Run", "mxcxr_CS_Run" },
		  { "mxpxf_CS_Prone_Forward", "mxpxb_CS_Prone_Backward",
		    "mxpxl_CS_Prone_Left", "mxpxr_CS_Prone_Right" } },
		{ "mxsxx_CS_Toss", "mxcxx_CS_Toss", "mxpxx_CS_Toss" },
		{ "mxsxx_CS_Pull_Pin", "mxcxx_CS_Pull_Pin",
		  "mxpxx_CS_Pull_Pin" },
		{ "mxsxx_CS_Equip", "mxcxx_CS_Equip", "mxpxx_CS_Prone_Equip" },
		"mxjxx_Jump_Fall", "mxjxx_Jump_Take_Off", 1.0f, 1.0f },
};
/* TP reload anim basename for a phase (0 start/full, 1 single,
   2 end) at a stance; pa_weapons tpReload is the standing
   name with the stance char at [2].  Segmented inserts
   _single/_end after _reload, revolver swaps dump_one for
   one/two, Colt/Nambu not-empty is reload2. */
static qboolean PA_TpReloadName( int widx, int stance, int phase,
		qboolean clipEmpty, char *buf, int bufSize ) {
	const paWeaponEntry_t *we = &pa_weapons[widx];
	const char *base = we->tpReload;
	char tmp[64];
	const char *ins;
	if ( !base ) {
		const char *eq = pa_tpClasses[we->tpClass]
			.equip[stance > 2 ? 0 : stance];
		if ( !eq ) return qfalse;
		Q_strncpyz( buf, eq, bufSize );
		return qtrue;
	}
	Q_strncpyz( tmp, base, sizeof( tmp ) );
	if ( stance == PA_STANCE_CROUCH ) tmp[2] = 'c';
	else if ( stance == PA_STANCE_PRONE ) tmp[2] = 'p';
	if ( we->reloadKind == PA_RELOAD_REVOLVER && phase > 0 ) {
		char *d = Q_stristr( tmp, "dump_one" );
		if ( d ) {
			Com_sprintf( buf, bufSize, "%.*s%s%s",
				(int)( d - tmp ), tmp,
				phase == 1 ? "one" : "two", d + 8 );
			return qtrue;
		}
	}
	ins = NULL;
	if ( we->reloadKind == PA_RELOAD_SEGMENTED && phase == 1 ) {
		ins = "_single";
	} else if ( we->reloadKind == PA_RELOAD_SEGMENTED
	            && phase == 2 ) {
		ins = "_end";
	} else if ( phase == 0 && !clipEmpty
	            && ( widx == 0 || widx == 2 ) ) {
		ins = "2"; /* reload2 */
	}
	if ( ins ) {
		char *d = Q_stristr( tmp, "_reload" );
		if ( d ) {
			int at = (int)( d - tmp ) + 7;
			Com_sprintf( buf, bufSize, "%.*s%s%s",
				at, tmp, ins, tmp + at );
			return qtrue;
		}
	}
	Q_strncpyz( buf, tmp, bufSize );
	return qtrue;
}
static cvar_t *r_pa_bodyanim, *r_pa_bodyanim_force;
static cvar_t *r_pa_bodyblend;
static cvar_t *r_pa_rootmotion, *r_pa_animevents;
/* Retail partitions (include.hag upper_body + complement),
   one mask pair per team submodel (body/head/helmet). */
static paGr2TrackMask_t *pa_bodyUpperMask[2][3];
static paGr2TrackMask_t *pa_bodyLowerMask[2][3];
typedef struct {
	vec3_t lastOrigin;
	int lastMs;
	int deadSinceMs;
	int fireSinceMs;
	int fireEndMs;
	qboolean wasDead, wasFiring, seen;
	float speed;
	vec3_t vel;		/* smoothed horizontal velocity */
	float velZ;
	int state;		/* coarse PA_ANIM_* for force/log */
	const paGr2Anim_t *locoAnim;
	char locoName[64];
	const paGr2Anim_t *prevLocoAnim;
	int locoBlendStartMs;
	float prevLocoTime;	/* frozen phase actually shown */
	float lastLocoTime;	/* phase shown last frame */
	const paGr2Anim_t *prevStateAnim;
	int blendStartMs;
	float prevAnimTime;	/* frozen phase actually shown */
	float lastStateTime;
	qboolean locoMoving;
	int stance;
	int airSinceMs;
	qboolean wasReloading, wasAimCharge, wasBashing;
	int bashSinceMs;
	int lastFlashMs;
	int reloadSinceMs, reloadWeapon, reloadNeed;
	qboolean reloadEmpty;
	int aimSinceMs;
	const paGr2Anim_t *upperAnim;
	char upperName[64];
	int upperSinceMs, upperEndMs;
	qboolean upperActive;
	float lastUpperTime;
	int weapon;
	float frameDt;
	float runPhase;		/* root-motion-matched run clock */
	float prevEventTime;	/* last loco anim time dispatched */
	const paGr2Anim_t *prevEventAnim;
	int stepCount;		/* autosteps dispatched */
} paBodyEntState_t;
/* Layer spec before per-model mask resolution:
   maskKind 0 identity, 1 upper_body, 2 lower (complement). */
typedef struct {
	const paGr2Anim_t *anim;
	float time;
	qboolean loop;
	float weight;
	int maskKind;
} paBodyLayerSpec_t;
static paBodyTeam_t pa_bodyTeam[2];
static void PA_BodyComputeMats( int team,
		const paGr2Model_t *model,
		const paBodyLayerSpec_t *specs, int numSpecs,
		float *mats ) {
	paGr2AnimLayer_t layers[8];
	int i, part = -1;
	if ( numSpecs > 8 ) numSpecs = 8;
	for ( i = 0; i < 3; i++ ) {
		if ( pa_bodyTeam[team].models[i] == model ) part = i;
	}
	for ( i = 0; i < numSpecs; i++ ) {
		layers[i].anim = specs[i].anim;
		layers[i].time = specs[i].time;
		layers[i].loop = specs[i].loop;
		layers[i].weight = specs[i].weight;
		layers[i].mask = NULL;
		layers[i].accumulate = qfalse; /* entity origin moves */
		if ( part >= 0 && specs[i].maskKind == 1 ) {
			layers[i].mask = pa_bodyUpperMask[team][part];
		} else if ( part >= 0 && specs[i].maskKind == 2 ) {
			layers[i].mask = pa_bodyLowerMask[team][part];
		}
	}
	PA_Gr2_ComputeBoneMatricesBlended( model, layers, numSpecs,
		NULL, 0, mats );
}
static paBodyEntState_t pa_bodyEnt[1024];
static paBodyTeam_t pa_bodyTeam[2];
static paAmbSurf_t pa_bodyPool[2][PA_BODY_POOL][PA_BODY_MAX_SURFS];
static qboolean pa_bodyPoolInit[2];
static cvar_t *r_pa_playerbodies;
/* Third-person weapon in hand: the body skeleton's JO_gun track
   (present in idle/run/shoot/death anims) carries the weapon root
   exactly like the FPS arms rig does -- same cyclic placement
   dv = axis[2]*x + axis[0]*y + axis[1]*z, scale 1.0, no centring.
   Weapon choice arrives in the marker's skinNum (PA index+1,
   server-packed; 0 = Garand fallback).  Per-entity surf clones
   pooled by draw slot, rebuilt when the slot's weapon changes.
   r_pa_tpweapon 0 disables. */
#define PA_TP_POOL ( PA_BODY_POOL * 2 )
static paAmbSurf_t pa_tpPool[PA_TP_POOL][PA_VM_MAX_SURFS];
static int pa_tpPoolWeapon[PA_TP_POOL];
static qboolean pa_tpPoolInit;
static int pa_bodyGunBone[2] = { -2, -2 };
static paAmbSurf_t pa_clipPool[PA_TP_POOL][4][8];
static int pa_clipPoolWeapon[PA_TP_POOL][4];
static cvar_t *r_pa_tpweapon;

static const char *pa_bodyParts[2][3] = {
	{ "models/characters/allied/models/bodies/allied_body_mediumhbtrolled.gr2",
	  "models/characters/allied/models/heads/frank_head.gr2",
	  "models/characters/allied/models/helmets/allied_helmet_m1.gr2" },
	{ "models/characters/axis/models/bodies/axis_body_mediummarineinfantry.gr2",
	  "models/characters/axis/models/heads/machinegunnerb_head.gr2",
	  "models/characters/axis/models/helmets/axis_helmet_marine.gr2" }
};
/* material overrides from the MP .hag case selections:
   allied_marine1_mp (MediumHBTRolled/HBT_GreenFaded/Frank Stubble/
   M1_Dry12Kill) and axis_marineinfantry_MP (MediumMarineInfantry/
   MarineInfantry_Clean/MachineGunnerB Normal/MarineHeadband_Mud),
   keyed by mesh-name suffix (LOD0_body/arm/gear/head). */
static const char *pa_bodyTex[2][4] = {
	{ "models/characters/allied/textures/uniforms/allied_lod0_body_hbt_greenfaded.tga",
	  "models/characters/allied/textures/arms/verylight_lod0_arm_clean.tga",
	  "models/characters/allied/textures/gear/allied_lod0_gear_m1_dry12kill.tga",
	  "models/characters/allied/textures/faces/frank_lod0_head_stubble.tga" },
	{ "models/characters/axis/textures/uniforms/axis_lod0_body_marineinfantry_clean.tga",
	  "models/characters/axis/textures/arms/verylight_lod0_arm_clean.tga",
	  "models/characters/axis/textures/gear/axis_lod0_gear_marineheadband_mud.tga",
	  "models/characters/axis/textures/faces/machinegunnerb_lod0_head_normal.tga" }
};

static shader_t *PA_BodyShader( int team, const char *meshName ) {
	int slot = -1;
	image_t *img;
	char name[64];
	if ( Q_stristr( meshName, "_body" ) ) slot = 0;
	else if ( Q_stristr( meshName, "_arm" ) ) slot = 1;
	else if ( Q_stristr( meshName, "_gear" ) ) slot = 2;
	else if ( Q_stristr( meshName, "_head" ) ) slot = 3;
	if ( slot < 0 ) {
		return NULL; /* eyes keep embedded diffuse */
	}
	img = PA_FindTex( pa_bodyTex[team][slot] );
	if ( !img ) {
		ri.Printf( PRINT_WARNING, "PA_Body: texture missing %s\n",
			pa_bodyTex[team][slot] );
		return NULL;
	}
	Com_sprintf( name, sizeof( name ), "<pa_body_%i_%i>", team, slot );
	return R_PA_CreateMaterialShader( name, img, NULL, NULL,
		qfalse, qfalse, qfalse, 0, 0.0f, 0.0f, 0.0f, 0.0f, qfalse );
}

static paBodyTeam_t *PA_BodyLoad( int team ) {
	paBodyTeam_t *bt = &pa_bodyTeam[team];
	int part, si;
	if ( bt->init ) {
		return bt->failed ? NULL : bt;
	}
	bt->init = qtrue;
	for ( part = 0; part < 3; part++ ) {
		const paGr2Model_t *model =
			PA_Gr2_LoadModel( pa_bodyParts[team][part] );
		int n;
		if ( !model || model->failed ) {
			ri.Printf( PRINT_WARNING, "PA_Body: %s failed\n",
				pa_bodyParts[team][part] );
			bt->failed = qtrue;
			return NULL;
		}
		bt->models[part] = model;
		n = PA_AmbBuildModel( model, &bt->tmpl[bt->numSurfs],
			PA_BODY_MAX_SURFS - bt->numSurfs );
		ri.Printf( PRINT_ALL,
			"PA_Body[%i]: %s meshes=%i surfs=%i bounds "
			"(%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
			team, pa_bodyParts[team][part], model->numMeshes, n,
			model->mins[0], model->mins[1], model->mins[2],
			model->maxs[0], model->maxs[1], model->maxs[2] );
		bt->numSurfs += n;
	}
	if ( !bt->numSurfs ) {
		bt->failed = qtrue;
		return NULL;
	}
	for ( si = 0; si < bt->numSurfs; si++ ) {
		shader_t *sh = PA_BodyShader( team, bt->tmpl[si].meshName );
		if ( sh ) {
			bt->tmpl[si].shader = sh;
		}
	}
	/* per-entity surf clones: shared srcPos/shader, own verts */
	if ( !pa_bodyPoolInit[team] ) {
		int slot;
		pa_bodyPoolInit[team] = qtrue;
		for ( slot = 0; slot < PA_BODY_POOL; slot++ ) {
			for ( si = 0; si < bt->numSurfs; si++ ) {
				paAmbSurf_t *dst = &pa_bodyPool[team][slot][si];
				paAmbSurf_t *src = &bt->tmpl[si];
				*dst = *src;
				dst->surf = PA_AmbNewSurf(
					src->surf->numVerts,
					src->surf->numIndexes );
				memcpy( dst->surf->verts, src->surf->verts,
					sizeof( drawVert_t ) *
					src->surf->numVerts );
				memcpy( dst->surf->indexes,
					src->surf->indexes,
					sizeof( int ) *
					src->surf->numIndexes );
			}
		}
	}
	for ( part = 0; part < 3; part++ ) {
		if ( !pa_bodyUpperMask[team][part] &&
				bt->models[part] ) {
			int found = 0;
			pa_bodyUpperMask[team][part] =
				PA_Gr2_NewPlayerPartitionMask(
					bt->models[part],
					PA_GR2_PARTITION_UPPER_BODY,
					&found );
			pa_bodyLowerMask[team][part] =
				PA_Gr2_NewPlayerPartitionMask(
					bt->models[part],
					PA_GR2_PARTITION_UPPER_BODY,
					NULL );
			if ( pa_bodyLowerMask[team][part] ) {
				PA_Gr2_InvertTrackMask(
					pa_bodyLowerMask[team][part] );
			}
			ri.Printf( PRINT_ALL,
				"PA_BodyAnim: team %i part %i "
				"upper_body partition %i bones\n",
				team, part, found );
		}
	}
	/* warm the common rifle set + death */
	PA_BodyAnim( pa_tpClasses[PA_TP_RIFLE].idle[0] );
	PA_BodyAnim( pa_tpClasses[PA_TP_RIFLE].move[0][0] );
	PA_BodyAnim( pa_tpClasses[PA_TP_RIFLE].fire[0] );
	PA_BodyAnim( PA_BODY_DEATH_ANIM );
	return bt;
}

static void PA_PlayerBodiesFrame( void ) {
	int i, drawn = 0, drawnTeam[2] = { 0, 0 };
	static int lastDrawn = -1;
	static float mats[1024 * 12];
	int now;
	if ( !r_pa_playerbodies ) {
		r_pa_playerbodies = ri.Cvar_Get( "r_pa_playerbodies",
			"1", 0 );
		r_pa_bodyanim = ri.Cvar_Get( "r_pa_bodyanim", "1", 0 );
		r_pa_bodyanim_force = ri.Cvar_Get(
			"r_pa_bodyanim_force", "-1", 0 );
		r_pa_bodyblend = ri.Cvar_Get( "r_pa_bodyblend",
			"1", 0 );
		r_pa_rootmotion = ri.Cvar_Get( "r_pa_rootmotion",
			"1", 0 );
		r_pa_animevents = ri.Cvar_Get( "r_pa_animevents",
			"0", 0 );
		r_pa_tpweapon = ri.Cvar_Get( "r_pa_tpweapon",
			"1", 0 );
	}
	if ( !r_pa_playerbodies->integer || !R_PA_WorldActive() ) {
		return;
	}
	if ( PA_ShellEnsureEnts() && pa_shellCamPresent ) {
		return; /* shell menu: no player bodies */
	}
	now = ri.Milliseconds();
	for ( i = 0; i < tr.refdef.num_entities; i++ ) {
		refEntity_t *e = &tr.refdef.entities[i].e;
		paBodyTeam_t *bt;
		paBodyEntState_t *es;
		vec3_t fwd, left, up = { 0, 0, 1 }, origin;
		vec3_t gunOrigin, gunAxis[3];
		float yaw;
		paBodyLayerSpec_t specs[8];
		int numSpecs = 0;
		int team, dead, firing, si, v, ch, state, force;
		int widx, tpSlot;
		int reloading = 0, onMg = 0;
		qboolean reloadEmpty = qfalse;
		float paPitch = 0.0f;
		qboolean haveGun = qfalse;
		qboolean animated;
		const paGr2Model_t *matsModel = NULL;
		int headBone = -1;
		if ( e->reType != RT_PORTALSURFACE ||
		     e->shaderRGBA[0] != 'P' || e->shaderRGBA[1] != 'B' ) {
			continue;
		}
		team = e->shaderRGBA[2] ? 1 : 0;
		dead = ( e->shaderRGBA[3] & 1 ) ? 1 : 0;
		firing = ( e->shaderRGBA[3] & 2 ) ? 1 : 0;
		{
			int stance = ( e->shaderRGBA[3] >> 3 ) & 3;
			reloading = ( e->shaderRGBA[3] & 4 ) ? 1 : 0;
			int bashing = ( e->skinNum & PA_SKIN_BASH ) ? 1 : 0;
			onMg = ( e->skinNum & PA_SKIN_MG ) ? 1 : 0;
			int aimCharge = ( e->shaderRGBA[3] & 32 ) ? 1 : 0;
			int reloadCount = ( e->skinNum & PA_SKIN_COUNT_MASK )
				>> PA_SKIN_COUNT_SHIFT;
			reloadEmpty =
				( e->skinNum & PA_SKIN_RELOAD_EMPTY )
				? qtrue : qfalse;
			const paTpClass_t *tc;
			const paGr2Anim_t *locoAnim = NULL;
			const paGr2Anim_t *upperAnim = NULL;
			char locoName[64] = "", upperName[64] = "";
			float locoTime = 0.0f, upperTime = 0.0f;
			qboolean locoLoop = qtrue, upperLoop = qtrue;
			qboolean upperActive = qfalse, moving = qfalse;
			float phase = ( e->entityNumber & 15 ) * 0.37f;
			qboolean blend = ( r_pa_bodyblend &&
				r_pa_bodyblend->integer ) ? qtrue : qfalse;
			int dir = 0, st3;
			if ( drawnTeam[team] >= PA_BODY_POOL ) {
				continue;
			}
			bt = PA_BodyLoad( team );
			if ( !bt ) {
				continue;
			}
			widx = ( e->skinNum & PA_SKIN_WEAPON_MASK ) - 1;
			if ( widx < 0 || widx >= PA_NUM_WEAPONS ) {
				widx = PA_DEFAULT_WEAPON;
			}
			tc = &pa_tpClasses[pa_weapons[widx].tpClass];
			/* aim pitch: spine/gun follow view pitch
			   (approximation of retail aim controllers) */
			{
				float s = e->axis[0][2];
				if ( s < -1.0f ) s = -1.0f;
				if ( s > 1.0f ) s = 1.0f;
				paPitch = asinf( s );
				if ( paPitch < -0.9f ) paPitch = -0.9f;
				if ( paPitch > 0.9f ) paPitch = 0.9f;
				paPitch *= 0.7f;
				if ( dead || stance == PA_STANCE_PRONE ) {
					paPitch = 0.0f;
				}
			}
			/* per-entity anim state; reset on first sight,
			   respawn, teleport or a long unseen gap (map
			   change reuses entity numbers) */
			es = &pa_bodyEnt[e->entityNumber & 1023];
			{
				vec3_t delta;
				float dist;
				VectorSubtract( e->origin, es->lastOrigin,
					delta );
				dist = VectorLength( delta );
				if ( !es->seen || now - es->lastMs > 2000
				     || dist > 400.0f
				     || ( es->wasDead && !dead ) ) {
					memset( es, 0, sizeof( *es ) );
					es->seen = qtrue;
					es->state = PA_ANIM_IDLE;
					es->locoBlendStartMs = now - 1000;
					es->blendStartMs = now - 1000;
					es->fireEndMs = now - 1000;
					es->upperEndMs = now - 1000;
					es->runPhase = phase;
					es->prevEventTime = -1.0f;
					es->weapon = widx;
					es->stance = stance;
					VectorCopy( e->origin,
						es->lastOrigin );
					es->lastMs = now;
				}
			}
			es->frameDt = ( now > es->lastMs &&
				now - es->lastMs < 1000 ) ?
				( now - es->lastMs ) * 0.001f : 0.0f;
			if ( es->frameDt > 0.0f ) {
				vec3_t delta;
				float dt = es->frameDt, inst, k;
				VectorSubtract( e->origin, es->lastOrigin,
					delta );
				es->velZ = delta[2] / dt;
				delta[2] = 0;
				inst = VectorLength( delta ) / dt;
				if ( inst > 600.0f ) {
					inst = 0.0f; /* teleport */
					VectorClear( es->vel );
				} else {
					k = dt * 8.0f > 1.0f ? 1.0f
						: dt * 8.0f;
					es->vel[0] += ( delta[0] / dt
						- es->vel[0] ) * k;
					es->vel[1] += ( delta[1] / dt
						- es->vel[1] ) * k;
					es->vel[2] = 0;
				}
				es->speed += ( inst - es->speed ) *
					( dt * 8.0f > 1.0f ? 1.0f
						: dt * 8.0f );
			}
			VectorCopy( e->origin, es->lastOrigin );
			es->lastMs = now;
			/* edges */
			if ( dead && !es->wasDead ) {
				es->deadSinceMs = now;
				es->prevStateAnim = es->locoAnim;
				es->prevAnimTime = es->lastLocoTime;
				es->blendStartMs = now;
			}
			es->wasDead = dead ? qtrue : qfalse;
			if ( firing && !es->wasFiring ) {
				es->fireSinceMs = now;
			}
			if ( !firing && es->wasFiring ) {
				es->fireEndMs = now;
			}
			es->wasFiring = firing ? qtrue : qfalse;
			if ( reloading && !es->wasReloading ) {
				es->reloadSinceMs = now;
				es->reloadWeapon = widx;
				es->reloadNeed = reloadCount;
				es->reloadEmpty = reloadEmpty;
			}
			es->wasReloading = reloading ? qtrue : qfalse;
			if ( aimCharge && !es->wasAimCharge ) {
				es->aimSinceMs = now;
			}
			es->wasAimCharge = aimCharge ? qtrue : qfalse;
			if ( bashing && !es->wasBashing ) {
				es->bashSinceMs = now;
			}
			es->wasBashing = bashing ? qtrue : qfalse;
			if ( stance == PA_STANCE_AIR
			     && es->stance != PA_STANCE_AIR ) {
				es->airSinceMs = now;
			}
			es->stance = stance;
			es->weapon = widx;
			/* direction-aware loco from smoothed velocity
			   in the facing frame */
			{
				float yaw0 = atan2f( e->axis[0][1],
					e->axis[0][0] );
				float fc = es->vel[0] * cosf( yaw0 )
					+ es->vel[1] * sinf( yaw0 );
				float lc = -es->vel[0] * sinf( yaw0 )
					+ es->vel[1] * cosf( yaw0 );
				if ( es->speed > 40.0f ) {
					if ( fabsf( fc ) >= fabsf( lc ) ) {
						dir = fc >= 0 ? 0 : 1;
					} else {
						dir = lc >= 0 ? 2 : 3;
					}
				}
			}
			st3 = stance > 2 ? 0 : stance;
			force = r_pa_bodyanim_force->integer;
			/* ---- locomotion base ---- */
			if ( dead ) {
				int variant = reloadCount;
				if ( variant < 0 || variant > 14 ) {
					variant = 0;
				}
				Com_sprintf( locoName, sizeof( locoName ),
				             "death%i", variant );
				locoAnim = PA_BodyAnim(
					pa_deathAnims[variant] );
				if ( !locoAnim ) {
					locoAnim = PA_BodyAnim(
						PA_BODY_DEATH_ANIM );
				}
				locoTime = ( now - es->deadSinceMs )
					* 0.001f;
				locoLoop = qfalse;
			} else if ( stance == PA_STANCE_AIR ) {
				const char *jn = ( es->velZ > 60.0f
					&& now - es->airSinceMs < 350
					&& tc->jumpTake )
					? tc->jumpTake : tc->jumpFall;
				Q_strncpyz( locoName, jn,
					sizeof( locoName ) );
				locoAnim = PA_BodyAnim( jn );
				locoTime = ( now - es->airSinceMs )
					* 0.001f;
				locoLoop = qfalse;
				moving = qtrue;
			} else {
				float on = stance == PA_STANCE_PRONE
					? 18.0f : stance == PA_STANCE_CROUCH
					? 40.0f : 50.0f;
				float off = stance == PA_STANCE_PRONE
					? 9.0f : stance == PA_STANCE_CROUCH
					? 22.0f : 30.0f;
				if ( es->speed > on ) {
					moving = qtrue;
				} else if ( es->speed < off ) {
					moving = qfalse;
				} else {
					moving = es->locoMoving;
				}
				es->locoMoving = moving;
				if ( moving ) {
					const char *mn = tc->move[st3][dir];
					Q_strncpyz( locoName, mn,
						sizeof( locoName ) );
					locoAnim = PA_BodyAnim( mn );
					if ( !locoAnim ) {
						locoAnim = PA_BodyAnim(
							tc->move[st3][0] );
					}
					/* root-motion clock: feet
					   match ground travel */
					if ( r_pa_rootmotion
					     && r_pa_rootmotion->integer
					     && locoAnim ) {
						float rs = PA_Gr2_AnimRootSpeed(
							locoAnim );
						if ( rs > 1.0f ) {
							float ratio = es->speed
								/ rs;
							if ( ratio < 0.4f )
								ratio = 0.4f;
							if ( ratio > 1.8f )
								ratio = 1.8f;
							es->runPhase +=
								es->frameDt
								* ratio;
						} else {
							es->runPhase +=
								es->frameDt;
						}
						locoTime = es->runPhase;
					} else {
						locoTime = now * 0.001f
							+ phase;
					}
				} else {
					Q_strncpyz( locoName, tc->idle[st3],
						sizeof( locoName ) );
					locoAnim = PA_BodyAnim( tc->idle[st3] );
					locoTime = now * 0.001f + phase;
				}
			}
			if ( !locoAnim ) { /* class fallback: rifle idle */
				locoAnim = PA_BodyAnim(
					pa_tpClasses[PA_TP_RIFLE].idle[st3] );
			}
			/* ---- upper-body overlay ---- */
			if ( !dead && reloading ) {
				const paWeaponEntry_t *we =
					&pa_weapons[es->reloadWeapon];
				float t = ( now - es->reloadSinceMs )
					* 0.001f;
				int phaseIdx = 0;
				float phaseDur = we->reloadDur;
				float phaseT = t;
				if ( we->reloadKind == PA_RELOAD_SEGMENTED ) {
					if ( t < we->reloadDur ) {
						phaseIdx = 0;
						phaseDur = we->reloadDur;
						phaseT = t;
					} else if ( t < we->reloadDur
						+ we->reloadSeg
						  * es->reloadNeed ) {
						phaseIdx = 1;
						phaseDur = we->reloadSeg;
						phaseT = t - we->reloadDur;
						phaseT -= (int)( phaseT
							/ phaseDur )
							* phaseDur;
					} else {
						phaseIdx = 2;
						phaseDur = we->reloadEnd;
						phaseT = t - we->reloadDur
							- we->reloadSeg
							  * es->reloadNeed;
					}
				} else if ( we->reloadKind
				            == PA_RELOAD_REVOLVER ) {
					if ( t < we->reloadDur ) {
						phaseIdx = 0;
						phaseDur = we->reloadDur;
						phaseT = t;
					} else {
						phaseIdx = es->reloadNeed > 3
							? 2 : 1;
						phaseDur = es->reloadNeed > 3
							? we->reloadEnd
							: we->reloadSeg;
						phaseT = t - we->reloadDur;
					}
				} else if ( !es->reloadEmpty
				            && we->reloadDur2 > 0 ) {
					phaseDur = we->reloadDur2;
				}
				if ( PA_TpReloadName( es->reloadWeapon,
						stance, phaseIdx,
						es->reloadEmpty,
						upperName,
						sizeof( upperName ) ) ) {
					upperAnim = PA_BodyAnim( upperName );
				}
				if ( upperAnim && phaseDur > 0.0f ) {
					upperTime = phaseT
						* upperAnim->duration
						/ phaseDur;
				} else {
					upperTime = phaseT;
				}
				upperLoop = qfalse;
				upperActive = upperAnim ? qtrue : qfalse;
			} else if ( !dead && bashing ) {
				/* right-click bash TP upper: generic
				   class melee (anims_*.hag) */
				const char *fn;
				int cls = pa_weapons[widx].tpClass;
				if ( cls == PA_TP_PISTOL ) {
					fn = stance == PA_STANCE_CROUCH
						? "mpcxx_melee" : "mpsxx_melee";
				} else if ( cls == PA_TP_SMG ) {
					fn = stance == PA_STANCE_CROUCH
						? "mmcxx_melee" : "mmsxx_melee";
				} else {
					fn = stance == PA_STANCE_CROUCH
						? "mrcxx_melee" : "mrsxx_melee";
				}
				Q_strncpyz( upperName, fn,
				            sizeof( upperName ) );
				upperAnim = PA_BodyAnim( fn );
				upperTime = ( now - es->bashSinceMs )
					* 0.001f;
				upperLoop = qfalse;
				upperActive = upperAnim ? qtrue : qfalse;
			} else if ( !dead && aimCharge
			            && tc->charge[st3] ) {
				/* grenade pull-pin / satchel charge */
				Q_strncpyz( upperName, tc->charge[st3],
					sizeof( upperName ) );
				upperAnim = PA_BodyAnim( upperName );
				upperTime = ( now - es->aimSinceMs )
					* 0.001f * tc->chargeRate;
				upperLoop = qfalse;
				upperActive = upperAnim ? qtrue : qfalse;
			} else if ( !dead && firing ) {
				const char *fn = tc->fire[st3];
				if ( widx == 18 || widx == 19 ) {
					fn = stance == PA_STANCE_CROUCH
						? "mrcxx_melee"
						: "mrsxx_melee";
				} else if ( widx == 23 ) {
					fn = stance == PA_STANCE_CROUCH
						? "mxcxx_CS_Throw_Underhand"
						: stance == PA_STANCE_PRONE
						? "mxpxx_CS_Toss"
						: "mxsxx_CS_Throw_Underhand";
				} else if ( widx == 17 ) {
					fn = stance == PA_STANCE_CROUCH
						? "mmcai_Aim_Shoot_Shotgun"
						: stance == PA_STANCE_PRONE
						? "mmpai_Aim_Shoot_Shotgun"
						: "mmsai_Aim_Shoot_Shotgun";
				}
				Q_strncpyz( upperName, fn,
					sizeof( upperName ) );
				upperAnim = PA_BodyAnim( fn );
				if ( !upperAnim ) {
					upperAnim = PA_BodyAnim( tc->fire[st3] );
				}
				upperTime = ( now - es->fireSinceMs )
					* 0.001f * tc->fireRate;
				upperLoop = qtrue;
				upperActive = upperAnim ? qtrue : qfalse;
			}
			/* upper fade edges */
			if ( upperActive && ( !es->upperActive
			     || es->upperAnim != upperAnim ) ) {
				es->upperSinceMs = now;
			}
			if ( !upperActive && es->upperActive ) {
				es->upperEndMs = now;
			}
			es->upperActive = upperActive;
			if ( upperActive ) es->upperAnim = upperAnim;
			/* loco cross-blend from the phase actually
			   shown last frame (not wall-clock) */
			if ( locoAnim != es->locoAnim ) {
				es->prevLocoAnim = es->locoAnim;
				es->prevLocoTime = es->lastLocoTime;
				es->locoBlendStartMs = now;
				es->prevEventAnim = NULL;
				if ( Q_stricmp( locoName, es->locoName )
				     || Q_stricmp( upperName,
						es->upperName ) ) {
					ri.Printf( PRINT_ALL,
						"PA_BodyAnim: ent %i team %i loco %s upper %s stance %i speed %.0f dead %i firing %i reloading %i weapon %i\n",
						e->entityNumber, team,
						locoName,
						upperName[0] ? upperName : "-",
						stance, es->speed, dead,
						firing, reloading, widx );
				}
			} else if ( Q_stricmp( upperName, es->upperName )
			            && upperName[0] ) {
				ri.Printf( PRINT_ALL,
					"PA_BodyAnim: ent %i team %i loco %s upper %s stance %i speed %.0f dead %i firing %i reloading %i weapon %i\n",
					e->entityNumber, team, locoName,
					upperName, stance, es->speed, dead,
					firing, reloading, widx );
			}
			Q_strncpyz( es->locoName, locoName,
				sizeof( es->locoName ) );
			Q_strncpyz( es->upperName, upperName,
				sizeof( es->upperName ) );
			es->locoAnim = locoAnim;
			es->lastLocoTime = locoTime;
			es->lastStateTime = locoTime;
			/* autostep events at half-cycle boundaries */
			if ( moving && !dead && locoAnim
			     && locoAnim->duration > 0.0f
			     && es->prevEventAnim == locoAnim
			     && es->prevEventTime >= 0.0f
			     && locoTime > es->prevEventTime
			     && locoTime - es->prevEventTime < 2.0f ) {
				float half = locoAnim->duration * 0.5f;
				int steps = (int)( locoTime / half )
					- (int)( es->prevEventTime / half );
				if ( steps > 0 && steps < 8 ) {
					es->stepCount += steps;
					if ( r_pa_animevents
					     && r_pa_animevents->integer ) {
						ri.Printf( PRINT_ALL,
							"PA_BodyAnimEvent: ent %i autostep %i speed %.0f\n",
							e->entityNumber,
							es->stepCount,
							es->speed );
					}
				}
			}
			es->prevEventAnim = locoAnim;
			es->prevEventTime = locoTime;
			state = dead ? PA_ANIM_DEATH
				: firing ? PA_ANIM_FIRE
				: moving ? PA_ANIM_RUN : PA_ANIM_IDLE;
			es->state = state;
			/* ---- build layer specs ---- */
			animated = qfalse;
			if ( r_pa_bodyanim->integer ) {
				if ( force >= 0 && force <= 7 ) {
					const char *fn2 = NULL;
					float ft = now * 0.001f + phase;
					qboolean floop = qtrue;
					char rname[64];
					switch ( force ) {
					case 0: fn2 = tc->idle[0]; break;
					case 1: fn2 = tc->move[0][0]; break;
					case 2: fn2 = tc->fire[0]; break;
					case 3: fn2 = PA_BODY_DEATH_ANIM;
						floop = qfalse; break;
					case 4: fn2 = tc->idle[1]; break;
					case 5: fn2 = tc->idle[2]; break;
					case 6:
						if ( PA_TpReloadName( widx,
								0, 0, qtrue,
								rname,
								sizeof( rname ) ) ) {
							fn2 = rname;
						}
						break;
					default: fn2 = tc->jumpFall;
						floop = qfalse; break;
					}
					if ( fn2 ) {
						specs[numSpecs].anim =
							PA_BodyAnim( fn2 );
						specs[numSpecs].time = ft;
						specs[numSpecs].loop = floop;
						specs[numSpecs].weight = 1.0f;
						specs[numSpecs].maskKind = 0;
						numSpecs++;
					}
				} else if ( dead || !blend ) {
					float bf = 1.0f;
					if ( blend && dead
					     && now - es->blendStartMs < 200
					     && es->prevStateAnim ) {
						bf = ( now - es->blendStartMs )
							/ 200.0f;
						bf = bf * bf
							* ( 3.0f - 2.0f * bf );
						specs[numSpecs].anim =
							es->prevStateAnim;
						specs[numSpecs].time =
							es->prevAnimTime;
						specs[numSpecs].loop = qfalse;
						specs[numSpecs].weight =
							1.0f - bf;
						specs[numSpecs].maskKind = 0;
						numSpecs++;
					}
					specs[numSpecs].anim = locoAnim;
					specs[numSpecs].time = locoTime;
					specs[numSpecs].loop = locoLoop;
					specs[numSpecs].weight = bf;
					specs[numSpecs].maskKind = 0;
					numSpecs++;
					if ( !dead && upperActive ) {
						specs[numSpecs].anim =
							upperAnim;
						specs[numSpecs].time =
							upperTime;
						specs[numSpecs].loop =
							upperLoop;
						specs[numSpecs].weight = 1.0f;
						specs[numSpecs].maskKind = 1;
						numSpecs++;
					}
				} else {
					/* loco base (+ frozen cross-fade)
					   with upper partition overlay */
					float lf = 1.0f, ff = 0.0f;
					int baseSpecs, bi;
					if ( now - es->locoBlendStartMs < 200 ) {
						lf = ( now
							- es->locoBlendStartMs )
							/ 200.0f;
						lf = lf * lf
							* ( 3.0f - 2.0f * lf );
					}
					if ( upperActive ) {
						ff = ( now - es->upperSinceMs )
							/ 150.0f;
						if ( ff > 1.0f ) ff = 1.0f;
					} else if ( now - es->upperEndMs < 150
					            && es->upperAnim ) {
						ff = 1.0f - ( now
							- es->upperEndMs )
							/ 150.0f;
						upperAnim = es->upperAnim;
						upperTime = es->lastUpperTime;
						upperLoop = qfalse;
					}
					if ( ff < 0.0f ) ff = 0.0f;
					if ( lf < 1.0f && es->prevLocoAnim
					     && es->prevLocoAnim != locoAnim ) {
						specs[numSpecs].anim =
							es->prevLocoAnim;
						specs[numSpecs].time =
							es->prevLocoTime;
						specs[numSpecs].loop = qfalse;
						specs[numSpecs].weight =
							1.0f - lf;
						specs[numSpecs].maskKind =
							ff > 0.0f ? 2 : 0;
						numSpecs++;
					}
					specs[numSpecs].anim = locoAnim;
					specs[numSpecs].time = locoTime;
					specs[numSpecs].loop = locoLoop;
					specs[numSpecs].weight = lf;
					specs[numSpecs].maskKind =
						ff > 0.0f ? 2 : 0;
					numSpecs++;
					baseSpecs = numSpecs;
					if ( ff > 0.0f && upperAnim ) {
						if ( ff < 1.0f ) {
							for ( bi = 0;
							      bi < baseSpecs
							      && numSpecs < 7;
							      bi++ ) {
								specs[numSpecs]
									= specs[bi];
								specs[numSpecs]
									.weight *=
									1.0f - ff;
								specs[numSpecs]
									.maskKind = 1;
								numSpecs++;
							}
						}
						specs[numSpecs].anim =
							upperAnim;
						specs[numSpecs].time =
							upperTime;
						specs[numSpecs].loop =
							upperLoop;
						specs[numSpecs].weight = ff;
						specs[numSpecs].maskKind = 1;
						numSpecs++;
					}
					if ( upperActive ) {
						es->lastUpperTime = upperTime;
					}
				}
				{
					int si2;
					for ( si2 = 0; si2 < numSpecs; si2++ ) {
						if ( specs[si2].anim
						     && !specs[si2].anim->failed
						     && specs[si2].weight
						        > 0.0f ) {
							animated = qtrue;
						}
					}
				}
			}
		}
		/* yaw only: body stays upright while aiming */
		yaw = atan2f( e->axis[0][1], e->axis[0][0] );
		VectorSet( fwd, cosf( yaw ), sinf( yaw ), 0 );
		VectorSet( left, -sinf( yaw ), cosf( yaw ), 0 );
		VectorCopy( e->origin, origin );
		if ( dead && !animated ) {
			origin[2] += 8.0f; /* lying thickness, fallback */
		}
		/* JO_gun posed transform (model game space): the skin
		   matrix maps bind game-space to posed game-space, so
		   posed origin = K * bind worldPos and posed axes =
		   Krot * bind worldAxis.  Axes normalized: the body
		   skeleton root scaleShear (1.08) rides in worldAxis
		   length, and the weapon itself is scale 1.0.  Bind
		   pose (bodyanim off) uses the bind transform as-is. */
		tpSlot = drawn;
		if ( r_pa_tpweapon->integer && bt->models[0] &&
		     bt->models[0]->numBones <= 1024 ) {
			const paGr2Model_t *bm = bt->models[0];
			if ( pa_bodyGunBone[team] == -2 ) {
				int bi;
				pa_bodyGunBone[team] = -1;
				for ( bi = 0; bi < bm->numBones; bi++ ) {
					if ( !Q_stricmp(
						bm->bones[bi].name,
						"JO_gun" ) ) {
						pa_bodyGunBone[team] = bi;
						break;
					}
				}
				ri.Printf( PRINT_ALL,
					"PA_TpWeapon: team %i JO_gun bone %i of %i\n",
					team, pa_bodyGunBone[team],
					bm->numBones );
			}
			if ( pa_bodyGunBone[team] >= 0 ) {
				const paGr2Bone_t *gb =
					&bm->bones[pa_bodyGunBone[team]];
				int a, r2;
				if ( animated ) {
					const float *m;
					PA_BodyComputeMats( team, bm,
						specs, numSpecs, mats );
					matsModel = bm;
					m = &mats[pa_bodyGunBone[team]
						* 12];
					for ( r2 = 0; r2 < 3; r2++ ) {
						gunOrigin[r2] =
							m[r2*4+0] *
							  gb->worldPos[0] +
							m[r2*4+1] *
							  gb->worldPos[1] +
							m[r2*4+2] *
							  gb->worldPos[2] +
							m[r2*4+3];
					}
					for ( a = 0; a < 3; a++ ) {
						for ( r2 = 0; r2 < 3;
						      r2++ ) {
							gunAxis[a][r2] =
							m[r2*4+0] *
							  gb->worldAxis[a][0] +
							m[r2*4+1] *
							  gb->worldAxis[a][1] +
							m[r2*4+2] *
							  gb->worldAxis[a][2];
						}
						VectorNormalize(
							gunAxis[a] );
					}
				} else {
					VectorCopy( gb->worldPos,
						gunOrigin );
					for ( a = 0; a < 3; a++ ) {
						VectorCopy(
							gb->worldAxis[a],
							gunAxis[a] );
						VectorNormalize(
							gunAxis[a] );
					}
				}
				haveGun = qtrue;
			}
		}
		for ( si = 0; si < bt->numSurfs; si++ ) {
			paAmbSurf_t *as = &pa_bodyPool[team][drawnTeam[team]][si];
			if ( animated && as->skinModel &&
					as->skinModel != matsModel &&
					as->skinModel->numBones <= 1024 ) {
				PA_BodyComputeMats( team,
					as->skinModel, specs, numSpecs,
					mats );
				matsModel = as->skinModel;
				headBone = -1;
				{
					int bi;
					for ( bi = 0; bi <
							matsModel->numBones;
							bi++ ) {
						if ( !Q_stricmp(
								matsModel->bones[bi].name,
								"JO_head" ) ) {
							headBone = bi;
							break;
						}
					}
				}
			}
			for ( v = 0; v < as->surf->numVerts; v++ ) {
				const float *sp = &as->srcPos[v * 3];
				const float *sn = &as->srcNrm[v * 3];
				float posedPos[3], posedNrm[3];
				drawVert_t *dv = &as->surf->verts[v];
				float tint[3];
				if ( animated && matsModel &&
						as->skinModel == matsModel ) {
					if ( as->skinMesh &&
							!as->skinMesh->boneIndices &&
							headBone >= 0 ) {
						/* rigid part (axis helmet):
						   no vertex weights, follow
						   JO_head like retail prop
						   attachment */
						const float *m =
							&mats[headBone * 12];
						int r2;
						for ( r2 = 0; r2 < 3; r2++ ) {
							posedPos[r2] =
								m[r2*4+0] * sp[0] +
								m[r2*4+1] * sp[1] +
								m[r2*4+2] * sp[2] +
								m[r2*4+3];
							posedNrm[r2] =
								m[r2*4+0] * sn[0] +
								m[r2*4+1] * sn[1] +
								m[r2*4+2] * sn[2];
						}
					} else {
						PA_Gr2_SkinVertex(
							as->skinMesh,
							as->skinVert[v], mats,
							sp, sn, posedPos,
							posedNrm );
					}
					sp = posedPos;
					sn = posedNrm;
				}
				if ( paPitch != 0.0f && !dead ) {
					/* spine pitch: rotate upper body about
					   the left axis through z=45, weight
					   ramping in by height */
					float wgt = ( sp[2] - 40.0f ) / 30.0f;
					float a2, ca, sa, px, pz, nx, nz;
					if ( wgt < 0.0f ) wgt = 0.0f;
					if ( wgt > 1.0f ) wgt = 1.0f;
					a2 = paPitch * wgt;
					ca = cosf( a2 ); sa = sinf( a2 );
					px = sp[0] * ca - ( sp[2] - 45.0f ) * sa;
					pz = 45.0f + sp[0] * sa
						+ ( sp[2] - 45.0f ) * ca;
					nx = sn[0] * ca - sn[2] * sa;
					nz = sn[0] * sa + sn[2] * ca;
					posedPos[0] = px; posedPos[1] = sp[1];
					posedPos[2] = pz;
					posedNrm[0] = nx; posedNrm[1] = sn[1];
					posedNrm[2] = nz;
					sp = posedPos;
					sn = posedNrm;
				}
				if ( dead && !animated ) {
					/* pitch back about left axis:
					   fwd->up, up->-fwd */
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] = origin[ch]
							- fwd[ch] * sp[2]
							+ left[ch] * sp[1]
							+ up[ch] * sp[0];
						dv->normal[ch] =
							- fwd[ch] * sn[2]
							+ left[ch] * sn[1]
							+ up[ch] * sn[0];
					}
				} else {
					for ( ch = 0; ch < 3; ch++ ) {
						dv->xyz[ch] = origin[ch]
							+ fwd[ch] * sp[0]
							+ left[ch] * sp[1]
							+ up[ch] * sp[2];
						dv->normal[ch] =
							fwd[ch] * sn[0]
							+ left[ch] * sn[1]
							+ up[ch] * sn[2];
					}
				}
				VectorNormalize( dv->normal );
				/* team tint: Allied green, Axis warm */
				tint[0] = team ? 1.0f : 0.88f;
				tint[1] = team ? 0.82f : 1.0f;
				tint[2] = team ? 0.72f : 0.88f;
				{
					float lit[3];
					PA_ObjectLight( dv->normal, 1.0f, 1.0f,
						lit );
					for ( ch = 0; ch < 3; ch++ ) {
						dv->color[ch] = PA_Graded(
							lit[ch] * tint[ch], ch );
					}
				}
				dv->color[3] = 255;
			}
			VectorCopy( origin, as->surf->localOrigin );
			R_AddDrawSurf( (surfaceType_t *)as->surf,
				as->shader, 0 );
		}
		/* third-person weapon at JO_gun (see pool comment) */
		if ( haveGun && !onMg && tpSlot < PA_TP_POOL ) {
			paVmCache_t *vm = PA_VmLoad( widx );
			if ( vm ) {
				static qboolean tpLogged[PA_NUM_WEAPONS];
				int wsi, wv;
				if ( !pa_tpPoolInit ) {
					int s3;
					pa_tpPoolInit = qtrue;
					for ( s3 = 0; s3 < PA_TP_POOL;
					      s3++ ) {
						pa_tpPoolWeapon[s3] = -1;
					}
				}
				if ( !tpLogged[widx] ) {
					tpLogged[widx] = qtrue;
					ri.Printf( PRINT_ALL,
						"PA_TpWeapon: ent %i team %i state %s weapon [%i] %s surfs %i JO_gun model (%.1f %.1f %.1f) barrel (%.2f %.2f %.2f)\n",
						e->entityNumber, team,
						es->locoName,
						widx,
						pa_weapons[widx].hag,
						vm->numSurfs,
						gunOrigin[0], gunOrigin[1],
						gunOrigin[2],
						gunAxis[2][0], gunAxis[2][1],
						gunAxis[2][2] );
				}
				/* weapon-mesh reload pose + magazine
				   hidejoint, same authored windows
				   as FP */
				{
					static float tpGunMats[1024 * 12];
					const paGr2Anim_t *ga = NULL;
					float gaT = 0.0f;
					float rAge = ( now
						- es->reloadSinceMs )
						* 0.001f;
					pa_tpGunMats = NULL;
					pa_tpHideMag = qfalse;
					if ( reloading && !dead ) {
						ga = PA_GunReloadAnimAt(
							vm, widx, rAge,
							es->reloadNeed,
							reloadEmpty, &gaT );
						pa_tpHideMag =
							PA_MagHiddenAt(
							widx, rAge,
							es->reloadNeed );
					}
					if ( ga && vm->gunModel
					     && vm->gunModel->numBones
					        <= 1024 ) {
						PA_Gr2_ComputeBoneMatrices(
							vm->gunModel, ga,
							gaT, qfalse,
							tpGunMats );
						pa_tpGunMats = tpGunMats;
					}
				}
				for ( wsi = 0; wsi < vm->numSurfs;
				      wsi++ ) {
					paAmbSurf_t *src =
						&vm->surfs[wsi];
					paAmbSurf_t *as =
						&pa_tpPool[tpSlot][wsi];
					if ( pa_tpPoolWeapon[tpSlot]
					     != widx || !as->surf ) {
						/* clone template surf;
						   old surf hunk-leaks on
						   weapon change (rare) */
						*as = *src;
						as->surf = PA_AmbNewSurf(
							src->surf->numVerts,
							src->surf->numIndexes );
						memcpy( as->surf->verts,
							src->surf->verts,
							sizeof( drawVert_t ) *
							src->surf->numVerts );
						memcpy( as->surf->indexes,
							src->surf->indexes,
							sizeof( int ) *
							src->surf->numIndexes );
					}
					for ( wv = 0;
					      wv < as->surf->numVerts;
					      wv++ ) {
						float posedPos[3], posedNrm[3];
						const float *sp =
							&as->srcPos[wv * 3];
						const float *sn =
							&as->srcNrm[wv * 3];
						if ( pa_tpGunMats
						     && as->skinMesh ) {
							PA_Gr2_SkinVertex(
								as->skinMesh,
								as->skinVert[wv],
								pa_tpGunMats,
								sp, sn,
								posedPos,
								posedNrm );
							sp = posedPos;
							sn = posedNrm;
						}
						drawVert_t *dv =
							&as->surf->verts[wv];
						float pp[3], pn[3];
						int a, r2;
						/* weapon game coords:
						   x fwd = JO_gun native
						   Z, y left = native X,
						   z up = native Y --
						   same cyclic placement
						   as the viewmodel */
						for ( r2 = 0; r2 < 3;
						      r2++ ) {
							pp[r2] = gunOrigin[r2]
							  + gunAxis[2][r2] * sp[0]
							  + gunAxis[0][r2] * sp[1]
							  + gunAxis[1][r2] * sp[2];
							pn[r2] =
							  gunAxis[2][r2] * sn[0]
							  + gunAxis[0][r2] * sn[1]
							  + gunAxis[1][r2] * sn[2];
						}
						(void)a;
						if ( paPitch != 0.0f && !dead ) {
							float ca = cosf( paPitch );
							float sa = sinf( paPitch );
							float px = pp[0] * ca
								- ( pp[2] - 45.0f ) * sa;
							float pz = 45.0f + pp[0] * sa
								+ ( pp[2] - 45.0f ) * ca;
							float nx = pn[0] * ca - pn[2] * sa;
							float nz = pn[0] * sa + pn[2] * ca;
							pp[0] = px; pp[2] = pz;
							pn[0] = nx; pn[2] = nz;
						}
						if ( dead && !animated ) {
							for ( ch = 0;
							      ch < 3;
							      ch++ ) {
								dv->xyz[ch] =
								  origin[ch]
								  - fwd[ch] * pp[2]
								  + left[ch] * pp[1]
								  + up[ch] * pp[0];
								dv->normal[ch] =
								  - fwd[ch] * pn[2]
								  + left[ch] * pn[1]
								  + up[ch] * pn[0];
							}
						} else {
							for ( ch = 0;
							      ch < 3;
							      ch++ ) {
								dv->xyz[ch] =
								  origin[ch]
								  + fwd[ch] * pp[0]
								  + left[ch] * pp[1]
								  + up[ch] * pp[2];
								dv->normal[ch] =
								  fwd[ch] * pn[0]
								  + left[ch] * pn[1]
								  + up[ch] * pn[2];
							}
						}
						VectorNormalize(
							dv->normal );
						{
							float lit[3];
							PA_ObjectLight(
								dv->normal,
								1.0f, 1.0f, lit );
							for ( ch = 0; ch < 3;
							      ch++ ) {
								dv->color[ch] =
								  PA_Graded(
								    lit[ch],
								    ch );
							}
						}
						dv->color[3] = 255;
					}
					if ( pa_tpHideMag && as->hideVert ) {
						int t2;
						for ( t2 = 0; t2 + 2
						      < as->surf->numIndexes;
						      t2 += 3 ) {
							int i0 = as->surf
								->indexes[t2];
							int i1 = as->surf
								->indexes[t2+1];
							int i2 = as->surf
								->indexes[t2+2];
							if ( as->hideVert[i0]
							     || as->hideVert[i1]
							     || as->hideVert[i2] ) {
								VectorCopy(
									as->surf->verts[i0].xyz,
									as->surf->verts[i1].xyz );
								VectorCopy(
									as->surf->verts[i0].xyz,
									as->surf->verts[i2].xyz );
							}
						}
					}
					VectorCopy( origin,
						as->surf->localOrigin );
					R_AddDrawSurf(
						(surfaceType_t *)as->surf,
						as->shader, 0 );
				}
				pa_tpPoolWeapon[tpSlot] = widx;
			}
		}

		/* TP muzzle flash + smoke (bug 24): retail
		   tagspawn/tagdlight per gun; was FP-only.
		   Firing bit is continuous, so re-flash at
		   ~90ms cadence while it holds. */
		if ( !dead && firing && haveGun && !onMg && widx < 18 ) {
			paVmCache_t *vm = PA_VmLoad( widx );
			if ( vm && now - es->lastFlashMs >= 90 ) {
				static srfTriangles_t *tpFlash[16];
				static shader_t *tpFlashShader;
				vec3_t tip, vel;
				int slot = tpSlot & 15, q, ch;
				es->lastFlashMs = now;
				for ( ch = 0; ch < 3; ch++ ) {
					tip[ch] = gunOrigin[ch]
						+ gunAxis[2][ch]
							* vm->muzzle[0]
						+ gunAxis[0][ch]
							* vm->muzzle[1]
						+ gunAxis[1][ch]
							* vm->muzzle[2];
					vel[ch] = gunAxis[2][ch] * 35.0f;
				}
				vel[2] += 18.0f;
				{
					int ns, nSmoke = vm->smokeCount > 0
						? vm->smokeCount : 1;
					if ( nSmoke > 3 ) nSmoke = 3;
					for ( ns = 0; ns < nSmoke; ns++ ) {
						PA_SpawnMuzzleSmoke( tip,
							vel, vm->smokeLife,
							vm->smokeAlpha, 2.0f,
							vm->smokeColor );
					}
				}
				if ( !tpFlash[slot] ) {
					image_t *img = PA_FindTex(
						"textures/vfx/weapons/"
						"muzzle_hotpoint.dds" );
					tpFlash[slot] = PA_AmbNewSurf( 4, 6 );
					tpFlash[slot]->indexes[0] = 0;
					tpFlash[slot]->indexes[1] = 1;
					tpFlash[slot]->indexes[2] = 2;
					tpFlash[slot]->indexes[3] = 0;
					tpFlash[slot]->indexes[4] = 2;
					tpFlash[slot]->indexes[5] = 3;
					if ( !tpFlashShader ) {
						tpFlashShader = img
							? R_PA_CreateMaterialShader(
								"<pa_tpflash>",
								img, NULL, NULL,
								qtrue, qfalse,
								qtrue, 3, 0.0f,
								0.0f, 0.0f, 0.0f,
								qfalse )
							: pa_flatShader;
					}
				}
				{
					float size = 1.5f
						+ vm->flashRadius * 0.008f
						+ ( vm->flashCount > 0
							? sqrtf( (float)
								vm->flashCount )
								* 0.45f
							: 0.6f );
					for ( q = 0; q < 4; q++ ) {
						drawVert_t *dv =
							&tpFlash[slot]->verts[q];
						float sx = ( q & 1 )
							? 1.0f : -1.0f;
						float sy = ( q & 2 )
							? 1.0f : -1.0f;
						for ( ch = 0; ch < 3; ch++ ) {
							dv->xyz[ch] = tip[ch]
								+ tr.refdef.viewaxis[1][ch]
									* sx * size
								+ tr.refdef.viewaxis[2][ch]
									* sy * size;
							dv->normal[ch] =
								tr.refdef.viewaxis[0][ch];
							dv->color[ch] = (byte)(
								vm->flashColor[ch]
								* 392.0f > 255.0f
								? 255.0f
								: vm->flashColor[ch]
									* 392.0f );
						}
						dv->st[0] = ( q & 1 )
							? 1.0f : 0.0f;
						dv->st[1] = ( q & 2 )
							? 1.0f : 0.0f;
						dv->color[3] = 230;
					}
					VectorCopy( tip,
						tpFlash[slot]->localOrigin );
					R_AddDrawSurf(
						(surfaceType_t *)tpFlash[slot],
						tpFlashShader, 0 );
				}
			}
		}
		/* TP reload clips at JO_prop/JO_gun/bullet joints
		   (attachmodel windows, PA_ClipDrawList) */
		if ( !dead && reloading && haveGun && !onMg
		     && tpSlot < PA_TP_POOL ) {
			paVmCache_t *vm = PA_VmLoad( widx );
			paClipDraw_t draws[4];
			int numDraws = vm ? PA_ClipDrawList( widx,
				( now - es->reloadSinceMs ) * 0.001f,
				es->reloadNeed, reloadEmpty, draws ) : 0;
			int di;
			for ( di = 0; di < numDraws; di++ ) {
				int numClip = 0;
				paAmbSurf_t *clipSurfs = PA_ClipSurfsFor(
					vm, draws[di].slot, &numClip );
				vec3_t clipOrigin, clipAxis[3];
				qboolean clipOk = qfalse;
				int wsi;
				if ( !numClip ) continue;
				if ( draws[di].joint
				     != PA_CLIP_JOINT_PROP ) {
					const float *off = NULL;
					VectorCopy( gunOrigin, clipOrigin );
					memcpy( clipAxis, gunAxis,
					        sizeof( clipAxis ) );
					if ( draws[di].joint
					     == PA_CLIP_JOINT_BULLETSPAWN ) {
						off = vm->bulletSpawn;
					} else if ( draws[di].joint
					     == PA_CLIP_JOINT_BULLETL ) {
						off = vm->bulletL;
					} else if ( draws[di].joint
					     == PA_CLIP_JOINT_BULLETR ) {
						off = vm->bulletR;
					}
					if ( off ) {
						int r2;
						for ( r2 = 0; r2 < 3; r2++ ) {
							clipOrigin[r2] +=
								gunAxis[2][r2] * off[0]
								+ gunAxis[0][r2] * off[1]
								+ gunAxis[1][r2] * off[2];
						}
					}
					clipOk = qtrue;
				} else if ( animated && bt->models[0]
				            && bt->models[0]->numBones
				               <= 1024 ) {
					const paGr2Model_t *bm =
						bt->models[0];
					int bi, propBone = -1;
					for ( bi = 0; bi < bm->numBones;
					      bi++ ) {
						if ( !Q_stricmp(
							bm->bones[bi].name,
							"JO_prop" ) ) {
							propBone = bi;
							break;
						}
					}
					if ( propBone >= 0 ) {
						const paGr2Bone_t *pb =
							&bm->bones[propBone];
						const float *m;
						int a, r2;
						PA_BodyComputeMats( team, bm,
							specs, numSpecs, mats );
						m = &mats[propBone * 12];
						for ( r2 = 0; r2 < 3; r2++ ) {
							clipOrigin[r2] =
								m[r2*4+0]
								* pb->worldPos[0]
								+ m[r2*4+1]
								* pb->worldPos[1]
								+ m[r2*4+2]
								* pb->worldPos[2]
								+ m[r2*4+3];
						}
						for ( a = 0; a < 3; a++ ) {
							for ( r2 = 0; r2 < 3;
							      r2++ ) {
								clipAxis[a][r2] =
									m[r2*4+0]
									* pb->worldAxis[a][0]
									+ m[r2*4+1]
									* pb->worldAxis[a][1]
									+ m[r2*4+2]
									* pb->worldAxis[a][2];
							}
							VectorNormalize(
								clipAxis[a] );
						}
						clipOk = qtrue;
					}
				}
				if ( !clipOk ) continue;
				if ( numClip > 8 ) numClip = 8;
				for ( wsi = 0; wsi < numClip; wsi++ ) {
					paAmbSurf_t *src =
						&clipSurfs[wsi];
					paAmbSurf_t *as =
						&pa_clipPool[tpSlot][di][wsi];
					int wv;
					if ( pa_clipPoolWeapon[tpSlot][di]
					     != ( widx + 1 ) * 4
					        + draws[di].slot
					     || !as->surf
					     || as->surf->numVerts
					        != src->surf->numVerts ) {
						*as = *src;
						as->surf = PA_AmbNewSurf(
							src->surf->numVerts,
							src->surf->numIndexes );
						memcpy( as->surf->indexes,
							src->surf->indexes,
							sizeof( int )
							* src->surf->numIndexes );
					}
					for ( wv = 0;
					      wv < as->surf->numVerts;
					      wv++ ) {
						const float *sp =
							&as->srcPos[wv * 3];
						const float *sn =
							&as->srcNrm[wv * 3];
						drawVert_t *dv =
							&as->surf->verts[wv];
						float pp[3], pn[3];
						int r2;
						for ( r2 = 0; r2 < 3; r2++ ) {
							pp[r2] =
								clipOrigin[r2]
								+ clipAxis[2][r2]
								  * sp[0]
								+ clipAxis[0][r2]
								  * sp[1]
								+ clipAxis[1][r2]
								  * sp[2];
							pn[r2] =
								clipAxis[2][r2]
								* sn[0]
								+ clipAxis[0][r2]
								* sn[1]
								+ clipAxis[1][r2]
								* sn[2];
						}
						for ( ch = 0; ch < 3; ch++ ) {
							dv->xyz[ch] =
								origin[ch]
								+ fwd[ch] * pp[0]
								+ left[ch] * pp[1]
								+ up[ch] * pp[2];
							dv->normal[ch] =
								fwd[ch] * pn[0]
								+ left[ch] * pn[1]
								+ up[ch] * pn[2];
						}
						VectorNormalize(
							dv->normal );
						{
							float lit[3];
							PA_ObjectLight(
								dv->normal,
								1.0f, 1.0f, lit );
							for ( ch = 0; ch < 3;
							      ch++ ) {
								dv->color[ch] =
									PA_Graded(
									lit[ch], ch );
							}
						}
						dv->color[3] = 255;
					}
					VectorCopy( origin,
						as->surf->localOrigin );
					R_AddDrawSurf(
						(surfaceType_t *)as->surf,
						as->shader, 0 );
				}
				pa_clipPoolWeapon[tpSlot][di] =
					( widx + 1 ) * 4 + draws[di].slot;
			}
		}
		drawnTeam[team]++;
		drawn++;
	}
	if ( drawn != lastDrawn ) {
		lastDrawn = drawn;
		ri.Printf( PRINT_ALL, "PA_Body: drawing %i player bodies\n",
			drawn );
	}
}


/* Mounted map MG: dynamic turret at the clamped aim
   (pa_mg_* bridge from fgame).  The baked .wld instance
   still draws the rest pose underneath -- known double
   draw until bake suppression lands. */
static char pa_mgCachedTurret[MAX_QPATH];
static paAmbSurf_t pa_mgSurfs[PA_VM_MAX_SURFS];
static int pa_mgNumSurfs;
static srfTriangles_t *pa_mgFlashSurf;
static void PA_MgTurretFrame( void ) {
	static cvar_t *mgYaw, *mgPitch, *mgX, *mgY, *mgZ;
	static cvar_t *mgFiring, *mgTurret, *mgKind, *mgShow;
	static const paGr2Model_t *turretModel;
	static float bindMats[1024 * 12];
	static float boundsMin[3], boundsMax[3];
	static int lastSmokeMs;
	vec3_t origin, fwd, left;
	float yaw, pitch, cy, sy, cp, sp, recoil;
	int si, v, ch;
	if ( !mgYaw ) {
		mgYaw = ri.Cvar_Get( "pa_mg_yaw", "0", 0 );
		mgPitch = ri.Cvar_Get( "pa_mg_pitch", "0", 0 );
		mgX = ri.Cvar_Get( "pa_mg_x", "0", 0 );
		mgY = ri.Cvar_Get( "pa_mg_y", "0", 0 );
		mgZ = ri.Cvar_Get( "pa_mg_z", "0", 0 );
		mgFiring = ri.Cvar_Get( "pa_mg_firing", "0", 0 );
		mgTurret = ri.Cvar_Get( "pa_mg_turret", "", 0 );
		mgKind = ri.Cvar_Get( "pa_mg_kind", "0", 0 );
		mgShow = ri.Cvar_Get( "pa_mg_show", "0", 0 );
		if ( !pa_mg_on ) {
			pa_mg_on = ri.Cvar_Get( "pa_mg_on", "0", 0 );
		}
	}
	if ( ( !pa_mg_on->integer && !mgShow->integer )
	     || !R_PA_WorldActive() || !mgTurret->string[0] ) {
		return;
	}
	if ( Q_stricmp( pa_mgCachedTurret, mgTurret->string ) ) {
		char gr2[MAX_QPATH];
		const paGr2Model_t *model = NULL;
		Q_strncpyz( pa_mgCachedTurret, mgTurret->string,
		            sizeof( pa_mgCachedTurret ) );
		pa_mgNumSurfs = 0;
		turretModel = NULL;
		if ( PA_HagGr2Path( pa_mgCachedTurret, gr2,
		                    sizeof( gr2 ) ) ) {
			model = PA_Gr2_LoadModel( gr2 );
		}
		if ( model && !model->failed ) {
			pa_mgNumSurfs = PA_AmbBuildModel( model, pa_mgSurfs,
			                             PA_VM_MAX_SURFS );
			turretModel = model;
			memcpy( boundsMin, model->mins,
				sizeof( boundsMin ) );
			memcpy( boundsMax, model->maxs,
				sizeof( boundsMax ) );
			if ( model->numBones <= 1024 ) {
				PA_Gr2_ComputeBoneMatrices( model,
					NULL, 0, qfalse, bindMats );
			}
		}
		ri.Printf( PRINT_ALL,
			"PA_MG: turret %s gr2 %s surfs %i bones %i "
			"bounds (%.1f %.1f %.1f)-(%.1f %.1f %.1f)\n",
			pa_mgCachedTurret, gr2, pa_mgNumSurfs,
			model ? model->numBones : 0,
			boundsMin[0], boundsMin[1], boundsMin[2],
			boundsMax[0], boundsMax[1], boundsMax[2] );
	}
	if ( !pa_mgNumSurfs ) return;
	yaw = mgYaw->value * (float)M_PI / 180.0f;
	pitch = mgPitch->value * (float)M_PI / 180.0f;
	cy = cosf( yaw ); sy = sinf( yaw );
	cp = cosf( pitch ); sp = sinf( pitch );
	VectorSet( fwd, cy, sy, 0 );
	VectorSet( left, -sy, cy, 0 );
	VectorSet( origin, mgX->value, mgY->value, mgZ->value );
	recoil = mgFiring->integer
		? 1.2f + 0.8f * sinf( ri.Milliseconds() * 0.09f )
		: 0.0f;
	/* Dynamic turret mesh (bug 22): bind-pose skinned
	   verts yawed/pitched about the trunnion so the gun
	   visibly manoeuvres with aim.  The baked .wld
	   instance still shows rest pose underneath (known
	   double-draw); the aimed copy is the one that
	   tracks.  Mortar (kind 1) tube pitches steep. */
	{
		float pivotZ = boundsMax[2] * 0.55f;
		if ( pivotZ < 8.0f ) pivotZ = 8.0f;
		if ( pivotZ > 48.0f ) pivotZ = 48.0f;
	for ( si = 0; si < pa_mgNumSurfs; si++ ) {
		paAmbSurf_t *as = &pa_mgSurfs[si];
		for ( v = 0; v < as->surf->numVerts; v++ ) {
			float posedPos[3], posedNrm[3];
			const float *lp = posedPos;
			const float *ln = posedNrm;
			drawVert_t *dv = &as->surf->verts[v];
			float px, pz, rx, rz, nx, nz;
			if ( as->skinMesh && turretModel
			     && turretModel->numBones <= 1024 ) {
				PA_Gr2_SkinVertex( as->skinMesh,
					as->skinVert[v], bindMats,
					&as->srcPos[v * 3],
					&as->srcNrm[v * 3],
					posedPos, posedNrm );
			} else {
				memcpy( posedPos, &as->srcPos[v * 3],
					sizeof( posedPos ) );
				memcpy( posedNrm, &as->srcNrm[v * 3],
					sizeof( posedNrm ) );
			}
			px = lp[0] - recoil; pz = lp[2] - pivotZ;
			rx = px * cp + pz * sp;
			rz = pivotZ - px * sp + pz * cp;
			nx = ln[0] * cp + ln[2] * sp;
			nz = -ln[0] * sp + ln[2] * cp;
			for ( ch = 0; ch < 3; ch++ ) {
				dv->xyz[ch] = origin[ch]
					+ fwd[ch] * rx + left[ch] * lp[1];
				dv->normal[ch] = fwd[ch] * nx
					+ left[ch] * ln[1];
			}
			dv->xyz[2] += rz;
			dv->normal[2] += nz;
			VectorNormalize( dv->normal );
			{
				float lit[3];
				PA_ObjectLight( dv->normal, 1.0f, 1.0f,
				                lit );
				for ( ch = 0; ch < 3; ch++ ) {
					dv->color[ch] = PA_Graded(
						lit[ch], ch );
				}
			}
			dv->color[3] = 255;
		}
		VectorCopy( origin, as->surf->localOrigin );
		R_AddDrawSurf( (surfaceType_t *)as->surf,
		               as->shader, 0 );
	}
	}
	if ( mgFiring->integer ) {
		/* muzzle flash at barrel tip */
		vec3_t tip, right, up;
		float pivotZ = boundsMax[2] * 0.55f;
		float px = boundsMax[0] - recoil;
		float pz = boundsMax[2] * 0.8f - pivotZ;
		float rx, rz;
		if ( pivotZ < 8.0f ) pivotZ = 8.0f;
		if ( pivotZ > 48.0f ) pivotZ = 48.0f;
		rx = px * cp + pz * sp;
		rz = pivotZ - px * sp + pz * cp;
		int q;
		if ( !pa_mgFlashSurf ) {
			pa_mgFlashSurf = PA_AmbNewSurf( 4, 6 );
			pa_mgFlashSurf->indexes[0] = 0;
			pa_mgFlashSurf->indexes[1] = 1;
			pa_mgFlashSurf->indexes[2] = 2;
			pa_mgFlashSurf->indexes[3] = 0;
			pa_mgFlashSurf->indexes[4] = 2;
			pa_mgFlashSurf->indexes[5] = 3;
		}
		VectorCopy( origin, tip );
		VectorMA( tip, rx, fwd, tip );
		tip[2] += rz;
		VectorCopy( tr.refdef.viewaxis[1], right );
		VectorCopy( tr.refdef.viewaxis[2], up );
		for ( q = 0; q < 4; q++ ) {
			drawVert_t *dv = &pa_mgFlashSurf->verts[q];
			float sx = ( q & 1 ) ? 1.0f : -1.0f;
			float sy2 = ( q & 2 ) ? 1.0f : -1.0f;
			for ( ch = 0; ch < 3; ch++ ) {
				dv->xyz[ch] = tip[ch]
					+ right[ch] * sx * 7.0f
					+ up[ch] * sy2 * 7.0f;
				dv->normal[ch] =
					tr.refdef.viewaxis[0][ch];
			}
			dv->st[0] = ( q & 1 ) ? 1.0f : 0.0f;
			dv->st[1] = ( q & 2 ) ? 1.0f : 0.0f;
			dv->color[0] = 255; dv->color[1] = 190;
			dv->color[2] = 80; dv->color[3] = 220;
		}
		VectorCopy( tip, pa_mgFlashSurf->localOrigin );
		R_AddDrawSurf( (surfaceType_t *)pa_mgFlashSurf,
		               pa_flatShader, 0 );
		/* MG/mortar muzzle smoke (retail tagspawn:
		   mortar smoke_dyn_02 x7 + core; MG smoke) */
		if ( ri.Milliseconds() - lastSmokeMs >= 90 ) {
			vec3_t vel;
			float col[3] = { 0.5f, 0.5f, 0.5f };
			int ns, nSmoke = mgKind->integer >= 1
				? 5 : 2;
			lastSmokeMs = ri.Milliseconds();
			VectorSet( vel, fwd[0] * 40.0f,
				fwd[1] * 40.0f, 25.0f );
			for ( ns = 0; ns < nSmoke; ns++ ) {
				PA_SpawnMuzzleSmoke( tip, vel,
					mgKind->integer >= 1
						? 0.8f : 0.4f,
					0.35f, 3.0f, col );
			}
		}
	}
}

/* Viewmodel/body/tp/clip/explosive/MG surf caches are also
   hunk-allocated and init-gated, so they dangle the same way
   across a map change: shell return flushed the hunk, then
   the next match wrote body verts through stale pool surfs
   and crashed.  Drop every cached surf on each world load;
   PA_PreloadDynamic rebuilds bodies/viewmodels on the new
   hunk (Gr2 model cache is retained, so this is surf-only).
   Pool clones share srcPos/srcNrm with their template/vm
   owner, so only owners free; pools are just cleared. */
static void PA_FreeAmbSurfSrc( paAmbSurf_t *surfs, int num ) {
	int i;
	for ( i = 0; i < num; i++ ) {
		if ( surfs[i].srcPos ) ri.Free( surfs[i].srcPos );
		if ( surfs[i].srcNrm ) ri.Free( surfs[i].srcNrm );
		if ( surfs[i].skinVert ) ri.Free( surfs[i].skinVert );
		if ( surfs[i].hideVert ) ri.Free( surfs[i].hideVert );
	}
}
static void PA_DynamicStateReset( void ) {
	int i, t;
	for ( i = 0; i < PA_NUM_WEAPONS; i++ ) {
		paVmCache_t *vm = &pa_vmCache[i];
		PA_FreeAmbSurfSrc( vm->surfs, vm->numSurfs );
		PA_FreeAmbSurfSrc( vm->armSurfs, vm->numArmSurfs );
		PA_FreeAmbSurfSrc( vm->animArmSurfs, vm->numAnimArmSurfs );
		PA_FreeAmbSurfSrc( vm->clipSurfs, vm->numClipSurfs );
		PA_FreeAmbSurfSrc( vm->clipSurfsNE, vm->numClipSurfsNE );
		PA_FreeAmbSurfSrc( vm->clipSurfs2, vm->numClipSurfs2 );
		PA_FreeAmbSurfSrc( vm->clipSurfs3, vm->numClipSurfs3 );
	}
	memset( pa_vmCache, 0, sizeof( pa_vmCache ) );
	pa_vmCur = -1;
	pa_vmDrawIdx = -1;
	pa_vmSwitchFrom = -1;
	pa_vmKickIdx = pa_vmReloadIdx = -1;
	pa_vmChargeIdx = pa_vmBashIdx = -1;
	pa_vmSunVisValid = qfalse;
	for ( t = 0; t < 2; t++ ) {
		PA_FreeAmbSurfSrc( pa_bodyTeam[t].tmpl,
			pa_bodyTeam[t].numSurfs );
	}
	memset( pa_bodyTeam, 0, sizeof( pa_bodyTeam ) );
	memset( pa_bodyPool, 0, sizeof( pa_bodyPool ) );
	pa_bodyPoolInit[0] = pa_bodyPoolInit[1] = qfalse;
	memset( pa_tpPool, 0, sizeof( pa_tpPool ) );
	for ( i = 0; i < PA_TP_POOL; i++ ) pa_tpPoolWeapon[i] = -1;
	pa_tpPoolInit = qfalse;
	memset( pa_clipPool, 0, sizeof( pa_clipPool ) );
	memset( pa_clipPoolWeapon, 0, sizeof( pa_clipPoolWeapon ) );
	memset( pa_pgPool, 0, sizeof( pa_pgPool ) );
	for ( i = 0; i < PA_PG_POOL; i++ ) pa_pgPoolWeapon[i] = -1;
	pa_pgPoolInit = qfalse;
	PA_FreeAmbSurfSrc( pa_mgSurfs, pa_mgNumSurfs );
	memset( pa_mgSurfs, 0, sizeof( pa_mgSurfs ) );
	pa_mgNumSurfs = 0;
	pa_mgCachedTurret[0] = '\0';
	pa_mgFlashSurf = NULL;
	/* map-fx particle surfs are hunk-allocated too: drop them
	   (and the entity hash) so the next map rebuilds instead
	   of writing through stale pre-load hunk pointers */
	memset( pa_fxSurf, 0, sizeof( pa_fxSurf ) );
	pa_fxShader[0] = pa_fxShader[1] = NULL;
	pa_fxHash = 0;
	pa_fxNumEmitters = 0;
	memset( pa_fxParts, 0, sizeof( pa_fxParts ) );
}

/* Preload dynamic models at map load instead of hitching on
   first spawn/weapon switch/guy frame: shell guys on shell
   maps, both MP body teams + every viewmodel on MP maps.
   With the retained Gr2 cache this is mostly cache hits after
   the first map. */
static void PA_PreloadDynamic( const char *mapName ) {
	int t0 = ri.Milliseconds();
	if ( Q_stristr( mapName, "shell_" ) ) {
		if ( PA_ShellEnsureEnts() &&
		     ( !pa_guysInit || pa_guysHash != pa_shellEntHash ) ) {
			PA_GuysInit();
		}
	} else if ( Q_stristr( mapName, "dm/" ) ) {
		int i;
		PA_BodyLoad( 0 );
		PA_BodyLoad( 1 );
		for ( i = 0; i < PA_NUM_WEAPONS; i++ ) {
			PA_VmLoad( i );
		}
	}
	ri.Printf( PRINT_ALL, "PA_Load: preload %s %i ms\n",
		mapName, ri.Milliseconds() - t0 );
}
