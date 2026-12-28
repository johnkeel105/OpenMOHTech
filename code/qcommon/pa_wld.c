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
static paConvexBrush_t *pa_convex;
static int pa_numConvex;
static int pa_maxConvex;
/* WaterObjectDesc volumes, built from instances at map load:
   authored XY bounds + surface z (world_pos, as rendered). */
typedef struct {
	float mins[3];
	float maxs[3];
	float surfaceZ;
} paWaterVol_t;
static paWaterVol_t *pa_waterVols;
static int pa_numWaterVols;
static int pa_maxWaterVols;
static paWdbRecord_t *pa_wdb;
static int pa_numWdb;
static int pa_maxWdb;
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

/* ConvexBrush: faces prop -> ConvexBrushFace children, each with
   normal VECTOR3 + vertices -> ConvexBrushFaceVertex pos VECTOR3.
   materialName emb_string on the brush; havoc on the parent list
   (passed in by the walker via stats-independent global). */
static int pa_convexListHavoc;
static void PA_AddConvexBrush( const paNode_t *node ) {
	paConvexBrush_t *br;
	const paNode_t *faces;
	int i, j, k;
	if ( pa_numConvex >= pa_maxConvex ) {
		int newMax = pa_maxConvex ? pa_maxConvex * 2 : 64;
		paConvexBrush_t *grown = (paConvexBrush_t *)Z_Malloc(
			(int)( sizeof( *grown ) * newMax ) );
		if ( pa_convex ) {
			memcpy( grown, pa_convex,
				sizeof( *grown ) * pa_numConvex );
			Z_Free( pa_convex );
		}
		pa_convex = grown;
		pa_maxConvex = newMax;
	}
	br = &pa_convex[pa_numConvex++];
	memset( br, 0, sizeof( *br ) );
	PA_PropString( node, "materialName", br->materialName,
		sizeof( br->materialName ) );
	br->havoc = pa_convexListHavoc;
	br->isWater = ( Q_stristr( br->materialName, "water" ) ||
		Q_stristr( br->materialName, "ocean" ) ) ? qtrue : qfalse;
	for ( i = 0; i < 3; i++ ) {
		br->mins[i] = 1e30f;
		br->maxs[i] = -1e30f;
	}
	faces = PA_FindProp( node, "faces" );
	if ( !faces ) return;
	for ( i = 0; i < faces->numChildren; i++ ) {
		const paNode_t *face = faces->children[i];
		const paNode_t *verts;
		float normal[3] = { 0, 0, 0 };
		float first[3] = { 0, 0, 0 };
		qboolean haveFirst = qfalse;
		if ( !face->className ||
		     strcmp( face->className, "ConvexBrushFace" ) ) {
			continue;
		}
		PA_ParseFloats( PA_PropText( face, "normal" ), normal, 3 );
		verts = PA_FindProp( face, "vertices" );
		if ( verts ) {
			for ( j = 0; j < verts->numChildren; j++ ) {
				float pos[3] = { 0, 0, 0 };
				if ( PA_ParseFloats( PA_PropText(
					verts->children[j], "pos" ),
					pos, 3 ) != 3 ) {
					continue;
				}
				if ( !haveFirst ) {
					memcpy( first, pos, sizeof( first ) );
					haveFirst = qtrue;
				}
				br->numVerts++;
				for ( k = 0; k < 3; k++ ) {
					if ( pos[k] < br->mins[k] )
						br->mins[k] = pos[k];
					if ( pos[k] > br->maxs[k] )
						br->maxs[k] = pos[k];
				}
			}
		}
		if ( haveFirst &&
		     br->numFaces < PA_CONVEX_MAX_FACES ) {
			float *pl = br->planes[br->numFaces++];
			pl[0] = normal[0]; pl[1] = normal[1];
			pl[2] = normal[2];
			pl[3] = normal[0] * first[0] +
				normal[1] * first[1] +
				normal[2] * first[2];
		}
	}
}

int PA_Convex_NumBrushes( void ) { return pa_numConvex; }
const paConvexBrush_t *PA_Convex_GetBrushes( void ) { return pa_convex; }

int PA_Convex_PointContents( const float point[3] ) {
	int i, f, contents = 0;
	for ( i = 0; i < pa_numConvex; i++ ) {
		const paConvexBrush_t *br = &pa_convex[i];
		qboolean inside = br->numFaces > 0;
		if ( point[0] < br->mins[0] || point[0] > br->maxs[0] ||
		     point[1] < br->mins[1] || point[1] > br->maxs[1] ||
		     point[2] < br->mins[2] || point[2] > br->maxs[2] ) {
			continue;
		}
		for ( f = 0; f < br->numFaces && inside; f++ ) {
			const float *pl = br->planes[f];
			if ( pl[0] * point[0] + pl[1] * point[1] +
			     pl[2] * point[2] > pl[3] + 0.01f ) {
				inside = qfalse;
			}
		}
		if ( inside ) {
			contents |= br->isWater ? 0x20 /*CONTENTS_WATER*/
						: 1 /*CONTENTS_SOLID*/;
		}
	}
	return contents;
}

int PA_Water_NumVolumes( void ) { return pa_numWaterVols; }

/* Combined PA point contents for CM_PointContents: ConvexBrush
   volumes plus WaterObjectDesc water.  The ocean rectangle
   overlaps shoreline land, so a point under terrain that rises
   above the surface is land, not water; a point below the
   seabed inside the bounds still reads water (authored bounds
   are the only bottom retail gives us). */
