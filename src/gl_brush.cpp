// gl_brush.cpp -- brush model drawing (world geometry pass, bmodels)
//
// Port of d3d_brush.cpp.  The instanced-bmodel shader, the two-pass (luma / no luma)
// world draw and the per-frame rebuild of inline bmodel vertices all survive; the D3D
// effect calls become Shader binds + uniform sets, and the vertex buffer "Lock" becomes
// a glBufferSubData into the world buffer.

#include "quakedef.h"
#include "gl_quake.h"
#include "gl_batchcore.h"
#include <vector>

// OK, it happens in GLQuake which is argument for 0, but it didn't happen in
// software, which is a bigger argument for 1.  So 1 it is.
cvar_t r_zhack ("r_zfighthack", "1", CVAR_ARCHIVE);
extern cvar_t r_warpspeed;
extern bool r_automap;

texture_t *R_TextureAnimation (texture_t *base);
void R_LightPoint (entity_t *e, float *c);
bool R_CullBox (vec3_t mins, vec3_t maxs);
void GL_RotateForEntity (entity_t *e, bool shadow = false);

extern msurface_t *skychain;

// CPU side mirror of the world vertex buffer (needed to rebuild inline bmodel verts)
extern brushvert_t *gl_WorldVertsCPU;


bool R_SetupBrushEntity (entity_t *e)
{
	bool rotated;
	vec3_t mins, maxs;
	model_t *clmodel = e->model;

	if (e->angles[0] || e->angles[1] || e->angles[2])
	{
		rotated = true;

		for (int i = 0; i < 3; i++)
		{
			mins[i] = e->origin[i] - clmodel->radius;
			maxs[i] = e->origin[i] + clmodel->radius;
		}
	}
	else
	{
		rotated = false;

		VectorAdd (e->origin, clmodel->mins, mins);
		VectorAdd (e->origin, clmodel->maxs, maxs);
	}

	if (!r_automap)
		if (R_CullBox (mins, maxs))
			return true;

	// set up modelorg and matrix
	VectorSubtract (r_refdef.vieworg, e->origin, modelorg);

	if (rotated)
	{
		vec3_t	temp;
		vec3_t	forward, right, up;

		VectorCopy (modelorg, temp);
		AngleVectors (e->angles, forward, right, up);
		modelorg[0] = DotProduct (temp, forward);
		modelorg[1] = -DotProduct (temp, right);
		modelorg[2] = DotProduct (temp, up);
	}

	if (r_zhack.value && clmodel->name[0] == '*')
	{
		// hack the origin to prevent bmodel z-fighting
		e->origin[0] -= DIST_EPSILON;
		e->origin[1] -= DIST_EPSILON;
		e->origin[2] -= DIST_EPSILON;
	}

	// store transform for model
	if (rotated)
	{
		glm::mat4 saved = gl_WorldMatrix;

		GL_LoadIdentity ();
		GL_RotateForEntity (e);
		clmodel->matrix = gl_WorldMatrix;

		gl_WorldMatrix = saved;
	}
	else
	{
		// lightweight translation-only
		clmodel->matrix = glm::mat4 (1.0f);
		clmodel->matrix[3][0] = e->origin[0];
		clmodel->matrix[3][1] = e->origin[1];
		clmodel->matrix[3][2] = e->origin[2];
	}

	if (r_zhack.value && clmodel->name[0] == '*')
	{
		// un-hack the origin
		e->origin[0] += DIST_EPSILON;
		e->origin[1] += DIST_EPSILON;
		e->origin[2] += DIST_EPSILON;
	}

	// not culled
	return false;
}


