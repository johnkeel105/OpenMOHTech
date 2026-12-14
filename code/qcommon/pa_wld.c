/*
===========================================================================
Pacific Assault .wld/.lum placement layer.  See pa_wld.h.

Hand-rolled, dependency-free parser for the regular PERSISTENT/PROP
XML serialization.  Tolerant by design: unknown classes/properties
are counted and skipped, malformed input warns and aborts the load
without crashing, missing .gr2 models warn once per unique model.
===========================================================================
*/

#ifdef PA_RENDERER_SHIM
#include "../renderergl1/pa_shim.h"
#else
#include "qcommon.h"
#endif
#include "pa_wld.h"

#define PA_WLD_MAX_DEPTH 64
#define PA_WLD_MAX_OBJECTS 200000

/* ------------------------------------------------------------------ */
/* Generic DOM node: one XML element.                                  */
/* ------------------------------------------------------------------ */

typedef struct paNode_s {
	char			*tag;
	char			*className;	// PERSISTENT class attribute
	char			*name;		// PROP name attribute
	char			*type;		// PROP type attribute
	char			*text;		// character data (trimmed)
	struct paNode_s	**children;
	int				numChildren;
	int				maxChildren;
} paNode_t;

typedef struct {
	const char	*p;
	const char	*end;
	int			objects;
	qboolean	failed;
} paParser_t;

static char *PA_Strndup( const char *s, size_t len ) {
	char *out = (char *)Z_Malloc( (int)len + 1 );
	memcpy( out, s, len );
	out[len] = '\0';
	return out;
}

static void PA_FreeNode( paNode_t *node ) {
	int i;
	if ( !node ) {
		return;
	}
	for ( i = 0; i < node->numChildren; i++ ) {
		PA_FreeNode( node->children[i] );
	}
	if ( node->children ) Z_Free( node->children );
	if ( node->tag ) Z_Free( node->tag );
	if ( node->className ) Z_Free( node->className );
	if ( node->name ) Z_Free( node->name );
	if ( node->type ) Z_Free( node->type );
	if ( node->text ) Z_Free( node->text );
	Z_Free( node );
}

static void PA_SkipSpace( paParser_t *ps ) {
	while ( ps->p < ps->end && ( *ps->p == ' ' || *ps->p == '\t' ||
			*ps->p == '\r' || *ps->p == '\n' ) ) {
		ps->p++;
	}
}

// Read an attribute value for key from a tag body [s,end); NULL if absent.
static char *PA_Attr( const char *s, const char *end, const char *key ) {
	size_t keyLen = strlen( key );
	const char *p = s;
	while ( p + keyLen < end ) {
		if ( !strncmp( p, key, keyLen ) && p[keyLen] == '=' &&
				p[keyLen + 1] == '"' ) {
			const char *v = p + keyLen + 2;
			const char *q = v;
			while ( q < end && *q != '"' ) q++;
			return PA_Strndup( v, (size_t)( q - v ) );
		}
		p++;
	}
	return NULL;
}

static paNode_t *PA_ParseElement( paParser_t *ps, int depth );

