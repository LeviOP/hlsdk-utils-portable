/***
*
*	Copyright (c) 1996-2002, Valve LLC. All rights reserved.
*	
*	This product contains software technology licensed from Id 
*	Software, Inc. ("Id Technology").  Id Technology (c) 1996 Id Software, Inc. 
*	All Rights Reserved.
*
****/

#include "qrad.h"

typedef struct
{
	dface_t		*faces[2];
	vec3_t		interface_normal;
	qboolean	coplanar;
} edgeshare_t;

edgeshare_t	edgeshare[MAX_MAP_EDGES];

vec3_t	face_centroids[MAX_MAP_EDGES];

static void format_float_str(float f, char *out)
{
    unsigned int bits = *(unsigned int *)&f;
    unsigned int exp  = (bits >> 23) & 0xFF;
    unsigned int mant = bits & 0x7FFFFF;
    int sign = (bits >> 31) & 1;

    if (exp == 0xFF)
    {
        if (mant == 0)
            sprintf(out, "%sinf", sign ? "-" : "");
        else
            sprintf(out, "%snan", sign ? "-" : "");
    }
    else if (exp == 0 && mant == 0)
    {
        /* zero -- normalize sign display so -0 and 0 print the same way
           across compilers; if you WANT to distinguish them, use "-0"/"0"
           instead of always "0" below */
        sprintf(out, "%s0", sign ? "-" : "");
    }
    else
    {
        sprintf(out, "%.9g", f);
    }
}

static void print_vec3(const char *label, vec_t *v)
{
    char b0[64], b1[64], b2[64];
    format_float_str(v[0], b0);
    format_float_str(v[1], b1);
    format_float_str(v[2], b2);
    printf("    %s = [hex: %08X %08X %08X]\n",
        label,
        *(unsigned int *)&v[0], *(unsigned int *)&v[1], *(unsigned int *)&v[2]);
    // printf("    %s = (%s, %s, %s) [hex: %08X %08X %08X]\n",
    //     label, b0, b1, b2,
    //     *(unsigned int *)&v[0], *(unsigned int *)&v[1], *(unsigned int *)&v[2]);
}

static void print_float(const char *label, float f)
{
    char buf[64];
    format_float_str(f, buf);
    printf("    %s = %s [hex: %08X]\n", label, buf, *(unsigned int *)&f);
}

#ifdef OBSOLETE_CODE

int			facelinks[MAX_MAP_FACES];
int			planelinks[2][MAX_MAP_PLANES];

/*
============
LinkPlaneFaces
============
*/
void LinkPlaneFaces (void)
{
	int		i;
	dface_t	*f;

	f = dfaces;
	for (i=0 ; i<numfaces ; i++, f++)
	{
		facelinks[i] = planelinks[f->side][f->planenum];
		planelinks[f->side][f->planenum] = i;
	}
}

#endif