/*
====================
GL_DrawInstancedBrushModels

Draws instanced brush models using shaders to handle origin and fullbrights.
====================
*/
void GL_DrawInstancedBrushModels (void)
{
	if (!r_drawentities.value) return;
	if (!(r_renderflags & R_RENDERINSTANCEDBRUSH)) return;

	Shader *sh = sh_InstancedBrush;

	sh->Use ();
	GL_SetMVP (sh);
	sh->set_float ("warptime", (cl.time * r_warpspeed.value));

	glm::mat4 ViewProj = gl_ProjMatrix * gl_ViewMatrix;

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		// R_TextureAnimation needs this
		currententity = cl_visedicts[i];

		// only doing instanced brush models here
		if (currententity->model->type != mod_brush) continue;
		if (currententity->model->name[0] == '*') continue;

		// cullbox test and other setup
		if (R_SetupBrushEntity (currententity)) continue;

		float bsplight[3];

		// get lighting information
		R_LightPoint (currententity, bsplight);

		// set origin in the vertex shader
		sh->set_mat4 ("ModelTransform", currententity->model->matrix);

		// the shader works in world space; the model transform supplies the origin
		sh->set_mat4 ("WorldProjMatrix", ViewProj);
		sh->set_vec3 ("Light", glm::vec3 (bsplight[0], bsplight[1], bsplight[2]));

		int s;
		msurface_t *surf;
		int CurrentPass = -1;
		int PassNum;

		for (s = 0, surf = currententity->model->bh->surfaces; s < currententity->model->bh->numsurfaces; s++, surf++)
		{
			surf->model = currententity->model;

			// note - glquake allows these so we probably should too...
			if (surf->flags & SURF_DRAWSKY) continue;

			// get the correct texture
			texture_t *tex = R_TextureAnimation (surf->texinfo->texture);

			if (surf->flags & SURF_DRAWTURB)
				PassNum = IB_PASS_LIQUID;
			else if (tex->gl_Fullbright)
			{
				GL_BindTexture (1, tex->gl_Fullbright);
				PassNum = IB_PASS_WITHLUMA;
			}
			else PassNum = IB_PASS_WITHOUTLUMA;

			// check for a change of pass
			if (PassNum != CurrentPass)
			{
				CurrentPass = PassNum;
				sh->set_int ("uMode", PassNum);
			}

			GL_BindTexture (0, tex->gl_Texture);
			sh->set_int ("uAlphaTest", (tex->flags & IMAGE_ALPHA) ? 1 : 0);

			c_brush_polys++;

			// draw the surface
			GL_DrawStaticWorld (surf->vboffset, surf->numedges, GL_TRIANGLE_FAN);
		}
	}

	glUseProgram (0);
}


void GL_RunBrushPass (int PassNum)
{
	msurface_t *s;
	texture_t *t;

	static std::vector<glbatch_item_t> worldBatch;
	static std::vector<GLint> batchFirst;
	static std::vector<GLsizei> batchCount;

	Shader *sh = sh_Brush;

	sh->set_int ("uMode", PassNum);

	for (int i = 0; i < cl.worldbrush->numtextures; i++)
	{
		// no texture (e2m3 gets this)
		if (!(t = cl.worldbrush->textures[i])) continue;

		// skip over passes
		if (PassNum == BRUSH_PASS_NOLUMA && t->gl_Fullbright) continue;
		if (PassNum == BRUSH_PASS_LUMA && !t->gl_Fullbright) continue;

		// nothing to draw for this texture
		if (!(s = t->texturechain)) continue;

		// skip over
		if (s->flags & SURF_DRAWTURB) continue;
		if (s->flags & SURF_DRAWSKY) continue;

		// bind regular texture
		GL_BindTexture (0, t->gl_Texture);

		// mask out transparent texels for '{' textures (the luma pass has to do the same
		// or the masked area would still glow)
		sh->set_int ("uAlphaTest", (t->flags & IMAGE_ALPHA) ? 1 : 0);

		// bind luma texture
		if (t->gl_Fullbright) GL_BindTexture (2, t->gl_Fullbright);

		// gather this texture's visible surfaces, keyed by their lightmap page
		worldBatch.clear ();

		for (; s; s = s->texturechain)
		{
			// check automap exclusion before anything else at all...!
			if (r_automap && s->maxs[2] > r_refdef.vieworg[2] + 100) continue;

			c_brush_polys++;

			if (s->numedges <= 0) continue;

			glbatch_item_t item = { s->gl_Lightmap, s->vboffset, s->numedges };
			worldBatch.push_back (item);
		}

		// sorted, each lightmap page becomes one run: bind the page once, then one multi-draw for the run
		GLBatch_SortByKey (worldBatch.data (), (int) worldBatch.size ());

		for (size_t i = 0; i < worldBatch.size (); )
		{
			const void *page = worldBatch[i].key;
			size_t j = i;

			batchFirst.clear ();
			batchCount.clear ();

			for (; j < worldBatch.size () && worldBatch[j].key == page; j++)
			{
				batchFirst.push_back (worldBatch[j].first);
				batchCount.push_back (worldBatch[j].count);
			}

			GL_BindLightmap (1, (decltype (s->gl_Lightmap)) page);
			GL_DrawStaticWorldMulti (batchFirst.data (), batchCount.data (), (int) batchFirst.size (), GL_TRIANGLE_FAN);

			i = j;
		}
	}
}


void GL_DrawWorldGeometry (void)
{
	Shader *sh = sh_Brush;

	sh->Use ();
	GL_SetMVP (sh);


	// lightmaps are 16 bit per channel, so a 4x modulate gives us the overbright range
	sh->set_float ("LightScale", 4.0f);

	// the passes we need to run will depend on what we are drawing
	if (r_renderflags & R_RENDERNOLUMA) GL_RunBrushPass (BRUSH_PASS_NOLUMA);
	if (r_renderflags & R_RENDERLUMA) GL_RunBrushPass (BRUSH_PASS_LUMA);


	glUseProgram (0);
}


void GL_InitSurfMinMaxs (msurface_t *surf);
void GL_CheckSurfMinMaxs (msurface_t *surf, float *v);

