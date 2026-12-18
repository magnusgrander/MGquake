// gl_alias.cpp -- alias model meshing and drawing
//
// Port of d3d_alias.cpp.  The tristrip/trianglefan command list generation, the
// shading dot-product tables, the muzzleflash non-interpolation hack and the viewmodel
// projection hack all survive.  The per-triangle DrawPrimitiveUP calls become one
// dynamic VBO upload per command.

#include "quakedef.h"
#include "gl_quake.h"

#define NUMVERTEXNORMALS	162

float	r_avertexnormals[NUMVERTEXNORMALS][3] =
{
#include "anorms.h"
};

// up to 16 color translated skins
gltexture_t playertextures[16] = {GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE,
								  GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE};

void R_LightPoint (entity_t *e, float *c);
bool R_CullBox (vec3_t mins, vec3_t maxs);
void GL_RotateForEntity (entity_t *e, bool shadow = false);

// scratch buffer for one command's worth of vertices
#include <vector>
#include <cstddef>
GLuint gl_SSBO_ShadeDots = 0;
static void GL_BuildAliasGPUData (aliashdr_t *hdr);

// Every alias model gets its own VAO and two buffer objects (poses + triangle list),
// built when the model is loaded.  The model's data lives in per-map memory and is
// thrown away between levels (Host_ClearMemory), so the GL objects have to be released
// at the same time or they leak - 3 objects and a few hundred KB of pose data per alias
// model per map, which is most of the per-level growth that eventually killed the
// renderer.  The names are tracked here instead of being read back out of the model
// headers because the headers are freed in between.
static std::vector<GLuint> alias_gpu_vaos;
static std::vector<GLuint> alias_gpu_buffers;

void GL_ReleaseAliasGPUData (void)
{
	if (!alias_gpu_vaos.empty ())
	{
		glDeleteVertexArrays ((GLsizei) alias_gpu_vaos.size (), alias_gpu_vaos.data ());
		alias_gpu_vaos.clear ();
	}

	if (!alias_gpu_buffers.empty ())
	{
		glDeleteBuffers ((GLsizei) alias_gpu_buffers.size (), alias_gpu_buffers.data ());
		alias_gpu_buffers.clear ();
	}
}

/*
=================================================================

ALIAS MODEL DISPLAY LIST GENERATION

=================================================================
*/

// higher capacity for aliasmodel meshing
#define MAX_CMDS 16384

// one mesh command is a count plus one (s,t) pair per vertex, so a strip can never have
// more than MAX_CMDS/3 vertexes.  The strip scratch arrays used to be a fixed 256 entries
// while these loops happily kept appending: a model with a single strip longer than that
// (a high-poly player model will do it) wrote past striptris[] and on into the globals
// that follow it, which included the command list itself.
#define MAX_STRIP_VERTS (MAX_CMDS / 3)

int	used[MAX_CMDS];

// the command list holds counts and s/t values that are valid for every frame
int		commands[MAX_CMDS];
int		numcommands;

// all frames will have their vertexes rearranged and expanded so they are in the
// order expected by the command list
int		vertexorder[MAX_CMDS];
int		numorder;

int		allverts, alltris;

int		stripverts[MAX_STRIP_VERTS];
int		striptris[MAX_STRIP_VERTS];
int		stripcount;


