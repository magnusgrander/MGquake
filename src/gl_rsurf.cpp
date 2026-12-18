// gl_rsurf.cpp -- surface-related refresh code (world model, PVS, vertex buffer)
//
// Port of d3d_rsurf.cpp.  The BSP traversal, the texture chains, the translucency
// pre-test and the world vertex buffer layout are unchanged; the D3D vertex buffer
// becomes a static VBO with a CPU side mirror (inline bmodels rebuild their verts in
// place every frame).

#include "quakedef.h"
#include "gl_quake.h"

// number of verts in the world vertex buffer
int gl_VertexBufferVerts = 0;

// CPU mirror of the world vertex buffer
brushvert_t *gl_WorldVertsCPU = NULL;

int r_renderflags = 0;

void R_DrawSkyChain (msurface_t *skychain);
bool R_CullBox (vec3_t mins, vec3_t maxs);
void GL_RotateForEntity (entity_t *e, bool shadow = false);
void R_StoreEfrags (efrag_t **ppefrag);
void GL_AddInlineBModelsToTextureChains (void);
void GL_DrawWorldGeometry (void);

msurface_t *skychain = NULL;

extern bool r_automap;

cvar_t r_lockpvs ("r_lockpvs", "0");

/*
===============
R_TextureAnimation

Returns the proper texture for a given time and base texture
===============
*/
texture_t *R_TextureAnimationInner (texture_t *base)
{
	int		relative;
	int		count;

	if (currententity->frame)
	{
		if (base->alternate_anims)
			base = base->alternate_anims;
	}

	if (!base->anim_total) return base;

	relative = (int) (cl.time * 10) % base->anim_total;

	count = 0;

	while (base->anim_min > relative || base->anim_max <= relative)
	{
		base = base->anim_next;

		// prevent crash here
		if (!base) return NULL;
		if (++count > 100) return NULL;
	}

	return base;
}


texture_t *R_TextureAnimation (texture_t *base)
{
	// check animation
	texture_t *tex = R_TextureAnimationInner (base);

	// catch errors
	if (!tex) tex = base;

	// update renderflags
	if (tex->gl_Fullbright)
		r_renderflags |= R_RENDERLUMA;
	else r_renderflags |= R_RENDERNOLUMA;

	// return what we got
	return tex;
}


/*
=============================================================

	WORLD MODEL

=============================================================
*/

void R_MarkLeafSurfs (mleaf_t *leaf, int visframe)
{
	msurface_t **mark = leaf->firstmarksurface;
	int c = leaf->nummarksurfaces;

	if (c)
	{
		do
		{
			(*mark)->visframe = visframe;
			mark++;
		} while (--c);
	}
}


void R_PlaneSide (mplane_t *plane, double *dot, int *side)
{
	// find which side of the node we are on
	switch (plane->type)
	{
	case PLANE_X:
		*dot = modelorg[0] - plane->dist;
		break;
	case PLANE_Y:
		*dot = modelorg[1] - plane->dist;
		break;
	case PLANE_Z:
		*dot = modelorg[2] - plane->dist;
		break;
	default:
		*dot = DotProduct (modelorg, plane->normal) - plane->dist;
		break;
	}

	if (*dot >= 0)
		*side = 0;
	else *side = 1;
}


