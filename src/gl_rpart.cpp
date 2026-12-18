

#include "quakedef.h"
#include "gl_quake.h"

// use classic Quake particles
// (note - enhanced particles not implemented yet...)
cvar_t r_classicparticles ("r_classicparticles", 1, CVAR_ARCHIVE);

// moved from glquake.h
typedef enum
{
	pt_pointfile,		// separate so that we can avoid clipping these particles against the world
	pt_static,
	pt_grav,
	pt_slowgrav,
	pt_fire,
	pt_explode,
	pt_explode2,
	pt_blob,
	pt_blob2
} ptype_t;

// !!! if this is changed, it must be changed in d_ifacea.h too !!!
typedef struct particle_s
{
	// driver-usable fields
	vec3_t		org;
	float		color;

	// drivers never touch the following fields
	struct particle_s	*next;
	vec3_t		vel;
	float		ramp;
	float		die;
	ptype_t		type;

	// render adjustable
	gltexture_t tex;
	float scale;
	float alpha;
	float fade;
	float growth;
	float scalemod;
	// GPU spawn record (R_CommitParticle)
	int slot;
	float spawntime;
	bool committed;
} particle_t;


gltexture_t particletexture = GLTEX_NONE;

// initially allocated batch - demo1 requires this number of particles,
// demo2 requires 2048, demo3 requires 3072 (rounding up to the nearest 1024 in each case)
#define PARTICLE_BATCH_SIZE      4096

// extra particles are allocated in batches of this size.  this
// is more than would be needed most of the time; we'd have to have
// 3 explosions going off exactly simultaneously to require an allocation
// beyond this amount.
#define PARTICLE_EXTRA_SIZE      2048

// particle colour ramps
int		ramp1[8] = {0x6f, 0x6d, 0x6b, 0x69, 0x67, 0x65, 0x63, 0x61};
int		ramp2[8] = {0x6f, 0x6e, 0x6d, 0x6c, 0x6b, 0x6a, 0x68, 0x66};
int		ramp3[8] = {0x6d, 0x6b, 6, 5, 4, 3};

particle_t	*active_particles, *free_particles;

particle_t	*particles;
int	r_numparticles;
int r_numallocations;

vec3_t			r_pright, r_pup, r_ppn;



/*
===============
R_InitParticles
===============
*/
/*
=============================================================================
GPU particles

A particle is spawned as a record (origin, velocity, colour, alpha, scale and the
rates that change them, spawn time, lifetime) in a slot of a shader storage buffer.
particle.vert evaluates its motion, colour ramp, fade and growth at the current time,
and every live particle is drawn in one instanced call. The CPU keeps the lifetime and
clipping bookkeeping. The motion formulas are the closed forms of the per-frame
integration that used to run in R_UpdateParticles (G = sv_gravity * 0.05 in units/s^2).
=============================================================================
*/

#include <vector>
#include <cmath>
#include <algorithm>

// one spawn record per particle slot, four vec4s in particle.vert
typedef struct partrec_s
{
	float	org[3], spawntime;			// origin at spawn, spawn time
	float	vel[3], type;				// velocity at spawn, ptype_t
	float	color, alpha, fade, ramp;	// palette index, alpha, fade rate, ramp position
	float	scale, growth, scalemod, life;	// size, growth rate, distance scale, lifetime
} partrec_t;

static std::vector<partrec_t> partrecs;		// CPU copy of the records, indexed by slot
static std::vector<int> partslot_free;		// slots released by expired particles
static int partslot_high = 0;				// slots handed out so far
static int partrec_dirty_lo = 0, partrec_dirty_hi = -1;	// records changed since the last upload

static GLuint gl_VAO_Particles = 0;
static GLuint gl_VBO_PartSlots = 0;			// per-instance slot indices, streamed
static GLuint gl_SSBO_PartRecs = 0;			// partrec_t per slot
static GLuint gl_SSBO_PartPalette = 0;		// vec4 palette[256], float ramps[24]
static size_t partrec_gl_count = 0;			// records held by gl_SSBO_PartRecs
static bool partpalette_uploaded = false;

