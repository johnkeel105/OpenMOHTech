/*
===========================================================================
Pacific Assault external .xmat parser/cache.  See pa_xmat.h.
Clean-room: schema and stage semantics measured from retail data
(MATERIALS.md, XMAT_RESOLUTION.md, DX9_RENDERER.md); no EA code.
Compiled into qcommon and, behind pa_shim.h, into renderergl1
(bridge A, same as pa_wld/pa_gr2) so the renderer copy of pa_gr2
resolves external materials without an ABI change.
===========================================================================
*/

#ifdef PA_RENDERER_SHIM
#include "../renderergl1/pa_shim.h"
#else
#include "qcommon.h"
#endif
#include "pa_xmat.h"

#define PA_XMAT_MAX_CACHE 1024

static paXMatDef_t *pa_xmatCache[PA_XMAT_MAX_CACHE];
static int pa_xmatCount;
static char pa_xmatMisses[PA_XMAT_MAX_CACHE][PA_XMAT_MAX_PATH];
static int pa_xmatMissCount;

/* PROP value within [begin,end): name="prop" ...>value<
   (same walker family as pa_gr2's PA_XmlProp; kept local so this
   file stands alone in both builds). */
static qboolean PA_XMatXmlProp( const char *begin, const char *end,
		const char *prop, char *out, int outSize ) {
	char pat[96];
	const char *p;
	Com_sprintf( pat, sizeof( pat ), "name=\"%s\"", prop );
	p = strstr( begin, pat );
	if ( !p || p >= end ) return qfalse;
	p = strchr( p, '>' );
	if ( !p || p >= end ) return qfalse;
	p++;
	{
		const char *q = strchr( p, '<' );
		int len;
		if ( !q || q > end ) q = end;
		len = (int)( q - p );
		while ( len > 0 && ( p[0] == ' ' || p[0] == '\t' ||
				p[0] == '\n' || p[0] == '\r' || p[0] == '"' ) ) {
			p++; len--;
		}
		while ( len > 0 && ( p[len-1] == ' ' || p[len-1] == '\t' ||
				p[len-1] == '\n' || p[len-1] == '\r' ||
				p[len-1] == '"' ) ) len--;
		if ( len >= outSize ) len = outSize - 1;
		memcpy( out, p, len );
		out[len] = '\0';
	}
	return qtrue;
}

static int PA_XMatXmlInt( const char *begin, const char *end,
		const char *prop, int fallback ) {
	char buf[32];
	if ( PA_XMatXmlProp( begin, end, prop, buf, sizeof( buf ) ) )
		return atoi( buf );
	return fallback;
}

static float PA_XMatXmlFloat( const char *begin, const char *end,
		const char *prop, float fallback ) {
	char buf[32];
	if ( PA_XMatXmlProp( begin, end, prop, buf, sizeof( buf ) ) )
		return (float)atof( buf );
	return fallback;
}

static void PA_XMatNormalize( char *path ) {
	int i;
	for ( i = 0; path[i]; i++ ) {
		if ( path[i] == '\\' ) path[i] = '/';
	}
}

static const char *PA_XMatStageTex( const paXMatDef_t *def, int stageId ) {
	int i;
	for ( i = 0; i < def->numStages; i++ ) {
		if ( def->stages[i].stageId == stageId )
			return def->stages[i].texture;
	}
	return NULL;
}

static void PA_XMatSetRole( char *dst, const char *src ) {
	if ( src && src[0] )
		Q_strncpyz( dst, src, PA_XMAT_MAX_PATH );
}

static qboolean PA_XMatIsNormalTex( const char *tex ) {
	return Q_stristr( tex, "_nm." ) || Q_stristr( tex, "_nm_" ) ||
		Q_stristr( tex, "/nm/" ) || Q_stristr( tex, "normal" );
}