// rebuild a bmodel surface's vertices for this frame, straight into the world buffer
void GL_RebuildSurfaceVerts (msurface_t *surf, brushvert_t *vdest, const glm::mat4 &m)
{
	// also rebuild extents
	GL_InitSurfMinMaxs (surf);

	// the plane and texinfo axes turn with the model, so they are rotated like the vertexes
	glm::mat3 m3 = glm::mat3 (m);
	glm::vec3 pn = m3 * glm::vec3 (surf->plane->normal[0], surf->plane->normal[1], surf->plane->normal[2]);
	glm::vec3 sa = m3 * glm::vec3 (surf->texinfo->vecs[0][0], surf->texinfo->vecs[0][1], surf->texinfo->vecs[0][2]);
	glm::vec3 ta = m3 * glm::vec3 (surf->texinfo->vecs[1][0], surf->texinfo->vecs[1][1], surf->texinfo->vecs[1][2]);

	for (int i = 0; i < surf->numedges; i++, vdest++)
	{
		// build vertexes
		int lindex = cl.worldbrush->surfedges[surf->firstedge + i];
		float *vec;

		if (lindex > 0)
			vec = cl.worldbrush->vertexes[cl.worldbrush->edges[lindex].v[0]].position;
		else vec = cl.worldbrush->vertexes[cl.worldbrush->edges[-lindex].v[1]].position;

		// transform by the matrix
		glm::vec4 p = m * glm::vec4 (vec[0], vec[1], vec[2], 1.0f);

		vdest->xyz[0] = p.x;
		vdest->xyz[1] = p.y;
		vdest->xyz[2] = p.z;

		vdest->normal[0] = pn.x;
		vdest->normal[1] = pn.y;
		vdest->normal[2] = pn.z;
		vdest->saxis[0] = sa.x;
		vdest->saxis[1] = sa.y;
		vdest->saxis[2] = sa.z;
		vdest->taxis[0] = ta.x;
		vdest->taxis[1] = ta.y;
		vdest->taxis[2] = ta.z;

		// also rebuild extents
		GL_CheckSurfMinMaxs (surf, vdest->xyz);
	}

	// push the rebuilt vertices to the GPU
	int numverts = surf->numedges;

	glBindVertexArray (gl_VAO_World);
	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_World);
	glBufferSubData (GL_ARRAY_BUFFER, surf->vboffset * sizeof (brushvert_t), numverts * sizeof (brushvert_t), &gl_WorldVertsCPU[surf->vboffset]);
}


void GL_AddInlineBModelsToTextureChains (void)
{
	if (!r_drawentities.value) return;
	if (!(r_renderflags & R_RENDERINLINEBRUSH)) return;

	for (int x = 0; x < cl_numvisedicts; x++)
	{
		// R_TextureAnimation needs this
		entity_t *e = cl_visedicts[x];
		model_t *clmodel = e->model;

		// only doing brushes here
		if (clmodel->type != mod_brush) continue;

		// only do inline models
		if (clmodel->name[0] != '*') continue;

		// set up, cull, matrix calc, etc
		if (R_SetupBrushEntity (e)) continue;

		// R_TextureAnimation needs this
		currententity = e;

		int i;
		msurface_t *surf;

		// mark the surfaces
		for (i = 0, surf = &clmodel->bh->surfaces[clmodel->bh->firstmodelsurface]; i < clmodel->bh->nummodelsurfaces; i++, surf++)
		{
			// prevent surfs from being added twice, causing the texture chain to loop
			// around on itself.
			if (surf->visframe == r_framecount) continue;
			surf->visframe = r_framecount;

			// set the model correctly
			surf->model = clmodel;

			// find which side of the node we are on
			float dot = DotProduct (modelorg, surf->plane->normal) - surf->plane->dist;

			// draw the polygon
			if ((((surf->flags & SURF_PLANEBACK) && (dot < -BACKFACE_EPSILON)) || (!(surf->flags & SURF_PLANEBACK) && (dot > BACKFACE_EPSILON))) || r_automap)
			{
				// rebuild the verts for the transformed surf and get the correct texture
				GL_RebuildSurfaceVerts (surf, &gl_WorldVertsCPU[surf->vboffset], clmodel->matrix);
				texture_t *tex = R_TextureAnimation (surf->texinfo->texture);

				if (surf->flags & SURF_DRAWTURB)
				{
					// add to the appropriate chain
					surf->texturechain = tex->texturechain;
					tex->texturechain = surf;

					// flag for rendering
					r_renderflags |= R_RENDERWATERSURFACE;
				}
				else if (surf->flags & SURF_DRAWSKY)
				{
					if (!r_automap)
					{
						// add to the appropriate chain
						surf->texturechain = skychain;
						skychain = surf;
					}
				}
				else
				{
					// check for lightmap modifications
					GL_CheckLightmapModification (surf);

					// link it in
					surf->texturechain = tex->texturechain;
					tex->texturechain = surf;
				}
			}
		}
	}
}