static int R_AllocParticleSlot (void)
{
	int slot;

	if (!partslot_free.empty ())
	{
		slot = partslot_free.back ();
		partslot_free.pop_back ();
		return slot;
	}

	slot = partslot_high++;

	// the GPU copy is re-created in full the next time particles are drawn
	if ((size_t) slot >= partrecs.size ())
		partrecs.resize (partrecs.empty () ? 8192 : partrecs.size () * 2);

	return slot;
}

static void R_ReleaseParticleSlot (int slot)
{
	partslot_free.push_back (slot);
}

static void R_ResetParticleSlots (void)
{
	partslot_free.clear ();
	partslot_high = 0;
}

void R_InitParticles (void)
{

	// setup anything else we need here...
}


/*
===============
R_ClearParticles
===============
*/
void R_ClearParticles (void)
{
	R_ResetParticleSlots ();
	int i;

	free_particles = (particle_t *) Heap_TagAlloc (TAG_PARTICLES, PARTICLE_BATCH_SIZE * sizeof (particle_t));
	active_particles = NULL;

	for (i = 0; i < PARTICLE_BATCH_SIZE; i++)
		free_particles[i].next = &free_particles[i + 1];

	free_particles[PARTICLE_BATCH_SIZE - 1].next = NULL;

	// track the number of particles
	r_numparticles = PARTICLE_BATCH_SIZE;

	// no allocations have been done yet
	r_numallocations = 0;
}


/*
===============
R_ResetParticles

Drops the particle lists without allocating anything.  Called from Host_ClearMemory
*before* the per-map heap blocks are released: free_particles/active_particles live
in TAG_PARTICLES memory, so leaving them set would have the next particle spawn
write into a freed block.  R_NewMap -> R_ClearParticles rebuilds the lists afterwards.
===============
*/
void R_ResetParticles (void)
{
	R_ResetParticleSlots ();
	free_particles = NULL;
	active_particles = NULL;
	particles = NULL;
	r_numparticles = 0;
}


particle_t *R_NewParticle (void)
{
	particle_t *p;
	int i;

	if (free_particles)
	{
		// just take from the free list
		p = free_particles;
		free_particles = p->next;
		p->next = active_particles;
		active_particles = p;

		// set default parameters
		// (these may be overwritten as required)
		// scale was 1.5, but we're going -/+, not just -, so we need to halve it.
		p->tex = particletexture;
		p->scale = 0.75;
		p->alpha = 255;
		p->fade = 0;
		p->growth = 0;
		p->scalemod = 0.004;
		p->slot = R_AllocParticleSlot ();
		p->spawntime = (float) cl.time;
		p->committed = false;

		return p;
	}
	else
	{
		// testing
		// Con_Printf ("%i Particle Allocations!\n", ++r_numallocations);

		// alloc some more free particles
		free_particles = (particle_t *) Heap_TagAlloc (TAG_PARTICLES, PARTICLE_EXTRA_SIZE * sizeof (particle_t));

		// link them up
		for (i = 0; i < PARTICLE_EXTRA_SIZE; i++)
			free_particles[i].next = &free_particles[i + 1];

		// finish the link
		free_particles[PARTICLE_EXTRA_SIZE - 1].next = NULL;

		// track the number of particles we have
		r_numparticles += PARTICLE_EXTRA_SIZE;

		// call recursively to return the first new free particle
		return R_NewParticle ();
	}
}