/* Stage-role resolution per the measured table in pa_xmat.h. */
static void PA_XMatResolveStages( paXMatDef_t *def ) {
	const char *meta = def->metamaterial;
	int i;

	if ( !Q_stricmp( meta, "bumpmap" ) ||
			!Q_stricmp( meta, "bumpmap_lit" ) ||
			!Q_stricmp( meta, "bumpmap_lit_lightmap" ) ||
			!Q_stricmp( meta, "metallic_lit_20" ) ||
			!Q_stricmp( meta, "skin" ) ||
			!Q_stricmp( meta, "clothes" ) ||
			!Q_stricmp( meta, "clothes_highend" ) ||
			!Q_stricmp( meta, "view_dep_billboard_bumpmap" ) ) {
		PA_XMatSetRole( def->normal, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 3 ) );
		if ( !Q_stricmp( meta, "metallic_lit_20" ) )
			PA_XMatSetRole( def->env, PA_XMatStageTex( def, 1 ) );
		if ( Q_stristr( meta, "lightmap" ) )
			PA_XMatSetRole( def->lightmap,
				PA_XMatStageTex( def, 2 ) );
	} else if ( !Q_stricmp( meta, "ocean" ) ||
			!Q_stricmp( meta, "ocean_shore" ) ||
			!Q_stricmp( meta, "ocean_fft" ) ||
			!Q_stricmp( meta, "ocean_lowend" ) ) {
		/* colour comes from Deep/Shallow consts; stage 3 is
		   the shore/mask texture, not a diffuse */
		PA_XMatSetRole( def->normal, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->env, PA_XMatStageTex( def, 1 ) );
		PA_XMatSetRole( def->mask, PA_XMatStageTex( def, 3 ) );
	} else if ( !Q_stricmp( meta, "River" ) ||
			!Q_stricmp( meta, "LakeWaterMeta" ) ) {
		PA_XMatSetRole( def->normal, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 1 ) );
		PA_XMatSetRole( def->env, PA_XMatStageTex( def, 3 ) );
	} else if ( !Q_stricmp( meta, "reflective_water" ) ) {
		PA_XMatSetRole( def->normal, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 1 ) );
		PA_XMatSetRole( def->env, PA_XMatStageTex( def, 2 ) );
		PA_XMatSetRole( def->mask, PA_XMatStageTex( def, 4 ) );
	} else if ( !Q_stricmp( meta, "default_prelit_alphamask" ) ||
			!Q_stricmp( meta, "default_prelit_alphamask_projtex" ) ) {
		PA_XMatSetRole( def->mask, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 2 ) );
	} else if ( !Q_stricmp( meta, "uvscroll_alphamask" ) ||
			!Q_stricmp( meta, "uvscroll_alphamask_lit" ) ||
			!Q_stricmp( meta, "uvscroll_alphamask" ) ) {
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->mask, PA_XMatStageTex( def, 1 ) );
	} else if ( !Q_stricmp( meta, "eyes" ) ) {
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->env, PA_XMatStageTex( def, 1 ) );
	} else if ( !Q_stricmp( meta, "metallic_lit_11" ) ) {
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->env, PA_XMatStageTex( def, 1 ) );
	} else if ( Q_stristr( meta, "lightmap" ) ) {
		PA_XMatSetRole( def->diffuse, PA_XMatStageTex( def, 0 ) );
		PA_XMatSetRole( def->lightmap, PA_XMatStageTex( def, 2 ) );
	} else {
		/* default_lit & friends: single stage is diffuse;
		   two-stage carries normal 0 (_nm) + diffuse 1
		   (hellcat, p38, playerarms -- measured) */
		const char *s0 = PA_XMatStageTex( def, 0 );
		const char *s1 = PA_XMatStageTex( def, 1 );
		if ( s0 && s1 && PA_XMatIsNormalTex( s0 ) ) {
			PA_XMatSetRole( def->normal, s0 );
			PA_XMatSetRole( def->diffuse, s1 );
		} else {
			PA_XMatSetRole( def->diffuse, s0 );
		}
	}

	/* Fallback: first stage that cannot be a normal/LUT/fresnel/
	   runtime target.  Keeps unknown templates textured. */
	if ( !def->diffuse[0] &&
			Q_stricmp( meta, "ocean" ) &&
			Q_stricmp( meta, "ocean_shore" ) &&
			Q_stricmp( meta, "ocean_fft" ) &&
			Q_stricmp( meta, "collision_debug" ) ) {
		for ( i = 0; i < def->numStages; i++ ) {
			const char *tex = def->stages[i].texture;
			if ( !tex[0] || tex[0] == '<' ) continue;
			if ( PA_XMatIsNormalTex( tex ) ) continue;
			if ( Q_stristr( tex, "lut" ) ||
					Q_stristr( tex, "fresnel" ) ||
					Q_stristr( tex, "cubemap" ) ) continue;
			PA_XMatSetRole( def->diffuse, tex );
			break;
		}
	}

	/* placeholder diffuse (NPC skins swap via .hag at runtime):
	   flat fallback beats purple, same rule as embedded */
	if ( Q_stristr( def->diffuse, "notexture" ) ||
			PA_XMatIsNormalTex( def->diffuse ) ) {
		def->diffuse[0] = '\0';
	}
}