/*
================
R_RecursiveWorldNode
================
*/
void R_RecursiveWorldNode (mnode_t *node)
{
	int			side;
	msurface_t	*surf;
	double		dot;

	if (node->contents == CONTENTS_SOLID) return;

	if (r_automap)
	{
		// never cullbox an automap
		if (!node->previousvisframe) return;
	}
	else
	{
		if (node->visframe != r_visframecount) return;
		if (R_CullBox (node->minmaxs, node->minmaxs + 3)) return;
	}

	// if a leaf node, draw stuff
	if (node->contents < 0)
	{
		// mark the surfs
		R_MarkLeafSurfs ((mleaf_t *) node, r_framecount);

		// deal with model fragments in this leaf
		if (((mleaf_t *) node)->efrags) R_StoreEfrags (&((mleaf_t *) node)->efrags);

		return;
	}

	// node is just a decision point, so go down the apropriate sides
	// find which side of the node we are on
	R_PlaneSide (node->plane, &dot, &side);

	// recurse down the children, front side first
	R_RecursiveWorldNode (node->children[side]);

	// add stuff to the draw lists
	int c = node->numsurfaces;

	if (c)
	{
		surf = cl.worldbrush->surfaces + node->firstsurface;

		if (dot < 0 - BACKFACE_EPSILON)
			side = SURF_PLANEBACK;
		else if (dot > BACKFACE_EPSILON)
			side = 0;

		for (; c; c--, surf++)
		{
			if (surf->visframe != r_framecount) continue;
			if (((dot < 0) ^ !!(surf->flags & SURF_PLANEBACK)) && !r_automap) continue;

			// get the correct animation sequence
			texture_t *tex = R_TextureAnimation (surf->texinfo->texture);

			// if sorting by texture, just store it out
			if (surf->flags & SURF_DRAWSKY)
			{
				if (!r_automap)
				{
					// link it in
					surf->texturechain = skychain;
					skychain = surf;
				}
			}
			else if (surf->flags & SURF_DRAWTURB)
			{
				// link it in
				surf->texturechain = tex->texturechain;
				tex->texturechain = surf;

				// mark the texture as having been visible
				tex->visframe = r_framecount;

				// flag for rendering
				r_renderflags |= R_RENDERWATERSURFACE;
			}
			else
			{
				// check under/over water
				if (surf->flags & SURF_UNDERWATER)
					r_renderflags |= R_RENDERUNDERWATER;
				else r_renderflags |= R_RENDERABOVEWATER;

				// check for lightmap modifications
				GL_CheckLightmapModification (surf);

				// link it in
				surf->texturechain = tex->texturechain;
				tex->texturechain = surf;
			}
		}
	}

	// recurse down the back side
	R_RecursiveWorldNode (node->children[!side]);
}


// used for translucency testing - no cullbox and no visframe dependency in nodes and leafs
void R_RecursiveTransTest (mnode_t *node)
{
	int			side;
	double		dot;

	if (node->contents == CONTENTS_SOLID) return;

	// if a leaf node, draw stuff
	if (node->contents < 0)
	{
		// check node contents to determine water translucency
		if (node->contents == CONTENTS_EMPTY)
			r_renderflags |= R_RENDERABOVEWATER;
		else if (node->contents == CONTENTS_WATER)
			r_renderflags |= R_RENDERUNDERWATER;
		else if (node->contents == CONTENTS_LAVA)
			r_renderflags |= R_RENDERUNDERWATER;
		else if (node->contents == CONTENTS_SLIME)
			r_renderflags |= R_RENDERUNDERWATER;

		return;
	}

	// find which side of the node we are on
	R_PlaneSide (node->plane, &dot, &side);

	// recurse down the children, front side first
	R_RecursiveTransTest (node->children[side]);

	// recurse down the back side
	R_RecursiveTransTest (node->children[!side]);
}