#ifdef QUAKE2
void R_DarkFieldParticles (entity_t *ent)
{
	int			i, j, k;
	particle_t	*p;
	float		vel;
	vec3_t		dir;
	vec3_t		org;

	org[0] = ent->origin[0];
	org[1] = ent->origin[1];
	org[2] = ent->origin[2];
	for (i=-16 ; i<16 ; i+=8)
		for (j=-16 ; j<16 ; j+=8)
			for (k=0 ; k<32 ; k+=8)
			{
				p = R_NewParticle ();
		
				p->die = cl.time + 0.2 + (rand()&7) * 0.02;
				p->color = 150 + rand()%6;
				p->type = pt_slowgrav;
				
				dir[0] = j*8;
				dir[1] = i*8;
				dir[2] = k*8;
	
				p->org[0] = org[0] + i + (rand()&3);
				p->org[1] = org[1] + j + (rand()&3);
				p->org[2] = org[2] + k + (rand()&3);
	
				VectorNormalize (dir);						
				vel = 50 + (rand()&63);
				VectorScale (dir, vel, p->vel);
			}
}
#endif


/*
===============
R_EntityParticles
===============
*/

#define NUMVERTEXNORMALS	162
extern	float	r_avertexnormals[NUMVERTEXNORMALS][3];
vec3_t	avelocities[NUMVERTEXNORMALS];
float	beamlength = 16;
vec3_t	avelocity = {23, 7, 3};
float	partstep = 0.01;
float	timescale = 0.01;

void R_EntityParticles (entity_t *ent)
{
	int			count;
	int			i;
	particle_t	*p;
	float		angle;
	float		sr, sp, sy, cr, cp, cy;
	vec3_t		forward;
	float		dist;
	
	dist = 64;
	count = 50;

if (!avelocities[0][0])
{
for (i=0 ; i<NUMVERTEXNORMALS*3 ; i++)
avelocities[0][i] = (rand()&255) * 0.01;
}


	for (i=0 ; i<NUMVERTEXNORMALS ; i++)
	{
		angle = cl.time * avelocities[i][0];
		sy = sin(angle);
		cy = cos(angle);
		angle = cl.time * avelocities[i][1];
		sp = sin(angle);
		cp = cos(angle);
		angle = cl.time * avelocities[i][2];
		sr = sin(angle);
		cr = cos(angle);
	
		forward[0] = cp*cy;
		forward[1] = cp*sy;
		forward[2] = -sp;

		p = R_NewParticle ();

		p->die = cl.time + 0.01;
		p->color = 0x6f;
		p->type = pt_explode;
		
		p->org[0] = ent->origin[0] + r_avertexnormals[i][0]*dist + forward[0]*beamlength;			
		p->org[1] = ent->origin[1] + r_avertexnormals[i][1]*dist + forward[1]*beamlength;			
		p->org[2] = ent->origin[2] + r_avertexnormals[i][2]*dist + forward[2]*beamlength;			
	}
}


void R_ReadPointFile_f (void)
{
	FILE	*f;
	vec3_t	org;
	int		r;
	int		c;
	particle_t	*p;
	char	name[MAX_OSPATH];
	
	sprintf (name,"maps/%s.pts", sv.name);

	COM_FOpenFile (name, &f);
	if (!f)
	{
		Con_Printf ("couldn't open %s\n", name);
		return;
	}
	
	Con_Printf ("Reading %s...\n", name);
	c = 0;
	for ( ;; )
	{
		r = fscanf (f,"%f %f %f\n", &org[0], &org[1], &org[2]);
		if (r != 3)
			break;
		c++;

		p = R_NewParticle ();
		
		p->die = 99999;
		p->color = (-c)&15;
		p->type = pt_pointfile;
		VectorCopy (vec3_origin, p->vel);
		VectorCopy (org, p->org);
	}

	fclose (f);
	Con_Printf ("%i points read\n", c);
}

/*
===============
R_ParseParticleEffect

Parse an effect out of the server message
===============
*/
void R_ParseParticleEffect (void)
{
	vec3_t		org, dir;
	int			i, count, msgcount, color;
	
	for (i=0 ; i<3 ; i++)
		org[i] = MSG_ReadCoord ();
	for (i=0 ; i<3 ; i++)
		dir[i] = MSG_ReadChar () * (1.0/16);
	msgcount = MSG_ReadByte ();
	color = MSG_ReadByte ();

if (msgcount == 255)
	count = 1024;
else
	count = msgcount;
	
	R_RunParticleEffect (org, dir, color, count);
}
	
