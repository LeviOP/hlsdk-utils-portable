/***
*
*	Copyright (c) 1996-2002, Valve LLC. All rights reserved.
*	
*	This product contains software technology licensed from Id 
*	Software, Inc. ("Id Technology").  Id Technology (c) 1996 Id Software, Inc. 
*	All Rights Reserved.
*
****/

static unsigned int fnv1a_bytes_array(const void *data, unsigned len)
{
	unsigned int hash = 2166136261u;
	const unsigned char *bytes = (const unsigned char *)data;
	unsigned i;
	for (i = 0; i < len; i++)
	{
		hash ^= bytes[i];
		hash *= 16777619u;
	}
	return hash;
}

#define HASH_ARRAY(arr, count) \
	printf("%s count: %d, hash: 0x%08X\n", #arr, (int)(count), \
			fnv1a_bytes_array((arr), (size_t)(count) * sizeof((arr)[0])))

#if !(defined(_MSC_VER) && _MSC_VER <= 1200)
#define DOT_ZYX(a,b) (((a)[2]*(b)[2] + (a)[1]*(b)[1]) + (a)[0]*(b)[0])
#define DOT_ZXY(a,b) (((a)[2]*(b)[2] + (a)[0]*(b)[0]) + (a)[1]*(b)[1])
#define DOT_ZYX_D(a,b) ((double)(a)[2]*(b)[2] + (double)(a)[1]*(b)[1] + (double)(a)[0]*(b)[0])
#define SCALE3(v,s,o) ((o)[0]=(v)[0]*(s), (o)[1]=(v)[1]*(s), (o)[2]=(v)[2]*(s))
#endif

void hash_facelights(int verbose);
void hash_dfaces(int verbose);
void hash_lightdata(int verbose);

#include "cmdlib.h"
#include "mathlib.h"
#include "bspfile.h"
#include "polylib.h"
#include "threads.h"

#ifdef WIN32
#include <windows.h>
#else
#include <limits.h>
#define MAX_PATH PATH_MAX
#define _MAX_PATH PATH_MAX
typedef int 		BOOL;
#define FALSE		    0
#define TRUE		    1
#ifndef NOMINMAX
#ifndef max
#define max(a,b)			(((a) > (b)) ? (a) : (b))
#endif
#ifndef min
#define min(a,b)			(((a) < (b)) ? (a) : (b))
#endif
#endif
#endif

#include <sys/types.h>
#include <sys/stat.h>
#ifndef _WIN32
#define _stat stat
#define _S_IREAD  S_IRUSR
#define _S_IWRITE S_IWUSR
#endif

#ifdef _WIN32
#pragma warning(disable: 4142 4028)
#define filelength IO_filelength
#include <io.h>
#undef filelength
#pragma warning(default: 4142 4028)
#endif

#include <fcntl.h>
#ifndef _WIN32
#define _O_RDONLY O_RDONLY
#define _O_WRONLY O_WRONLY
#define _O_RDWR O_RDWR
#define _O_CREAT  O_CREAT
#define _O_TRUNC  O_TRUNC
#define _O_BINARY 0
#include <unistd.h>
#define _open open
#define _read read
#define _write write
#define _close close
#define _access access
#define _lseek lseek
#endif
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/statvfs.h>
#endif
#include <ctype.h>

typedef enum
{
	emit_surface,
	emit_point,
	emit_spotlight,
	emit_skylight
} emittype_t;



typedef struct directlight_s
{
	struct directlight_s *next;
	emittype_t	type;
    int			style;
	vec3_t		origin;
	vec3_t		intensity;
	vec3_t		normal;		// for surfaces and spotlights
	float		stopdot;		// for spotlights
	float		stopdot2;		// for spotlights
} directlight_t;


#define	TRANSFER_SCALE (1.0f/16384)
#define	INVERSE_TRANSFER_SCALE	16384

typedef struct
{
	unsigned short	patch;
	unsigned short	transfer;
} transfer_t;


#define	MAX_PATCHES	65536

typedef struct patch_s
{
	winding_t	*winding;
	vec3_t		mins, maxs, face_mins, face_maxs;
	struct patch_s		*next;		// next in face
	int			numtransfers;
	transfer_t	*transfers;
	vec3_t		origin;
	vec3_t		normal;

	dplane_t	*plane;

	float		chop;				// smallest acceptable width of patch face
	float		scale[2];			// Scaling of texture in s & t

	qboolean	sky;

	vec3_t		totallight;			// accumulated by radiosity
									// does NOT include light
									// accounted for by direct lighting
	vec3_t		baselight;			// emissivity only
	vec3_t		directlight;		// direct light value
	float		area;

	vec3_t		reflectivity;		// Average RGB of texture, modified by material type.

	vec3_t		samplelight;
	int			samples;		// for averaging direct light
	int			faceNumber;
} patch_t;

extern	patch_t		*face_patches[MAX_MAP_FACES];
extern	entity_t	*face_entity[MAX_MAP_FACES];
extern	vec3_t		face_offset[MAX_MAP_FACES];		// for rotating bmodels
extern  vec3_t		face_centroids[MAX_MAP_EDGES];
extern	patch_t		patches[MAX_PATCHES];
extern	unsigned	num_patches;

extern	int		leafparents[MAX_MAP_LEAFS];
extern	int		nodeparents[MAX_MAP_NODES];

extern	float	lightscale;
extern	float	dlight_threshold;
extern  float	coring;

void MakeShadowSplits (void);

//==============================================

#ifndef _MSC_VER
#define _int64 long long
#endif

_int64 getfreespace(char *filepath);
long getfilesize(char *filename);
time_t getfiletime(char *filename);

void BuildVisMatrix (void);
void FreeVisMatrix (void);
qboolean CheckVisBit (int p1, int p2);
void TouchVMFFile (void);

//==============================================

extern  qboolean extra;
extern	vec3_t ambient;
extern  float maxlight;
extern	unsigned numbounce;
extern	directlight_t	*directlights[MAX_MAP_LEAFS];
extern	byte	nodehit[MAX_MAP_NODES];
extern  float	gamma;
extern	float	indirect_sun;
extern	float	smoothing_threshold;

void MakeTnodes (dmodel_t *bm);
void PairEdges (void);
qboolean IsIncremental(char *filename);
int SaveIncremental(char *filename);
int PartialHead (void);
void BuildFacelights (int facenum);
void PrecompLightmapOffsets();
void FinalLightFace (int facenum);
void PvsForOrigin (vec3_t org, byte *pvs);
int TestLine_r (int node, vec3_t start, vec3_t stop);
void CreateDirectLights (void);
void DeleteDirectLights (void);
int ProgressiveRefinement (void);
vec_t PatchPlaneDist( patch_t *patch );
void GetPhongNormal( int facenum, vec3_t spot, vec3_t phongnormal );

dleaf_t		*PointInLeaf (vec3_t point);