int PA_PointContents( const float point[3] ) {
	int i, contents = PA_Convex_PointContents( point );
	for ( i = 0; i < pa_numWaterVols; i++ ) {
		const paWaterVol_t *w = &pa_waterVols[i];
		float ground;
		if ( point[0] < w->mins[0] || point[0] > w->maxs[0] ||
		     point[1] < w->mins[1] || point[1] > w->maxs[1] ||
		     point[2] > w->surfaceZ || point[2] < w->mins[2] ) {
			continue;
		}
		if ( PA_Terrain_HeightAt( point[0], point[1], &ground ) &&
		     ground > w->surfaceZ + 2.0f &&
		     point[2] < ground ) {
			continue;	/* land above the waterline */
		}
		contents |= 0x20;	/* CONTENTS_WATER */
		break;
	}
	return contents;
}

/* Swept box vs ConvexBrush volumes: box centre segment against
   each brush's planes expanded by the box support function
   (Cyrus-Beck).  Water volumes are not solid. */
int PA_SurfFromName( const char *name, int fallback ) {
	static const struct { const char *kw; int surf; } table[] = {
		{ "glass", SURF_GLASS }, { "window", SURF_GLASS },
		{ "sandbag", SURF_SAND }, { "sand", SURF_SAND },
		{ "metal", SURF_METAL }, { "steel", SURF_METAL },
		{ "iron", SURF_METAL }, { "tank", SURF_METAL },
		{ "vehicle", SURF_METAL }, { "truck", SURF_METAL },
		{ "jeep", SURF_METAL }, { "cannon", SURF_METAL },
		{ "mortar", SURF_METAL }, { "barrel", SURF_METAL },
		{ "drum", SURF_METAL }, { "plane", SURF_METAL },
		{ "aircraft", SURF_METAL }, { "gun", SURF_METAL },
		{ "rock", SURF_ROCK }, { "stone", SURF_ROCK },
		{ "concrete", SURF_ROCK }, { "bunker", SURF_ROCK },
		{ "pillbox", SURF_ROCK }, { "cliff", SURF_ROCK },
		{ "grass", SURF_GRASS }, { "foliage", SURF_FOLIAGE },
		{ "bush", SURF_FOLIAGE }, { "leaf", SURF_FOLIAGE },
		{ "fern", SURF_FOLIAGE }, { "plant", SURF_FOLIAGE },
		{ "weed", SURF_FOLIAGE }, { "vine", SURF_FOLIAGE },
		{ "bamboo", SURF_FOLIAGE }, { "shrub", SURF_FOLIAGE },
		{ "reed", SURF_FOLIAGE },
		{ "mud", SURF_MUD }, { "dirt", SURF_DIRT },
		{ "wood", SURF_WOOD }, { "crate", SURF_WOOD },
		{ "plank", SURF_WOOD }, { "pallet", SURF_WOOD },
		{ "hut", SURF_WOOD }, { "house", SURF_WOOD },
		{ "building", SURF_WOOD }, { "bridge", SURF_WOOD },
		{ "pier", SURF_WOOD }, { "dock", SURF_WOOD },
		{ "fence", SURF_WOOD }, { "pole", SURF_WOOD },
		{ "tree", SURF_WOOD }, { "palm", SURF_WOOD },
		{ "trunk", SURF_WOOD }, { "box", SURF_WOOD },
		{ NULL, 0 }
	};
	int i;
	if ( !name ) return fallback;
	for ( i = 0; table[i].kw; i++ ) {
		if ( Q_stristr( name, table[i].kw ) ) return table[i].surf;
	}
	return fallback;
}

qboolean PA_Convex_Trace( const float start[3], const float end[3],
		const float mins[3], const float maxs[3], float *fraction,
		float normal[3], qboolean *startsolid, qboolean *allsolid,
		int *surf ) {
	float centre[3], half[3], dir[3];
	float bestT = *fraction;
	const float *bestPlane = NULL;
	const paConvexBrush_t *bestBrush = NULL;
	int i, f;
	if ( !pa_numConvex ) return qfalse;
	for ( i = 0; i < 3; i++ ) {
		centre[i] = start[i] + ( mins[i] + maxs[i] ) * 0.5f;
		half[i] = ( maxs[i] - mins[i] ) * 0.5f;
		dir[i] = end[i] - start[i];
	}
	for ( i = 0; i < pa_numConvex; i++ ) {
		const paConvexBrush_t *br = &pa_convex[i];
		float tEnter = 0, tLeave = bestT;
		const float *enterPlane = NULL;
		qboolean ok = qtrue;
		if ( br->isWater || br->numFaces <= 0 ) continue;
		/* AABB reject (expanded by box) */
		if ( br->maxs[0] < centre[0] - half[0] &&
			 br->maxs[0] < centre[0] + dir[0] - half[0] ) continue;
		if ( br->mins[0] > centre[0] + half[0] &&
			 br->mins[0] > centre[0] + dir[0] + half[0] ) continue;
		if ( br->maxs[1] < centre[1] - half[1] &&
			 br->maxs[1] < centre[1] + dir[1] - half[1] ) continue;
		if ( br->mins[1] > centre[1] + half[1] &&
			 br->mins[1] > centre[1] + dir[1] + half[1] ) continue;
		if ( br->maxs[2] < centre[2] - half[2] &&
			 br->maxs[2] < centre[2] + dir[2] - half[2] ) continue;
		if ( br->mins[2] > centre[2] + half[2] &&
			 br->mins[2] > centre[2] + dir[2] + half[2] ) continue;
		for ( f = 0; f < br->numFaces; f++ ) {
			const float *pl = br->planes[f];
			float support = fabsf( pl[0] ) * half[0] +
				fabsf( pl[1] ) * half[1] +
				fabsf( pl[2] ) * half[2];
			float dist0 = pl[0]*centre[0] + pl[1]*centre[1] +
				pl[2]*centre[2] - ( pl[3] + support );
			float denom = pl[0]*dir[0] + pl[1]*dir[1] +
				pl[2]*dir[2];
			if ( denom < -0.000001f ) {
				float t = -dist0 / denom;
				if ( t > tEnter ) {
					tEnter = t;
					enterPlane = pl;
				}
			} else if ( denom > 0.000001f ) {
				float t = -dist0 / denom;
				if ( t < tLeave ) tLeave = t;
			} else if ( dist0 > 0 ) {
				ok = qfalse;
				break;
			}
			if ( tEnter > tLeave ) { ok = qfalse; break; }
		}
		if ( !ok || tEnter > bestT ) continue;
		if ( tEnter <= 0 ) {
			/* Starting inside the expanded brush.  If the
			   segment leaves within this trace it is an
			   escape: do not flag startsolid, or pmove
			   treats a successful escape as stuck (the
			   startsolid leak).  Only a segment that stays
			   inside for the whole trace is allsolid. */
			if ( tLeave >= bestT && bestT > 0 ) {
				/* Blocked, but no allsolid/startsolid:
				   those send PM_GroundTrace into the
				   jitter-and-give-up path and the player
				   sticks inside squared brush areas that
				   overlap the ground (v.09).  Fraction-0
				   up-normal reads as ground; leaving the
				   brush stays free via the escape above. */
				*fraction = 0;
				normal[0] = normal[1] = 0;
				normal[2] = 1;
				return qtrue;
			}
			continue;
		}
		bestT = tEnter;
		bestPlane = enterPlane;
		bestBrush = br;
	}
	if ( !bestPlane ) return qfalse;
	*fraction = bestT;
	if ( surf ) *surf = PA_SurfFromName(
		bestBrush ? bestBrush->materialName : NULL, SURF_ROCK );
	normal[0] = bestPlane[0];
	normal[1] = bestPlane[1];
	normal[2] = bestPlane[2];
	return qtrue;
}