/*
===============
R_ParticleExplosion

===============
*/
void R_ParticleExplosion (vec3_t org)
{
	int			i, j;
	particle_t	*p;
	
	for (i=0 ; i<1024 ; i++)
	{
		p = R_NewParticle ();

		p->die = cl.time + 5;
		p->color = ramp1[0];
		p->ramp = rand()&3;
		if (i & 1)
		{
			p->type = pt_explode;
			for (j=0 ; j<3 ; j++)
			{
				p->org[j] = org[j] + ((rand()%32)-16);
				p->vel[j] = (rand()%512)-256;
			}
		}
		else
		{
			p->type = pt_explode2;
			for (j=0 ; j<3 ; j++)
			{
				p->org[j] = org[j] + ((rand()%32)-16);
				p->vel[j] = (rand()%512)-256;
			}
		}
	}
}

/*
===============
R_ParticleExplosion2

===============
*/
void R_ParticleExplosion2 (vec3_t org, int colorStart, int colorLength)
{
	int			i, j;
	particle_t	*p;
	int			colorMod = 0;

	for (i=0; i<512; i++)
	{
		p = R_NewParticle ();

		p->die = cl.time + 0.3;
		p->color = colorStart + (colorMod % colorLength);
		colorMod++;

		p->type = pt_blob;
		for (j=0 ; j<3 ; j++)
		{
			p->org[j] = org[j] + ((rand()%32)-16);
			p->vel[j] = (rand()%512)-256;
		}
	}
}

/*
===============
R_BlobExplosion

===============
*/
void R_BlobExplosion (vec3_t org)
{
	int			i, j;
	particle_t	*p;
	
	for (i=0 ; i<1024 ; i++)
	{
		p = R_NewParticle ();

		p->die = cl.time + 1 + (rand()&8)*0.05;

		if (i & 1)
		{
			p->type = pt_blob;
			p->color = 66 + rand()%6;
			for (j=0 ; j<3 ; j++)
			{
				p->org[j] = org[j] + ((rand()%32)-16);
				p->vel[j] = (rand()%512)-256;
			}
		}
		else
		{
			p->type = pt_blob2;
			p->color = 150 + rand()%6;
			for (j=0 ; j<3 ; j++)
			{
				p->org[j] = org[j] + ((rand()%32)-16);
				p->vel[j] = (rand()%512)-256;
			}
		}
	}
}

/*
===============
R_RunParticleEffect

===============
*/
void R_RunParticleEffect (vec3_t org, vec3_t dir, int color, int count)
{
	int			i, j;
	particle_t	*p;
	
	for (i=0 ; i<count ; i++)
	{
		p = R_NewParticle ();

		if (count == 1024)
		{	// rocket explosion
			p->die = cl.time + 5;
			p->color = ramp1[0];
			p->ramp = rand()&3;
			if (i & 1)
			{
				p->type = pt_explode;
				for (j=0 ; j<3 ; j++)
				{
					p->org[j] = org[j] + ((rand()%32)-16);
					p->vel[j] = (rand()%512)-256;
				}
			}
			else
			{
				p->type = pt_explode2;
				for (j=0 ; j<3 ; j++)
				{
					p->org[j] = org[j] + ((rand()%32)-16);
					p->vel[j] = (rand()%512)-256;
				}
			}
		}
		else
		{
			p->die = cl.time + 0.1*(rand()%5);
			p->color = (color&~7) + (rand()&7);
			p->type = pt_slowgrav;
			for (j=0 ; j<3 ; j++)
			{
				p->org[j] = org[j] + ((rand()&15)-8);
				p->vel[j] = dir[j]*15;// + (rand()%300)-150;
			}
		}
	}
}