/*
================
StripLength
================
*/
int	StripLength (aliashdr_t *hdr, int starttri, int startv)
{
	int			m1, m2;
	int			j;
	mtriangle_t	*last, *check;
	int			k;

	used[starttri] = 2;

	last = &triangles[starttri];

	stripverts[0] = last->vertindex[(startv) % 3];
	stripverts[1] = last->vertindex[(startv + 1) % 3];
	stripverts[2] = last->vertindex[(startv + 2) % 3];

	striptris[0] = starttri;
	stripcount = 1;

	m1 = last->vertindex[(startv + 2) % 3];
	m2 = last->vertindex[(startv + 1) % 3];

	// look for a matching triangle
nexttri:
	for (j = starttri + 1, check = &triangles[starttri + 1]; j < hdr->numtris; j++, check++)
	{
		if (check->facesfront != last->facesfront)
			continue;

		for (k = 0; k < 3; k++)
		{
			if (check->vertindex[k] != m1)
				continue;
			if (check->vertindex[(k + 1) % 3] != m2)
				continue;

			// this is the next part of the fan

			// if we can't use this triangle, this tristrip is done
			if (used[j])
				goto done;

			// the new edge
			if (stripcount & 1)
				m2 = check->vertindex[(k + 2) % 3];
			else m1 = check->vertindex[(k + 2) % 3];

			// out of scratch space for this strip - stop extending it here
			if (stripcount + 2 >= MAX_STRIP_VERTS) goto done;

			stripverts[stripcount + 2] = check->vertindex[(k + 2) % 3];
			striptris[stripcount] = j;
			stripcount++;

			used[j] = 2;
			goto nexttri;
		}
	}
done:

	// clear the temp used flags
	for (j = starttri + 1; j < hdr->numtris; j++)
		if (used[j] == 2)
			used[j] = 0;

	return stripcount;
}


/*
===========
FanLength
===========
*/
int	FanLength (aliashdr_t *hdr, int starttri, int startv)
{
	int			m1, m2;
	int			j;
	mtriangle_t	*last, *check;
	int			k;

	used[starttri] = 2;

	last = &triangles[starttri];

	stripverts[0] = last->vertindex[(startv) % 3];
	stripverts[1] = last->vertindex[(startv + 1) % 3];
	stripverts[2] = last->vertindex[(startv + 2) % 3];

	striptris[0] = starttri;
	stripcount = 1;

	m1 = last->vertindex[(startv + 0) % 3];
	m2 = last->vertindex[(startv + 2) % 3];

	// look for a matching triangle
nexttri:
	for (j = starttri + 1, check = &triangles[starttri + 1]; j < hdr->numtris; j++, check++)
	{
		if (check->facesfront != last->facesfront)
			continue;

		for (k = 0; k < 3; k++)
		{
			if (check->vertindex[k] != m1)
				continue;
			if (check->vertindex[(k + 1) % 3] != m2)
				continue;

			// this is the next part of the fan

			// if we can't use this triangle, this tristrip is done
			if (used[j])
				goto done;

			// the new edge
			m2 = check->vertindex[(k + 2) % 3];

			// out of scratch space for this strip - stop extending it here
			if (stripcount + 2 >= MAX_STRIP_VERTS) goto done;

			stripverts[stripcount + 2] = m2;
			striptris[stripcount] = j;
			stripcount++;

			used[j] = 2;
			goto nexttri;
		}
	}
done:

	// clear the temp used flags
	for (j = starttri + 1; j < hdr->numtris; j++)
		if (used[j] == 2)
			used[j] = 0;

	return stripcount;
}


