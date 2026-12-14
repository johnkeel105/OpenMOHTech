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

cvar_t *r_drawpaworld;
cvar_t *r_pa_debugground;
cvar_t *r_pa_cam;
/* NPC bodies off until the character system lands (user decision
   2026-12-14, characters last): bind-pose T-pose ghosts block the
   shell camera.  Registered lazily here to avoid tr_init/tr_local
   churn; set before map load, takes effect at bake. */
static cvar_t *r_pa_bodies;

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
#define PA_HG_N 128
#define PA_HG_CELL 128.0f
#define PA_HG_MIN -8192.0f
static float pa_terrainH[PA_HG_N * PA_HG_N];
static byte pa_terrainHValid[PA_HG_N * PA_HG_N];
static srfTriangles_t *pa_foamRibbon;
/* near/glint grids chunked under tess caps (2048 verts) */
#define PA_MAX_WATER_TILES 128
static struct { srfTriangles_t *nearSurf, *glintSurf; int base, verts; }
	pa_waterTiles[PA_MAX_WATER_TILES];
static int pa_numWaterTiles;
static float *pa_waterBase; /* per vert: x, y, shoreFactor */
static float *pa_foamBase;  /* per vert: profile alpha, phase */
static int pa_waterVerts, pa_foamVerts;
static float pa_waterZ;
static shader_t *pa_surfFoamShader;
#define PA_MAX_SURF_CHUNKS 8
static srfTriangles_t *pa_surfChunks[PA_MAX_SURF_CHUNKS];
static int pa_numSurfChunks;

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

void R_PA_Grade( float grade[3] ) {
	grade[0] = pa_grade[0]; grade[1] = pa_grade[1];
	grade[2] = pa_grade[2];
}
static byte PA_Graded( float v, int channel ) {
	float g = v * pa_grade[channel];
	if ( g < 0.0f ) g = 0.0f;
	if ( g > 1.0f ) g = 1.0f;
	return (byte)( g * 255.0f + 0.5f );
}

/* Generated material shaders, cached by diffuse|lightmap|blend. */
#define PA_MAX_MAT_SHADERS 512
typedef struct {
	char key[512];
	shader_t *shader;
} paMatShader_t;
static paMatShader_t pa_matShaders[PA_MAX_MAT_SHADERS];
static int pa_numMatShaders;
static int pa_texDiffuseOk, pa_texDiffuseMiss;
static int pa_texLightmapOk, pa_texLightmapMiss;
static int pa_matAssigned, pa_matFlat;

static image_t *PA_FindTex( const char *ref ) {
	image_t *img;
	char alt[MAX_QPATH];
	int len;
	if ( !ref[0] ) return NULL;
	img = R_FindImageFileOld( ref, qtrue, qtrue, qfalse,
		GL_REPEAT, GL_REPEAT );
	if ( img ) return img;
	len = strlen( ref );
	if ( len > 4 && !Q_stricmp( ref + len - 4, ".tga" ) ) {
		Q_strncpyz( alt, ref, sizeof( alt ) );
		Q_strncpyz( alt + len - 4, ".dds", sizeof( alt ) - ( len - 4 ) );
		img = R_FindImageFileOld( alt, qtrue, qtrue, qfalse,
			GL_REPEAT, GL_REPEAT );
		if ( img ) return img;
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
			img = R_FindImageFileOld( alt, qtrue, qtrue, qfalse,
				GL_REPEAT, GL_REPEAT );
			if ( img ) return img;
		}
	}
	return NULL;
}