/*
===============
R_LavaSplash

===============
*/
void R_LavaSplash (vec3_t org)
{
	int			i, j, k;
	particle_t	*p;
	float		vel;
	vec3_t		dir;

	for (i=-16 ; i<16 ; i++)
		for (j=-16 ; j<16 ; j++)
			for (k=0 ; k<1 ; k++)
			{
				p = R_NewParticle ();
		
				p->die = cl.time + 2 + (rand()&31) * 0.02;
				p->color = 224 + (rand()&7);
				p->type = pt_slowgrav;
				
				dir[0] = j*8 + (rand()&7);
				dir[1] = i*8 + (rand()&7);
				dir[2] = 256;
	
				p->org[0] = org[0] + dir[0];
				p->org[1] = org[1] + dir[1];
				p->org[2] = org[2] + (rand()&63);
	
				VectorNormalize (dir);						
				vel = 50 + (rand()&63);
				VectorScale (dir, vel, p->vel);
			}
}

/*
===============
R_TeleportSplash

===============
*/
void R_TeleportSplash (vec3_t org)
{
	int			i, j, k;
	particle_t	*p;
	float		vel;
	vec3_t		dir;

	for (i=-16 ; i<16 ; i+=4)
		for (j=-16 ; j<16 ; j+=4)
			for (k=-24 ; k<32 ; k+=4)
			{
				p = R_NewParticle ();
		
				p->die = cl.time + 0.2 + (rand()&7) * 0.02;
				p->color = 7 + (rand()&7);
				p->type = pt_slowgrav;
				
				dir[0] = j*8;
				dir[1] = i*8;
				dir[2] = k*8;
	
				p->org[0] = org[0] + i + (rand()&3);
				p->org[1] = org[1] + j + (rand()&3);
				p->org[2] = org[2] + k + (rand()&3);
	
				VectorNormalize (dir);						
				vel = 50 + (rand()&63);
				VectorScale (dir, vel, p->vel);
			}
}

void R_RocketTrail (vec3_t start, vec3_t end, int type)
{
	vec3_t		vec;
	float		len;
	int			j;
	particle_t	*p;
	int			dec;
	static int	tracercount;

	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);
	if (type < 128)
		dec = 3;
	else
	{
		dec = 1;
		type -= 128;
	}

	while (len > 0)
	{
		len -= dec;

		p = R_NewParticle ();
		
		VectorCopy (vec3_origin, p->vel);
		p->die = cl.time + 2;

		switch (type)
		{
			case 0:	// rocket trail
				p->ramp = (rand()&3);
				p->color = ramp3[(int)p->ramp];
				p->type = pt_fire;
				for (j=0 ; j<3 ; j++)
					p->org[j] = start[j] + ((rand()%6)-3);
				break;

			case 1:	// smoke smoke
				p->ramp = (rand()&3) + 2;
				p->color = ramp3[(int)p->ramp];
				p->type = pt_fire;
				for (j=0 ; j<3 ; j++)
					p->org[j] = start[j] + ((rand()%6)-3);
				break;

			case 2:	// blood
				p->type = pt_grav;
				p->color = 67 + (rand()&3);
				for (j=0 ; j<3 ; j++)
					p->org[j] = start[j] + ((rand()%6)-3);
				break;

			case 3:
			case 5:	// tracer
				p->die = cl.time + 0.5;
				p->type = pt_static;
				if (type == 3)
					p->color = 52 + ((tracercount&4)<<1);
				else
					p->color = 230 + ((tracercount&4)<<1);
			
				tracercount++;

				VectorCopy (start, p->org);
				if (tracercount & 1)
				{
					p->vel[0] = 30*vec[1];
					p->vel[1] = 30*-vec[0];
				}
				else
				{
					p->vel[0] = 30*-vec[1];
					p->vel[1] = 30*vec[0];
				}
				break;

			case 4:	// slight blood
				p->type = pt_grav;
				p->color = 67 + (rand()&3);
				for (j=0 ; j<3 ; j++)
					p->org[j] = start[j] + ((rand()%6)-3);
				len -= 3;
				break;

			case 6:	// voor trail
				p->color = 9*16 + 8 + (rand()&3);
				p->type = pt_static;
				p->die = cl.time + 0.3;
				for (j=0 ; j<3 ; j++)
					p->org[j] = start[j] + ((rand()&15)-8);
				break;
		}
		

		VectorAdd (start, vec, start);
	}
}