/*
================
BuildTris

Generate a list of trifans or strips for the model, which holds for all frames
================
*/
void BuildTris (aliashdr_t *hdr)
{
	int		i, j, k;
	int		startv;
	float	s, t;
	int		len, bestlen, besttype;
	int		bestverts[MAX_STRIP_VERTS];
	int		besttris[MAX_STRIP_VERTS];
	int		type;

	// build tristrips or fans
	numorder = 0;
	numcommands = 0;
	memset (used, 0, sizeof (used));

	for (i = 0; i < hdr->numtris; i++)
	{
		// pick an unused triangle and start the trifan
		if (used[i])
			continue;

		bestlen = 0;

		for (type = 0; type < 2; type++)
		{
			for (startv = 0; startv < 3; startv++)
			{
				if (type == 1)
					len = StripLength (hdr, i, startv);
				else len = FanLength (hdr, i, startv);

				if (len > bestlen)
				{
					besttype = type;
					bestlen = len;

					for (j = 0; j < bestlen + 2; j++)
						bestverts[j] = stripverts[j];

					for (j = 0; j < bestlen; j++)
						besttris[j] = striptris[j];
				}
			}
		}

		// mark the tris on the best strip as used
		for (j = 0; j < bestlen; j++)
			used[besttris[j]] = 1;

		// a mesh that would not fit the command list used to run off the end of it
		if (numcommands + 3 + (bestlen + 2) * 2 > MAX_CMDS || numorder + bestlen + 2 > MAX_CMDS)
			Sys_Error ("BuildTris: %i triangles need more than %i mesh commands", hdr->numtris, MAX_CMDS);

		if (besttype == 1)
			commands[numcommands++] = (bestlen + 2);
		else commands[numcommands++] = -(bestlen + 2);

		for (j = 0; j < bestlen + 2; j++)
		{
			// emit a vertex into the reorder buffer
			k = bestverts[j];
			vertexorder[numorder++] = k;

			// emit s/t coords into the commands stream
			s = stverts[k].s;
			t = stverts[k].t;

			if (!triangles[besttris[0]].facesfront && stverts[k].onseam)
				s += hdr->skinwidth / 2;	// on back side

			s = (s + 0.5) / hdr->skinwidth;
			t = (t + 0.5) / hdr->skinheight;

			*(float *) &commands[numcommands++] = s;
			*(float *) &commands[numcommands++] = t;
		}
	}

	commands[numcommands++] = 0;		// end of list marker

	Con_DPrintf ("%3i tri  %3i vert  %3i cmd\n", hdr->numtris, numorder, numcommands);

	allverts += numorder;
	alltris += hdr->numtris;
}


float Mesh_ScaleVert (aliashdr_t *hdr, drawvertx_t *invert, int index)
{
	float outvert = invert->v[index];

	outvert *= hdr->scale[index];
	outvert += hdr->scale_origin[index];

	return outvert;
}


/*
================
GL_MakeAliasModelDisplayLists
================
*/
void GL_MakeAliasModelDisplayLists (model_t *m, aliashdr_t *hdr)
{
	int		i, j;
	drawvertx_t	*verts;

	// build it from scratch
	BuildTris (hdr);

	// save the data out
	hdr->poseverts = numorder;

	hdr->commands = (int *) Heap_TagAlloc (TAG_ALIASMODELS, numcommands * 4);
	memcpy (hdr->commands, commands, numcommands * 4);
	hdr->posedata = Heap_TagAlloc (TAG_ALIASMODELS, hdr->numposes * hdr->poseverts * sizeof (drawvertx_t));

	verts = (drawvertx_t *) hdr->posedata;

	// store out the verts
	for (i = 0; i < hdr->numposes; i++)
	{
		for (j = 0; j < hdr->poseverts; j++, verts++)
		{
			// fill in
			verts->lightnormalindex = poseverts[i][vertexorder[j]].lightnormalindex;

			// prescale
			verts->v[0] = poseverts[i][vertexorder[j]].v[0];
			verts->v[1] = poseverts[i][vertexorder[j]].v[1];
			verts->v[2] = poseverts[i][vertexorder[j]].v[2];

			// lerp by default
			verts->lerpvert = true;
		}
	}

	// here's a nasty hack for you!
	// code for non-interpolation of muzzleflashes on viewmodels.
	// is it a view model???
	if ((m->name[6] == 'v' || m->name[6] == 'V') && m->name[7] == '_' && hdr->numframes > 2)
	{
		// get pointers to the verts
		drawvertx_t *vertsf0 = (drawvertx_t *) hdr->posedata;
		drawvertx_t *vertsf1 = (drawvertx_t *) hdr->posedata;

		// set these pointers to the 0th and 1st frames
		vertsf0 += hdr->frames[0].firstpose * hdr->poseverts;
		vertsf1 += hdr->frames[1].firstpose * hdr->poseverts;

		// now go through them and compare. we expect that (a) the animation is sensible
		// and there's no major difference between the 2 frames to be expected, and (b)
		// any verts that do exhibit a major difference can be assumed to belong to the
		// muzzleflash
		for (j = 0; j < hdr->poseverts; j++)
		{
			// get difference in front to back movement
			float vdiff = Mesh_ScaleVert (hdr, vertsf1, 0) - Mesh_ScaleVert (hdr, vertsf0, 0);

			// if it's above a certain treshold, assume a muzzleflash and mark for nolerp
			if (vdiff > 10)
				vertsf0->lerpvert = false;
			else vertsf0->lerpvert = true;

			// next set of verts
			vertsf0++;
			vertsf1++;
		}

		// now we mark every other vert in the model as per the instructions in the first frame
		for (i = 1; i < hdr->numframes; i++)
		{
			// get pointers to the verts
			drawvertx_t *vertsf0 = (drawvertx_t *) hdr->posedata;
			drawvertx_t *vertsfi = (drawvertx_t *) hdr->posedata;

			// set these pointers to the 0th and i'th frames
			vertsf0 += hdr->frames[0].firstpose * hdr->poseverts;
			vertsfi += hdr->frames[i].firstpose * hdr->poseverts;

			for (j = 0; j < hdr->poseverts; j++)
			{
				// just copy it across
				vertsfi->lerpvert = vertsf0->lerpvert;

				// next set of verts
				vertsf0++;
				vertsfi++;
			}
		}
	}

	// GPU copies of the poses and the triangle list. A dedicated server has no GL
	// context and never draws models, so it keeps only the CPU data (bounds, frames).
	if (isDedicated) return;

	GL_BuildAliasGPUData (hdr);
}