void R_CheckTransWater (void)
{
	entity_t	ent;

	memset (&ent, 0, sizeof (ent));
	ent.model = cl.worldmodel;

	VectorCopy (r_refdef.vieworg, modelorg);

	currententity = &ent;
	r_renderflags = 0;

	// build the world (all leafs/nodes visible and no frustum culling)
	R_RecursiveTransTest (cl.worldbrush->nodes);

	// no translucent water
	cl.worldbrush->transwater = false;

	if ((r_renderflags & R_RENDERUNDERWATER) && (r_renderflags & R_RENDERABOVEWATER))
	{
		Con_DPrintf ("Map %s has potential for translucent water\n", cl.worldmodel->name);

		for (int i = 0; i < cl.worldbrush->numleafs; i++)
		{
			// get the current leaf
			mleaf_t *leaf = &(i[cl.worldbrush->leafs]);

			// only interested in empty leafs here
			if (leaf->contents != CONTENTS_EMPTY) continue;

			// see has it any turb surfs in it
			msurface_t **mark = leaf->firstmarksurface;
			int c = leaf->nummarksurfaces;

			// this will store the leaf back if it does
			mleaf_t *goodleaf = NULL;

			// now check it
			if (c)
			{
				do
				{
					if ((*mark)->flags & SURF_DRAWTURB)
					{
						// one is enough
						goodleaf = leaf;
						break;
					}

					mark++;
				} while (--c);
			}

			// not valid for vis testing
			if (!goodleaf) continue;

			// run a standard vis test on this leaf to determine if we can see through
			// the water...
			byte *vis = Mod_LeafPVS (goodleaf, cl.worldmodel);

			for (int j = 0; j < cl.worldbrush->numleafs; j++)
			{
				// standard vis test
				if (!vis || (vis[j >> 3] & (1 << (j & 7))))
				{
					// true if we hit translucency
					bool transhit = false;

					// check for a leaf in the PVS that has the correct contents
					if (cl.worldbrush->leafs[j + 1].contents == CONTENTS_WATER) transhit = true;
					if (cl.worldbrush->leafs[j + 1].contents == CONTENTS_LAVA) transhit = true;
					if (cl.worldbrush->leafs[j + 1].contents == CONTENTS_SLIME) transhit = true;

					// did we get one?
					if (transhit)
					{
						// one is enough
						Con_DPrintf ("Map %s has translucent water\n", cl.worldmodel->name);
						r_renderflags = 0;
						cl.worldbrush->transwater = true;
						return;
					}
				}
			}

			// the goodleaf doesn't have the correct contents in it's PVS
			break;
		}
	}

	Con_DPrintf ("Map %s doesn't have translucent water\n", cl.worldmodel->name);

	r_renderflags = 0;
}


/*
=============
R_DrawWorld
=============
*/
void R_DrawWorld (void)
{
	entity_t	ent;

	memset (&ent, 0, sizeof (ent));
	ent.model = cl.worldmodel;

	VectorCopy (r_refdef.vieworg, modelorg);
	currententity = &ent;


	// build the world
	R_RecursiveWorldNode (cl.worldbrush->nodes);


	// add inline models
	GL_AddInlineBModelsToTextureChains ();

	// upload all lightmaps that were modified
	GL_UnlockLightmaps ();

	// draw sky first (required by z-buffer mangling going on in there)
	GL_DrawSkyChain (skychain);

	GL_DrawWorldGeometry ();
}


/*
===============
R_MarkLeaves
===============
*/
void R_LeafVisibility (byte *vis)
{
	mnode_t *node;

	for (int i = 0; i < cl.worldbrush->numleafs; i++)
	{
		if (!vis || (vis[i >> 3] & (1 << (i & 7))))
		{
			node = (mnode_t *) &cl.worldbrush->leafs[i + 1];

			do
			{
				// already added
				if (node->visframe == r_visframecount) break;

				// add it
				node->visframe = r_visframecount;
				node->previousvisframe = true;
				node = node->parent;
			} while (node);
		}
	}
}


void R_MarkLeaves (void)
{
	extern byte *mod_novis;

	// viewleaf hasn't changed
	if ((r_oldviewleaf == r_viewleaf && !r_novis.value) || r_lockpvs.value) return;

	// go to a new visframe
	r_visframecount++;

	if (r_novis.value)
	{
		// add them all
		R_LeafVisibility (NULL);
		return;
	}

	// add viewleaf to visible lists
	R_LeafVisibility (Mod_LeafPVS (r_viewleaf, cl.worldmodel));
}


void GL_InitSurfMinMaxs (msurface_t *surf)
{
	surf->mins[0] = surf->mins[1] = surf->mins[2] = 999999999;
	surf->maxs[0] = surf->maxs[1] = surf->maxs[2] = -999999999;
}