/*
===============
R_DrawParticles
===============
*/
extern	cvar_t	sv_gravity;




float partst[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
float partv[6][2] = {{-1, -1}, {-1, 1}, {1, -1}, {-1, 1}, {1, 1}, {1, -1}};

/*
=============
R_ParticleOrigin

Position of a particle t seconds after it was spawned. This is the same closed form as
ParticleOrigin in particle.vert; it is used for the solid/sky clip test.
=============
*/
static void R_ParticleOrigin (const particle_t *p, float t, vec3_t out)
{
	float G = sv_gravity.value * 0.05f;
	const float *org = p->org;
	const float *vel = p->vel;

	out[0] = org[0] + vel[0] * t;
	out[1] = org[1] + vel[1] * t;
	out[2] = org[2] + vel[2] * t;

	switch (p->type)
	{
	case pt_fire:
		out[2] += 0.5f * G * t * t;
		break;

	case pt_grav:
	case pt_slowgrav:
		out[2] -= 0.5f * G * t * t;
		break;

	case pt_explode:
	case pt_blob:
	{
		// velocity grows by 4/s, z also falls at G
		float e = expf (std::min (4.0f * t, 30.0f));

		out[0] = org[0] + vel[0] * (e - 1.0f) * 0.25f;
		out[1] = org[1] + vel[1] * (e - 1.0f) * 0.25f;
		out[2] = org[2] + (vel[2] - G * 0.25f) * (e - 1.0f) * 0.25f + G * t * 0.25f;
		break;
	}

	case pt_explode2:
	{
		// velocity decays at 1/s, z also falls at G
		float d = expf (-t);

		out[0] = org[0] + vel[0] * (1.0f - d);
		out[1] = org[1] + vel[1] * (1.0f - d);
		out[2] = org[2] + (vel[2] + G) * (1.0f - d) - G * t;
		break;
	}

	case pt_blob2:
	{
		// x and y decay at 4/s, z falls at G
		float d = expf (-4.0f * t);

		out[0] = org[0] + vel[0] * (1.0f - d) * 0.25f;
		out[1] = org[1] + vel[1] * (1.0f - d) * 0.25f;
		out[2] = org[2] + vel[2] * t - 0.5f * G * t * t;
		break;
	}

	default:
		break;
	}
}

/*
=============
R_CommitParticle

Writes a new particle's spawn record and works out its lifetime. The per-frame update
used to kill a particle when its alpha or scale ran out, or when its colour ramp reached
the end of the table, so those moments are found from the spawn values.
=============
*/
static void R_CommitParticle (particle_t *p)
{
	float life = p->die - p->spawntime;
	partrec_t *r;

	if (p->fade > 0) life = std::min (life, p->alpha / p->fade);
	if (p->growth < 0) life = std::min (life, -p->scale / p->growth);

	if (p->type == pt_fire) life = std::min (life, (6 - p->ramp) / 5.0f);
	else if (p->type == pt_explode) life = std::min (life, (8 - p->ramp) / 10.0f);
	else if (p->type == pt_explode2) life = std::min (life, (8 - p->ramp) / 15.0f);

	if (life < 0) life = 0;

	p->die = p->spawntime + life;

	r = &partrecs[p->slot];

	r->org[0] = p->org[0];
	r->org[1] = p->org[1];
	r->org[2] = p->org[2];
	r->spawntime = p->spawntime;
	r->vel[0] = p->vel[0];
	r->vel[1] = p->vel[1];
	r->vel[2] = p->vel[2];
	r->type = (float) p->type;
	r->color = p->color;
	r->alpha = p->alpha;
	r->fade = p->fade;
	r->ramp = p->ramp;
	r->scale = p->scale;
	r->growth = p->growth;
	r->scalemod = p->scalemod;
	r->life = life;

	if (partrec_dirty_hi < partrec_dirty_lo)
	{
		partrec_dirty_lo = partrec_dirty_hi = p->slot;
	}
	else
	{
		partrec_dirty_lo = std::min (partrec_dirty_lo, p->slot);
		partrec_dirty_hi = std::max (partrec_dirty_hi, p->slot);
	}

	p->committed = true;
}

/*
=============
R_UploadParticleGPU

Creates the particle buffers the first time, uploads the palette and ramps once, and
sends the spawn records changed since the last frame.
=============
*/
static void R_UploadParticleGPU (void)
{
	if (!gl_VAO_Particles)
	{
		glGenVertexArrays (1, &gl_VAO_Particles);
		glGenBuffers (1, &gl_VBO_PartSlots);
		glGenBuffers (1, &gl_SSBO_PartRecs);
		glGenBuffers (1, &gl_SSBO_PartPalette);

		// one unsigned slot index per instance
		glBindVertexArray (gl_VAO_Particles);
		glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_PartSlots);
		glEnableVertexAttribArray (0);
		glVertexAttribIPointer (0, 1, GL_UNSIGNED_INT, sizeof (GLuint), (void *) 0);
		glVertexAttribDivisor (0, 1);
		glBindVertexArray (0);
		glBindBuffer (GL_ARRAY_BUFFER, 0);
	}

	if (!partpalette_uploaded)
	{
		float data[256 * 4 + 24];
		unsigned v;
		int i;

		// d_8to24table holds 0xAARRGGBB, so the channels are pulled out with shifts;
		// reinterpreting it as bytes gives BGRA on little-endian and swaps red/blue
		for (i = 0; i < 256; i++)
		{
			v = d_8to24table[i];
			data[i * 4 + 0] = ((v >> 16) & 0xff) / 255.0f;
			data[i * 4 + 1] = ((v >> 8) & 0xff) / 255.0f;
			data[i * 4 + 2] = (v & 0xff) / 255.0f;
			data[i * 4 + 3] = 1.0f;
		}

		for (i = 0; i < 8; i++)
		{
			data[256 * 4 + i] = (float) ramp1[i];
			data[256 * 4 + 8 + i] = (float) ramp2[i];
			data[256 * 4 + 16 + i] = (float) ramp3[i];
		}

		glBindBuffer (GL_SHADER_STORAGE_BUFFER, gl_SSBO_PartPalette);
		glBufferData (GL_SHADER_STORAGE_BUFFER, sizeof (data), data, GL_STATIC_DRAW);
		partpalette_uploaded = true;
	}

	glBindBuffer (GL_SHADER_STORAGE_BUFFER, gl_SSBO_PartRecs);

	if (partrec_gl_count != partrecs.size ())
	{
		glBufferData (GL_SHADER_STORAGE_BUFFER, partrecs.size () * sizeof (partrec_t), partrecs.data (), GL_DYNAMIC_DRAW);
		partrec_gl_count = partrecs.size ();
	}
	else if (partrec_dirty_hi >= partrec_dirty_lo)
	{
		int n = partrec_dirty_hi - partrec_dirty_lo + 1;

		glBufferSubData (GL_SHADER_STORAGE_BUFFER, partrec_dirty_lo * sizeof (partrec_t), n * sizeof (partrec_t), &partrecs[partrec_dirty_lo]);
	}

	partrec_dirty_lo = 0;
	partrec_dirty_hi = -1;

	glBindBuffer (GL_SHADER_STORAGE_BUFFER, 0);
}