/* Lift authored animation parameters out of the const registers. */
static void PA_XMatResolveConsts( paXMatDef_t *def ) {
	int i;
	def->throb = !Q_stricmp( def->metamaterial, "throbbing" );
	for ( i = 0; i < def->numConsts; i++ ) {
		const paXMatConst_t *c = &def->consts[i];
		if ( Q_stristr( c->description, "UV Scroll Speed" ) ||
				Q_stristr( c->description,
					"UV Translate Speed" ) ) {
			def->uvScroll[0] = c->vector[0];
			def->uvScroll[1] = c->vector[1];
		} else if ( Q_stristr( c->description, "UV Rotate Speed" ) ||
				!Q_stricmp( c->description, "UV Speed" ) ) {
			def->uvRotateSpeed = c->vector[0];
		} else if ( def->throb && c->varType == 3 ) {
			/* throbbing consts ship with empty descriptions;
			   the colour register is the vec4 (1,0,0,1) */
			def->throbColor[0] = c->vector[0];
			def->throbColor[1] = c->vector[1];
			def->throbColor[2] = c->vector[2];
		}
	}
}

static qboolean PA_XMatParse( const char *path, const char *xml,
		paXMatDef_t *def ) {
	const char *end = xml + strlen( xml );
	const char *p;
	memset( def, 0, sizeof( *def ) );
	Q_strncpyz( def->path, path, sizeof( def->path ) );
	def->cullMode = -1;
	def->fogEnable = -1;
	if ( !strstr( xml, "class=\"Material\"" ) ) return qfalse;
	PA_XMatXmlProp( xml, end, "name_material", def->name,
		sizeof( def->name ) );
	PA_XMatXmlProp( xml, end, "name_metamaterial", def->metamaterial,
		sizeof( def->metamaterial ) );
	def->alphaBlend = PA_XMatXmlInt( xml, end, "alpha_blend_func", 0 );
	def->alphaTest = PA_XMatXmlInt( xml, end, "alpha_test_enable", 0 );
	def->alphaRef = PA_XMatXmlInt( xml, end, "alpha_ref", 128 );
	def->cullMode = PA_XMatXmlInt( xml, end, "cull_mode", -1 );
	def->fogEnable = PA_XMatXmlInt( xml, end, "fog_enable", -1 );
	def->sortKey = PA_XMatXmlInt( xml, end, "sortkey", 0 );
	def->specular = PA_XMatXmlFloat( xml, end, "specular", 0.0f );
	def->validStages = PA_XMatXmlInt( xml, end,
		"valid_texture_stages", 0 );

	p = xml;
	while ( def->numStages < PA_XMAT_MAX_STAGES &&
			( p = strstr( p, "class=\"TextureStage\"" ) ) != NULL ) {
		const char *send = strstr( p + 20, "class=\"TextureStage\"" );
		paXMatStage_t *stage = &def->stages[def->numStages];
		if ( !send ) send = end;
		stage->stageId = PA_XMatXmlInt( p, send, "stage_id",
			def->numStages );
		stage->texture[0] = '\0';
		PA_XMatXmlProp( p, send, "name_texture", stage->texture,
			sizeof( stage->texture ) );
		PA_XMatNormalize( stage->texture );
		def->numStages++;
		p += 20;
	}

	p = xml;
	while ( def->numConsts < PA_XMAT_MAX_CONSTS &&
			( p = strstr( p,
				"class=\"ConstantRegisterVariable\"" ) )
				!= NULL ) {
		const char *cend = strstr( p + 32,
			"class=\"ConstantRegisterVariable\"" );
		const char *vec;
		paXMatConst_t *c = &def->consts[def->numConsts];
		char buf[64];
		int k;
		if ( !cend ) cend = end;
		/* consts precede textures in the file; stop at the
		   textures list so a later block cannot bleed in */
		{
			const char *tex = strstr( p, "name=\"textures\"" );
			if ( tex && tex < cend ) cend = tex;
		}
		c->description[0] = '\0';
		PA_XMatXmlProp( p, cend, "description", c->description,
			sizeof( c->description ) );
		/* "&amp;" in descriptions (Direction & Offset) */
		{
			char *amp = strstr( c->description, "&amp;" );
			if ( amp ) memmove( amp + 1, amp + 5,
				strlen( amp + 5 ) + 1 );
		}
		c->reg = PA_XMatXmlInt( p, cend, "const_register", -1 );
		c->varType = PA_XMatXmlInt( p, cend, "VariableType", 0 );
		c->functionType = PA_XMatXmlInt( p, cend, "function_type", 0 );
		c->floatValue = 0.0f;
		if ( PA_XMatXmlProp( p, cend, "float_value", buf,
				sizeof( buf ) ) )
			c->floatValue = (float)atof( buf );
		for ( k = 0; k < 4; k++ ) c->vector[k] = 0.0f;
		vec = strstr( p, "name=\"vector\"" );
		if ( vec && vec < cend ) {
			const char *q = vec;
			for ( k = 0; k < 4; k++ ) {
				q = strstr( q, "type=\"float\">" );
				if ( !q || q >= cend ) break;
				q += 13;
				c->vector[k] = (float)atof( q );
			}
		}
		def->numConsts++;
		p += 32;
	}

	PA_XMatResolveStages( def );
	PA_XMatResolveConsts( def );
	return qtrue;
}