void GL_CheckSurfMinMaxs (msurface_t *surf, float *v)
{
	if (v[0] < surf->mins[0]) surf->mins[0] = v[0];
	if (v[1] < surf->mins[1]) surf->mins[1] = v[1];
	if (v[2] < surf->mins[2]) surf->mins[2] = v[2];

	if (v[0] > surf->maxs[0]) surf->maxs[0] = v[0];
	if (v[1] > surf->maxs[1]) surf->maxs[1] = v[1];
	if (v[2] > surf->maxs[2]) surf->maxs[2] = v[2];
}


void GL_BuildWarpSurfVB (msurface_t *surf, model_t *mod, brushvert_t *vdest)
{
	int			i;
	int			lindex;
	float		*vec;

	for (i = 0; i < surf->numedges; i++, vdest++)
	{
		lindex = mod->bh->surfedges[surf->firstedge + i];

		if (lindex > 0)
			vec = mod->bh->vertexes[mod->bh->edges[lindex].v[0]].position;
		else vec = mod->bh->vertexes[mod->bh->edges[-lindex].v[1]].position;

		// verts
		vdest->xyz[0] = vec[0];
		vdest->xyz[1] = vec[1];
		vdest->xyz[2] = vec[2];

		// check world extents
		GL_CheckSurfMinMaxs (surf, vec);

		// texcoords
		vdest->st[0] = DotProduct (vec, surf->texinfo->vecs[0]) / 4;
		vdest->st[1] = DotProduct (vec, surf->texinfo->vecs[1]) / 4;

		// store a quarter again in lm texcoords to speed up the pixel shader
		vdest->lm[0] = vdest->st[0] / 4;
		vdest->lm[1] = vdest->st[1] / 4;
		VectorCopy (surf->plane->normal, vdest->normal);
		VectorCopy (surf->texinfo->vecs[0], vdest->saxis);
		VectorCopy (surf->texinfo->vecs[1], vdest->taxis);
	}
}


void GL_BuildSurfaceVertexBuffer (msurface_t *surf, model_t *mod, brushvert_t *vdest)
{
	int			i, lindex;
	float		*vec;

	// go through all of the verts
	for (i = 0; i < surf->numedges; i++, vdest++)
	{
		// build vertexes
		lindex = mod->bh->surfedges[surf->firstedge + i];

		if (lindex > 0)
			vec = mod->bh->vertexes[mod->bh->edges[lindex].v[0]].position;
		else vec = mod->bh->vertexes[mod->bh->edges[-lindex].v[1]].position;

		// copy verts in
		vdest->xyz[0] = vec[0];
		vdest->xyz[1] = vec[1];
		vdest->xyz[2] = vec[2];

		// check world extents
		GL_CheckSurfMinMaxs (surf, vec);

		// build texcoords
		vdest->st[0] = DotProduct (vec, surf->texinfo->vecs[0]) + surf->texinfo->vecs[0][3];
		vdest->st[0] /= surf->texinfo->texture->width;

		vdest->st[1] = DotProduct (vec, surf->texinfo->vecs[1]) + surf->texinfo->vecs[1][3];
		vdest->st[1] /= surf->texinfo->texture->height;

		// make lightmap coords
		GL_MakeLightmapTexCoords (surf, vec, vdest->lm);
		// per-pixel dynamic lights: plane normal and texinfo axes
		VectorCopy (surf->plane->normal, vdest->normal);
		VectorCopy (surf->texinfo->vecs[0], vdest->saxis);
		VectorCopy (surf->texinfo->vecs[1], vdest->taxis);
	}
}