/*
=============
R_KillParticles

Gives new particles their records, removes expired ones, and kills particles that have
moved into solid or sky (checked at their current position).
=============
*/
void R_KillParticles (void)
{
	particle_t *p;
	particle_t *kill;

	// no particles at all!
	if (!active_particles) return;

	for (p = active_particles; p; p = p->next)
		if (!p->committed) R_CommitParticle (p);

	// remove expired particles from the head of the list
	for (;;)
	{
		kill = active_particles;

		if (kill && kill->die < cl.time)
		{
			active_particles = kill->next;
			kill->next = free_particles;
			free_particles = kill;
			R_ReleaseParticleSlot (kill->slot);
			continue;
		}

		break;
	}

	for (p = active_particles; p; p = p->next)
	{
		// remove from a mid-point in the list
		for (;;)
		{
			kill = p->next;

			if (kill && kill->die < cl.time)
			{
				p->next = kill->next;
				kill->next = free_particles;
				free_particles = kill;
				R_ReleaseParticleSlot (kill->slot);
				continue;
			}

			break;
		}

		// particle is potentially drawable; see if it is visible
		if (p->type != pt_pointfile)
		{
			// particles coming from a pointfile command are not clipped
			vec3_t org;

			R_ParticleOrigin (p, (float) (cl.time - p->spawntime), org);

			int particlecontents = Mod_PointInLeaf (org, cl.worldmodel)->contents;

			// kill it for next frame
			if (particlecontents == CONTENTS_SOLID || particlecontents == CONTENTS_SKY) p->die = -1;
		}
	}
}