/* .wdb DBRecord tree walk (separate from PA_Walk: records nest
   through children props and carry no model instances). */
static void PA_WdbWalk( const paNode_t *node, int depth ) {
	int i;
	if ( node->className && !strcmp( node->className, "DBRecord" ) ) {
		paWdbRecord_t *rec;
		const paNode_t *bv = PA_FindProp( node, "bounding_volumes" );
		const paNode_t *children = PA_FindProp( node, "children" );
		const paNode_t *anti = PA_FindProp( node, "antiportals" );
		if ( pa_numWdb >= pa_maxWdb ) {
			int newMax = pa_maxWdb ? pa_maxWdb * 2 : 256;
			paWdbRecord_t *grown = (paWdbRecord_t *)Z_Malloc(
				(int)( sizeof( *grown ) * newMax ) );
			if ( pa_wdb ) {
				memcpy( grown, pa_wdb,
					sizeof( *grown ) * pa_numWdb );
				Z_Free( pa_wdb );
			}
			pa_wdb = grown;
			pa_maxWdb = newMax;
		}
		rec = &pa_wdb[pa_numWdb++];
		memset( rec, 0, sizeof( *rec ) );
		rec->depth = depth;
		rec->flags = PA_PropInt( node, "flags", 0 );
		rec->index = PA_PropInt( node, "index", -1 );
		rec->visibleIndex = PA_PropInt( node, "visibleIndex", -1 );
		rec->isVisibilityRecord =
			PA_PropInt( node, "isVisibilityRecord", 0 ) != 0;
		rec->numChildren = children ? children->numChildren : 0;
		rec->numAntiportals = anti ? anti->numChildren : 0;
		if ( bv && bv->numChildren > 0 ) {
			/* first GeomAabb; union any extras */
			for ( i = 0; i < bv->numChildren; i++ ) {
				float mn[3] = { 0, 0, 0 };
				float mx[3] = { 0, 0, 0 };
				int a;
				PA_ParseFloats( PA_PropText(
					bv->children[i], "m_oMins" ), mn, 3 );
				PA_ParseFloats( PA_PropText(
					bv->children[i], "m_oMaxs" ), mx, 3 );
				for ( a = 0; a < 3; a++ ) {
					if ( i == 0 || mn[a] < rec->mins[a] )
						rec->mins[a] = mn[a];
					if ( i == 0 || mx[a] > rec->maxs[a] )
						rec->maxs[a] = mx[a];
				}
			}
		}
		if ( children ) {
			for ( i = 0; i < children->numChildren; i++ ) {
				PA_WdbWalk( children->children[i],
					depth + 1 );
			}
		}
		return;
	}
	for ( i = 0; i < node->numChildren; i++ ) {
		PA_WdbWalk( node->children[i], depth );
	}
}

int PA_Wdb_NumRecords( void ) { return pa_numWdb; }
const paWdbRecord_t *PA_Wdb_GetRecords( void ) { return pa_wdb; }