static const paXMatDef_t *PA_XMatLoadPath( const char *path ) {
	int i;
	void *buf = NULL;
	long len;
	paXMatDef_t *def;
	for ( i = 0; i < pa_xmatCount; i++ ) {
		if ( !Q_stricmp( pa_xmatCache[i]->path, path ) )
			return pa_xmatCache[i];
	}
	for ( i = 0; i < pa_xmatMissCount; i++ ) {
		if ( !Q_stricmp( pa_xmatMisses[i], path ) ) return NULL;
	}
	len = FS_ReadFileEx( path, &buf, qtrue );
	if ( len <= 0 || !buf ) {
		if ( buf ) FS_FreeFile( buf );
		if ( pa_xmatMissCount < PA_XMAT_MAX_CACHE ) {
			Q_strncpyz( pa_xmatMisses[pa_xmatMissCount++], path,
				PA_XMAT_MAX_PATH );
		}
		return NULL;
	}
	def = (paXMatDef_t *)Z_Malloc( sizeof( paXMatDef_t ) );
	if ( !PA_XMatParse( path, (const char *)buf, def ) ) {
		Com_Printf( S_COLOR_YELLOW
			"PA_XMat: %s: not a Material, ignored\n", path );
		Z_Free( def );
		FS_FreeFile( buf );
		if ( pa_xmatMissCount < PA_XMAT_MAX_CACHE ) {
			Q_strncpyz( pa_xmatMisses[pa_xmatMissCount++], path,
				PA_XMAT_MAX_PATH );
		}
		return NULL;
	}
	FS_FreeFile( buf );
	if ( pa_xmatCount < PA_XMAT_MAX_CACHE ) {
		pa_xmatCache[pa_xmatCount++] = def;
	}
	return def;
}

const paXMatDef_t *PA_XMat_Load( const char *nameOrPath ) {
	char path[PA_XMAT_MAX_PATH];
	const paXMatDef_t *def;
	int len;
	if ( !nameOrPath || !nameOrPath[0] ) return NULL;
	Q_strncpyz( path, nameOrPath, sizeof( path ) );
	PA_XMatNormalize( path );
	len = strlen( path );
	/* explicit path forms first */
	if ( len > 5 && !Q_stricmp( path + len - 5, ".xmat" ) ) {
		def = PA_XMatLoadPath( path );
		if ( def ) return def;
		if ( !strchr( path, '/' ) ) {
			char alt[PA_XMAT_MAX_PATH];
			Com_sprintf( alt, sizeof( alt ), "materials/%s", path );
			return PA_XMatLoadPath( alt );
		}
		return NULL;
	}
	if ( strchr( path, '/' ) ) {
		char alt[PA_XMAT_MAX_PATH];
		Com_sprintf( alt, sizeof( alt ), "%s.xmat", path );
		def = PA_XMatLoadPath( alt );
		if ( def ) return def;
	}
	/* bare material name: materials/<name>.xmat is the retail
	   convention (shellmetal, CARD_MAN_FRONT, ...) */
	{
		char alt[PA_XMAT_MAX_PATH];
		const char *base = strrchr( path, '/' );
		base = base ? base + 1 : path;
		Com_sprintf( alt, sizeof( alt ), "materials/%s.xmat", base );
		return PA_XMatLoadPath( alt );
	}
}

