/*
===========================================================================
Pacific Assault external .xmat materials.

Embedded XMaterials inside .gr2 models cover the shell tent
(XMAT_RESOLUTION.md), but campaign/MP surfaces resolve through
external materials/<name>.xmat files: 489 in pak0, 577 unique paths
merged across all held paks (pak5 MP +87, pak9 +10, pak8 +3,
pak4 +1, overrides by later pak).  Same PERSISTENT XML schema as
the embedded definitions, plus const_register_variables carrying
the authored effect parameters (ocean colours, UV scroll speeds,
throbbing colour, ...).

Stage ids are semantic slots per metamaterial, measured from the
merged census (2026-12-14), not list order:
  bumpmap/bumpmap_lit/metallic_lit_20/skin/clothes/clothes_highend/
    view_dep_billboard_bumpmap   normal 0, diffuse 3
                                   (metallic env 1, skin LUTs 1/2)
  ocean/ocean_shore/ocean_fft    normal 0, reflect 1,
                                   fresnel_lut 2, mask 3
                                   (no diffuse texture; colour is
                                   the Deep/Shallow consts)
  River                          normal 0, diffuse 1, env 3
  LakeWaterMeta                  normal 0, diffuse 1, env 3
  reflective_water               normal 0, diffuse 1, env 2,
                                   falloff 3, mask 4
  default_prelit_alphamask       alpha mask 0, diffuse tile 2
  uvscroll_alphamask(_lit)       diffuse 0, mask 1
  eyes                           diffuse 0, env cubemap 1
  *lightmap*                     diffuse 0, lightmap 2
  default_lit two-stage          normal 0 (_nm), diffuse 1
  everything else                diffuse 0
Fallback when the table misses: first stage that is not a normal
map (_nm), LUT, fresnel or <runtime target>.

Resolution order for a model material name: embedded definition
first (pa_gr2), then materials/<name>.xmat, then <name>.xmat /
<name> as a path.  Lookup keys by path, not name_material: only
389/492 name_material values equal the filename stem and 40 names
are duplicated (XMAT_RESOLUTION.md).
===========================================================================
*/
#ifndef PA_XMAT_H
#define PA_XMAT_H

#include "q_shared.h"

#define PA_XMAT_MAX_PATH 256
#define PA_XMAT_MAX_NAME 128
#define PA_XMAT_MAX_STAGES 8
#define PA_XMAT_MAX_CONSTS 16

typedef struct paXMatStage_s {
	int		stageId;
	char	texture[PA_XMAT_MAX_PATH];	// backslashes normalized
} paXMatStage_t;

typedef struct paXMatConst_s {
	char	description[96];	// may be empty (throbbing)
	int		reg;			// const_register
	int		varType;		// VariableType
	int		functionType;		// 1 = time-driven (throbbing)
	float	floatValue;
	float	vector[4];
} paXMatConst_t;

typedef struct paXMatDef_s {
	char	path[PA_XMAT_MAX_PATH];	// materials/<name>.xmat
	char	name[PA_XMAT_MAX_NAME];	// name_material
	char	metamaterial[64];
	/* resolved stage roles; empty string = absent */
	char	diffuse[PA_XMAT_MAX_PATH];
	char	lightmap[PA_XMAT_MAX_PATH];
	char	normal[PA_XMAT_MAX_PATH];
	char	env[PA_XMAT_MAX_PATH];
	char	mask[PA_XMAT_MAX_PATH];
	int		alphaBlend;		// alpha_blend_func
	int		alphaTest;		// alpha_test_enable
	int		alphaRef;		// alpha_ref (0-255)
	int		cullMode;		// cull_mode, -1 absent
	int		fogEnable;		// fog_enable, -1 absent
	int		sortKey;
	float		specular;		// authored specular prop (0 in all held .xmat)
	int		validStages;		// valid_texture_stages bitmask
	paXMatStage_t	stages[PA_XMAT_MAX_STAGES];
	int		numStages;
	paXMatConst_t	consts[PA_XMAT_MAX_CONSTS];
	int		numConsts;
	/* authored animation parameters lifted from consts, 0 = none */
	float	uvScroll[2];		// UV Scroll/Translate Speed
	float	uvRotateSpeed;		// UV Speed / UV Rotate Speed
	float	throbColor[3];		// throbbing colour const
	qboolean	throb;			// throbbing metamaterial
} paXMatDef_t;

/* Load by material name or path; cached (hits and misses).
   Returns NULL when no external .xmat exists for the name.
   One warning per unique miss is the caller's job: misses here
   are silent because most embedded names have no external twin. */
const paXMatDef_t *PA_XMat_Load( const char *nameOrPath );

/* Parse every materials/*.xmat visible in the filesystem, log
   counts by metamaterial, return number parsed.  Idempotent:
   results feed the same cache PA_XMat_Load uses. */
int PA_XMat_Census( void );

const paXMatConst_t *PA_XMat_FindConst( const paXMatDef_t *def,
		const char *descriptionSubstring );

void PA_XMat_ClearCache( void );

#endif // PA_XMAT_H