int PA_Wdb_PointQuery( const float point[3] ) {
	int i, best = -1;
	double bestVol = 0;
	for ( i = 0; i < pa_numWdb; i++ ) {
		const paWdbRecord_t *r = &pa_wdb[i];
		double vol;
		if ( point[0] < r->mins[0] || point[0] > r->maxs[0] ||
		     point[1] < r->mins[1] || point[1] > r->maxs[1] ||
		     point[2] < r->mins[2] || point[2] > r->maxs[2] ) {
			continue;
		}
		vol = (double)( r->maxs[0] - r->mins[0] ) *
			( r->maxs[1] - r->mins[1] ) *
			( r->maxs[2] - r->mins[2] );
		if ( best < 0 || vol < bestVol ) {
			best = i;
			bestVol = vol;
		}
	}
	return best;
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
			/* WaterObjectDesc carries no model; its surface
			   material (shell_start_ocean, wake_envmap, ...)
			   and type live in these props.  world_pos is the
			   volume CENTRE, not the surface: Wake's volume
			   is 15484 tall, centre z=-7674, surface near
			   worldMax. */
			PA_PropString( node, "material_name", inst->material,
				sizeof( inst->material ) );
			inst->waterType = PA_PropInt( node, "water_type", 0 );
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
			PA_ParseFloats( PA_PropText( node, "m_InsetExtents3" ),
				pa_globalLight.insetExtents[2], 4 );
		} else if ( !strcmp( cls, "PGlobalLight" ) ) {
			PA_ParseGlobalLight( node, "AmbientColor", "Color",
				"Direction" );
		} else if ( !strcmp( cls, "ConvexBrushList" ) ) {
			pa_convexListHavoc = PA_PropInt( node, "havoc", 0 );
		} else if ( !strcmp( cls, "ConvexBrush" ) ) {
			PA_AddConvexBrush( node );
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
/* Pacific .ter heightfield collision (basic)                          */
/*                                                                     */
/* Leaf patches are located by the same counts triple the renderer    */
/* uses (1536 indices, 289 verts, 3072 index bytes; TER_FORMAT.md)    */
/* and rasterized into a 1025x1025 height grid over the terrain         */
/* extents.  Where LOD patches overlap, the finest patch wins.        */
/* This is ground collision only: props/buildings still collide via   */
/* BSP brushes, and there is no Havok (physics-off strategy).          */
/* ------------------------------------------------------------------ */

#define PA_HF_N 1025
static float *pa_hfHeights;		/* PA_HF_N * PA_HF_N, world z */
static float pa_hfMins[2];
static float pa_hfCell;			/* world units per grid step */
static qboolean pa_hfValid;

static unsigned int PA_HfRd32( const byte *d, int off ) {
	return (unsigned int)d[off] | ( (unsigned int)d[off+1] << 8 ) |
		( (unsigned int)d[off+2] << 16 ) |
		( (unsigned int)d[off+3] << 24 );
}
static float PA_HfRdF( const byte *d, int off ) {
	unsigned int u = PA_HfRd32( d, off ); float f;
	memcpy( &f, &u, 4 ); return f;
}

static void PA_Terrain_ClearHeightfield( void ) {
	if ( pa_hfHeights ) Z_Free( pa_hfHeights );
	pa_hfHeights = NULL;
	pa_hfValid = qfalse;
}

static void PA_Terrain_LoadHeightfield( void ) {
	char path[MAX_QPATH];
	byte *d = NULL;
	long len;
	int off, patches = 0, filled = 0, i;
	float mins[3], scale[3], extent;
	short *span;	/* finest patch span per cell, local units */

	PA_Terrain_ClearHeightfield();
#ifdef PA_RENDERER_SHIM
	return;	/* renderer copy never traces */
#endif
	if ( !pa_terrainFile[0] ) return;
	Com_sprintf( path, sizeof( path ), "terrain/%s", pa_terrainFile );
	len = FS_ReadFile( path, (void **)&d );
	if ( len < 36 || !d || (int)PA_HfRd32( d, 0 ) != 127 ) {
		if ( d ) FS_FreeFile( d );
		return;
	}
	for ( i = 0; i < 3; i++ ) {
		mins[i] = PA_HfRdF( d, 4 + i * 4 );
		scale[i] = PA_HfRdF( d, 16 + i * 4 );
	}
	extent = 2048.0f * scale[0];
	if ( extent <= 0 || scale[1] <= 0 ) { FS_FreeFile( d ); return; }
	pa_hfMins[0] = mins[0];
	pa_hfMins[1] = mins[1];
	pa_hfCell = extent / ( PA_HF_N - 1 );
	pa_hfHeights = (float *)Z_Malloc(
		sizeof( float ) * PA_HF_N * PA_HF_N );
	span = (short *)Z_Malloc( sizeof( short ) * PA_HF_N * PA_HF_N );
	for ( i = 0; i < PA_HF_N * PA_HF_N; i++ ) {
		pa_hfHeights[i] = -1e30f;
		span[i] = 32767;
	}
	for ( off = 0; off + 12 + 4 + 289 * 36 <= len; off++ ) {
		const byte *idxp, *vertp;
		float v[289][3];
		float pmin[2], pmax[2];
		int patchSpan, t, gx0, gx1, gy0, gy1, gx, gy;
		int numIdx = (int)PA_HfRd32( d, off );
		int idxBytes = (int)PA_HfRd32( d, off + 8 );
		/* clipped patches ship <1536 indices (30/85 Bataan);
		   accepting only full patches left collision holes
		   exactly where the renderer had visual holes */
		if ( numIdx < 3 || numIdx > 1536 || numIdx % 3 != 0 ||
			 PA_HfRd32( d, off + 4 ) != 289 ||
			 idxBytes != numIdx * 2 ||
			 off + 12 + idxBytes + 4 + 289 * 36 > len ) {
			continue;
		}
		idxp = d + off + 12;
		vertp = idxp + idxBytes + 4;
		if ( PA_HfRd32( d, off + 12 + idxBytes ) != 289 * 36 ) continue;
		patches++;
		pmin[0] = pmin[1] = 1e30f;
		pmax[0] = pmax[1] = -1e30f;
		for ( i = 0; i < 289; i++ ) {
			const byte *vp = vertp + i * 36;
			v[i][0] = mins[0] + PA_HfRdF( vp, 0 ) * scale[0];
			v[i][1] = mins[1] + PA_HfRdF( vp, 4 ) * scale[1];
			v[i][2] = mins[2] + PA_HfRdF( vp, 8 ) * scale[2];
			if ( v[i][0] < pmin[0] ) pmin[0] = v[i][0];
			if ( v[i][1] < pmin[1] ) pmin[1] = v[i][1];
			if ( v[i][0] > pmax[0] ) pmax[0] = v[i][0];
			if ( v[i][1] > pmax[1] ) pmax[1] = v[i][1];
		}
		if ( pmin[0] < mins[0] - scale[0] ||
			 pmax[0] > mins[0] + 2049.0f * scale[0] ||
			 pmin[1] < mins[1] - scale[1] ||
			 pmax[1] > mins[1] + 2049.0f * scale[1] ) {
			continue;	/* byte-scan false hit */
		}
		patchSpan = (int)( ( pmax[0] - pmin[0] ) / scale[0] );
		if ( patchSpan < 1 ) patchSpan = 1;
		if ( patchSpan > 32766 ) patchSpan = 32766;
		gx0 = (int)( ( pmin[0] - pa_hfMins[0] ) / pa_hfCell );
		gx1 = (int)( ( pmax[0] - pa_hfMins[0] ) / pa_hfCell ) + 1;
		gy0 = (int)( ( pmin[1] - pa_hfMins[1] ) / pa_hfCell );
		gy1 = (int)( ( pmax[1] - pa_hfMins[1] ) / pa_hfCell ) + 1;
		if ( gx0 < 0 ) gx0 = 0;
		if ( gy0 < 0 ) gy0 = 0;
		if ( gx1 >= PA_HF_N ) gx1 = PA_HF_N - 1;
		if ( gy1 >= PA_HF_N ) gy1 = PA_HF_N - 1;
		for ( t = 0; t < numIdx; t += 3 ) {
			int ia = idxp[t*2] | ( idxp[t*2+1] << 8 );
			int ib = idxp[t*2+2] | ( idxp[t*2+3] << 8 );
			int ic = idxp[t*2+4] | ( idxp[t*2+5] << 8 );
			float denom;
			if ( ia >= 289 || ib >= 289 || ic >= 289 ) continue;
			denom = ( v[ib][1] - v[ic][1] ) * ( v[ia][0] - v[ic][0] ) +
				( v[ic][0] - v[ib][0] ) * ( v[ia][1] - v[ic][1] );
			if ( denom == 0 ) continue;
			/* per-triangle grid bbox (coarse patches are huge) */
			{
				float tminx = v[ia][0], tmaxx = v[ia][0];
				float tminy = v[ia][1], tmaxy = v[ia][1];
				if ( v[ib][0] < tminx ) tminx = v[ib][0];
				if ( v[ic][0] < tminx ) tminx = v[ic][0];
				if ( v[ib][0] > tmaxx ) tmaxx = v[ib][0];
				if ( v[ic][0] > tmaxx ) tmaxx = v[ic][0];
				if ( v[ib][1] < tminy ) tminy = v[ib][1];
				if ( v[ic][1] < tminy ) tminy = v[ic][1];
				if ( v[ib][1] > tmaxy ) tmaxy = v[ib][1];
				if ( v[ic][1] > tmaxy ) tmaxy = v[ic][1];
				gx0 = (int)( ( tminx - pa_hfMins[0] ) / pa_hfCell );
				gx1 = (int)( ( tmaxx - pa_hfMins[0] ) / pa_hfCell ) + 1;
				gy0 = (int)( ( tminy - pa_hfMins[1] ) / pa_hfCell );
				gy1 = (int)( ( tmaxy - pa_hfMins[1] ) / pa_hfCell ) + 1;
				if ( gx0 < 0 ) gx0 = 0;
				if ( gy0 < 0 ) gy0 = 0;
				if ( gx1 >= PA_HF_N ) gx1 = PA_HF_N - 1;
				if ( gy1 >= PA_HF_N ) gy1 = PA_HF_N - 1;
			}
			for ( gy = gy0; gy <= gy1; gy++ ) {
				float y = pa_hfMins[1] + gy * pa_hfCell;
				for ( gx = gx0; gx <= gx1; gx++ ) {
					float x = pa_hfMins[0] + gx * pa_hfCell;
					float wa = ( ( v[ib][1] - v[ic][1] ) * ( x - v[ic][0] ) +
						( v[ic][0] - v[ib][0] ) * ( y - v[ic][1] ) ) / denom;
					float wb = ( ( v[ic][1] - v[ia][1] ) * ( x - v[ic][0] ) +
						( v[ia][0] - v[ic][0] ) * ( y - v[ic][1] ) ) / denom;
					float wc = 1.0f - wa - wb;
					int cell;
					if ( wa < -0.001f || wb < -0.001f || wc < -0.001f ) {
						continue;
					}
					cell = gy * PA_HF_N + gx;
					if ( patchSpan <= span[cell] ) {
						if ( span[cell] == 32767 ) filled++;
						span[cell] = (short)patchSpan;
						pa_hfHeights[cell] = wa * v[ia][2] +
							wb * v[ib][2] + wc * v[ic][2];
					}
				}
			}
		}
	}
	Z_Free( span );
	FS_FreeFile( d );
	if ( patches > 0 && filled > 0 &&
		 filled < PA_HF_N * PA_HF_N ) {
		/* Fill holes (patch tiling does not cover the whole
		   extent: Bataan 77%): dilate nearest heights inward
		   so HeightAt never drops out mid-map and characters
		   do not fall through gaps at patch/extent edges. */
		int pass, remaining = PA_HF_N * PA_HF_N - filled;
		int holeFilled = 0;
		for ( pass = 0; pass < PA_HF_N && remaining > 0; pass++ ) {
			int gx, gy, progressed = 0;
			for ( gy = 0; gy < PA_HF_N; gy++ ) {
				for ( gx = 0; gx < PA_HF_N; gx++ ) {
					int cell = gy * PA_HF_N + gx;
					float sum = 0;
					int cnt = 0;
					if ( pa_hfHeights[cell] > -1e29f ) continue;
					if ( gx > 0 && pa_hfHeights[cell-1] > -1e29f ) { sum += pa_hfHeights[cell-1]; cnt++; }
					if ( gx+1 < PA_HF_N && pa_hfHeights[cell+1] > -1e29f ) { sum += pa_hfHeights[cell+1]; cnt++; }
					if ( gy > 0 && pa_hfHeights[cell-PA_HF_N] > -1e29f ) { sum += pa_hfHeights[cell-PA_HF_N]; cnt++; }
					if ( gy+1 < PA_HF_N && pa_hfHeights[cell+PA_HF_N] > -1e29f ) { sum += pa_hfHeights[cell+PA_HF_N]; cnt++; }
					if ( cnt ) {
						pa_hfHeights[cell] = sum / cnt;
						progressed++;
					}
				}
			}
			holeFilled += progressed;
			remaining -= progressed;
			if ( !progressed ) break;
		}
		Com_Printf( "PA_Terrain: hole-filled %i cells (%i passes)\n",
			holeFilled, pass );
	}
	if ( patches > 0 && filled > 0 ) {
		pa_hfValid = qtrue;
		Com_Printf( "PA_Terrain: heightfield %s patches=%i cells=%i/%i "
			"cell=%.0f\n", path, patches, filled,
			PA_HF_N * PA_HF_N, pa_hfCell );
	} else {
		PA_Terrain_ClearHeightfield();
	}
}

qboolean PA_Terrain_HasHeightfield( void ) { return pa_hfValid; }

qboolean PA_Terrain_HeightAt( float x, float y, float *height ) {
	float fx, fy;
	int gx, gy;
	float h00, h10, h01, h11;
	if ( !pa_hfValid ) return qfalse;
	fx = ( x - pa_hfMins[0] ) / pa_hfCell;
	fy = ( y - pa_hfMins[1] ) / pa_hfCell;
	/* Outside the terrain extent there is no heightfield
	   ground: clamping manufactured an invisible floor past
	   the edge (55 Bataan spawns east of the extent stood on
	   it).  BSP/COL floors carry movement out there.  One
	   cell of grace so edge samples still resolve. */
	if ( fx < -1 || fy < -1 ||
		fx > PA_HF_N || fy > PA_HF_N ) return qfalse;
	if ( fx < 0 ) fx = 0;
	if ( fy < 0 ) fy = 0;
	if ( fx > PA_HF_N - 1 ) fx = PA_HF_N - 1;
	if ( fy > PA_HF_N - 1 ) fy = PA_HF_N - 1;
	gx = (int)fx; gy = (int)fy;
	if ( gx >= PA_HF_N - 1 ) gx = PA_HF_N - 2;
	if ( gy >= PA_HF_N - 1 ) gy = PA_HF_N - 2;
	fx -= gx; fy -= gy;
	h00 = pa_hfHeights[gy * PA_HF_N + gx];
	h10 = pa_hfHeights[gy * PA_HF_N + gx + 1];
	h01 = pa_hfHeights[(gy + 1) * PA_HF_N + gx];
	h11 = pa_hfHeights[(gy + 1) * PA_HF_N + gx + 1];
	{
		/* weighted average of filled corners (holes are
		   filled at load; this is belt-and-braces) */
		float w[4], sum = 0, wsum = 0;
		float h[4];
		int i;
		h[0]=h00; h[1]=h10; h[2]=h01; h[3]=h11;
		w[0]=(1-fx)*(1-fy); w[1]=fx*(1-fy);
		w[2]=(1-fx)*fy;     w[3]=fx*fy;
		for ( i = 0; i < 4; i++ ) {
			if ( h[i] > -1e29f ) { sum += h[i]*w[i]; wsum += w[i]; }
		}
		if ( wsum <= 0 ) return qfalse;
		*height = sum / wsum;
	}
	return qtrue;
}

/* Ground height under a box footprint: 3x3 samples at 0.55x
   half-extents (inside the r=15 capsule pmove traces with;
   0.7x let the uphill corner sample snag on steep PA slopes).
   contact (optional) receives the argmax sample point: the
   surface actually touched, whose gradient is the hit normal. */
static qboolean PA_Terrain_GroundUnder( float x, float y,
		const float mins[3], const float maxs[3], float *height,
		float contact[2] ) {
	float best = -1e30f, bx = x, by = y;
	qboolean any = qfalse;
	int ix, iy;
	for ( iy = -1; iy <= 1; iy++ ) {
		for ( ix = -1; ix <= 1; ix++ ) {
			float h;
			float sx = x + ( ix < 0 ? mins[0] :
				ix > 0 ? maxs[0] : 0 ) * 0.55f;
			float sy = y + ( iy < 0 ? mins[1] :
				iy > 0 ? maxs[1] : 0 ) * 0.55f;
			if ( PA_Terrain_HeightAt( sx, sy, &h ) ) {
				any = qtrue;
				if ( h > best ) { best = h; bx = sx; by = sy; }
			}
		}
	}
	if ( any ) {
		*height = best;
		if ( contact ) { contact[0] = bx; contact[1] = by; }
	}
	return any;
}

static void PA_Terrain_NormalAt( float px, float py, float ground,
		float normal[3] ) {
	float hx0, hx1, hy0, hy1, inv;
	/* 16u baseline (was 4u): cell=8 heightfield noise made
	   4u gradients far steeper than the walked surface, so
	   pmove read walkable PA slopes as walls. */
	float e = pa_hfCell > 16.0f ? pa_hfCell : 16.0f;
	if ( !PA_Terrain_HeightAt( px - e, py, &hx0 ) ) hx0 = ground;
	if ( !PA_Terrain_HeightAt( px + e, py, &hx1 ) ) hx1 = ground;
	if ( !PA_Terrain_HeightAt( px, py - e, &hy0 ) ) hy0 = ground;
	if ( !PA_Terrain_HeightAt( px, py + e, &hy1 ) ) hy1 = ground;
	normal[0] = -( hx1 - hx0 ) / ( 2 * e );
	normal[1] = -( hy1 - hy0 ) / ( 2 * e );
	normal[2] = 1.0f;
	inv = 1.0f / (float)sqrt( normal[0] * normal[0] +
		normal[1] * normal[1] + 1.0f );
	normal[0] *= inv; normal[1] *= inv; normal[2] *= inv;
}

qboolean PA_Terrain_Trace( const float start[3], const float end[3],
		const float mins[3], const float maxs[3], float *fraction,
		float normal[3], qboolean *startsolid, qboolean *allsolid,
		int *surf ) {
	if ( surf ) *surf = SURF_DIRT; /* heightfield ground */
	/* Penetration tolerance, cf. SURFACE_CLIP_EPSILON: landing
	   exactly on the surface must not read as startsolid next
	   frame (that was the sink/fall-through trap). */
	const float eps = 0.125f;
	float ground0, f0, prevT, dx, dy, dist;
	float contact0[2];
	int steps, s;
	if ( !pa_hfValid ) return qfalse;
	if ( !PA_Terrain_GroundUnder( start[0], start[1], mins, maxs,
			&ground0, contact0 ) ) {
		return qfalse;
	}
	dx = end[0] - start[0];
	dy = end[1] - start[1];
	f0 = ( start[2] + mins[2] ) - ground0;
	/* Cave guard: far below the heightfield surface the
	   terrain is a roof, not ground (27 Bataan cave spawns sit
	   ~200u under it).  Ignore the heightfield there; BSP/COL
	   floors carry movement. */
	if ( ground0 - ( start[2] + maxs[2] ) > 64.0f ) {
		return qfalse;
	}
	if ( f0 < -eps ) {
		float ground1, f1;
		/* allsolid only if the whole box is under the surface */
		if ( start[2] + maxs[2] < ground0 ) {
			*startsolid = qtrue;
			*allsolid = qtrue;
			*fraction = 0;
			normal[0] = normal[1] = 0; normal[2] = 1;
			return qtrue;
		}
		/* Partial penetration is a real hit at fraction 0
		   (BSP trace contract), unless the move escapes:
		   stepping up / moving away must not stick. */
		if ( PA_Terrain_GroundUnder( end[0], end[1], mins,
				maxs, &ground1, NULL ) ) {
			f1 = ( end[2] + mins[2] ) - ground1;
			/* Escape (stepping up / moving away): return
			   no hit and, crucially, no startsolid --
			   flagging it leaked into cm_trace and pmove
			   read a successful escape as stuck. */
			if ( f1 > f0 + eps ) return qfalse;
		}
		/* Partial penetration: report a fraction-0 ground
		   hit WITHOUT startsolid.  Flagging startsolid made
		   PM_GroundTrace run PM_CorrectAllSolid, whose +-1u
		   jitter traces all start sunk too, so it gave up,
		   set fraction 1 (free fall) and the player stuck
		   sunk into the ground (v.09 "stuck on ground").
		   A heightfield surface is not a solid volume;
		   allsolid above covers the whole-box-under case. */
		*fraction = 0;
		PA_Terrain_NormalAt( contact0[0], contact0[1],
			ground0, normal );
		return qtrue;
	}
	dist = (float)sqrt( dx * dx + dy * dy +
		( end[2] - start[2] ) * ( end[2] - start[2] ) );
	steps = (int)( dist / 4.0f ) + 1;
	if ( steps > 2048 ) steps = 2048;
	prevT = 0;
	for ( s = 1; s <= steps; s++ ) {
		float t = *fraction * s / steps;
		float x = start[0] + dx * t;
		float y = start[1] + dy * t;
		float ground, f, contact[2];
		if ( !PA_Terrain_GroundUnder( x, y, mins, maxs,
				&ground, contact ) ) {
			prevT = t;
			continue;
		}
		f = ( start[2] + mins[2] +
			( end[2] - start[2] ) * t ) - ground;
		if ( ground - ( start[2] + maxs[2] +
				( end[2] - start[2] ) * t ) > 64.0f ) {
			prevT = t;	/* under a terrain roof */
			continue;
		}
		if ( f < -eps ) {
			/* bisect the crossing between prevT and t */
			float lo = prevT, hi = t;
			float hitGround = ground, hitContact[2];
			int it;
			hitContact[0] = contact[0];
			hitContact[1] = contact[1];
			for ( it = 0; it < 16; it++ ) {
				float mid = ( lo + hi ) * 0.5f;
				float mg, mf, mc[2];
				if ( !PA_Terrain_GroundUnder(
						start[0] + dx * mid,
						start[1] + dy * mid,
						mins, maxs, &mg, mc ) ) {
					lo = mid;
					continue;
				}
				mf = ( start[2] + mins[2] +
					( end[2] - start[2] ) * mid ) - mg;
				if ( mf < -eps ) {
					hi = mid;
					hitGround = mg;
					hitContact[0] = mc[0];
					hitContact[1] = mc[1];
				} else {
					lo = mid;
				}
			}
			*fraction = lo;
			/* normal at the contact sample, not the centre:
			   centre gradient on a convex slope under-clips
			   velocity and the uphill corner snags. */
			PA_Terrain_NormalAt( hitContact[0],
				hitContact[1], hitGround, normal );
			return qtrue;
		}
		prevT = t;
	}
	return qfalse;
}

/* ------------------------------------------------------------------ */
/* Public interface                                                    */
/* ------------------------------------------------------------------ */

void PA_Wld_Clear( void ) {
	PA_Terrain_ClearHeightfield();
	if ( pa_instances ) Z_Free( pa_instances );
	if ( pa_overrides ) Z_Free( pa_overrides );
	if ( pa_convex ) Z_Free( pa_convex );
	if ( pa_waterVols ) Z_Free( pa_waterVols );
	if ( pa_wdb ) Z_Free( pa_wdb );
	pa_instances = NULL;
	pa_overrides = NULL;
	pa_convex = NULL;
	pa_waterVols = NULL;
	pa_wdb = NULL;
	pa_numInstances = pa_maxInstances = 0;
	pa_numOverrides = pa_maxOverrides = 0;
	pa_numConvex = pa_maxConvex = 0;
	pa_numWaterVols = pa_maxWaterVols = 0;
	pa_numWdb = pa_maxWdb = 0;
	pa_convexListHavoc = 0;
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

	/* ConvexBrush volumes consumed from the .wld walk above. */
	if ( pa_numConvex > 0 ) {
		int water = 0;
		for ( i = 0; i < pa_numConvex; i++ ) {
			if ( pa_convex[i].isWater ) water++;
		}
		Com_Printf( "PA_Convex: %i brushes (%i water, %i collision) "
			"first '%s' faces=%i bounds (%.0f %.0f %.0f)-"
			"(%.0f %.0f %.0f) havoc=%i\n",
			pa_numConvex, water, pa_numConvex - water,
			pa_convex[0].materialName, pa_convex[0].numFaces,
			pa_convex[0].mins[0], pa_convex[0].mins[1],
			pa_convex[0].mins[2], pa_convex[0].maxs[0],
			pa_convex[0].maxs[1], pa_convex[0].maxs[2],
			pa_convex[0].havoc );
	}

	/* .wdb culling tree: same serialization, DBRecord root. */
	Com_sprintf( path, sizeof( path ), "%s.wdb", base );
	{
		void *buffer = NULL;
		long length = FS_ReadFileEx( path, &buffer, qtrue );
		if ( length > 0 && buffer ) {
			paNode_t *root = PA_ParseDocument(
				(const char *)buffer, length, NULL );
			if ( root ) {
				int leaves = 0, anti = 0, vis = 0, maxDepth = 0;
				PA_WdbWalk( root, 0 );
				PA_FreeNode( root );
				for ( i = 0; i < pa_numWdb; i++ ) {
					if ( !pa_wdb[i].numChildren ) leaves++;
					anti += pa_wdb[i].numAntiportals;
					if ( pa_wdb[i].isVisibilityRecord ) vis++;
					if ( pa_wdb[i].depth > maxDepth )
						maxDepth = pa_wdb[i].depth;
				}
				Com_Printf( "PA_Wdb: %s: %i records, %i leaves, "
					"maxDepth %i, antiportals %i, "
					"visibility %i\n",
					path, pa_numWdb, leaves, maxDepth,
					anti, vis );
			} else {
				Com_Printf( S_COLOR_YELLOW
					"PA_Wdb: %s malformed, skipping\n",
					path );
			}
		}
		if ( buffer ) FS_FreeFile( buffer );
	}

	PA_Terrain_LoadHeightfield();

	/* Water volumes from retail WaterObjectDesc instances:
	   surface = world_pos z (renderer draws the plane there),
	   bounds = world_min/world_max.  If the authored z bounds
	   do not bracket the surface, only the surface is trusted
	   and the volume extends below it. */
	for ( i = 0; i < pa_numInstances; i++ ) {
		const paWldInstance_t *inst = &pa_instances[i];
		paWaterVol_t *w;
		if ( strcmp( inst->className, "WaterObjectDesc" ) ) {
			continue;
		}
		if ( pa_numWaterVols >= pa_maxWaterVols ) {
			int newMax = pa_maxWaterVols ? pa_maxWaterVols * 2 : 16;
			paWaterVol_t *grown = (paWaterVol_t *)Z_Malloc(
				(int)( sizeof( *grown ) * newMax ) );
			if ( pa_waterVols ) {
				memcpy( grown, pa_waterVols,
					sizeof( *grown ) * pa_numWaterVols );
				Z_Free( pa_waterVols );
			}
			pa_waterVols = grown;
			pa_maxWaterVols = newMax;
		}
		w = &pa_waterVols[pa_numWaterVols++];
		memcpy( w->mins, inst->worldMin, sizeof( w->mins ) );
		memcpy( w->maxs, inst->worldMax, sizeof( w->maxs ) );
		w->surfaceZ = inst->origin[2] ? inst->origin[2] :
			0.5f * ( inst->worldMin[2] + inst->worldMax[2] );
		if ( w->mins[2] >= w->surfaceZ ) {
			w->mins[2] = w->surfaceZ - 4096.0f;
		}
	}
	if ( pa_numWaterVols > 0 ) {
		Com_Printf( "PA_Water: %i volumes, first surface z=%.0f "
			"bounds (%.0f %.0f %.0f)-(%.0f %.0f %.0f)\n",
			pa_numWaterVols, pa_waterVols[0].surfaceZ,
			pa_waterVols[0].mins[0], pa_waterVols[0].mins[1],
			pa_waterVols[0].mins[2], pa_waterVols[0].maxs[0],
			pa_waterVols[0].maxs[1], pa_waterVols[0].maxs[2] );
	}

	return pa_numInstances;
}