/*
=============
R_RenderParticles

All live particles go out as one instanced draw. particle.vert does the rest.
=============
*/
void R_RenderParticles (void)
{
	static std::vector<GLuint> instances;

	// no particles to render
	if (!active_particles) return;

	R_UploadParticleGPU ();

	// one instance per particle in the active list
	instances.clear ();

	for (particle_t *p = active_particles; p; p = p->next)
		instances.push_back ((GLuint) p->slot);

	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_PartSlots);
	glBufferData (GL_ARRAY_BUFFER, instances.size () * sizeof (GLuint), instances.data (), GL_STREAM_DRAW);
	glBindBuffer (GL_ARRAY_BUFFER, 0);

	// anything queued for 2D must hit the framebuffer before 3D geometry
	GL2D_Flush ();

	Shader *sh = sh_Particle;

	sh->Use ();
	GL_SetMVP (sh);
	sh->set_vec3 ("uViewOrigin", glm::vec3 (r_origin[0], r_origin[1], r_origin[2]));
	sh->set_vec3 ("uVpn", glm::vec3 (vpn[0], vpn[1], vpn[2]));
	sh->set_vec3 ("uVup", glm::vec3 (vup[0], vup[1], vup[2]));
	sh->set_vec3 ("uVright", glm::vec3 (vright[0], vright[1], vright[2]));
	sh->set_float ("uTime", (float) cl.time);
	sh->set_float ("uGravity", sv_gravity.value * 0.05f);

	// disable z buffer writing and enable blending
	GL_SetDepthWrite (false);
	GL_SetAlphaBlend (true);

	// don't cull these as they should never backface
	GL_SetCull (0);

	// all particles use the particle texture
	GL_BindTexture (0, particletexture);

	glBindBufferBase (GL_SHADER_STORAGE_BUFFER, 3, gl_SSBO_PartPalette);
	glBindBufferBase (GL_SHADER_STORAGE_BUFFER, 4, gl_SSBO_PartRecs);

	glBindVertexArray (gl_VAO_Particles);
	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_PartSlots);
	glDrawArraysInstanced (GL_TRIANGLES, 0, 6, (GLsizei) instances.size ());
	glBindVertexArray (0);

	glUseProgram (0);

	// revert state
	GL_SetCull (1);
	GL_SetDepthWrite (true);
	GL_SetAlphaBlend (false);
}

/*
=============
R_DrawParticles
=============
*/
void R_DrawParticles (void)
{
	// commit new particles, expire old ones and clip the rest against the world
	R_KillParticles ();

	// render all particles still in the active list
	R_RenderParticles ();
}