static shader_t *PA_MeshShader( const paGr2Mesh_t *mesh ) {
	char key[512];
	int i;
	image_t *diffuse = NULL, *lightmap = NULL;
	shader_t *shader;
	char name[MAX_QPATH];
	if ( !mesh->diffuseTex[0] && !mesh->lightmapTex[0] ) {
		pa_matFlat++;
		return pa_flatShader;
	}
	Com_sprintf( key, sizeof( key ), "%s|%s|%s|%i|%i|%i|%i|%i|%g|%g|%g|%i",
		mesh->diffuseTex, mesh->lightmapTex, mesh->metamaterial,
		mesh->alphaBlend, mesh->alphaTest, pa_fullbright,
		mesh->cullMode, mesh->fogEnable, mesh->uvScroll[0],
		mesh->uvScroll[1], mesh->uvRotateSpeed, mesh->throb );
	for ( i = 0; i < pa_numMatShaders; i++ ) {
		if ( !strcmp( pa_matShaders[i].key, key ) )
			return pa_matShaders[i].shader;
	}
	if ( mesh->diffuseTex[0] ) {
		diffuse = PA_FindTex( mesh->diffuseTex );
		if ( diffuse ) pa_texDiffuseOk++; else pa_texDiffuseMiss++;
	}
	if ( mesh->lightmapTex[0] ) {
		lightmap = PA_FindTex( mesh->lightmapTex );
		if ( lightmap ) pa_texLightmapOk++; else pa_texLightmapMiss++;
	}
	if ( !diffuse && !lightmap ) {
		pa_matFlat++;
		shader = pa_flatShader;
	} else if ( diffuse && Q_stristr( mesh->diffuseTex, "_surf" ) ) {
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
					1, 1, qtrue, qtrue, qtrue, 0,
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
		/* bump/metallic templates authored specular we
		   discard with their normal maps; fresnel env
		   sheen stands in (jeep/DUKW/weapons/hellcat) */
		shader = R_PA_CreateMaterialShader( name, diffuse, lightmap,
			mesh->alphaBlend == 1, mesh->alphaTest != 0,
			/* authored fog_enable=0 (external .xmat) is
			   nofog, same as skybox; -1 unknown = fogged */
			pa_fullbright || mesh->fogEnable == 0,
			pa_fullbright ? 3 : mesh->cullMode,
			!Q_stricmp( mesh->metamaterial, "metallic_lit_20" ) ?
				0.18f :
			( !Q_stricmp( mesh->metamaterial, "bumpmap" ) ||
			  !Q_stricmp( mesh->metamaterial, "bumpmap_lit" ) ) ?
				0.06f : 0.0f,
			mesh->uvScroll[0], mesh->uvScroll[1],
			mesh->uvRotateSpeed, mesh->throb );
		pa_matAssigned++;
	}
	ri.Printf( PRINT_ALL, "PA_Mat: %s meta=%s diffuse=%s lightmap=%s "
		"blend=%i atest=%i cull=%i\n", mesh->name, mesh->metamaterial,
		mesh->diffuseTex, mesh->lightmapTex, mesh->alphaBlend,
		mesh->alphaTest, mesh->cullMode );
	if ( pa_numMatShaders < PA_MAX_MAT_SHADERS ) {
		Q_strncpyz( pa_matShaders[pa_numMatShaders].key, key,
			sizeof( pa_matShaders[0].key ) );
		pa_matShaders[pa_numMatShaders].shader = shader;
		pa_numMatShaders++;
	}
	return shader;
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
						vec3_t instMin, vec3_t instMax ) {
	int *remap;
	int numChunks = 0;
	int tri, i;
	int chunkVerts = 0, chunkIndexes = 0;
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

	for ( tri = 0; tri + 2 < mesh->numIndices; tri += 3 ) {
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
					float d = nrm[0] * pa_toSun[0] +
							  nrm[1] * pa_toSun[1] +
							  nrm[2] * pa_toSun[2];
					float lit[3];
					int ch;
					static const float skyAmb[3] =
						{ 1.25f, 1.35f, 1.55f };
					static const float gndAmb[3] =
						{ 1.20f, 1.00f, 0.70f };
					float hemi = nrm[2] * 0.5f + 0.5f;
					float wrap = ( d + 0.40f ) / 1.40f;
					if ( wrap < 0.0f ) wrap = 0.0f;
					if ( wrap > 1.0f ) wrap = 1.0f;
					if ( !Q_stricmp( mesh->metamaterial,
							"default_uniform_lit" ) ) {
						wrap = 0.55f;
						hemi = 0.5f;
					}
					for ( ch = 0; ch < 3; ch++ ) {
						float amb = pa_ambient[ch] *
							( gndAmb[ch] + ( skyAmb[ch] -
							  gndAmb[ch] ) * hemi );
						lit[ch] = amb + pa_sunColor[ch] *
							0.92f * wrap;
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
						   mesh->lightmapTex[0] ) {
						for ( ch = 0; ch < 3; ch++ )
							dv->color[ch] = PA_Graded( 1.12f, ch );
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
	(void)inst;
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
			qtrue, qtrue, qfalse, GL_REPEAT, GL_REPEAT );
		if ( img ) {
			shader = R_PA_CreateMaterialShader( "<pa_terrain>",
				img, NULL, qfalse, qfalse, qfalse, 3, 0.0f,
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
   triple (1536 indices, 289 verts, 3072 index bytes); layer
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

static image_t *pa_insetImg[2];
static shader_t *pa_insetShader[2];
static float pa_insetExt[2][4];
static int pa_insetPatches;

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
		for ( k = 0; k < 2; k++ ) {
			char sname[64];
			Com_sprintf( ref, sizeof( ref ), "terrain/%s_i%i.dds",
				base, k + 1 );
			pa_insetImg[k] = PA_FindTex( ref );
			Com_sprintf( sname, sizeof( sname ), "<pa_ter_inset%i>", k + 1 );
			pa_insetShader[k] = pa_insetImg[k] ?
				R_PA_CreateLayerShader( sname, pa_insetImg[k], 4 ) : NULL;
			pa_insetExt[k][0] = gl->insetExtents[k][0];
			pa_insetExt[k][1] = gl->insetExtents[k][1];
			pa_insetExt[k][2] = gl->insetExtents[k][2];
			pa_insetExt[k][3] = gl->insetExtents[k][3];
			ri.Printf( PRINT_ALL, "PA_Terrain: inset%i %s %s extents "
				"(%.0f %.0f)-(%.0f %.0f)\n", k + 1, ref,
				pa_insetImg[k] ? "ok" : "MISSING",
				pa_insetExt[k][0], pa_insetExt[k][1],
				pa_insetExt[k][2], pa_insetExt[k][3] );
		}
	}
	/* scan leaf meshes */
	for ( off = 0; off + 12 + 3072 + 4 + 289 * 36 <= len; off++ ) {
		int layers[4], pass;
		const byte *idxp, *vertp;
		if ( PA_Rd32( d, off ) != 1536 || PA_Rd32( d, off + 4 ) != 289 ||
			 PA_Rd32( d, off + 8 ) != 3072 ) {
			continue;
		}
		if ( off < 16 ) continue;
		for ( i = 0; i < 4; i++ )
			layers[i] = (int)PA_Rd32( d, off - 16 + i * 4 );
		if ( layers[0] < 0 || layers[0] >= ntex ) continue;
		idxp = d + off + 12;
		vertp = idxp + 3072 + 4;
		if ( PA_Rd32( d, off + 12 + 3072 ) != 289 * 36 ) continue;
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
		for ( pass = 0; pass < 3; pass++ ) {
			int ti = layers[pass], v;
			srfTriangles_t *surf; paBakedSurf_t *bs;
			int anyAlpha = 0;
			if ( ti < 0 || ti >= ntex ) continue;
			for ( v = 0; v < 289; v++ ) {
				int a = pass == 0 ? 255 :
					vertp[v * 36 + 32 + ( pass - 1 )];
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
			surf->numVerts = 289; surf->numIndexes = 1536;
			surf->verts = (drawVert_t *)ri.Hunk_Alloc(
				sizeof( drawVert_t ) * 289, h_low );
			surf->indexes = (int *)ri.Hunk_Alloc(
				sizeof( int ) * 1536, h_low );
			for ( v = 0; v < 1536; v++ ) {
				surf->indexes[v] = idxp[v * 2] | ( idxp[v * 2 + 1] << 8 );
			}
			for ( v = 0; v < 289; v++ ) {
				const byte *vp = vertp + v * 36;
				drawVert_t *dv = &surf->verts[v];
				float tile = texTile[ti] > 0 ? 102.4f / texTile[ti] : 1.0f;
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
				if ( pa_insetShader[0] || pa_insetShader[1] ) {
					dv->color[0] = PA_Graded( 1.0f, 0 );
					dv->color[1] = PA_Graded( 1.0f, 1 );
					dv->color[2] = PA_Graded( 1.0f, 2 );
				} else {
					dv->color[0] = PA_Graded( vp[28] / 255.0f, 0 );
					dv->color[1] = PA_Graded( vp[29] / 255.0f, 1 );
					dv->color[2] = PA_Graded( vp[30] / 255.0f, 2 );
				}
				dv->color[3] = pass == 0 ? 255 : vp[32 + ( pass - 1 )];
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
		/* inset lightmap multiply pass (i2 if patch centre in
		   its extents, else i1) */
		{
			float cx = 0, cy = 0;
			int k = 0, v;
			for ( v = 0; v < 289; v++ ) {
				cx += mins[0] + PA_RdF( vertp + v * 36, 0 ) * scale[0];
				cy += mins[1] + PA_RdF( vertp + v * 36, 4 ) * scale[1];
			}
			cx /= 289; cy /= 289;
			if ( pa_insetShader[1] &&
				 cx >= pa_insetExt[1][0] && cx <= pa_insetExt[1][2] &&
				 cy >= pa_insetExt[1][1] && cy <= pa_insetExt[1][3] ) {
				k = 1;
			}
			if ( pa_insetShader[k] &&
				 pa_insetExt[k][2] > pa_insetExt[k][0] &&
				 pa_insetExt[k][3] > pa_insetExt[k][1] ) {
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
				surf->numVerts = 289; surf->numIndexes = 1536;
				surf->verts = (drawVert_t *)ri.Hunk_Alloc(
					sizeof( drawVert_t ) * 289, h_low );
				surf->indexes = (int *)ri.Hunk_Alloc(
					sizeof( int ) * 1536, h_low );
				for ( v = 0; v < 1536; v++ ) {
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
					dv->xyz[2] += 1.0f; /* avoid z-fight w/ base */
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
		off += 12 + 3072 + 4 + 289 * 36 - 1;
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
		shader_t *shader, qboolean nearGrid, int baseOff ) {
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
			dv->st[0] = wx / 384.0f;
			dv->st[1] = wy / 384.0f;
			if ( nearGrid && pa_waterBase ) {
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
				/* shallow turquoise -> authored deep
				   (lifted for GL1 LDR), shallow alpha
				   low so wet sand shows through and
				   the waterline softens */
				dv->color[0] = PA_Graded(
					( 96 - 58 * shore ) / 255.0f, 0 );
				dv->color[1] = PA_Graded(
					( 150 - 68 * shore ) / 255.0f, 1 );
				dv->color[2] = PA_Graded(
					( 140 - 62 * shore ) / 255.0f, 2 );
				dv->color[3] = (byte)( 105 + 140 * shore );
			} else {
				dv->color[0] = PA_Graded( 38 / 255.0f, 0 );
				dv->color[1] = PA_Graded( 82 / 255.0f, 1 );
				dv->color[2] = PA_Graded( 78 / 255.0f, 2 );
				dv->color[3] = 242;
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

static void PA_BakeFoamRibbon( float x1, float y0, float y1,
		float z ) {
	/* Ribbon along the actual terrain=z crossing, scanned
	   east->west per row from the height grid.  Width 310
	   (140 seaward, 170 wash onto beach), profile alpha
	   animated in PA_WaterFrame as a shoreward wash. */
	static const float offs[4] = { -140, -40, 60, 170 };
	static const float prof[4] = { 0.0f, 0.55f, 0.95f, 0.0f };
	int rows = (int)( ( y1 - y0 ) / 64.0f ) + 1;
	int r, c, v = 0, idx = 0, usedRows = 0;
	float *shoreX = (float *)ri.Malloc( rows * sizeof( float ) );
	srfTriangles_t *surf; paBakedSurf_t *bs;
	for ( r = 0; r < rows; r++ ) {
		float wy = y0 + r * 64.0f;
		float found = 1e30f, wx;
		for ( wx = x1; wx > x1 - 7000.0f; wx -= 32.0f ) {
			qboolean valid;
			float th = PA_TerrainHeightAt( wx, wy, &valid );
			if ( valid && th < z ) { found = wx; break; }
		}
		shoreX[r] = found;
		if ( found < 1e29f ) usedRows++;
	}
	if ( usedRows < 4 ) { ri.Free( shoreX ); return; }
	PA_GrowSurfs();
	bs = &pa_surfs[pa_numSurfs++];
	surf = (srfTriangles_t *)ri.Hunk_Alloc( sizeof( *surf ), h_low );
	memset( surf, 0, sizeof( *surf ) );
	surf->surfaceType = SF_TRIANGLES;
#ifdef __vita__
	surf->vitaVboSurfIdx = -1;
#endif
	surf->numVerts = rows * 4;
	surf->numIndexes = ( rows - 1 ) * 3 * 6;
	surf->verts = (drawVert_t *)ri.Hunk_Alloc(
		sizeof( drawVert_t ) * surf->numVerts, h_low );
	surf->indexes = (int *)ri.Hunk_Alloc(
		sizeof( int ) * surf->numIndexes, h_low );
	pa_foamBase = (float *)ri.Malloc(
		surf->numVerts * 2 * sizeof( float ) );
	pa_foamVerts = surf->numVerts;
	for ( r = 0; r < rows; r++ ) {
		float wy = y0 + r * 64.0f;
		float sx = shoreX[r];
		if ( sx > 1e29f ) sx = ( r > 0 ) ? shoreX[r - 1] : x1;
		for ( c = 0; c < 4; c++, v++ ) {
			drawVert_t *dv = &surf->verts[v];
			qboolean valid;
			float wx = sx + offs[c];
			float th = PA_TerrainHeightAt( wx, wy, &valid );
			memset( dv, 0, sizeof( *dv ) );
			dv->xyz[0] = wx; dv->xyz[1] = wy;
			dv->xyz[2] = ( valid && th + 5 > z + 3 ) ?
				th + 5 : z + 3;
			dv->normal[2] = 1.0f;
			dv->st[0] = ( offs[c] + 140 ) / 310.0f;
			dv->st[1] = wy / 256.0f;
			dv->color[0] = dv->color[1] = dv->color[2] = 255;
			dv->color[3] = (byte)( prof[c] * 200 );
			pa_foamBase[v * 2 + 0] = prof[c];
			pa_foamBase[v * 2 + 1] = wy * 0.004f + c * 0.9f;
		}
	}
	for ( r = 0; r < rows - 1; r++ ) {
		for ( c = 0; c < 3; c++ ) {
			int a = r * 4 + c;
			surf->indexes[idx++] = a;
			surf->indexes[idx++] = a + 4;
			surf->indexes[idx++] = a + 5;
			surf->indexes[idx++] = a;
			surf->indexes[idx++] = a + 5;
			surf->indexes[idx++] = a + 1;
		}
	}
	surf->bounds[0][0] = x1 - 7000; surf->bounds[0][1] = y0;
	surf->bounds[0][2] = z;
	surf->bounds[1][0] = x1; surf->bounds[1][1] = y1;
	surf->bounds[1][2] = z + 64;
	bs->surf = surf;
	bs->shader = pa_surfFoamShader ? pa_surfFoamShader :
		R_PA_CreateLayerShader( "<pa_foam>", NULL, 5 );
	VectorAdd( surf->bounds[0], surf->bounds[1], bs->center );
	VectorScale( bs->center, 0.5f, bs->center );
	bs->radius = 0.5f * Distance( surf->bounds[0], surf->bounds[1] );
	VectorCopy( bs->center, surf->localOrigin );
	surf->radius = bs->radius;
	pa_foamRibbon = surf;
	ri.Printf( PRINT_ALL,
		"PA_World: foam ribbon rows=%i/%i shoreX@campY "
		"y-1400=%.0f y-1200=%.0f y-800=%.0f z=%.0f\n",
		usedRows, rows,
		shoreX[(int)( ( -1400 - y0 ) / 64 )],
		shoreX[(int)( ( -1200 - y0 ) / 64 )],
		shoreX[(int)( ( -800 - y0 ) / 64 )], z );
	ri.Free( shoreX );
}

static void PA_BakeWater( const paWldInstance_t *instances, int num ) {
	int i;
	for ( i = 0; i < num; i++ ) {
		const paWldInstance_t *inst = &instances[i];
		float z, x0, x1, y0, y1, nx0, ny0, ny1;
		int nx, ny;
		image_t *wimg;
		if ( strcmp( inst->className, "WaterObjectDesc" ) ) continue;
		x0 = inst->worldMin[0]; x1 = inst->worldMax[0];
		y0 = inst->worldMin[1]; y1 = inst->worldMax[1];
		z = inst->origin[2] ? inst->origin[2] :
			0.5f * ( inst->worldMin[2] + inst->worldMax[2] );
		pa_waterZ = z;
		/* far plane, authored bounds */
		PA_WaterGridSurf( x0, x1, y0, y1, z, 24, 24,
			R_PA_CreateLayerShader( "<pa_water>", NULL, 3 ),
			qfalse, 0 );
		/* scrolling waves detail over far plane */
		wimg = PA_FindTex( "textures/ocean/waves2.tga" );
		{
			srfTriangles_t *ws = PA_WaterGridSurf( x0, x1,
				y0, y1, z + 2, 8, 8,
				R_PA_CreateLayerShader( "<pa_waves>",
					wimg, 2 ), qfalse, 0 );
			int v;
			for ( v = 0; v < ws->numVerts; v++ ) {
				ws->verts[v].color[3] = 42;
			}
		}
		/* near-shore animated grid: east 6500 of the bounds,
		   +-3500 around the water origin, 64-unit cells */
		nx0 = x1 - 6500.0f; if ( nx0 < x0 ) nx0 = x0;
		ny0 = inst->origin[1] - 3500.0f; if ( ny0 < y0 ) ny0 = y0;
		ny1 = inst->origin[1] + 3500.0f; if ( ny1 > y1 ) ny1 = y1;
		nx = (int)( ( x1 - nx0 ) / 64.0f );
		ny = (int)( ( ny1 - ny0 ) / 64.0f );
		{
			int tx, ty, base = 0;
			/* total verts across 40x40-cell tiles */
			pa_waterVerts = 0;
			for ( ty = 0; ty < ny; ty += 40 ) {
				int tny = ny - ty > 40 ? 40 : ny - ty;
				for ( tx = 0; tx < nx; tx += 40 ) {
					int tnx = nx - tx > 40 ? 40 : nx - tx;
					pa_waterVerts += ( tnx + 1 ) * ( tny + 1 );
				}
			}
			pa_waterBase = (float *)ri.Malloc(
				pa_waterVerts * 3 * sizeof( float ) );
			for ( ty = 0; ty < ny; ty += 40 ) {
				int tny = ny - ty > 40 ? 40 : ny - ty;
				float ty0 = ny0 + ( ny1 - ny0 ) * ty / ny;
				float ty1 = ny0 + ( ny1 - ny0 ) *
					( ty + tny ) / ny;
				for ( tx = 0; tx < nx; tx += 40 ) {
					int tnx = nx - tx > 40 ? 40 : nx - tx;
					float tx0 = nx0 + ( x1 - nx0 ) * tx / nx;
					float tx1 = nx0 + ( x1 - nx0 ) *
						( tx + tnx ) / nx;
					int tileVerts = ( tnx + 1 ) * ( tny + 1 );
					if ( pa_numWaterTiles >=
					     PA_MAX_WATER_TILES ) break;
					pa_waterTiles[pa_numWaterTiles].base =
						base;
					pa_waterTiles[pa_numWaterTiles].verts =
						tileVerts;
					pa_waterTiles[pa_numWaterTiles].nearSurf =
						PA_WaterGridSurf( tx0, tx1,
						ty0, ty1, z + 1, tnx, tny,
						R_PA_CreateLayerShader(
						"<pa_water_near>", NULL, 3 ),
						qtrue, base );
					pa_waterTiles[pa_numWaterTiles].glintSurf =
						PA_WaterGridSurf( tx0, tx1,
						ty0, ty1, z + 2.5f, tnx, tny,
						R_PA_CreateLayerShader(
						"<pa_water_glint>", wimg, 6 ),
						qtrue, base );
					{
						srfTriangles_t *g =
						pa_waterTiles[
						pa_numWaterTiles].glintSurf;
						int v;
						for ( v = 0; v < g->numVerts; v++ ) {
							g->verts[v].color[0] =
								PA_Graded( 0.75f, 0 );
							g->verts[v].color[1] =
								PA_Graded( 0.85f, 1 );
							g->verts[v].color[2] =
								PA_Graded( 0.85f, 2 );
							g->verts[v].color[3] = 36;
						}
					}
					pa_numWaterTiles++;
					base += tileVerts;
				}
			}
		}
		PA_BakeFoamRibbon( x1, ny0, ny1, z );
		ri.Printf( PRINT_ALL,
			"PA_World: water plane z=%.0f bounds "
			"(%.0f %.0f)-(%.0f %.0f) nearGrid %ix%i verts=%i "
			"anim=%i (FFT deferred, GL1 waves+glint+foam)\n",
			z, x0, y0, x1, y1, nx, ny, pa_waterVerts,
			r_pa_wateranim ? r_pa_wateranim->integer : 1 );
	}
}

/* Per-frame ocean animation: Gerstner-lite vertex waves
   travelling shoreward (+x, authored angle 180), amplitude
   damped in the shallows so the waterline laps instead of
   flooding; specular glint from wave slope vs sun; foam
   ribbon wash + authored surf strip alpha pulse. */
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
		for ( v = 0; v < pa_waterTiles[tile].verts; v++ ) {
			int bv = pa_waterTiles[tile].base + v;
			float wx = pa_waterBase[bv * 3 + 0];
			float wy = pa_waterBase[bv * 3 + 1];
			float shore = pa_waterBase[bv * 3 + 2];
			float amp = 1.5f + 4.5f * shore;
			float ph1 = wx * 0.011f + wy * 0.003f - t * 1.6f;
			float ph2 = wx * 0.023f - wy * 0.007f - t * 2.3f;
			float ph3 = wx * 0.005f + wy * 0.009f - t * 0.9f;
			float h = amp * ( 0.55f * sinf( ph1 ) +
				0.30f * sinf( ph2 ) + 0.45f * sinf( ph3 ) );
			float slope = amp * ( 0.55f * 0.011f * cosf( ph1 ) +
				0.30f * 0.023f * cosf( ph2 ) +
				0.45f * 0.005f * cosf( ph3 ) );
			float glint = slope * 9.0f;
			drawVert_t *dv =
				&pa_waterTiles[tile].nearSurf->verts[v];
			drawVert_t *gv =
				&pa_waterTiles[tile].glintSurf->verts[v];
			if ( glint < 0.0f ) glint = 0.0f;
			if ( glint > 1.0f ) glint = 1.0f;
			dv->xyz[2] = pa_waterZ + 1 + h;
			dv->xyz[0] = wx + h * 0.35f;
			gv->xyz[2] = pa_waterZ + 2.5f + h;
			gv->xyz[0] = wx + h * 0.35f;
			gv->color[3] = (byte)( ( 14 + 95 * glint ) *
				( 0.35f + 0.65f * shore ) );
		}
		}
	}
	if ( pa_foamRibbon ) {
		for ( v = 0; v < pa_foamVerts; v++ ) {
			float prof = pa_foamBase[v * 2 + 0];
			float phase = pa_foamBase[v * 2 + 1];
			float wash = 0.75f + 0.25f *
				sinf( t * 1.15f - phase );
			pa_foamRibbon->verts[v].color[3] =
				(byte)( prof * 255 * wash );
		}
	}
	/* authored surf strip: pulse its faint alpha so the wash
	   reaches visibly toward the sandbags (east edge x=2291) */
	{
		int c;
		float pulse = 1.15f + 0.55f * sinf( t * 1.15f - 2.0f );
		for ( c = 0; c < pa_numSurfChunks; c++ ) {
			srfTriangles_t *s = pa_surfChunks[c];
			for ( v = 0; v < s->numVerts; v++ ) {
				float east = ( s->verts[v].xyz[0] -
					800.0f ) / 1500.0f;
				if ( east < 0.25f ) east = 0.25f;
				if ( east > 1.0f ) east = 1.0f;
				s->verts[v].color[3] = (byte)(
					0.45f * 255 * pulse * east );
			}
		}
	}
}

/* Skybox by naming convention models/skyboxes/<map>_skybox.gr2
   (5 card meshes E/N/S/W/Top), baked scaled around the scene.
   Not a .wld instance; retail engine loads it from the map name. */
static void PA_BakeSkybox( const char *mapName ) {
	char path[MAX_QPATH], base[MAX_QPATH];
	const char *slash = strrchr( mapName, '/' );
	const paGr2Model_t *model;
	float m[16], scale, extent;
	byte color[4] = { 255, 255, 255, 255 };
	vec3_t instMin, instMax;
	int i, chunks = 0;
	Q_strncpyz( base, slash ? slash + 1 : mapName, sizeof( base ) );
	{
		char *dot = strrchr( base, '.' );
		if ( dot ) *dot = '\0';
	}
	Com_sprintf( path, sizeof( path ), "models/skyboxes/%s_skybox.gr2",
		base );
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
	scale = 15000.0f / extent;
	memset( m, 0, sizeof( m ) );
	m[0] = m[5] = m[10] = scale;
	m[12] = -0.5f * ( model->mins[0] + model->maxs[0] ) * scale;
	m[13] = -0.5f * ( model->mins[1] + model->maxs[1] ) * scale;
	m[14] = 446.0f - model->mins[2] * scale;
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
		chunks += PA_BakeMesh( NULL, mesh, m, color,
			PA_MeshShader( mesh ), instMin, instMax );
	}
	pa_fullbright = qfalse;
	ri.Printf( PRINT_ALL, "PA_World: skybox %s meshes=%i chunks=%i "
		"scale=%.2f bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
		path, model->numMeshes, chunks, scale,
		instMin[0], instMin[1], instMin[2],
		instMax[0], instMax[1], instMax[2] );
}

void R_InitPAWorld( const char *mapName ) {
	int numInstances, i;
	const paWldInstance_t *instances;
	int bakedInstances = 0, skippedMissing = 0, colMeshes = 0, lodMeshes = 0;
	int hiddenBodies = 0;
	int totalVerts = 0, totalIndexes = 0;
	float maxBoundsDev = 0.0f;
	int boundsOutside = 0;
	int boundsChecked = 0;

	if ( !r_pa_bodies ) {
		r_pa_bodies = ri.Cvar_Get( "r_pa_bodies", "0", CVAR_CHEAT );
	}
	if ( !r_pa_wateranim ) {
		r_pa_wateranim = ri.Cvar_Get( "r_pa_wateranim", "1", 0 );
	}
	pa_numSurfs = 0;
	pa_foamRibbon = NULL;
	pa_numWaterTiles = 0;
	pa_waterVerts = pa_foamVerts = 0;
	pa_numSurfChunks = 0;
	pa_surfFoamShader = NULL;
	memset( pa_terrainH, 0, sizeof( pa_terrainH ) );
	memset( pa_terrainHValid, 0, sizeof( pa_terrainHValid ) );
	pa_numMatShaders = 0;
	pa_texDiffuseOk = pa_texDiffuseMiss = 0;
	pa_texLightmapOk = pa_texLightmapMiss = 0;
	pa_matAssigned = pa_matFlat = 0;
	pa_haveBounds = qfalse;
	PA_Gr2_ClearCache();

	pa_grade[0] = pa_grade[1] = pa_grade[2] = 1.0f;
	pa_insetPatches = 0;
	pa_insetImg[0] = pa_insetImg[1] = NULL;
	pa_insetShader[0] = pa_insetShader[1] = NULL;
	numInstances = PA_Wld_LoadForMap( mapName );
	if ( numInstances <= 0 ) {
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
		ri.Printf( PRINT_ALL, "PA_Light: ambient %.3f %.3f %.3f sun "
			"%.3f %.3f %.3f toSun %.3f %.3f %.3f grade %.3f %.3f %.3f\n",
			pa_ambient[0], pa_ambient[1], pa_ambient[2],
			pa_sunColor[0], pa_sunColor[1], pa_sunColor[2],
			pa_toSun[0], pa_toSun[1], pa_toSun[2],
			pa_grade[0], pa_grade[1], pa_grade[2] );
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

		if ( !inst->model[0] ||
		     !strcmp( inst->className, "WaterObjectDesc" ) ) {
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
		   unskinned.  Data-driven, no name list.
		   r_pa_bodies 1 restores bind-pose bake. */
		if ( !r_pa_bodies->integer &&
		     model->numSkinnedMeshes * 2 >= model->numMeshes &&
		     model->totalBones >= 40 ) {
			hiddenBodies++;
			ri.Printf( PRINT_ALL,
				"PA_World: body hidden %s skinnedMeshes=%i/%i "
				"skeletons=%i bones=%i (r_pa_bodies 0)\n",
				inst->model, model->numSkinnedMeshes,
				model->numMeshes, model->numSkeletons,
				model->totalBones );
			continue;
		}
		PA_InstanceMatrix( inst, m );
		PA_ModelTint( inst->model, color );
		if ( Q_stristr( inst->model, "_surf" ) ) {
			/* ocean_shore alpha const 0.45; foam texture
			   alpha (DXT5, mean ~59/255) modulates on top */
			color[0] = color[1] = color[2] = 255;
			color[3] = (byte)( 0.45f * 255.0f );
		}
		instMin[0] = instMin[1] = instMin[2] = 1e30f;
		instMax[0] = instMax[1] = instMax[2] = -1e30f;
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
			{
				int surfsBefore = pa_numSurfs;
				chunks += PA_BakeMesh( inst, mesh, m, color,
					PA_MeshShader( mesh ), instMin,
					instMax );
				if ( Q_stristr( inst->model, "_surf" ) ) {
					int s;
					for ( s = surfsBefore;
					      s < pa_numSurfs &&
					      pa_numSurfChunks <
					      PA_MAX_SURF_CHUNKS; s++ ) {
						pa_surfChunks[
							pa_numSurfChunks++] =
							pa_surfs[s].surf;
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
	}

	if ( pa_numSurfs > 0 && r_pa_debugground && r_pa_debugground->integer ) {
		if ( !PA_BakeTerrain() ) {
			PA_BakeGroundQuad();
		}
		PA_BakeWater( instances, numInstances );
	}
	ri.Printf( PRINT_ALL,
		"PA_World: %i instances, %i baked, %i missing-model skipped, "
		"%i surfaces, %i verts, %i indexes, COL filtered %i, "
		"LOD filtered %i, bodies hidden %i, boundsChecked %i, "
		"boundsOutside>64: %i, "
		"maxBoundsDev %.0f\n",
		numInstances, bakedInstances, skippedMissing, pa_numSurfs,
		totalVerts, totalIndexes, colMeshes, lodMeshes, hiddenBodies,
		boundsChecked, boundsOutside, maxBoundsDev );
	ri.Printf( PRINT_ALL,
		"PA_World: materials %i generated, %i flat fallback; "
		"diffuse textures %i ok %i missing (placeholder), "
		"lightmaps %i ok %i missing\n",
		pa_matAssigned, pa_matFlat, pa_texDiffuseOk,
		pa_texDiffuseMiss, pa_texLightmapOk, pa_texLightmapMiss );
	if ( pa_haveBounds ) {
		ri.Printf( PRINT_ALL,
			"PA_World: baked scene bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
			pa_bakedMin[0], pa_bakedMin[1], pa_bakedMin[2],
			pa_bakedMax[0], pa_bakedMax[1], pa_bakedMax[2] );
	}
	PA_BakeSkybox( mapName );
}

int R_PA_WorldActive( void ) {
	return pa_numSurfs > 0 && r_drawpaworld && r_drawpaworld->integer;
}

static void PA_ShellAmbient( void );

void R_AddPAWorldSurfaces( void ) {
	int i;
	if ( !pa_numSurfs || !r_drawpaworld || !r_drawpaworld->integer ) {
		return;
	}
	PA_WaterFrame();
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
static int pa_camFlyStart, pa_camFlyDur;
static qboolean pa_camFlying;
static char pa_camTargetName[64];
static int pa_camIdleFrames;
static int pa_camHoverCooldown;
static cvar_t *r_pa_shellcam;
static cvar_t *r_pa_shellcam_idle;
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
	if ( !Q_stricmp( name, pa_camTargetName ) && !pa_camFlying ) {
		return;
	}
	VectorCopy( pa_camPos, pa_camFromPos );
	VectorCopy( pa_camLook, pa_camFromLook );
	VectorCopy( pos, pa_camToPos );
	VectorCopy( look, pa_camToLook );
	VectorSubtract( pos, pa_camPos, delta );
	dist = VectorLength( delta );
	pa_camFlyDur = (int)( 900.0f + dist * 1.6f );
	if ( pa_camFlyDur > 2400 ) pa_camFlyDur = 2400;
	if ( pa_camFlyDur < 700 ) pa_camFlyDur = 700;
	pa_camFlyStart = now;
	pa_camFlying = qtrue;
	Q_strncpyz( pa_camTargetName, name, sizeof( pa_camTargetName ) );
	pa_camIdleFrames = 0;
	pa_camHoverCooldown = 30;
	ri.Printf( PRINT_ALL,
	           "PA_ShellCam: fly to %s (%.0f %.0f %.0f) look (%.0f %.0f %.0f) %ims\n",
	           name, pos[0], pos[1], pos[2], look[0], look[1], look[2],
	           pa_camFlyDur );
}

static float PA_SmoothStep( float t ) {
	if ( t < 0.0f ) t = 0.0f;
	if ( t > 1.0f ) t = 1.0f;
	return t * t * ( 3.0f - 2.0f * t );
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
		r_pa_shellcam_idle = ri.Cvar_Get( "r_pa_shellcam_idle", "500", 0 );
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
		PA_ShellFlyTo( "camera_idle_pos", now );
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
		for ( i = 0; i < 3; i++ ) {
			pa_camPos[i] = pa_camFromPos[i] +
				( pa_camToPos[i] - pa_camFromPos[i] ) * s;
			pa_camLook[i] = pa_camFromLook[i] +
				( pa_camToLook[i] - pa_camFromLook[i] ) * s;
		}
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
25-35 s retail gap.  Characters/NPC threads are NOT here
(user sequencing: characters last).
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
	qboolean isProp;
	vec3_t propCenter;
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
		shader = PA_MeshShader( mesh );
		for ( tri = 0; tri + 2 < mesh->numIndices && num < maxSurfs; ) {
			int chunkTris = ( mesh->numIndices - tri ) / 3;
			paAmbSurf_t *as;
			int t, k;
			if ( chunkTris > 512 ) chunkTris = 512;
			as = &surfs[num];
			memset( as, 0, sizeof( *as ) );
			as->surf = PA_AmbNewSurf( chunkTris * 3, chunkTris * 3 );
			as->shader = shader;
			as->srcPos = (float *)ri.Malloc(
				sizeof( float ) * chunkTris * 9 );
			as->srcNrm = (float *)ri.Malloc(
				sizeof( float ) * chunkTris * 9 );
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
					dv->lightmap[0] = dv->st[0];
					dv->lightmap[1] = dv->st[1];
					as->surf->indexes[t * 3 + k] = t * 3 + k;
					VectorAdd( as->propCenter,
						&as->srcPos[o], as->propCenter );
				}
			}
			VectorScale( as->propCenter,
				1.0f / ( chunkTris * 3 ), as->propCenter );
			tri += chunkTris * 3;
			num++;
		}
		ri.Printf( PRINT_ALL,
			"PA_ShellAmb: plane mesh %s verts=%i tris=%i "
			"bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f) prop=%i\n",
			mesh->name, mesh->numVerts, mesh->numIndices / 3,
			mesh->mins[0], mesh->mins[1], mesh->mins[2],
			mesh->maxs[0], mesh->maxs[1], mesh->maxs[2],
			strstr( mesh->name, "prop" ) ? 1 : 0 );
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
			float d;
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
			d = dv->normal[0] * pa_toSun[0] +
				dv->normal[1] * pa_toSun[1] +
				dv->normal[2] * pa_toSun[2];
			if ( d < 0.0f ) d = 0.0f;
			for ( ch = 0; ch < 3; ch++ ) {
				dv->color[ch] = PA_Graded(
					pa_ambient[ch] + pa_sunColor[ch] * d,
					ch );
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
}