/*
=============================================================

  ALIAS MODELS

=============================================================
*/

vec3_t	shadevector;
float shadelight[3];

// precalculated dot products for quantized angles
#define SHADEDOT_QUANT 16
float	r_avertexnormal_dots[SHADEDOT_QUANT][256] =
#include "anorm_dots.h"
;

float *shadedots1 = r_avertexnormal_dots[0];
float *shadedots2 = r_avertexnormal_dots[0];
float lightlerpoffset;

int	lastposenum;


/*
=============
GL_BuildAliasGPUData

Uploads a model's poses once, when it loads. The poses go to a shader storage buffer as
one uvec4 per pose vertex: x, y, z and lightnormalindex | lerpvert << 8. The command list
is expanded to a plain triangle list. Each entry holds the pose vertex index (the running
count over the command list, as GL_DrawAliasFrame used to walk the poses) and the texture
coordinates. A model is then one glDrawArrays, and alias.vert morphs the two poses and
works out the lighting.
=============
*/
typedef struct aliasgpuvert_s
{
	GLint	index;
	float	st[2];
} aliasgpuvert_t;

static void GL_BuildAliasGPUData (aliashdr_t *hdr)
{
	int i, j;
	int numpose = hdr->numposes * hdr->poseverts;
	drawvertx_t *src = (drawvertx_t *) hdr->posedata;

	std::vector<unsigned int> pose (numpose * 4);

	for (i = 0; i < numpose; i++)
	{
		pose[i * 4 + 0] = src[i].v[0];
		pose[i * 4 + 1] = src[i].v[1];
		pose[i * 4 + 2] = src[i].v[2];
		pose[i * 4 + 3] = src[i].lightnormalindex | (src[i].lerpvert ? 0x100u : 0u);
	}

	std::vector<aliasgpuvert_t> tris;
	std::vector<aliasgpuvert_t> strip;
	int *order = hdr->commands;
	int k = 0;

	for (;;)
	{
		int count = *order++;

		if (!count) break;

		bool fan = count < 0;

		if (fan) count = -count;

		strip.resize (count);

		for (i = 0; i < count; i++, k++, order += 2)
		{
			strip[i].index = k;
			strip[i].st[0] = ((float *) order)[0];
			strip[i].st[1] = ((float *) order)[1];
		}

		for (j = 0; j < count - 2; j++)
		{
			if (fan)
			{
				tris.push_back (strip[0]);
				tris.push_back (strip[j + 1]);
				tris.push_back (strip[j + 2]);
			}
			else if (j & 1)
			{
				// odd triangles of a strip swap their first two vertexes, as GL does
				tris.push_back (strip[j + 1]);
				tris.push_back (strip[j]);
				tris.push_back (strip[j + 2]);
			}
			else
			{
				tris.push_back (strip[j]);
				tris.push_back (strip[j + 1]);
				tris.push_back (strip[j + 2]);
			}
		}
	}

	glGenBuffers (1, &hdr->gpu_pose);
	alias_gpu_buffers.push_back (hdr->gpu_pose);
	glBindBuffer (GL_SHADER_STORAGE_BUFFER, hdr->gpu_pose);
	glBufferData (GL_SHADER_STORAGE_BUFFER, pose.size () * sizeof (unsigned int), pose.data (), GL_STATIC_DRAW);
	glBindBuffer (GL_SHADER_STORAGE_BUFFER, 0);

	glGenVertexArrays (1, &hdr->gpu_vao);
	alias_gpu_vaos.push_back (hdr->gpu_vao);
	glGenBuffers (1, &hdr->gpu_vbo);
	alias_gpu_buffers.push_back (hdr->gpu_vbo);

	glBindVertexArray (hdr->gpu_vao);
	glBindBuffer (GL_ARRAY_BUFFER, hdr->gpu_vbo);
	glBufferData (GL_ARRAY_BUFFER, tris.size () * sizeof (aliasgpuvert_t), tris.data (), GL_STATIC_DRAW);

	glEnableVertexAttribArray (0);
	glVertexAttribIPointer (0, 1, GL_INT, sizeof (aliasgpuvert_t), (void *) offsetof (aliasgpuvert_t, index));
	glEnableVertexAttribArray (1);
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, sizeof (aliasgpuvert_t), (void *) offsetof (aliasgpuvert_t, st));

	glBindVertexArray (0);
	glBindBuffer (GL_ARRAY_BUFFER, 0);

	hdr->gpu_count = (int) tris.size ();
}