// Parse children/text until the matching close tag of `node`.
static void PA_ParseContent( paParser_t *ps, paNode_t *node, int depth ) {
	while ( !ps->failed && ps->p < ps->end ) {
		if ( *ps->p == '<' ) {
			if ( ps->p + 1 < ps->end && ps->p[1] == '/' ) {
				// close tag: consume through '>'
				while ( ps->p < ps->end && *ps->p != '>' ) ps->p++;
				if ( ps->p < ps->end ) ps->p++;
				return;
			}
			if ( ps->p + 1 < ps->end && ( ps->p[1] == '?' || ps->p[1] == '!' ) ) {
				while ( ps->p < ps->end && *ps->p != '>' ) ps->p++;
				if ( ps->p < ps->end ) ps->p++;
				continue;
			}
			{
				paNode_t *child = PA_ParseElement( ps, depth + 1 );
				if ( child ) {
					if ( node->numChildren >= node->maxChildren ) {
						int newMax = node->maxChildren ? node->maxChildren * 2 : 8;
						paNode_t **grown = (paNode_t **)Z_Malloc(
							(int)( sizeof( *grown ) * newMax ) );
						if ( node->children ) {
							memcpy( grown, node->children,
								sizeof( *grown ) * node->numChildren );
							Z_Free( node->children );
						}
						node->children = grown;
						node->maxChildren = newMax;
					}
					node->children[node->numChildren++] = child;
				}
			}
		} else {
			// character data up to next tag; keep first non-empty run
			const char *s = ps->p;
			const char *e;
			while ( ps->p < ps->end && *ps->p != '<' ) ps->p++;
			e = ps->p;
			while ( s < e && ( *s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' ) ) s++;
			while ( e > s && ( e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n' ) ) e--;
			if ( e > s && !node->text ) {
				node->text = PA_Strndup( s, (size_t)( e - s ) );
			}
		}
	}
	if ( ps->p >= ps->end && depth > 0 ) {
		ps->failed = qtrue;	// truncated
	}
}

static paNode_t *PA_ParseElement( paParser_t *ps, int depth ) {
	const char *tagStart, *tagEnd, *p;
	paNode_t *node;
	qboolean selfClose = qfalse;

	if ( depth > PA_WLD_MAX_DEPTH || ps->p >= ps->end || *ps->p != '<' ) {
		ps->failed = qtrue;
		return NULL;
	}
	ps->p++;	// '<'
	tagStart = ps->p;
	while ( ps->p < ps->end && *ps->p != '>' ) ps->p++;
	if ( ps->p >= ps->end ) {
		ps->failed = qtrue;
		return NULL;
	}
	tagEnd = ps->p;
	ps->p++;	// '>'
	if ( tagEnd > tagStart && tagEnd[-1] == '/' ) {
		selfClose = qtrue;
		tagEnd--;
	}

	node = (paNode_t *)Z_Malloc( sizeof( *node ) );
	p = tagStart;
	while ( p < tagEnd && *p != ' ' && *p != '\t' ) p++;
	node->tag = PA_Strndup( tagStart, (size_t)( p - tagStart ) );
	node->className = PA_Attr( tagStart, tagEnd, "class" );
	node->name = PA_Attr( tagStart, tagEnd, "name" );
	node->type = PA_Attr( tagStart, tagEnd, "type" );

	if ( !strcmp( node->tag, "PERSISTENT" ) ) {
		if ( ++ps->objects > PA_WLD_MAX_OBJECTS ) {
			ps->failed = qtrue;
		}
	}

	if ( !selfClose ) {
		PA_ParseContent( ps, node, depth );
	}
	if ( ps->failed ) {
		PA_FreeNode( node );
		return NULL;
	}
	return node;
}

static paNode_t *PA_ParseDocument( const char *data, long length, int *objects ) {
	paParser_t ps;
	paNode_t *root;
	ps.p = data;
	ps.end = data + length;
	ps.objects = 0;
	ps.failed = qfalse;
	PA_SkipSpace( &ps );
	root = PA_ParseElement( &ps, 0 );
	if ( objects ) {
		*objects = ps.objects;
	}
	if ( ps.failed ) {
		PA_FreeNode( root );
		return NULL;
	}
	return root;
}

/* ------------------------------------------------------------------ */
/* Instance extraction                                                 */
/* ------------------------------------------------------------------ */

static paWldInstance_t	*pa_instances;
static int				pa_numInstances;
static int				pa_maxInstances;
static paWldLightOverride_t *pa_overrides;
static int				pa_numOverrides;
static int				pa_maxOverrides;
static char				pa_terrainFile[MAX_QPATH];
static char				pa_loadedMap[MAX_QPATH];
static paWldGlobalLight_t pa_globalLight;
static const char *PA_PropText( const paNode_t *node, const char *name );
static int PA_ParseFloats( const char *text, float *out, int count );

static void PA_ParseGlobalLight( const paNode_t *node,
		const char *ambientProp, const char *colorProp,
		const char *dirProp ) {
	float v[4] = { 0, 0, 0, 0 };
	if ( PA_ParseFloats( PA_PropText( node, ambientProp ), v, 4 ) == 4 ) {
		pa_globalLight.ambient[0] = v[1];
		pa_globalLight.ambient[1] = v[2];
		pa_globalLight.ambient[2] = v[3];
		pa_globalLight.valid = qtrue;
	}
	if ( PA_ParseFloats( PA_PropText( node, colorProp ), v, 4 ) == 4 ) {
		pa_globalLight.sunColor[0] = v[1];
		pa_globalLight.sunColor[1] = v[2];
		pa_globalLight.sunColor[2] = v[3];
	}
	PA_ParseFloats( PA_PropText( node, dirProp ),
		pa_globalLight.sunDirection, 3 );
}

static paWldInstance_t *PA_AddInstance( const char *className ) {
	paWldInstance_t *inst;
	int i;
	if ( pa_numInstances >= pa_maxInstances ) {
		int newMax = pa_maxInstances ? pa_maxInstances * 2 : 256;
		paWldInstance_t *grown = (paWldInstance_t *)Z_Malloc(
			(int)( sizeof( *grown ) * newMax ) );
		if ( pa_instances ) {
			memcpy( grown, pa_instances, sizeof( *grown ) * pa_numInstances );
			Z_Free( pa_instances );
		}
		pa_instances = grown;
		pa_maxInstances = newMax;
	}
	inst = &pa_instances[pa_numInstances++];
	memset( inst, 0, sizeof( *inst ) );
	Q_strncpyz( inst->className, className ? className : "", sizeof( inst->className ) );
	for ( i = 0; i < 16; i++ ) {
		inst->matrix[i] = ( i % 5 == 0 ) ? 1.0f : 0.0f;
	}
	inst->quat[3] = 1.0f;
	inst->scale = 1.0f;
	return inst;
}

static const paNode_t *PA_FindProp( const paNode_t *node, const char *name ) {
	int i;
	for ( i = 0; i < node->numChildren; i++ ) {
		const paNode_t *child = node->children[i];
		if ( child->name && !strcmp( child->name, name ) ) {
			return child;
		}
	}
	return NULL;
}

static const char *PA_PropText( const paNode_t *node, const char *name ) {
	const paNode_t *prop = PA_FindProp( node, name );
	return ( prop && prop->text ) ? prop->text : NULL;
}

static int PA_PropInt( const paNode_t *node, const char *name, int fallback ) {
	const char *text = PA_PropText( node, name );
	return text ? atoi( text ) : fallback;
}

static float PA_PropFloat( const paNode_t *node, const char *name, float fallback ) {
	const char *text = PA_PropText( node, name );
	return text ? (float)atof( text ) : fallback;
}

// emb_string values are quoted: "\"models/.../x.gr2\""
static void PA_PropString( const paNode_t *node, const char *name,
		char *out, int outSize ) {
	const char *text = PA_PropText( node, name );
	size_t len;
	out[0] = '\0';
	if ( !text ) {
		return;
	}
	if ( text[0] == '"' ) {
		text++;
	}
	Q_strncpyz( out, text, outSize );
	len = strlen( out );
	if ( len && out[len - 1] == '"' ) {
		out[len - 1] = '\0';
	}
}

static int PA_ParseFloats( const char *text, float *out, int count ) {
	int i = 0;
	const char *p = text;
	if ( !text ) {
		return 0;
	}
	while ( i < count && *p ) {
		char *next = NULL;
		out[i] = (float)strtod( p, &next );
		if ( next == p ) {
			break;
		}
		p = next;
		i++;
	}
	return i;
}

static void PA_FillCommon( const paNode_t *node, paWldInstance_t *inst ) {
	inst->havoc = PA_PropInt( node, "havoc", 0 );
	inst->shadowFlags = PA_PropInt( node, "shadow_flags", 0 );
	inst->uniqueId = PA_PropInt( node, "uniqueid", 0 );
	inst->scale = PA_PropFloat( node, "scale", 1.0f );
	PA_PropString( node, "resource_reference",
		inst->resourceReference, sizeof( inst->resourceReference ) );
	PA_ParseFloats( PA_PropText( node, "world_pos" ), inst->origin, 3 );
	PA_ParseFloats( PA_PropText( node, "world_rot" ), inst->quat, 4 );
	PA_ParseFloats( PA_PropText( node, "world_min" ), inst->worldMin, 3 );
	PA_ParseFloats( PA_PropText( node, "world_max" ), inst->worldMax, 3 );
}

// Walk the DOM; returns via counters.  Unknown classes are counted.
typedef struct {
	int	objects;
	int	modelRefs;		// m_hagname/model_name props seen (incl. empty)
	int	unknownClasses;
	int	unknownProps;
} paStats_t;

static qboolean PA_IsKnownClass( const char *cls ) {
	static const char *known[] = {
		"WorldList", "WorldDB", "GlobalWorldInfo", "PGlobalLight",
		"OrientedClientEntityGroup", "NonOrientedClientEntityGroup",
		"GrannyPrefab", "WaterObjectDesc",
		"ConvexBrushList", "ConvexBrush", "ConvexBrushFace",
		"ConvexBrushFaceVertex",
		"LuminationFile", "InstanceMaterialOverride",
		NULL
	};
	int i;
	if ( !cls ) {
		return qfalse;
	}
	for ( i = 0; known[i]; i++ ) {
		if ( !strcmp( cls, known[i] ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void PA_Walk( const paNode_t *node, paStats_t *stats ) {
	int i;
	const char *cls = node->className;

	if ( node->tag && !strcmp( node->tag, "PERSISTENT" ) && cls ) {
		stats->objects++;
		if ( !PA_IsKnownClass( cls ) ) {
			stats->unknownClasses++;
		}

		if ( !strcmp( cls, "OrientedClientEntityGroup" ) ) {
			const paNode_t *transforms = PA_FindProp( node, "m_transforms" );
			int elements = PA_PropInt( node, "m_number_of_elements", 0 );
			int made = 0;
			stats->modelRefs++;
			if ( transforms ) {
				for ( i = 0; i < transforms->numChildren && made < elements; i++ ) {
					const paNode_t *t = transforms->children[i];
					paWldInstance_t *inst;
					if ( !t->type || strcmp( t->type, "MATRIX4" ) ) {
						stats->unknownProps++;
						continue;
					}
					inst = PA_AddInstance( cls );
					PA_FillCommon( node, inst );
					PA_PropString( node, "m_hagname", inst->model, sizeof( inst->model ) );
					if ( PA_ParseFloats( t->text, inst->matrix, 16 ) == 16 ) {
						inst->origin[0] = inst->matrix[12];
						inst->origin[1] = inst->matrix[13];
						inst->origin[2] = inst->matrix[14];
					}
					made++;
				}
			}
			if ( !made ) {
				paWldInstance_t *inst = PA_AddInstance( cls );
				PA_FillCommon( node, inst );
				PA_PropString( node, "m_hagname", inst->model, sizeof( inst->model ) );
			}
		} else if ( !strcmp( cls, "NonOrientedClientEntityGroup" ) ) {
			const paNode_t *positions = PA_FindProp( node, "m_positions" );
			int elements = PA_PropInt( node, "m_number_of_elements", 0 );
			int made = 0;
			stats->modelRefs++;
			if ( positions ) {
				for ( i = 0; i < positions->numChildren && made < elements; i++ ) {
					const paNode_t *t = positions->children[i];
					paWldInstance_t *inst;
					float v[4] = { 0, 0, 0, 0 };
					if ( !t->type || strcmp( t->type, "VECTOR4" ) ) {
						stats->unknownProps++;
						continue;
					}
					PA_ParseFloats( t->text, v, 4 );
					inst = PA_AddInstance( cls );
					PA_FillCommon( node, inst );
					PA_PropString( node, "m_hagname", inst->model, sizeof( inst->model ) );
					inst->origin[0] = v[0];
					inst->origin[1] = v[1];
					inst->origin[2] = v[2];
					inst->matrix[12] = v[0];
					inst->matrix[13] = v[1];
					inst->matrix[14] = v[2];
					made++;
				}
			}
			if ( !made ) {
				paWldInstance_t *inst = PA_AddInstance( cls );
				PA_FillCommon( node, inst );
				PA_PropString( node, "m_hagname", inst->model, sizeof( inst->model ) );
			}
		} else if ( !strcmp( cls, "GrannyPrefab" ) ||
				!strcmp( cls, "WaterObjectDesc" ) ) {
			paWldInstance_t *inst = PA_AddInstance( cls );
			stats->modelRefs++;
			PA_FillCommon( node, inst );
			PA_PropString( node, "model_name", inst->model, sizeof( inst->model ) );
			inst->matrix[12] = inst->origin[0];
			inst->matrix[13] = inst->origin[1];
			inst->matrix[14] = inst->origin[2];
		} else if ( !strcmp( cls, "GlobalWorldInfo" ) ) {
			PA_PropString( node, "m_TerrainFileName",
				pa_terrainFile, sizeof( pa_terrainFile ) );
			PA_ParseGlobalLight( node, "m_AmbientColor", "m_Color",
				"m_Direction" );
			PA_ParseFloats( PA_PropText( node, "m_InsetExtents1" ),
				pa_globalLight.insetExtents[0], 4 );
			PA_ParseFloats( PA_PropText( node, "m_InsetExtents2" ),
				pa_globalLight.insetExtents[1], 4 );
		} else if ( !strcmp( cls, "PGlobalLight" ) ) {
			PA_ParseGlobalLight( node, "AmbientColor", "Color",
				"Direction" );
		} else if ( !strcmp( cls, "InstanceMaterialOverride" ) ) {
			paWldLightOverride_t *ov;
			if ( pa_numOverrides >= pa_maxOverrides ) {
				int newMax = pa_maxOverrides ? pa_maxOverrides * 2 : 64;
				paWldLightOverride_t *grown = (paWldLightOverride_t *)Z_Malloc(
					(int)( sizeof( *grown ) * newMax ) );
				if ( pa_overrides ) {
					memcpy( grown, pa_overrides, sizeof( *grown ) * pa_numOverrides );
					Z_Free( pa_overrides );
				}
				pa_overrides = grown;
				pa_maxOverrides = newMax;
			}
			ov = &pa_overrides[pa_numOverrides++];
			memset( ov, 0, sizeof( *ov ) );
			PA_PropString( node, "material_name", ov->materialName, sizeof( ov->materialName ) );
			PA_PropString( node, "texture_name", ov->textureName, sizeof( ov->textureName ) );
			PA_PropString( node, "texture_stage", ov->textureStage, sizeof( ov->textureStage ) );
			ov->uniqueId = PA_PropInt( node, "unique_id", 0 );
		}
	}

	for ( i = 0; i < node->numChildren; i++ ) {
		PA_Walk( node->children[i], stats );
	}
}

/* ------------------------------------------------------------------ */
/* Public interface                                                    */
/* ------------------------------------------------------------------ */

void PA_Wld_Clear( void ) {
	if ( pa_instances ) Z_Free( pa_instances );
	if ( pa_overrides ) Z_Free( pa_overrides );
	pa_instances = NULL;
	pa_overrides = NULL;
	pa_numInstances = pa_maxInstances = 0;
	pa_numOverrides = pa_maxOverrides = 0;
	pa_terrainFile[0] = '\0';
	pa_loadedMap[0] = '\0';
	memset( &pa_globalLight, 0, sizeof( pa_globalLight ) );
}

int PA_Wld_NumInstances( void ) { return pa_numInstances; }
const paWldInstance_t *PA_Wld_GetInstances( void ) { return pa_instances; }
int PA_Wld_NumLightOverrides( void ) { return pa_numOverrides; }
const paWldLightOverride_t *PA_Wld_GetLightOverrides( void ) { return pa_overrides; }
const char *PA_Wld_TerrainFileName( void ) { return pa_terrainFile; }
const paWldGlobalLight_t *PA_Wld_GlobalLight( void ) {
	return &pa_globalLight;
}

// Parse one companion file; returns qfalse if absent/malformed.
static qboolean PA_LoadCompanion( const char *path, paStats_t *stats ) {
	void *buffer = NULL;
	long length;
	paNode_t *root;
	int objects = 0;

	length = FS_ReadFileEx( path, &buffer, qtrue );
	if ( length <= 0 || !buffer ) {
		return qfalse;
	}
	root = PA_ParseDocument( (const char *)buffer, length, &objects );
	FS_FreeFile( buffer );
	if ( !root ) {
		Com_Printf( S_COLOR_YELLOW "PA_Wld: %s is malformed/truncated, skipping\n", path );
		return qfalse;
	}
	memset( stats, 0, sizeof( *stats ) );
	PA_Walk( root, stats );
	PA_FreeNode( root );
	return qtrue;
}

int PA_Wld_LoadForMap( const char *mapName ) {
	char base[MAX_QPATH];
	char path[MAX_QPATH];
	char *dot;
	paStats_t stats;
	int i, j;
	int uniqueModels = 0;
	int missingModels = 0;

	if ( !mapName || !mapName[0] ) {
		return 0;
	}
	if ( !Q_stricmp( pa_loadedMap, mapName ) ) {
		return pa_numInstances;
	}
	PA_Wld_Clear();
	Q_strncpyz( pa_loadedMap, mapName, sizeof( pa_loadedMap ) );

	Q_strncpyz( base, mapName, sizeof( base ) );
	dot = strrchr( base, '.' );
	if ( dot ) {
		*dot = '\0';
	}

	Com_sprintf( path, sizeof( path ), "%s.wld", base );
	if ( !PA_LoadCompanion( path, &stats ) ) {
		// No .wld: Allied Assault map or missing data.  Silent no-op.
		return 0;
	}

	// Unique model census + one warning per missing unique model.
	for ( i = 0; i < pa_numInstances; i++ ) {
		paWldInstance_t *inst = &pa_instances[i];
		qboolean seen = qfalse;
		if ( !inst->model[0] ) {
			continue;
		}
		for ( j = 0; j < i; j++ ) {
			if ( !Q_stricmp( pa_instances[j].model, inst->model ) ) {
				seen = qtrue;
				inst->modelMissing = pa_instances[j].modelMissing;
				break;
			}
		}
		if ( !seen ) {
			fileHandle_t h = 0;
			long len;
			uniqueModels++;
			len = FS_FOpenFileRead( inst->model, &h, qtrue, qtrue );
			if ( len <= 0 ) {
				inst->modelMissing = qtrue;
				missingModels++;
				Com_Printf( S_COLOR_YELLOW
					"PA_Wld: model not found (placeholder, no-draw): %s\n",
					inst->model );
			} else {
				FS_FCloseFile( h );
			}
		}
	}

	Com_Printf( "PA_Wld: %s: %i objects, %i model refs, %i unique models "
		"(%i missing), %i instances, %i unknown classes, terrain '%s'\n",
		path, stats.objects, stats.modelRefs, uniqueModels,
		missingModels, pa_numInstances, stats.unknownClasses,
		pa_terrainFile );

	// Per-class instance counts.
	for ( i = 0; i < pa_numInstances; i++ ) {
		qboolean seen = qfalse;
		int count = 0;
		for ( j = 0; j < i; j++ ) {
			if ( !strcmp( pa_instances[j].className, pa_instances[i].className ) ) {
				seen = qtrue;
				break;
			}
		}
		if ( seen ) {
			continue;
		}
		for ( j = i; j < pa_numInstances; j++ ) {
			if ( !strcmp( pa_instances[j].className, pa_instances[i].className ) ) {
				count++;
			}
		}
		Com_Printf( "PA_Wld:   %s x%i\n", pa_instances[i].className, count );
	}

	// .lum shares the same serialization; optional.
	Com_sprintf( path, sizeof( path ), "%s.lum", base );
	if ( PA_LoadCompanion( path, &stats ) ) {
		Com_Printf( "PA_Wld: %s: %i objects, %i lightmap overrides\n",
			path, stats.objects, pa_numOverrides );
	}

	return pa_numInstances;
}