/*
==================
GL_ValidateBrushModel

The vertex buffer builder trusts the BSP's face/edge/vertex indexes completely, so if a
model's arrays have been damaged (or were never built) the first symptom is a SIGSEGV
inside GL_BuildSurfaceVertexBuffer, a long way from the cause.  Checking the indexes
first turns that into a message that names the model and the surface, and the model is
then skipped instead of taking the process down.
==================
*/
bool GL_ValidateBrushModel (model_t *m)
{
	brushhdr_t *bh = m ? m->bh : NULL;

	if (!bh)
	{
		Con_Printf ("GL_ValidateBrushModel: %s has no brush header - skipped\n", m ? m->name : "(null)");
		return false;
	}

	if (!bh->surfaces || !bh->surfedges || !bh->edges || !bh->vertexes)
	{
		Con_Printf ("GL_ValidateBrushModel: %s is missing its surfaces/edges/vertexes - skipped\n", m->name);
		return false;
	}

	if (bh->numsurfaces < 0 || bh->numsurfedges < 0 || bh->numedges < 0 || bh->numvertexes < 0)
	{
		Con_Printf ("GL_ValidateBrushModel: %s has a negative array count (surfaces %i, surfedges %i, edges %i, vertexes %i) - skipped\n",
			m->name, bh->numsurfaces, bh->numsurfedges, bh->numedges, bh->numvertexes);
		return false;
	}

	for (int i = 0; i < bh->numsurfaces; i++)
	{
		msurface_t *surf = &bh->surfaces[i];

		if (surf->firstedge < 0 || surf->numedges < 0 || surf->firstedge + surf->numedges > bh->numsurfedges)
		{
			Con_Printf ("GL_ValidateBrushModel: %s surface %i: firstedge %i + numedges %i > %i surfedges - skipped\n",
				m->name, i, surf->firstedge, surf->numedges, bh->numsurfedges);
			return false;
		}

		for (int k = 0; k < surf->numedges; k++)
		{
			int lindex = bh->surfedges[surf->firstedge + k];
			int edge = (lindex < 0) ? -lindex : lindex;
			int vert;

			if (edge >= bh->numedges)
			{
				Con_Printf ("GL_ValidateBrushModel: %s surface %i: surfedge %i is edge %i, only %i edges - skipped\n",
					m->name, i, k, lindex, bh->numedges);
				return false;
			}

			vert = (lindex < 0) ? bh->edges[edge].v[1] : bh->edges[edge].v[0];

			if (vert >= bh->numvertexes)
			{
				Con_Printf ("GL_ValidateBrushModel: %s surface %i: edge %i vertex %i, only %i vertexes - skipped\n",
					m->name, i, lindex, vert, bh->numvertexes);
				return false;
			}
		}
	}

	return true;
}


void GL_PutSurfacesInVertexBuffer (void)
{
	// release the old mirror
	if (gl_WorldVertsCPU)
	{
		Heap_QFreeFull (gl_WorldVertsCPU);
		gl_WorldVertsCPU = NULL;
	}

	gl_WorldVertsCPU = (brushvert_t *) Heap_QMalloc (sizeof (brushvert_t) * (gl_VertexBufferVerts > 0 ? gl_VertexBufferVerts : 1));

	brushvert_t *verts = gl_WorldVertsCPU;
	int vboffset = 0;

	for (int j = 1; j < MAX_MODELS; j++)
	{
		model_t *m = cl.model_precache[j];

		if (!m) break;
		if (m->name[0] == '*') continue;
		if (m->type != mod_brush) continue;

		// don't trust the indexes, they are the only thing between us and a SIGSEGV
		if (!GL_ValidateBrushModel (m)) continue;

		msurface_t *surf = m->bh->surfaces;

		for (int i = 0; i < m->bh->numsurfaces; i++, surf++)
		{
			// skip
			if (surf->flags & SURF_DRAWSKY) continue;

			// initial world extents
			GL_InitSurfMinMaxs (surf);

			// build the vertex buffer for this surf
			if (surf->flags & SURF_DRAWTURB)
				GL_BuildWarpSurfVB (surf, m, verts);
			else GL_BuildSurfaceVertexBuffer (surf, m, verts);

			// set offset
			surf->vboffset = vboffset;

			// advance pointers
			verts += surf->numedges;
			vboffset += surf->numedges;
		}
	}

	gl_WorldVerts = vboffset;

	// upload it as one static buffer
	glBindVertexArray (gl_VAO_World);
	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_World);
	glBufferData (GL_ARRAY_BUFFER, sizeof (brushvert_t) * (gl_WorldVerts > 0 ? gl_WorldVerts : 1), gl_WorldVertsCPU, GL_STATIC_DRAW);

	glBindVertexArray (0);
}