/*
=============
GL_UploadShadeDots

The per-angle dot product table, shared by every alias model.
=============
*/
static void GL_UploadShadeDots (void)
{
	glGenBuffers (1, &gl_SSBO_ShadeDots);
	glBindBuffer (GL_SHADER_STORAGE_BUFFER, gl_SSBO_ShadeDots);
	glBufferData (GL_SHADER_STORAGE_BUFFER, sizeof (r_avertexnormal_dots), r_avertexnormal_dots, GL_STATIC_DRAW);
	glBindBuffer (GL_SHADER_STORAGE_BUFFER, 0);
}

/*
=============
GL_DrawAliasFrame

Draws a model between two poses. The poses are morphed in alias.vert, which also does
the vertex lighting, so the CPU only sends the frame indices and the lighting parameters.
=============
*/
void GL_DrawAliasFrame (aliashdr_t *hdr, int pose1, int pose2, float backlerp, int alphaval)
{
	float frontlerp = 1.0f - backlerp;
	int dot1 = (int) ((shadedots1 - &r_avertexnormal_dots[0][0]) / 256);
	int dot2 = (int) ((shadedots2 - &r_avertexnormal_dots[0][0]) / 256);

	lastposenum = pose1;

	if (!gl_SSBO_ShadeDots) GL_UploadShadeDots ();

	Shader *sh = sh_Alias;

	sh->Use ();
	sh->set_int ("uPoseBase1", pose1 * hdr->poseverts);
	sh->set_int ("uPoseBase2", pose2 * hdr->poseverts);
	sh->set_float ("uFrontLerp", frontlerp);
	sh->set_float ("uBackLerp", backlerp);
	sh->set_int ("uDot1", dot1);
	sh->set_int ("uDot2", dot2);
	sh->set_float ("uLightLerpOffset", lightlerpoffset);
	sh->set_vec3 ("uShadeLight", glm::vec3 (shadelight[0], shadelight[1], shadelight[2]));
	sh->set_float ("uAlpha", BYTE_CLAMP (alphaval) / 255.0f);

	glBindBufferBase (GL_SHADER_STORAGE_BUFFER, 1, hdr->gpu_pose);
	glBindBufferBase (GL_SHADER_STORAGE_BUFFER, 2, gl_SSBO_ShadeDots);

	glBindVertexArray (hdr->gpu_vao);
	glDrawArrays (GL_TRIANGLES, 0, hdr->gpu_count);
	glBindVertexArray (0);
}