static unsigned int fnv1a_bytes(const void *data, size_t len, unsigned int hash)
{
    const unsigned char *bytes = (const unsigned char *)data;
    size_t i;
    for (i = 0; i < len; i++)
    {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static unsigned int hash_edgeshare(edgeshare_t *e, unsigned int hash)
{
    int i;

    for (i = 0; i < 2; i++)
    {
        if (e->faces[i] != NULL)
        {
            /* dereference the shared dfaces[] pointer -- hash the actual
               face data, not the address, since the same logical face
               will sit at a different pointer value across separate runs */
			int lightofs = e->faces[i]->lightofs;
			e->faces[i]->lightofs = 0;
            hash = fnv1a_bytes(e->faces[i], sizeof(dface_t), hash);
			e->faces[i]->lightofs = lightofs;
        }
        else
        {
            unsigned int nullmarker = 0xFFFFFFFFu;
            hash = fnv1a_bytes(&nullmarker, sizeof(nullmarker), hash);
        }
    }

    hash = fnv1a_bytes(e->interface_normal, sizeof(e->interface_normal), hash);
    hash = fnv1a_bytes(&e->coplanar, sizeof(e->coplanar), hash);

    return hash;
}

static void hash_edgeshares()
{
    unsigned int hash = 2166136261u;
    int i;

    for (i = 0; i < numedges; i++)
    {
        hash = hash_edgeshare(&edgeshare[i], hash);
    }

    printf("edgeshares hash: 0x%08X\n", hash);
}

/*
============
PairEdges
============
*/
void PairEdges (void)
{
	int		i, j, k, n;
	dface_t	*f;
	edgeshare_t	*e;

	f = dfaces;
	for (i=0 ; i<numfaces ; i++, f++)
	{
		for (j=0 ; j<f->numedges ; j++)
		{
			k = dsurfedges[f->firstedge + j];
			if (k < 0)
			{
				e = &edgeshare[-k];
				e->faces[1] = f;
			}
			else
			{
				e = &edgeshare[k];
				e->faces[0] = f;
			}

			if (e->faces[0] && e->faces[1])
			{
				// determine if coplanar
				if (e->faces[0]->planenum == e->faces[1]->planenum)
					e->coplanar = true;
				else if ( smoothing_threshold > 0 )
				{
					// see if they fall into a "smoothing group" based on angle of the normals
					vec3_t	normals[2];
					double	cos_normals_angle;
					for(n=0; n<2; n++)
					{
						VectorCopy( dplanes[e->faces[n]->planenum].normal, normals[n] );
						if ( e->faces[n]->side )
							VectorSubtract( vec3_origin, normals[n], normals[n] );
					}
					cos_normals_angle = DotProduct( normals[0], normals[1] );
					if ( cos_normals_angle >= smoothing_threshold ) 
					{
						VectorAdd( normals[0], normals[1], e->interface_normal );
						VectorNormalize( e->interface_normal );
					}
				}
			}
		}
	}
	hash_edgeshares();
}

/*
=================================================================

  POINT TRIANGULATION

=================================================================
*/

typedef struct triedge_s
{
	int			p0, p1;
	vec3_t		normal;
	vec_t		dist;
	struct triangle_s	*tri;
} triedge_t;

typedef struct triangle_s
{
	triedge_t	*edges[3];
} triangle_t;

#define	MAX_TRI_POINTS		2048  // Was 1024 originally.
#define	MAX_TRI_EDGES		(MAX_TRI_POINTS*6)
#define	MAX_TRI_TRIS		(MAX_TRI_POINTS*2)

typedef struct
{
	int			numpoints;
	int			numedges;
	int			numtris;
	dplane_t	*plane;
	triedge_t	*edgematrix[MAX_TRI_POINTS][MAX_TRI_POINTS];
	patch_t		*points[MAX_TRI_POINTS];
	triedge_t	edges[MAX_TRI_EDGES];
	triangle_t	tris[MAX_TRI_TRIS];
} triangulation_t;

/*
===============
AllocTriangulation
===============
*/
triangulation_t	*AllocTriangulation (dplane_t *plane)
{
#ifdef _WIN32
	triangulation_t	*t = NULL;


    HANDLE h;
	if ( h = GlobalAlloc( GMEM_FIXED | GMEM_ZEROINIT, sizeof(triangulation_t) ) )
	{
		t = GlobalLock( h );

#else
	triangulation_t	*t = calloc( 1, sizeof(triangulation_t) );


	if ( t )
	{
#endif
		t->numpoints = 0;
		t->numedges = 0;
		t->numtris = 0;

		t->plane = plane;
	}
	else
		Error("Cannot alloc triangulation memory!");

	return t;
}

/*
===============
FreeTriangulation
===============
*/
void FreeTriangulation (triangulation_t *tr)
{
#ifdef _WIN32
    HANDLE h = GlobalHandle(tr);
    
	if ( h )
	{
		GlobalUnlock(h);
		GlobalFree(h);
#else
	if ( tr )
	{
		free(tr);
#endif
	}
	else
		Error("Cannot free triangulation memory!");
}


triedge_t	*FindEdge (triangulation_t *trian, int p0, int p1)
{
	triedge_t	*e, *be;
	vec3_t		v1;
	vec3_t		normal;
	vec_t		dist;

	if (trian->edgematrix[p0][p1])
		return trian->edgematrix[p0][p1];

	if (trian->numedges > MAX_TRI_EDGES-2)
		Error ("trian->numedges > MAX_TRI_EDGES-2");

	VectorSubtract (trian->points[p1]->origin, trian->points[p0]->origin, v1);
	VectorNormalize (v1);
	CrossProduct (v1, trian->plane->normal, normal);
#if defined(_MSC_VER) && _MSC_VER <= 1200
	dist = DotProduct (trian->points[p0]->origin, normal);
#else
	dist = DOT_ZYX (trian->points[p0]->origin, normal);
#endif

	e = &trian->edges[trian->numedges];
	e->p0 = p0;
	e->p1 = p1;
	e->tri = NULL;
	VectorCopy (normal, e->normal);
	e->dist = dist;
	trian->numedges++;
	trian->edgematrix[p0][p1] = e;

	be = &trian->edges[trian->numedges];
	be->p0 = p1;
	be->p1 = p0;
	be->tri = NULL;
	VectorSubtract (vec3_origin, normal, be->normal);
	be->dist = -dist;
	trian->numedges++;
	trian->edgematrix[p1][p0] = be;

	return e;
}

triangle_t	*AllocTriangle (triangulation_t *trian)
{
	triangle_t	*t;

	if (trian->numtris >= MAX_TRI_TRIS)
		Error ("trian->numtris >= MAX_TRI_TRIS");

	t = &trian->tris[trian->numtris];
	trian->numtris++;

	return t;
}

/*
============
TriEdge_r
============
*/
void TriEdge_r (triangulation_t *trian, triedge_t *e)
{
	int		i, bestp;
	vec3_t	v1, v2;
	vec_t	*p0, *p1, *p;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	vec_t	best, ang;
#else
	vec_t	best;
	double	ang;
#endif
	triangle_t	*nt;

	if (e->tri)
		return;		// allready connected by someone

	// find the point with the best angle
	p0 = trian->points[e->p0]->origin;
	p1 = trian->points[e->p1]->origin;
	best = 1.1f;
	for (i=0 ; i< trian->numpoints ; i++)
	{
		p = trian->points[i]->origin;
		// a 0 dist will form a degenerate triangle
#if defined(_MSC_VER) && _MSC_VER <= 1200
		if (DotProduct(p, e->normal) - e->dist < 0)
#else
		if (DOT_ZXY(p, e->normal) - e->dist < 0)
#endif
			continue;	// behind edge
		VectorSubtract (p0, p, v1);
		VectorSubtract (p1, p, v2);
		if (!VectorNormalize (v1))
			continue;
		if (!VectorNormalize (v2))
			continue;
#if defined(_MSC_VER) && _MSC_VER <= 1200
		ang = DotProduct (v1, v2);
#else
		ang = DOT_ZYX (v1, v2);
#endif
		if (ang < best)
		{
			best = ang;
			bestp = i;
		}
	}
	if (best >= 1)
		return;		// edge doesn't match anything

	// make a new triangle
	nt = AllocTriangle (trian);
	nt->edges[0] = e;
	nt->edges[1] = FindEdge (trian, e->p1, bestp);
	nt->edges[2] = FindEdge (trian, bestp, e->p0);
	for (i=0 ; i<3 ; i++)
		nt->edges[i]->tri = nt;
	TriEdge_r (trian, FindEdge (trian, bestp, e->p1));
	TriEdge_r (trian, FindEdge (trian, e->p0, bestp));
}

/*
============
TriangulatePoints
============
*/
void TriangulatePoints (triangulation_t *trian)
{
#if defined(_MSC_VER) && _MSC_VER <= 1200
	vec_t	d, bestd;
#else
	double	d;
	vec_t	bestd;
#endif
	vec3_t	v1;
	int		bp1, bp2, i, j;
	vec_t	*p1, *p2;
	triedge_t	*e, *e2;

	if (trian->numpoints < 2)
		return;

	// find the two closest points
	bestd = 9999;
	for (i=0 ; i<trian->numpoints ; i++)
	{
		p1 = trian->points[i]->origin;
		for (j=i+1 ; j<trian->numpoints ; j++)
		{
			p2 = trian->points[j]->origin;
			VectorSubtract (p2, p1, v1);
#if defined(_MSC_VER) && _MSC_VER <= 1200
			d = (float)VectorLength (v1);
#else
			d = VectorLength (v1);
#endif
			if (d < bestd)
			{
				bestd = d;
				bp1 = i;
				bp2 = j;
			}
		}
	}

	e = FindEdge (trian, bp1, bp2);
	e2 = FindEdge (trian, bp2, bp1);
	TriEdge_r (trian, e);
	TriEdge_r (trian, e2);
}

/*
===============
AddPatchToTriangulation
===============
*/
void AddPatchToTriangulation (patch_t *patch, triangulation_t *trian)
{
	int			pnum;

	pnum = trian->numpoints;
	if (pnum == MAX_TRI_POINTS)
		Error ("trian->numpoints == MAX_TRI_POINTS");
	trian->points[pnum] = patch;
	trian->numpoints++;
}

/*
===============
LerpTriangle
===============
*/
void LerpTriangle (triangulation_t *trian, triangle_t *t, vec3_t point, vec3_t result)
{
	patch_t		*p1, *p2, *p3;
	vec3_t		base, d1, d2;
	vec_t		x, y, x1, y1, x2, y2;
	int			i;

	p1 = trian->points[t->edges[0]->p0];
	p2 = trian->points[t->edges[1]->p0];
	p3 = trian->points[t->edges[2]->p0];

	VectorCopy( p1->totallight, base );

	VectorSubtract( p2->totallight, base, d1 );
	VectorSubtract( p3->totallight, base, d2 );

#if defined(_MSC_VER) && _MSC_VER <= 1200
	x = DotProduct (point, t->edges[0]->normal) - t->edges[0]->dist;
	y = DotProduct (point, t->edges[2]->normal) - t->edges[2]->dist;
#else
	x = DOT_ZXY (point, t->edges[0]->normal) - t->edges[0]->dist;
	y = DOT_ZYX (point, t->edges[2]->normal) - t->edges[2]->dist;
#endif

	x1 = 0;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	y1 = DotProduct (p2->origin, t->edges[2]->normal) - t->edges[2]->dist;
#else
	y1 = DOT_ZYX (p2->origin, t->edges[2]->normal) - t->edges[2]->dist;
#endif

	x2 = DotProduct (p3->origin, t->edges[0]->normal) - t->edges[0]->dist;
	y2 = 0;

#ifdef BROKEN_CODE
	if (fabs(y1)<ON_EPSILON || fabs(x2)<ON_EPSILON)
	{
		VectorCopy( base, result );
	}
	else
	{
		for( i=0; i<3; i++ )
			result[i] = base[i] + x*d2[i]/x2 + y*d1[i]/y1;
	}
#else
	VectorCopy( base, result );
	if ( fabs(x2) >= ON_EPSILON )
		for( i=0; i<3; i++)
#if defined(_MSC_VER) && _MSC_VER <= 1200
			result[i] += x*d2[i]/x2;
#else
			result[i] += (double)x*d2[i]/x2;
#endif
	if ( fabs(y1) >= ON_EPSILON )
		for( i=0; i<3; i++)
#if defined(_MSC_VER) && _MSC_VER <= 1200
			result[i] += y*d1[i]/y1;
#else
			result[i] += (double)y*d1[i]/y1;
#endif
#endif

}

qboolean PointInTriangle (vec3_t point, triangle_t *t)
{
	int		i;
	triedge_t	*e;
	vec_t	d;

	for (i=0 ; i<3 ; i++)
	{
		e = t->edges[i];
		d = DotProduct (e->normal, point) - e->dist;
		if (d < 0)
			return false;	// not inside
	}

	return true;
}

/*
===============
SampleTriangulation
===============
*/
void SampleTriangulation (vec3_t point, triangulation_t *trian, triangle_t **last_tri, vec3_t result)
{
	triangle_t	*t;
	triedge_t	*e;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	vec_t		d, best;
#else
	double		d;
	vec_t		best;
#endif
	patch_t		*p0, *p1;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	vec3_t		v1, v2;
#else
	vec3_t		v1;
	double		v2[3];
#endif
	int			i, j;

	if (trian->numpoints == 0)
	{
		VectorFill( result, 0 );
		return;
	}

	if (trian->numpoints == 1)
	{
		VectorCopy( trian->points[0]->totallight, result );
		return;
	}

	// try the last one that worked first
	if (*last_tri)
	{
		if (PointInTriangle (point, *last_tri))
		{
			LerpTriangle (trian, *last_tri, point, result);
			return;
		}
	}

	// search for triangles
	for (t = trian->tris, j=0 ; j < trian->numtris ; t++, j++)
	{
		if (t == *last_tri)
			continue;
		
		if (!PointInTriangle (point, t))
			continue;

		// this is it
		*last_tri = t;
		LerpTriangle (trian, t, point, result);
		return;
	}

	// search for exterior edge
	for (e=trian->edges, j=0 ; j< trian->numedges ; e++, j++)
	{
		if (e->tri)
			continue;		// not an exterior edge

#if defined(_MSC_VER) && _MSC_VER <= 1200
		d = DotProduct (point, e->normal) - e->dist;
#else
		d = DOT_ZYX (point, e->normal) - e->dist;
#endif
		if (d < 0)
			continue;	// not in front of edge

		p0 = trian->points[e->p0];
		p1 = trian->points[e->p1];
	
		VectorSubtract (p1->origin, p0->origin, v1);
		VectorNormalize (v1);
#if defined(_MSC_VER) && _MSC_VER <= 1200
		VectorSubtract (point, p0->origin, v2);
		d = DotProduct (v2, v1);
#else
		v2[0] = (double)point[0] - p0->origin[0];
		v2[1] = (double)point[1] - p0->origin[1];
		v2[2] = (double)point[2] - p0->origin[2];
		d = DOT_ZYX (v2, v1);
#endif
		if (d < 0)
			continue;
#if !(defined(_MSC_VER) && _MSC_VER <= 1200)
		d = (float)d;	// MSVC stores d as float here
#endif
		if (d > 1)
			continue;

		for( i=0; i<3; i++ )
#if defined(_MSC_VER) && _MSC_VER <= 1200
			result[i] = p0->totallight[i] + d * (p1->totallight[i] - p0->totallight[i]);
#else
			result[i] = p0->totallight[i] + d * ((double)p1->totallight[i] - p0->totallight[i]);
#endif

		return;
	}

	// search for nearest point
	best = 99999;
	p1 = NULL;
	for (j=0 ; j<trian->numpoints ; j++)
	{
		p0 = trian->points[j];
		VectorSubtract (point, p0->origin, v1);
#if defined(_MSC_VER) && _MSC_VER <= 1200
		d = (float)VectorLength (v1);
#else
		d = VectorLength (v1);
#endif
		if (d < best)
		{
			best = d;
			p1 = p0;
		}
	}

	if (!p1)
		Error ("SampleTriangulation: no points");

	VectorCopy( p1->totallight, result );
}

/*
=================================================================

  LIGHTMAP SAMPLE GENERATION

=================================================================
*/


#define	SINGLEMAP	(18*18*4)

typedef struct
{
	vec3_t	lightmaps[MAXLIGHTMAPS][SINGLEMAP];
	int		numlightstyles;
	vec_t	*light;
	vec_t	facedist;
	vec3_t	facenormal;

	int		numsurfpt;
	vec3_t	surfpt[SINGLEMAP];
	vec3_t	facemid;		// world coordinates of center

	vec3_t	texorg;
	vec3_t	worldtotex[2];	// s = (world - texorg) . worldtotex[0]
	vec3_t	textoworld[2];	// world = texorg + s * textoworld[0]

	vec_t	exactmins[2], exactmaxs[2];
	
	int		texmins[2], texsize[2];
	int		lightstyles[256];
	int		surfnum;
	dface_t	*face;
} lightinfo_t;


/*
================
CalcFaceExtents

Fills in s->texmins[] and s->texsize[]
also sets exactmins[] and exactmaxs[]
================
*/
void CalcFaceExtents (lightinfo_t *l)
{
	dface_t *s;
	vec_t	mins[2], maxs[2], val;
	int		i,j, e;
	dvertex_t	*v;
	texinfo_t	*tex;
	
	s = l->face;

	mins[0] = mins[1] = 999999;
	maxs[0] = maxs[1] = -99999;

	tex = &texinfo[s->texinfo];
	
	for (i=0 ; i<s->numedges ; i++)
	{
		e = dsurfedges[s->firstedge+i];
		if (e >= 0)
			v = dvertexes + dedges[e].v[0];
		else
			v = dvertexes + dedges[-e].v[1];
		
		for (j=0 ; j<2 ; j++)
		{
#if defined(_MSC_VER) && _MSC_VER <= 1200
			val = v->point[0] * tex->vecs[j][0] + 
				v->point[1] * tex->vecs[j][1] +
				v->point[2] * tex->vecs[j][2] +
				tex->vecs[j][3];
#else
			val = (double)v->point[0] * tex->vecs[j][0] +
				(double)v->point[1] * tex->vecs[j][1] +
				(double)v->point[2] * tex->vecs[j][2] +
				tex->vecs[j][3];
#endif
			if (val < mins[j])
				mins[j] = val;
			if (val > maxs[j])
				maxs[j] = val;
		}
	}

	for (i=0 ; i<2 ; i++)
	{	
		l->exactmins[i] = mins[i];
		l->exactmaxs[i] = maxs[i];
		
		mins[i] = (float)floor(mins[i]/16);
		maxs[i] = (float)ceil(maxs[i]/16);

		l->texmins[i] = (int)mins[i];
		l->texsize[i] = (int)(maxs[i] - mins[i]);
		if (l->texsize[i] > 17)
			Error ("Bad surface extents");
	}
}

/*
================
CalcFaceVectors

Fills in texorg, worldtotex. and textoworld
================
*/
void CalcFaceVectors (lightinfo_t *l)
{
	texinfo_t	*tex;
	int			i, j;
	vec3_t	texnormal;
	vec_t	distscale;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	vec_t	dist, len;
#else
	double	dist;
	vec_t	len;
#endif

	tex = &texinfo[l->face->texinfo];
	
// convert from float to double
	for (i=0 ; i<2 ; i++)
		for (j=0 ; j<3 ; j++)
			l->worldtotex[i][j] = tex->vecs[i][j];

// calculate a normal to the texture axis.  points can be moved along this
// without changing their S/T
#if defined(_MSC_VER) && _MSC_VER <= 1200
	texnormal[0] = tex->vecs[1][1]*tex->vecs[0][2]
		- tex->vecs[1][2]*tex->vecs[0][1];
	texnormal[1] = tex->vecs[1][2]*tex->vecs[0][0]
		- tex->vecs[1][0]*tex->vecs[0][2];
	texnormal[2] = tex->vecs[1][0]*tex->vecs[0][1]
		- tex->vecs[1][1]*tex->vecs[0][0];
#else
	texnormal[0] = (double)tex->vecs[1][1]*tex->vecs[0][2]
		- (double)tex->vecs[1][2]*tex->vecs[0][1];
	texnormal[1] = (double)tex->vecs[1][2]*tex->vecs[0][0]
		- (double)tex->vecs[1][0]*tex->vecs[0][2];
	texnormal[2] = (double)tex->vecs[1][0]*tex->vecs[0][1]
		- (double)tex->vecs[1][1]*tex->vecs[0][0];
#endif
	VectorNormalize (texnormal);

// flip it towards plane normal
#if defined(_MSC_VER) && _MSC_VER <= 1200
	distscale = DotProduct (texnormal, l->facenormal);
#else
	distscale = DOT_ZXY (texnormal, l->facenormal);
#endif
	if (!distscale)
		Error ("Texture axis perpendicular to face");
	if (distscale < 0)
	{
		distscale = -distscale;
		VectorSubtract (vec3_origin, texnormal, texnormal);
	}	

// distscale is the ratio of the distance along the texture normal to
// the distance along the plane normal
	distscale = 1/distscale;

	for (i=0 ; i<2 ; i++)
	{
		len = (float)VectorLength (l->worldtotex[i]);
#if defined(_MSC_VER) && _MSC_VER <= 1200
		dist = DotProduct (l->worldtotex[i], l->facenormal);
#else
		dist = DOT_ZYX (l->worldtotex[i], l->facenormal);
#endif
		dist *= distscale;
		VectorMA (l->worldtotex[i], -dist, texnormal, l->textoworld[i]);
#if defined(_MSC_VER) && _MSC_VER <= 1200
		VectorScale (l->textoworld[i], (1/len)*(1/len), l->textoworld[i]);
#else
		VectorScale (l->textoworld[i], (1/(double)len)*(1/(double)len), l->textoworld[i]);
#endif
	}


// calculate texorg on the texture plane
	for (i=0 ; i<3 ; i++)
#if defined(_MSC_VER) && _MSC_VER <= 1200
		l->texorg[i] = -tex->vecs[0][3]* l->textoworld[0][i] - tex->vecs[1][3] * l->textoworld[1][i];
#else
		l->texorg[i] = -(double)tex->vecs[0][3]* l->textoworld[0][i] - (double)tex->vecs[1][3] * l->textoworld[1][i];
#endif

// project back to the face plane
#if defined(_MSC_VER) && _MSC_VER <= 1200
	dist = DotProduct (l->texorg, l->facenormal) - l->facedist - 1;
#else
	dist = DOT_ZYX (l->texorg, l->facenormal) - l->facedist - 1;
#endif
	dist *= distscale;
	VectorMA (l->texorg, -dist, texnormal, l->texorg);
	
}

/*
=================
CalcPoints

For each texture aligned grid point, back project onto the plane
to get the world xyz value of the sample point
=================
*/
void CalcPoints (lightinfo_t *l)
{
	int		i;
	int		s, t, j;
	int		w, h, step;
	vec_t	starts, startt, us, ut;
	vec_t	*surf;
	vec_t	mids, midt;
	vec3_t	origin;

	surf = l->surfpt[0];
	mids = (l->exactmaxs[0] + l->exactmins[0])/2;
	midt = (l->exactmaxs[1] + l->exactmins[1])/2;

	for (j=0 ; j<3 ; j++)
#if defined(_MSC_VER) && _MSC_VER <= 1200
		l->facemid[j] = l->texorg[j] + l->textoworld[0][j]*mids + l->textoworld[1][j]*midt;
#else
		l->facemid[j] = (double)l->textoworld[0][j]*mids + (double)l->textoworld[1][j]*midt + l->texorg[j];
#endif

	h = l->texsize[1]+1;
	w = l->texsize[0]+1;
	starts = (float)l->texmins[0]*16;
	startt = (float)l->texmins[1]*16;
	step = 16;

	l->numsurfpt = w * h;

	// get the origin offset for rotating bmodels
	VectorCopy (face_offset[l->surfnum], origin);

	for (t=0 ; t<h ; t++)
	{
		for (s=0 ; s<w ; s++, surf+=3)
		{
			us = starts + s*step;
			ut = startt + t*step;


		// if a line can be traced from surf to facemid, the point is good
			for (i=0 ; i<64; i++)
			{
			// calculate texture point
				dleaf_t		*luxelleaf;

				for (j=0 ; j<3 ; j++)
#if defined(_MSC_VER) && _MSC_VER <= 1200
					surf[j] = l->texorg[j] + l->textoworld[0][j]*us
					+ l->textoworld[1][j]*ut;
#else
					surf[j] = (double)l->textoworld[0][j]*us
					+ (double)l->textoworld[1][j]*ut + l->texorg[j];
#endif
				VectorAdd (surf, origin, surf);

				luxelleaf = PointInLeaf(surf);

				// Make sure we are "in the world"(Not the zero leaf)
				if ( luxelleaf != dleafs )
				{
#if defined(BUGGY_TEST)
					if (TestLine_r (0, l->facemid, surf) == CONTENTS_EMPTY)
#endif
						break;	// got it
				}
				// nudge it
				if (i & 1)
				{
					if (us > mids)
					{
						us -= 8;
						if (us < mids)
							us = mids;
					}
					else
					{
						us += 8;
						if (us > mids)
							us = mids;
					}
				}
				else
				{
					if (ut > midt)
					{
						ut -= 8;
						if (ut < midt)
							ut = midt;
					}
					else
					{
						ut += 8;
						if (ut > midt)
							ut = midt;
					}
				}
			}
		}
	}
	
}


//==============================================================



typedef struct
{
	vec3_t		pos;
	vec3_t		light;
} sample_t;

typedef struct
{
	int			numsamples;
	sample_t	*samples[MAXLIGHTMAPS];
} facelight_t;

directlight_t	*directlights[MAX_MAP_LEAFS];
facelight_t		facelight[MAX_MAP_FACES];
int				numdlights;

/*
==================
FindTargetEntity
==================
*/
entity_t *FindTargetEntity (char *target)
{
	int		i;
	char	*n;

	for (i=0 ; i<num_entities ; i++)
	{
		n = ValueForKey (&entities[i], "targetname");
		if (!strcmp (n, target))
			return &entities[i];
	}

	return NULL;
}

static unsigned int hash_directlight(directlight_t *dl, unsigned int hash, int leafnum, int index, int verbose)
{
	if (verbose) {
		printf("directlight[leaf=%d][%d] {\n", leafnum, index);

		printf("    type = %d\n", (int)dl->type);
		printf("    style = %d\n", dl->style);
	}
    hash = fnv1a_bytes(&dl->type,  sizeof(dl->type),  hash);
    hash = fnv1a_bytes(&dl->style, sizeof(dl->style), hash);

	if (verbose) {
		print_vec3("origin",    dl->origin);
		print_vec3("intensity", dl->intensity);
		print_vec3("normal",    dl->normal);
	}
    hash = fnv1a_bytes(dl->origin,    sizeof(dl->origin),    hash);
    hash = fnv1a_bytes(dl->intensity, sizeof(dl->intensity), hash);
    hash = fnv1a_bytes(dl->normal,    sizeof(dl->normal),    hash);

	if (verbose) {
		print_float("stopdot",  dl->stopdot);
		print_float("stopdot2", dl->stopdot2);
	}
    hash = fnv1a_bytes(&dl->stopdot,  sizeof(dl->stopdot),  hash);
    hash = fnv1a_bytes(&dl->stopdot2, sizeof(dl->stopdot2), hash);

    if (verbose) printf("  }\n");

    return hash;
}

static void hash_directlights(int verbose)
{
    unsigned int hash = 2166136261u;
    int leafnum;
    int count = 0;
    directlight_t *dl;

    if (verbose) printf("=== directlights ===\n");

    for (leafnum = 0; leafnum < MAX_MAP_LEAFS; leafnum++)
    {
        for (dl = directlights[leafnum]; dl != NULL; dl = dl->next)
        {
            hash = fnv1a_bytes(&leafnum, sizeof(leafnum), hash);
            hash = hash_directlight(dl, hash, leafnum, count, verbose);
            count++;
        }
    }

    printf("directlights count: %d (numdlights=%d), hash: 0x%08X\n", count, numdlights, hash);
}

#if defined(_MSC_VER) && _MSC_VER <= 1200
    typedef unsigned __int64 u64_t;
    #define U64_FMT "%016I64X"
#else
    typedef unsigned long long u64_t;
    #define U64_FMT "%016llX"
#endif

/*
=============
CreateDirectLights
=============
*/
#define	DIRECT_SCALE	0.1f
void CreateDirectLights (void)
{
	unsigned i;
	patch_t	*p;
	directlight_t	*dl;
	dleaf_t	*leaf;
	int		leafnum;
	entity_t	*e, *e2;
	char	*name;
	char	*target;
	float	angle;
	vec3_t	dest;

	numdlights = 0;

	//
	// surfaces
	//
	for (i=0, p=patches ; i<num_patches ; i++, p++)
	{
		if( VectorAvg( p->totallight ) >= dlight_threshold )
			{
			numdlights++;
			dl = calloc(1, sizeof(directlight_t));

			VectorCopy (p->origin, dl->origin);

			leaf = PointInLeaf (dl->origin);
			leafnum = leaf - dleafs;

			dl->next = directlights[leafnum];
			directlights[leafnum] = dl;

			dl->type = emit_surface;
			VectorCopy (p->normal, dl->normal);
			VectorCopy( p->totallight, dl->intensity );
			VectorScale( dl->intensity, p->area, dl->intensity );
#if defined(_MSC_VER) && _MSC_VER <= 1200
			VectorScale( dl->intensity, DIRECT_SCALE, dl->intensity );
#else
			VectorScale( dl->intensity, (float)DIRECT_SCALE, dl->intensity );
#endif
			}

		VectorFill( p->totallight, 0 );		// all sent now  // BUGBUG for progressive refinement runs
	}

	//
	// entities
	//
	for (i=0 ; i<(unsigned)num_entities ; i++)
	{
		char *pLight;
		double r, g, b, scaler;
#if defined(_MSC_VER) && _MSC_VER <= 1200
		float	l1;
#else
		double	l1;
#endif
		int argCnt;

		e = &entities[i];
		name = ValueForKey (e, "classname");
		if (strncmp (name, "light", 5))
			continue;

		numdlights++;
		dl = calloc(1, sizeof(directlight_t));

		GetVectorForKey (e, "origin", dl->origin);

		leaf = PointInLeaf (dl->origin);
		leafnum = leaf - dleafs;

		dl->next = directlights[leafnum];
		directlights[leafnum] = dl;

		dl->style = (int)FloatForKey (e, "style");

		pLight = ValueForKey( e, "_light" );
		// scanf into doubles, then assign, so it is vec_t size independent
		r = g = b = scaler = 0;
		argCnt = sscanf ( pLight, "%lf %lf %lf %lf", &r, &g, &b, &scaler );
		dl->intensity[0] = (float)r;
		if( argCnt == 1 )
		{
			// The R,G,B values are all equal.
			dl->intensity[1] = dl->intensity[2] = (float)r;
		}
		else if ( argCnt == 3 || argCnt == 4 )
		{
			// Save the other two G,B values.
			dl->intensity[1] = (float)g;
			dl->intensity[2] = (float)b;

			// Did we also get an "intensity" scaler value too?
			if ( argCnt == 4 )
			{
				// Scale the normalized 0-255 R,G,B values by the intensity scaler
#if defined(_MSC_VER) && _MSC_VER <= 1200
				dl->intensity[0] = dl->intensity[0] / 255 * (float)scaler;
				dl->intensity[1] = dl->intensity[1] / 255 * (float)scaler;
				dl->intensity[2] = dl->intensity[2] / 255 * (float)scaler;
#else
				dl->intensity[0] = (vec_t)(scaler * dl->intensity[0] * (float)(1.0f/255.0f));
				dl->intensity[1] = (vec_t)(scaler * dl->intensity[1] * (float)(1.0f/255.0f));
				dl->intensity[2] = (vec_t)(scaler * dl->intensity[2] * (float)(1.0f/255.0f));
#endif
			}
		}
		else
		{
			printf( "entity at (%f,%f,%f) has bad '_light' value : '%s'\n", 
					dl->origin[0], dl->origin[1], dl->origin[2], pLight);
			continue;
		}

		target = ValueForKey (e, "target");

		if (!strcmp (name, "light_spot") || !strcmp(name, "light_environment") || target[0])
		{
			if (!VectorAvg( dl->intensity ))
				VectorFill( dl->intensity, 500 );
			dl->type = emit_spotlight;
			dl->stopdot = FloatForKey (e, "_cone");
			if (!dl->stopdot)
				dl->stopdot = 10;
			dl->stopdot2 = FloatForKey (e, "_cone2");
			if (!dl->stopdot2) 
				dl->stopdot2 = dl->stopdot;
			if (dl->stopdot2 < dl->stopdot)
				dl->stopdot2 = dl->stopdot;

#if defined(_MSC_VER) && _MSC_VER <= 1200
			dl->stopdot2 = (float)cos(dl->stopdot2/180*Q_PI);
			dl->stopdot = (float)cos(dl->stopdot/180*Q_PI);
#else
			dl->stopdot2 = (float)cos((double)dl->stopdot2*(float)(1.0f/180)*Q_PI);
			dl->stopdot = (float)cos((double)dl->stopdot*(float)(1.0f/180)*Q_PI);
#endif

			if (target[0])
			{	// point towards target
				e2 = FindTargetEntity (target);
				if (!e2)
					printf ("WARNING: light at (%i %i %i) has missing target\n",
					(int)dl->origin[0], (int)dl->origin[1], (int)dl->origin[2]);
				else
				{
					GetVectorForKey (e2, "origin", dest);
					VectorSubtract (dest, dl->origin, dl->normal);
					VectorNormalize (dl->normal);
				}
			}
			else
			{	// point down angle
				vec3_t vAngles;
				GetVectorForKey( e, "angles", vAngles );

				angle = (float)FloatForKey (e, "angle");
				if (angle == ANGLE_UP)
				{
					dl->normal[0] = dl->normal[1] = 0;
					dl->normal[2] = 1;
				}
				else if (angle == ANGLE_DOWN)
				{
					dl->normal[0] = dl->normal[1] = 0;
					dl->normal[2] = -1;
				}
				else
				{
					// if we don't have a specific "angle" use the "angles" YAW
					if ( !angle )
					{
						angle = vAngles[1];
					}

#if defined(_MSC_VER) && _MSC_VER <= 1200
					dl->normal[2] = 0;
					dl->normal[0] = (float)cos (angle/180*Q_PI);
					dl->normal[1] = (float)sin (angle/180*Q_PI);
#else
					dl->normal[2] = 0;
					dl->normal[0] = (float)cos ((double)angle*(float)(1.0f/180)*Q_PI);
					dl->normal[1] = (float)sin ((double)angle*(float)(1.0f/180)*Q_PI);
#endif
				}

				angle = FloatForKey (e, "pitch");
				if ( !angle )
				{
					// if we don't have a specific "pitch" use the "angles" PITCH
					angle = vAngles[0];
				}


#if defined(_MSC_VER) && _MSC_VER <= 1200
				dl->normal[2] = (float)sin(angle/180*Q_PI);
				dl->normal[0] *= (float)cos(angle/180*Q_PI);
				dl->normal[1] *= (float)cos(angle/180*Q_PI);
#else
				dl->normal[2] = sin((double)angle*(float)(1.0f/180)*Q_PI);
				dl->normal[0] *= cos((double)angle*(float)(1.0f/180)*Q_PI);
				dl->normal[1] *= cos((double)angle*(float)(1.0f/180)*Q_PI);
#endif
			}
			if (FloatForKey( e, "_sky" ) || !strcmp(name, "light_environment")) 
			{
				dl->type = emit_skylight;
				dl->stopdot2 = FloatForKey( e, "_sky" ); // hack stopdot2 to a sky key number
			}
		}
		else
		{
			if (!VectorAvg( dl->intensity ))
				VectorFill( dl->intensity, 300 );
			dl->type = emit_point;
		}

		if (dl->type != emit_skylight)
		{
			l1 = max( dl->intensity[0], max( dl->intensity[1], dl->intensity[2] ) );
#if defined(_MSC_VER) && _MSC_VER <= 1200
			l1 = l1 * l1 / 10;
#else
			l1 = l1 * l1 * (float)0.1f;
#endif

			dl->intensity[0] *= l1;
			dl->intensity[1] *= l1;
			dl->intensity[2] *= l1;
		}
	}

	qprintf ("%i direct lights\n", numdlights);
	hash_directlights(false);
}

/*
=============
DeleteDirectLights
=============
*/

void DeleteDirectLights(void)
{
int					l;
directlight_t		*dl;

for ( l = 0; l < numleafs; l++ )
	while ( dl = directlights[l] )
	{
		directlights[l] = dl->next;
		free(dl);
	}
}

/*
=============
GatherSampleLight
=============
*/
#define NUMVERTEXNORMALS	162
float	r_avertexnormals[NUMVERTEXNORMALS][3] = {
#ifdef _WIN32
#include "..\..\engine\anorms.h"
#else
#include "../../engine/anorms.h"
#endif
};

#define VectorMaximum(a) ( max( (a)[0], max( (a)[1], (a)[2] ) ) )

void GatherSampleLight (vec3_t pos, byte *pvs, vec3_t normal, vec3_t *sample, byte *styles)
{
	int				i;
	directlight_t	*l;
	vec3_t			add;
	vec3_t			delta;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	float			dot, dot2;
#else
	float			dot;
	double			dot2;
#endif
	float			dist;
#if defined(_MSC_VER) && _MSC_VER <= 1200
	float			ratio;
#else
	double			ratio;
#endif
	int				style_index;
	directlight_t	*sky_used = NULL;

	for (i = 1 ; i<numleafs ; i++)
	{
		if ( (l = directlights[i]) && (pvs[ (i-1)>>3] & (1<<((i-1)&7))) )
		{
			for (; l ; l=l->next)
			{
				// skylights work fundamentally differently than normal lights
				if (l->type == emit_skylight)
				{
					// only allow one of each sky type to hit any given point
					if (sky_used)
						continue;
					sky_used = l;

					// make sure the angle is okay
#if defined(_MSC_VER) && _MSC_VER <= 1200
					dot = -DotProduct( normal, l->normal );
#else
					dot = -DOT_ZYX( normal, l->normal );
#endif
					if (dot <= ON_EPSILON/10)
						continue;

					// search back to see if we can hit a sky brush
#if defined(_MSC_VER) && _MSC_VER <= 1200
					VectorScale( l->normal, -10000, delta );
					VectorAdd( pos, delta, delta );
#else
					delta[0] = (float)(l->normal[0] * -10000) + pos[0];
					delta[1] = (float)(l->normal[1] * -10000) + pos[1];
					delta[2] = (double)l->normal[2] * -10000 + pos[2];
#endif
					if (TestLine_r (0, pos, delta) != CONTENTS_SKY)
						continue;	// occluded
					
#if defined(_MSC_VER) && _MSC_VER <= 1200
					VectorScale(l->intensity, dot, add);
#else
					SCALE3(l->intensity, dot, add);
#endif
				}
				else
				{
					VectorSubtract (l->origin, pos, delta);
					dist = VectorNormalize (delta);
#if defined(_MSC_VER) && _MSC_VER <= 1200
					dot = DotProduct (delta, normal);
#else
					dot = DOT_ZYX (delta, normal);
#endif
					if (dot <= ON_EPSILON/10)
						continue;	// behind sample surface

					if (dist < 1.0)
						dist = 1.0;

					switch (l->type)
					{
						case emit_point:
#if defined(_MSC_VER) && _MSC_VER <= 1200
							ratio = dot / (dist * dist);
							VectorScale(l->intensity, ratio, add);
#else
							ratio = dot / ((double)dist * dist);
							SCALE3(l->intensity, ratio, add);
#endif
							break;

						case emit_surface:
#if defined(_MSC_VER) && _MSC_VER <= 1200
							dot2 = -DotProduct (delta, l->normal);
#else
							dot2 = -DOT_ZYX (delta, l->normal);
#endif
							if (dot2 <= ON_EPSILON/10)
								continue; // behind light surface
#if defined(_MSC_VER) && _MSC_VER <= 1200
							ratio = dot * dot2 / (dist * dist);
							VectorScale(l->intensity, ratio, add);
#else
							ratio = dot * dot2 / ((double)dist * dist);
							SCALE3(l->intensity, ratio, add);
#endif
							break;

						case emit_spotlight:
#if defined(_MSC_VER) && _MSC_VER <= 1200
							dot2 = -DotProduct (delta, l->normal);
#else
							dot2 = (float)(-DOT_ZYX (delta, l->normal));
#endif
							if (dot2 <= l->stopdot2)
								continue; // outside light cone
#if defined(_MSC_VER) && _MSC_VER <= 1200
							ratio = dot * dot2 / (dist * dist);
#else
							ratio = dot * dot2 / ((double)dist * dist);
#endif
							if (dot2 <= l->stopdot)
#if defined(_MSC_VER) && _MSC_VER <= 1200
								ratio *= (dot2 - l->stopdot2) / (l->stopdot - l->stopdot2);
							VectorScale(l->intensity, ratio, add);
#else
								ratio *= (dot2 - l->stopdot2) / ((double)l->stopdot - l->stopdot2);
							SCALE3(l->intensity, ratio, add);
#endif
							break;
						default:
							Error ("Bad l->type");
					}
				}

				if( VectorMaximum( add ) > ( l->style ? coring : 0 ) )
				{
					if ( l->type != emit_skylight && TestLine_r (0, pos, l->origin) != CONTENTS_EMPTY )
						continue;	// occluded


					for( style_index = 0; style_index < MAXLIGHTMAPS; style_index++ )
						if ( styles[style_index] == l->style || styles[style_index] == 255 )
							break;

					if ( style_index == MAXLIGHTMAPS )
					{
						printf ("WARNING: Too many direct light styles on a face(%f,%f,%f)\n", 
							pos[0], pos[1], pos[2] );
						continue;
					}
					
					if ( styles[style_index] == 255 )
						styles[style_index] = l->style;

					VectorAdd( sample[style_index], add, sample[style_index] );
				}
			}
		}
	}
	if (sky_used && indirect_sun != 0.0)
	{
		vec3_t total;
		int j;
		vec3_t sky_intensity;

#if defined(_MSC_VER) && _MSC_VER <= 1200
		VectorScale( sky_used->intensity, indirect_sun / (NUMVERTEXNORMALS * 2), sky_intensity );
#else
		SCALE3( sky_used->intensity,
			indirect_sun * (double)(1.0 / (NUMVERTEXNORMALS * 2)),
			sky_intensity );
#endif

		total[0] = total[1] = total[2] = 0.0;
		for (j = 0; j < NUMVERTEXNORMALS; j++)
		{
			// make sure the angle is okay
#if defined(_MSC_VER) && _MSC_VER <= 1200
			dot = -DotProduct( normal, r_avertexnormals[j] );
#else
			dot = -DOT_ZXY( normal, r_avertexnormals[j] );
#endif
			if (dot <= ON_EPSILON/10)
				continue;

			// search back to see if we can hit a sky brush
			VectorScale( r_avertexnormals[j], -10000, delta );
			VectorAdd( pos, delta, delta );
			if (TestLine_r (0, pos, delta) != CONTENTS_SKY)
				continue;	// occluded
			
#if defined(_MSC_VER) && _MSC_VER <= 1200
			VectorScale(sky_intensity, dot, add);
			VectorAdd(total, add, total);
#else
			total[0] += (double)sky_intensity[0] * dot;
			total[1] += (float)(sky_intensity[1] * dot);
			total[2] += (float)(sky_intensity[2] * dot);
#endif
		}
		if( VectorMaximum( total ) > 0 )
		{
			for( style_index = 0; style_index < MAXLIGHTMAPS; style_index++ )
				if ( styles[style_index] == sky_used->style || styles[style_index] == 255 )
					break;

			if ( style_index == MAXLIGHTMAPS )
			{
				printf ("WARNING: Too many direct light styles on a face(%f,%f,%f)\n", 
					pos[0], pos[1], pos[2] );
				return;
			}
			
			if ( styles[style_index] == 255 )
				styles[style_index] = sky_used->style;

			VectorAdd( sample[style_index], total, sample[style_index] );
		}
	}
}

/*
=============
AddSampleToPatch

Take the sample's collected light and
add it back into the apropriate patch
for the radiosity pass.
=============
*/
void AddSampleToPatch (sample_t *s, int facenum)
{
	patch_t	*patch;
	vec3_t	mins, maxs;
	int		i;

	if (numbounce == 0)
		return;
	if( VectorAvg( s->light ) < 1)
		return;

	for (patch = face_patches[facenum] ; patch ; patch=patch->next)
	{
		// see if the point is in this patch (roughly)
		WindingBounds (patch->winding, mins, maxs);
		for (i=0 ; i<3 ; i++)
		{
#if defined(_MSC_VER) && _MSC_VER <= 1200
			if (mins[i] > s->pos[i] + 16)
				goto nextpatch;
			if (maxs[i] < s->pos[i] - 16)
				goto nextpatch;
#else
			if (mins[i] > (double)s->pos[i] + 16)
				goto nextpatch;
			if (maxs[i] < (double)s->pos[i] - 16)
				goto nextpatch;
#endif
		}

		// add the sample to the patch
		patch->samples++;
		VectorAdd( patch->samplelight, s->light, patch->samplelight );
		//return;

nextpatch:;
	}

	// don't worry if some samples don't find a patch
}

void
GetPhongNormal( int facenum, vec3_t spot, vec3_t phongnormal )
{
	int	j;
	dface_t		*f = dfaces + facenum;
	dplane_t	*p = dplanes + f->planenum;
	vec3_t		facenormal;

	VectorCopy( p->normal, facenormal );
	if ( f->side )
		VectorSubtract( vec3_origin, facenormal, facenormal );
	VectorCopy( facenormal, phongnormal );

	if ( smoothing_threshold != 0 )
	{
		// Calculate modified point normal for surface
		// Use the edge normals iff they are defined.  Bend the surface towards the edge normal(s)
		// Crude first attempt: find nearest edge normal and do a simple interpolation with facenormal.
		// Second attempt: find edge points+center that bound the point and do a three-point triangulation(baricentric)
		// Better third attempt: generate the point normals for all vertices and do baricentric triangulation.

		for (j=0 ; j<f->numedges ; j++)
		{
			vec3_t	p1, p2, v1, v2, vspot;
			int e = dsurfedges[f->firstedge + j];
			int e1 = dsurfedges[f->firstedge + ((j-1)%f->numedges)];
			int e2 = dsurfedges[f->firstedge + ((j+1)%f->numedges)];
			vec3_t	n1, n2;
			edgeshare_t	*es = &edgeshare[abs(e)];
			edgeshare_t	*es1 = &edgeshare[abs(e1)];
			edgeshare_t	*es2 = &edgeshare[abs(e2)];
			dface_t	*f2;
			float		a, a1, a2, d1, d2, aa, bb, ab;

			if ( es->coplanar && es1->coplanar && es2->coplanar 
			|| VectorCompare(es->interface_normal, vec3_origin)
			&& VectorCompare(es1->interface_normal, vec3_origin)
			&& VectorCompare(es2->interface_normal, vec3_origin) )
				continue;

			if (e > 0)
			{
				f2 = es->faces[1];
				VectorCopy( dvertexes[dedges[e].v[0]].point, p1 );
				VectorCopy( dvertexes[dedges[e].v[1]].point, p2 );
			}
			else
			{
				f2 = es->faces[0];
				VectorCopy( dvertexes[dedges[-e].v[1]].point, p1 );
				VectorCopy( dvertexes[dedges[-e].v[0]].point, p2 );
			}


			// Build vectors from the middle of the face to the edge vertexes and the sample pos.
#if defined(_MSC_VER) && _MSC_VER <= 1200
			VectorSubtract( p1, face_centroids[facenum], v1 );
			VectorSubtract( p2, face_centroids[facenum], v2 );
			VectorSubtract( spot, face_centroids[facenum], vspot );
			aa = DotProduct( v1, v1 );
			bb = DotProduct( v2, v2 );
			ab = DotProduct( v1, v2 );
			a1 = (bb * DotProduct( v1, vspot ) - ab * DotProduct( vspot, v2 )) / (aa * bb - ab * ab);
			a2 = (DotProduct( vspot, v2 ) - a1 * ab) / bb;

			// Test center to sample vector for inclusion between center to vertex vectors (Use dot product of vectors)
			if ( a1 >= 0.0 && a2 >= 0.0)
			{
				// calculate distance from edge to pos
				vec3_t	temp;
				VectorAdd( es->interface_normal, es1->interface_normal, n1 );

				if ( VectorCompare( n1, vec3_origin ) )
					VectorCopy( facenormal, n1 );
				VectorNormalize(n1);

				VectorAdd( es->interface_normal, es2->interface_normal, n2 );

				if ( VectorCompare( n2, vec3_origin ) )
					VectorCopy( facenormal, n2 );
				VectorNormalize(n2);

				// Interpolate between the center and edge normals based on sample position
				VectorScale( facenormal, 1.0 - a1 - a2, phongnormal );
				VectorScale( n1, a1, temp );
				VectorAdd( phongnormal, temp, phongnormal );
				VectorScale( n2, a2, temp );
				VectorAdd( phongnormal, temp, phongnormal );
				VectorNormalize( phongnormal );
				break;

			}
#else
			{
				double	v1x[3], v2x[3];
				double	aax, d1x;
				float	vsp[3];
				float	d2x;
				int k;

				for (k=0 ; k<3 ; k++)
				{
					v1x[k] = (double)p1[k] - face_centroids[facenum][k];
					v2x[k] = (double)p2[k] - face_centroids[facenum][k];
					vsp[k] = spot[k] - face_centroids[facenum][k];
				}
				bb = DOT_ZYX( v2x, v2x );
				ab = DOT_ZYX( v2x, v1x );
				d2x = DOT_ZYX( vsp, v2x );
				d1x = DOT_ZYX( vsp, v1x );
				aax = DOT_ZYX( v1x, v1x );
				a1 = (d1x * bb - (double)d2x * ab) / (aax * bb - (double)ab * ab);
				a2 = (d2x - (double)a1 * ab) / bb;

				if ( a1 >= 0.0 && a2 >= 0.0)
				{
					double	w, tx;
					float	ty, tz;

					VectorAdd( es->interface_normal, es1->interface_normal, n1 );
					if ( VectorCompare( n1, vec3_origin ) )
						VectorCopy( facenormal, n1 );
					VectorNormalize(n1);

					VectorAdd( es->interface_normal, es2->interface_normal, n2 );
					if ( VectorCompare( n2, vec3_origin ) )
						VectorCopy( facenormal, n2 );
					VectorNormalize(n2);

					w = 1.0 - a1 - a2;
					tx = (double)n1[0] * a1;
					ty = n1[1] * a1;
					tz = n1[2] * a1;
					phongnormal[0] = facenormal[0] * w + tx;
					phongnormal[1] = facenormal[1] * w + ty;
					phongnormal[2] = facenormal[2] * w + tz;

					tx = (double)n2[0] * a2;
					ty = n2[1] * a2;
					tz = n2[2] * a2;
					phongnormal[0] = phongnormal[0] + tx;
					phongnormal[1] = phongnormal[1] + ty;
					phongnormal[2] = phongnormal[2] + tz;
					VectorNormalize( phongnormal );
					break;
				}
			}
#endif
		}
	}
}

static unsigned int hash_facelight(facelight_t *fl, unsigned int hash, int index, int verbose)
{
    int style;

    if (verbose) {
        printf("facelight[%d] {\n", index);
        printf("    numsamples = %d\n", fl->numsamples);
    }

    hash = fnv1a_bytes(&fl->numsamples, sizeof(fl->numsamples), hash);

    for (style = 0; style < MAXLIGHTMAPS; style++)
    {
        if (fl->samples[style] != NULL)
        {
            int i;

            if (verbose) printf("    samples[%d] {\n", style);

            for (i = 0; i < fl->numsamples; i++)
            {
                sample_t *s = &fl->samples[style][i];

                if (verbose) {
                    printf("        sample[%d] {\n", i);
                    print_vec3("pos", s->pos);
                    print_vec3("light", s->light);
                    printf("        }\n");
                }

                hash = fnv1a_bytes(s->pos,   sizeof(s->pos),   hash);
                hash = fnv1a_bytes(s->light, sizeof(s->light), hash);
            }

            if (verbose) printf("    }\n");
        }
        else
        {
            unsigned int nullmarker = 0xFFFFFFFFu;

            if (verbose) printf("    samples[%d] = NULL\n", style);

            hash = fnv1a_bytes(&nullmarker, sizeof(nullmarker), hash);
        }
    }

    if (verbose) printf("}\n");

    return hash;
}

void hash_facelights(int verbose)
{
    unsigned int hash = 2166136261u;
    int i;

    if (verbose) printf("=== facelights ===\n");

    for (i = 0; i < numfaces; i++)
    {
        hash = hash_facelight(&facelight[i], hash, i, verbose);
    }

    printf("facelights count: %d, hash: 0x%08X\n", numfaces, hash);
}

/*
=============
BuildFacelights
=============
*/
void BuildFacelights (int facenum)
{
	dface_t		*f;
	vec3_t		sampled[MAXLIGHTMAPS];
	lightinfo_t	l;
	int			i, j, k;
	sample_t	*s;
	float		*spot;
	patch_t		*patch;
	byte		pvs[(MAX_MAP_LEAFS+7)/8];
    int         thisoffset = -1, lastoffset = -1;
	int			lightmapwidth, lightmapheight, size;
	vec3_t centroid = { 0, 0, 0 };

	f = &dfaces[facenum];

//
// some surfaces don't need lightmaps
//
	f->lightofs = -1;
	for (j=0 ; j<MAXLIGHTMAPS ; j++)
		f->styles[j] = 255;

	if ( texinfo[f->texinfo].flags & TEX_SPECIAL)
		return;		// non-lit texture

	f->styles[0] = 0; // Everyone gets the style zero map.

	memset (&l, 0, sizeof(l));
	l.surfnum = facenum;
	l.face = f;

//
// rotate plane
//
	VectorCopy (dplanes[f->planenum].normal, l.facenormal);
	l.facedist = dplanes[f->planenum].dist;
	if (f->side)
	{
		VectorSubtract (vec3_origin, l.facenormal, l.facenormal);
		l.facedist = -l.facedist;
	}

	CalcFaceVectors (&l);
	CalcFaceExtents (&l);
	CalcPoints (&l);

	lightmapwidth = l.texsize[0]+1;
	lightmapheight = l.texsize[1]+1;

	size = lightmapwidth*lightmapheight;
	if (size > SINGLEMAP)
		Error ("Bad lightmap size");

	facelight[facenum].numsamples = l.numsurfpt;

	for (k=0 ; k<MAXLIGHTMAPS; k++)
		facelight[facenum].samples[k] = calloc(l.numsurfpt, sizeof(sample_t));

	spot = l.surfpt[0];
	for (i=0 ; i<l.numsurfpt ; i++, spot += 3)
	{
		vec3_t	pointnormal = {0,0,0};

		for (k=0 ; k<MAXLIGHTMAPS; k++)
			VectorCopy (spot, facelight[facenum].samples[k][i].pos);

	    // get the PVS for the pos to limit the number of checks
        if (!visdatasize)
        {       
            memset (pvs, 255, (numleafs+7)/8 );
            lastoffset = -1;
        }
        else 
        {
            dleaf_t *leaf = PointInLeaf( spot );
            thisoffset = leaf->visofs;
            if ( i == 0 || thisoffset != lastoffset )
            { 
                if (thisoffset == -1)
                        Error ("leaf->visofs == -1");

                DecompressVis (&dvisdata[leaf->visofs], pvs);
            }
            lastoffset = thisoffset;
        }

		for( j = 0; j < MAXLIGHTMAPS; j++)
			VectorFill( sampled[j], 0 );

		// If we are doing "extra" samples, oversample the direct light around the point.
		if ( extra )
		{
			int		weighting[3][3] = { { 5, 9, 5 }, { 9, 16, 9 }, { 5, 9, 5 } };
			vec3_t	pos;
			int		s, t, subsamples = 0;
			for ( t = -1; t <= 1; t ++ )
			{
				for ( s = -1; s <= 1; s++ )
				{
					int	subsample = i + t * lightmapwidth + s;
					int	sample_s = i % lightmapwidth;
					int	sample_t = i / lightmapwidth;
					if ( (0 <= s+sample_s) && (s+sample_s < lightmapwidth)
					  && (0 <= t+sample_t) && (t+sample_t < lightmapheight) )
					{
						vec3_t		subsampled[MAXLIGHTMAPS];
						for( j = 0; j < MAXLIGHTMAPS; j++)
							VectorFill( subsampled[j], 0 );
						// Calculate the point one third of the way toward the "subsample point"
#if defined(_MSC_VER) && _MSC_VER <= 1200
						VectorCopy( l.surfpt[i], pos );
						VectorAdd( pos, l.surfpt[i], pos );
						VectorAdd( pos, l.surfpt[subsample], pos );
						VectorScale( pos, 1.0/3.0, pos );
#else
						{
							double x = (double)l.surfpt[i][0] + l.surfpt[i][0] + l.surfpt[subsample][0];
							pos[1] = l.surfpt[i][1] + l.surfpt[i][1] + l.surfpt[subsample][1];
							pos[2] = l.surfpt[i][2] + l.surfpt[i][2] + l.surfpt[subsample][2];
							pos[0] = (float)(x * (double)(1.0/3.0));
							pos[1] = (float)(pos[1] * (double)(1.0/3.0));
							pos[2] = (float)(pos[2] * (double)(1.0/3.0));
						}
#endif

						GetPhongNormal( facenum, pos, pointnormal );
						GatherSampleLight( pos, pvs, pointnormal, subsampled, f->styles );
						for( j = 0; j < MAXLIGHTMAPS && (f->styles[j] != 255); j++)
							{
#if defined(_MSC_VER) && _MSC_VER <= 1200
							VectorScale( subsampled[j], weighting[s+1][t+1], subsampled[j] );
							VectorAdd( sampled[j], subsampled[j], sampled[j] );
#else
							double p2 = (double)weighting[s+1][t+1] * subsampled[j][2];
							subsampled[j][0] = weighting[s+1][t+1] * subsampled[j][0];
							subsampled[j][1] = weighting[s+1][t+1] * subsampled[j][1];
							subsampled[j][2] = (float)p2;
							sampled[j][0] = sampled[j][0] + subsampled[j][0];
							sampled[j][1] = sampled[j][1] + subsampled[j][1];
							sampled[j][2] = (float)(p2 + sampled[j][2]);
#endif
							}
						subsamples += weighting[s+1][t+1];
					}
				}
			}
			for( j=0; j < MAXLIGHTMAPS && (f->styles[j] != 255); j++ )
				VectorScale( sampled[j], 1.0/subsamples, sampled[j] );
		}
		else
		{
			GetPhongNormal( facenum, spot, pointnormal );
			GatherSampleLight( spot, pvs, pointnormal, sampled, f->styles );
		}

		for( j=0; j < MAXLIGHTMAPS && (f->styles[j] != 255); j++ )
		{
			VectorCopy (sampled[j], facelight[facenum].samples[j][i].light );
			if ( f->styles[j] == 0 )
			{
				AddSampleToPatch ( &facelight[facenum].samples[j][i], facenum);
			}
		}
	}

	// average up the direct light on each patch for radiosity
	if (numbounce > 0)
	{
		for (patch = face_patches[facenum] ; patch ; patch=patch->next)
		{
			if (patch->samples)
			{ 
				vec3_t v;		// BUGBUG: Use a weighted average instead?
#if defined(_MSC_VER) && _MSC_VER <= 1200
				VectorScale( patch->samplelight, (1.0f/patch->samples), v );
				VectorAdd( patch->totallight, v, patch->totallight );
				VectorAdd( patch->directlight, v, patch->directlight );
#else
				double scale = (double)1.0f/patch->samples;
				double vz = patch->samplelight[2] * scale;
				v[0] = patch->samplelight[0] * scale;
				v[1] = patch->samplelight[1] * scale;
				patch->totallight[0] += v[0];
				patch->totallight[1] += v[1];
				patch->totallight[2] += vz;
				patch->directlight[0] += v[0];
				patch->directlight[1] += v[1];
				patch->directlight[2] += vz;
#endif
			}
		}
	}

	// add an ambient term if desired
	if (ambient[0] || ambient[1] || ambient[2])
	{
		for( j=0; j < MAXLIGHTMAPS && f->styles[j] != 255; j++ )
		{
			if ( f->styles[j] == 0 )
			{
				s = facelight[facenum].samples[j];
				for (i=0 ; i<l.numsurfpt ; i++, s++)
					VectorAdd(s->light, ambient, s->light);
				break;
			}
		}

	}

	// light from dlight_threshold and above is sent out, but the
	// texture itself should still be full bright

	// if( VectorAvg( face_patches[facenum]->baselight ) >= dlight_threshold)	// Now all lighted surfaces glow
	{
		for( j=0; j < MAXLIGHTMAPS && f->styles[j] != 255; j++ )
		{
			if ( f->styles[j] == 0 )
			{
				s = facelight[facenum].samples[j];
				for (i=0 ; i<l.numsurfpt ; i++, s++)
					VectorAdd( s->light, face_patches[facenum]->baselight, s->light ); 
				break;
			}
		}
	}
}

/*
=============
ProgressiveRefinement

Progressive mesh refinement of the patches
=============
*/

int
ProgressiveRefinement()
{
	return 0;
}

/*
=============
PrecompLightmapOffsets
=============
*/

void
PrecompLightmapOffsets()
{
int			facenum;
dface_t		*f;
patch_t		*patch;
facelight_t	*fl;
int			lightstyles;

lightdatasize = 0;

for( facenum = 0; facenum < numfaces; facenum++ )
	{
	f = &dfaces[facenum];
	fl = &facelight[facenum];

	if ( texinfo[f->texinfo].flags & TEX_SPECIAL)
		continue;		// non-lit texture

	for (lightstyles=0; lightstyles < MAXLIGHTMAPS; lightstyles++ )
		if ( f->styles[lightstyles] == 255 )
			break;

	if ( !lightstyles )
		continue;

	f->lightofs = lightdatasize;
	lightdatasize += fl->numsamples * 3 * lightstyles;
	}
}

void hash_dfaces(int verbose)
{
    unsigned int hash = 2166136261u;
    int i;

    for (i = 0; i < numfaces; i++)
    {
        if (verbose) printf("  face[%d] lightofs=%d styles=%d,%d,%d,%d\n", i,
            dfaces[i].lightofs, dfaces[i].styles[0], dfaces[i].styles[1],
            dfaces[i].styles[2], dfaces[i].styles[3]);
        hash = fnv1a_bytes(&dfaces[i], sizeof(dface_t), hash);
    }
    hash = fnv1a_bytes(&lightdatasize, sizeof(lightdatasize), hash);
    printf("dfaces hash: 0x%08X (lightdatasize %d)\n", hash, lightdatasize);
}

void hash_lightdata(int verbose)
{
    unsigned int hash = 2166136261u;
    int i, j, n;

    if (verbose)
        for (i = 0; i < lightdatasize; i += 16)
        {
            n = lightdatasize - i < 16 ? lightdatasize - i : 16;
            printf("%08X:", i);
            for (j = 0; j < n; j++) printf(" %02X", dlightdata[i + j]);
            printf("\n");
        }
    hash = fnv1a_bytes(dlightdata, lightdatasize, hash);
    printf("lightdata hash: 0x%08X\n", hash);
}

/*
=============
FinalLightFace

Add the indirect lighting on top of the direct
lighting and save into final map format
=============
*/
void FinalLightFace (int facenum)
{
	dface_t	*f, *f2;
	int		i, j, k;
	vec3_t	lb, v;
	patch_t	*patch;
	triangulation_t	*trian;
	edgeshare_t	*es;
	int		edgenum;
	facelight_t	*fl;
	sample_t	*samp;
	triangle_t	*last_tri;
	float		minlight;
	int			lightstyles;

	f = &dfaces[facenum];
	fl = &facelight[facenum];

	if ( texinfo[f->texinfo].flags & TEX_SPECIAL)
		return;		// non-lit texture

	for (lightstyles=0; lightstyles < MAXLIGHTMAPS; lightstyles++ )
		if ( f->styles[lightstyles] == 255 )
			break;

	if ( !lightstyles )
		return;

	//
	// set up the triangulation
	//
	if (numbounce > 0)
	{
		trian = AllocTriangulation (&dplanes[f->planenum]);

		for (patch = face_patches[facenum] ; patch ; patch=patch->next)
			AddPatchToTriangulation (patch, trian);
		for (j=0 ; j<f->numedges ; j++)
		{
			edgenum = dsurfedges[f->firstedge + j];
			if (edgenum > 0)
			{
				es = &edgeshare[edgenum];
				f2 = es->faces[1];
			}
			else
			{
				es = &edgeshare[-edgenum];
				f2 = es->faces[0];
			}

			if (!es->coplanar && VectorCompare(vec3_origin, es->interface_normal) )
				continue;
			for (patch = face_patches[f2-dfaces] ; patch ; patch=patch->next)
				AddPatchToTriangulation (patch, trian);
		}

		TriangulatePoints (trian);
	}
	//
	// sample the triangulation
	//
	minlight = FloatForKey (face_entity[facenum], "_minlight") * 128;

	for (k=0 ; k < lightstyles; k++ )
	{
		last_tri = NULL;
		samp = fl->samples[k];
		for (j=0 ; j<fl->numsamples ; j++, samp++)
		{
			// Should be a VectorCopy, but we scale by 2 to compensate for an earlier lighting flaw
			// Specifically, the directlight contribution was included in the bounced light AND the directlight
			// Since many of the levels were built with this assumption, this "fudge factor" compensates for it.
			VectorScale( samp->light, 2.0, lb ); 

			if (numbounce > 0 && k == 0 )
			{
				SampleTriangulation (samp->pos, trian, &last_tri, v);
				VectorAdd( lb, v, lb );
			}

			VectorScale( lb, lightscale, lb );

			// clip from the bottom first
			for( i=0; i<3; i++ )
				if( lb[i] < minlight )
					lb[i] = minlight;

			// clip from the top
			if( lb[0]>maxlight || lb[1]>maxlight || lb[2]>maxlight )
			{
				// find max value and scale the whole color down;
				float max = lb[0] > lb[1] ? lb[0] : lb[1];
				max = max > lb[2] ? max : lb[2];

				for( i=0; i<3; i++ )
#if defined(_MSC_VER) && _MSC_VER <= 1200
					lb[i] = ( lb[i] * maxlight ) / max;
#else
					lb[i] = ( (double)lb[i] * maxlight ) / max;
#endif
			}

			// gamma adjust
			if (gamma != 1.0)
				for( i=0; i<3; i++ )
					lb[i] = (float)pow( lb[i] / 256.0f, gamma ) * 256.0f;

			dlightdata[f->lightofs + k*fl->numsamples*3 + j*3] = (unsigned char)lb[0];
			dlightdata[f->lightofs + k*fl->numsamples*3 + j*3 + 1] = (unsigned char)lb[1];
			dlightdata[f->lightofs + k*fl->numsamples*3 + j*3 + 2] = (unsigned char)lb[2];
		}
	}

	if (numbounce > 0)
		FreeTriangulation (trian);
}