/*
==================
GL_BuildLightmaps

Builds the lightmap texture with all the surfaces from all brush models
==================
*/
void GL_BuildLightmaps (void)
{
	int		j;
	model_t	*m;
	extern int MaxExtents[];

	Con_DPrintf ("Max Surface Extents: %i x %i\n", MaxExtents[0], MaxExtents[1]);

	// this really has less connection with dlight cache than it does with general visibility
	r_framecount = 1;

	// clear down any previous lightmaps
	GL_ReleaseLightmaps ();

	// no verts yet
	gl_VertexBufferVerts = 0;

	// first pass: count the vertexes and find the largest lightmap block this map needs.
	// The scratch buffers must be sized from the surfaces we are about to build and not
	// from the MaxExtents global: that one is accumulated by Mod_LoadFaces and reset at
	// the end of this function, so a map that gets built a second time without being
	// reloaded (a client re-signing on to a live server does exactly that, and the models
	// then come back from the cache without running Mod_LoadFaces again) would size them
	// from zero and every surface would write its lightmap block over the heap.
	int maxext[2] = {0, 0};

	for (j = 1; j < MAX_MODELS; j++)
	{
		m = cl.model_precache[j];

		if (!m) break;
		if (m->name[0] == '*') continue;
		if (m->type != mod_brush) continue;
		if (!GL_ValidateBrushModel (m)) continue;

		msurface_t *surf = m->bh->surfaces;

		for (int i = 0; i < m->bh->numsurfaces; i++, surf++)
		{
			// increment vertex count
			gl_VertexBufferVerts += surf->numedges;

			// these never get a lightmap
			if (surf->flags & SURF_DRAWTURB) continue;
			if (surf->flags & SURF_DRAWSKY) continue;

			if (surf->extents[0] > maxext[0]) maxext[0] = surf->extents[0];
			if (surf->extents[1] > maxext[1]) maxext[1] = surf->extents[1];
		}
	}

	GL_CreateBlockLights (maxext[0], maxext[1]);

	// Mod_LoadFaces accumulates the max extents for the next map's debug print
	MaxExtents[0] = MaxExtents[1] = 0;

	// second pass: create the lightmaps
	int already = 0;

	for (j = 1; j < MAX_MODELS; j++)
	{
		m = cl.model_precache[j];

		if (!m) break;
		if (m->name[0] == '*') continue;
		if (m->type != mod_brush) continue;
		if (!GL_ValidateBrushModel (m)) continue;

		msurface_t *surf = m->bh->surfaces;

		for (int i = 0; i < m->bh->numsurfaces; i++, surf++)
		{
			// skip these
			if (surf->flags & SURF_DRAWTURB) continue;
			if (surf->flags & SURF_DRAWSKY) continue;

			// still has a lightmap from a previous build: this map is being built
			// without having been reloaded (the client signed on twice, a demo was
			// played over a live server, ...).  Report it - it is what used to walk off
			// the end of the scratch buffers below.
			if (surf->gl_Lightmap) already++;

			// create the lightmap
			GL_CreateSurfaceLightmap (surf);

			// no polys on these surfs
			surf->polys = NULL;
		}
	}

	// put all the surfaces into vertex buffers
	if (already)
	{
		// not fatal any more (the scratch buffers are sized from this map's surfaces),
		// but it means a map build was started twice; the client should have cleared
		// memory first and reloaded the BSP
		Con_DPrintf ("GL_BuildLightmaps: %i surfaces were already lightmapped - map built again without a reload\n", already);
	}

	GL_PutSurfacesInVertexBuffer ();

	// upload all lightmaps
	GL_UploadLightmaps ();
}