/*
=================
R_SetupAliasFrame

=================
*/
extern cvar_t r_lerpframe;

void R_SetupAliasFrame (entity_t *e, aliashdr_t *hdr)
{
	int pose, numposes;
	float interval;
	bool lerpmdl = true;
	float blend;

	// silently revert to frame 0
	if ((e->frame >= hdr->numframes) || (e->frame < 0)) e->frame = 0;

	pose = hdr->frames[e->frame].firstpose;
	numposes = hdr->frames[e->frame].numposes;

	if (numposes > 1)
	{
		interval = hdr->frames[e->frame].interval;
		pose += (int) (cl.time / interval) % numposes;

		// not really needed for non-interpolated mdls, but does no harm
		e->frame_interval = interval;
	}
	else e->frame_interval = 0.1;

	// conditions for turning lerping off
	if (e->pose2 != pose) lerpmdl = false;					// don't interpolate between different poses
	if (hdr->numposes == 1) lerpmdl = false;				// only one pose
	if (e == &cl.viewent && e->frame == 0) lerpmdl = false;	// super-nailgun spinning down bug
	if (e->pose1 == e->pose2) lerpmdl = false;				// both frames are identical
	if (!r_lerpframe.value) lerpmdl = false;
	if (e->lerpframe < 5 && e != &cl.viewent) lerpmdl = false;

	// wait till now to do this so we can correctly switch interpolation off
	if (!lerpmdl)
	{
		e->frame_start_time = realtime;
		e->pose1 = e->pose2;
		e->pose2 = pose;
		blend = 0;
	}
	else blend = (realtime - e->frame_start_time) / e->frame_interval;

	// don't let blend pass 1
	if (cl.paused || blend > 1.0) blend = 1.0;

	GL_DrawAliasFrame (hdr, e->pose1, e->pose2, blend, e->alphaval);
}


/*
=================
R_DrawAliasModel

=================
*/
void R_DrawAliasModel (entity_t *e)
{
	int			i;
	model_t		*clmodel;
	vec3_t		mins, maxs;
	aliashdr_t	*hdr;
	int			anim;

	// locate the proper data
	clmodel = currententity->model;
	hdr = currententity->model->ah;

	// revert to full model culling here
	VectorAdd (currententity->origin, e->model->mins, mins);
	VectorAdd (currententity->origin, e->model->maxs, maxs);

	// the gun or the chase model are never culled away
	if (currententity == &cl.viewent)
		;
	else if (currententity == cl_entities[cl.viewentity] && chase_active.value)
		;
	else if (R_CullBox (mins, maxs)) return;

	VectorCopy (currententity->origin, r_entorigin);
	VectorSubtract (r_origin, r_entorigin, modelorg);

	// get lighting information
	R_LightPoint (currententity, shadelight);

	// average light between frames
	for (i = 0; i < 3; i++)
	{
		shadelight[i] = (shadelight[i] + e->last_shadelight[i]) / 2;
		e->last_shadelight[i] = shadelight[i];
	}

	// precomputed shading dot products
	float ang_ceil;
	float ang_floor;

	lightlerpoffset = (e->angles[1] + e->angles[0]) * (SHADEDOT_QUANT / 360.0);

	ang_ceil = ceil (lightlerpoffset);
	ang_floor = floor (lightlerpoffset);

	lightlerpoffset = ang_ceil - lightlerpoffset;

	shadedots1 = r_avertexnormal_dots[(int) ang_ceil & (SHADEDOT_QUANT - 1)];
	shadedots2 = r_avertexnormal_dots[(int) ang_floor & (SHADEDOT_QUANT - 1)];

	// note - this misreports the actual number drawn
	c_alias_polys += hdr->numtris;

	GL_PushMatrix ();
	GL_RotateForEntity (e);
	GL_TranslateLocal (hdr->scale_origin[0], hdr->scale_origin[1], hdr->scale_origin[2]);
	GL_ScaleLocal (hdr->scale[0], hdr->scale[1], hdr->scale[2]);

	Shader *sh = sh_Alias;

	sh->Use ();
	GL_SetMVP (sh);
	sh->set_mat4 ("ModelMatrix", gl_WorldMatrix);

	GL_PopMatrix ();

	anim = (int) (cl.time * 10) & 3;

	gltexture_t tex = hdr->texture[currententity->skinnum][anim];

	// we can't dynamically colormap textures, so they are cached separately for the
	// players. Heads are just uncolored.
	if (currententity->colormap != vid.colormap && !gl_nocolors.value)
		if (currententity->entnum >= 1 && currententity->entnum <= cl.maxclients)
			tex = playertextures[currententity->entnum - 1];

	if (currententity->alphaval < 255) GL_SetAlphaBlend (true);

	GL_BindTexture (0, tex);

	if (hdr->fullbright[currententity->skinnum][anim])
	{
		// if the texture is switched for a player model we still use the baseline
		// fullbright map
		GL_BindTexture (1, hdr->fullbright[currententity->skinnum][anim]);

		// luma pass
		sh->set_int ("uMode", ALIAS_PASS_LUMA);
	}
	else sh->set_int ("uMode", ALIAS_PASS_NOLUMA);

	R_SetupAliasFrame (currententity, hdr);

	glUseProgram (0);

	if (currententity->alphaval < 255) GL_SetAlphaBlend (false);
}