const paXMatConst_t *PA_XMat_FindConst( const paXMatDef_t *def,
		const char *descriptionSubstring ) {
	int i;
	if ( !def || !descriptionSubstring ) return NULL;
	for ( i = 0; i < def->numConsts; i++ ) {
		if ( Q_stristr( def->consts[i].description,
				descriptionSubstring ) )
			return &def->consts[i];
	}
	return NULL;
}

int PA_XMat_Census( void ) {
	char **list;
	int num = 0, i, parsed = 0, withDiffuse = 0, consts = 0;
	/* metamaterial tally, small fixed table */
	struct { char meta[64]; int count; } tally[64];
	int nTally = 0;
#ifdef PA_RENDERER_SHIM
	list = ri.FS_ListFiles( "materials", ".xmat", &num );
#else
	list = FS_ListFiles( "materials", ".xmat", qtrue, &num );
#endif
	if ( !list || num <= 0 ) {
		Com_Printf( "PA_XMat census: no materials/*.xmat visible\n" );
		return 0;
	}
	for ( i = 0; i < num; i++ ) {
		char path[PA_XMAT_MAX_PATH];
		const paXMatDef_t *def;
		int j;
		if ( strchr( list[i], '/' ) )
			Q_strncpyz( path, list[i], sizeof( path ) );
		else
			Com_sprintf( path, sizeof( path ), "materials/%s",
				list[i] );
		def = PA_XMatLoadPath( path );
		if ( !def ) continue;
		parsed++;
		if ( def->diffuse[0] ) withDiffuse++;
		consts += def->numConsts;
		for ( j = 0; j < nTally; j++ ) {
			if ( !Q_stricmp( tally[j].meta, def->metamaterial ) )
				break;
		}
		if ( j == nTally && nTally < 64 ) {
			Q_strncpyz( tally[nTally].meta, def->metamaterial,
				sizeof( tally[nTally].meta ) );
			tally[nTally].count = 0;
			nTally++;
		}
		if ( j < 64 ) tally[j].count++;
	}
#ifdef PA_RENDERER_SHIM
	ri.FS_FreeFileList( list );
#else
	FS_FreeFileList( list );
#endif
	Com_Printf( "PA_XMat census: %i materials/*.xmat listed, %i parsed, "
		"%i with diffuse, %i const registers, %i metamaterials\n",
		num, parsed, withDiffuse, consts, nTally );
	{
		/* resolution probes: one per stage-semantics family,
		   proving name -> materials/<name>.xmat -> roles */
		static const char *probes[] = {
			"shellmetal", "thompson", "japanese_face",
			"CARD_MAN_FRONT", "2_1_smoke_column",
			"ammobox_us_throbbing", "0_1_ocean",
			"2_1_c2_waterflow", "alpha_test", NULL
		};
		int k;
		for ( k = 0; probes[k]; k++ ) {
			const paXMatDef_t *def = PA_XMat_Load( probes[k] );
			if ( def ) {
				Com_Printf( "PA_XMat probe: %s meta=%s "
					"diffuse=%s normal=%s env=%s mask=%s "
					"scroll=%g,%g rotate=%g throb=%i\n",
					probes[k], def->metamaterial,
					def->diffuse, def->normal, def->env,
					def->mask, def->uvScroll[0],
					def->uvScroll[1], def->uvRotateSpeed,
					def->throb );
			} else {
				Com_Printf( "PA_XMat probe: %s MISS\n",
					probes[k] );
			}
		}
	}
	for ( i = 0; i < nTally; i++ ) {
		Com_Printf( "PA_XMat census:   %i %s\n",
			tally[i].count, tally[i].meta );
	}
	return parsed;
}

void PA_XMat_ClearCache( void ) {
	int i;
	for ( i = 0; i < pa_xmatCount; i++ ) Z_Free( pa_xmatCache[i] );
	pa_xmatCount = 0;
	pa_xmatMissCount = 0;
}