void GL_DrawAliasModels (void)
{
	if (!r_drawentities.value) return;

	// checks for viewmodel
	bool renderview = true;

	// conditions for switching off view model
	if (!r_drawviewmodel.value) renderview = false;
	if (chase_active.value) renderview = false;
	if (cl.stats[STAT_HEALTH] <= 0) renderview = false;
	if (!cl.viewent.model) renderview = false;

	// update flags
	if (renderview) r_renderflags |= R_RENDERALIAS;

	// check for rendering (note - we expect this to always run in most circumstances)
	if (!(r_renderflags & R_RENDERALIAS)) return;

	extern bool chase_nodraw;

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		currententity = cl_visedicts[i];

		// not an alias model
		if (currententity->model->type != mod_alias) continue;

		if (currententity == cl_entities[cl.viewentity] && chase_active.value)
		{
			// don't draw if too close
			if (chase_nodraw) continue;

			// adjust angles (done here instead of chase_update as we only want the
			// angle for rendering to be adjusted)
			currententity->angles[0] *= 0.3;
		}

		R_DrawAliasModel (currententity);
	}


	// add in the viewmodel here while we have the state up
	if (renderview)
	{
		// select view ent
		currententity = &cl.viewent;

		// matrix for restoring projection
		glm::mat4 RestoreProjection = gl_ProjMatrix;

		// Y fov in radians
		extern float FovYRadians;

		// hack the depth range to prevent view model from poking into walls
		glDepthRange (0.0, 0.3);

		// only adjust if fov goes down (so that viewmodel will properly disappear in zoom mode)
		if (FovYRadians > 1.1989051f)
		{
			// adjust the projection matrix to keep the viewmodel the same shape and
			// visibility at all FOVs
			gl_ProjMatrix = glm::perspective (1.1989051f, (float) r_refdef.vrect.width / (float) r_refdef.vrect.height, 4.0f, 4096.0f);
		}

		// check for ring
		if (cl.items & IT_INVISIBILITY)
			currententity->alphaval = 96;
		else currententity->alphaval = 255;

		// draw it
		R_DrawAliasModel (currententity);

		// unhack the depth range
		glDepthRange (0.0, 1.0);

		// restore the projection matrix (only necessary if it was changed above)
		gl_ProjMatrix = RestoreProjection;
	}
}
