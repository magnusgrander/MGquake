
// r_main.c

#include "quakedef.h"
#include "gl_quake.h"

void RotatePointAroundVector (vec3_t dst, const vec3_t dir, const vec3_t point, float degrees);
void R_AnimateLight (void);
void V_CalcBlend (void);
void R_DrawWorld (void);
void R_DrawParticles (void);
void R_DrawWaterSurfaces (void);
void R_DrawSpriteModel (entity_t *e);
void GL_DrawAliasModels (void);
void GL_DrawInstancedBrushModels (void);
void GL_DrawSpriteModels (void);

void GL_BeginUnderwaterWarp (void);
void GL_EndUnderwaterWarp (void);

entity_t	r_worldentity;
float r_frametime;

bool	r_cache_thrash;		// compatability

vec3_t		modelorg, r_entorigin;
entity_t	*currententity;

int			r_visframecount;	// bumped when going to a new PVS
int			r_framecount;		// used for dlight push checking (and surf visibility)

mplane_t	frustum[4];

int			c_brush_polys, c_alias_polys;

//
// view origin
//
vec3_t	vup;
vec3_t	vpn;
vec3_t	vright;
vec3_t	r_origin;

//
// screen size info
//
refdef_t	r_refdef;

mleaf_t		*r_viewleaf, *r_oldviewleaf;

texture_t	*r_notexture_mip;

int		d_lightstylevalue[256];	// 8.8 fraction of base light value


void R_MarkLeaves (void);

cvar_t	r_norefresh ("r_norefresh","0");
cvar_t	r_drawentities ("r_drawentities","1");
cvar_t	r_drawviewmodel ("r_drawviewmodel","1");
cvar_t	r_speeds ("r_speeds","0");
cvar_t	r_fullbright ("r_fullbright","0");
cvar_t	r_lightmap ("r_lightmap","0");
cvar_t	r_shadows ("r_shadows","0", CVAR_ARCHIVE);
cvar_t	r_wateralpha ("r_wateralpha", 0.5, CVAR_ARCHIVE);
cvar_t	r_dynamic ("r_dynamic","1", CVAR_ARCHIVE);
cvar_t	r_novis ("r_novis","0");

cvar_t	gl_finish ("gl_finish","0");
cvar_t	gl_clear ("gl_clear","1", CVAR_ARCHIVE);
cvar_t	gl_cull ("gl_cull","1");
cvar_t	gl_smoothmodels ("gl_smoothmodels","1");
cvar_t	gl_affinemodels ("gl_affinemodels","0");
cvar_t	gl_polyblend ("gl_polyblend","1");
cvar_t	gl_nocolors ("gl_nocolors","0");
cvar_t	gl_doubleeyes ("gl_doubleeys", "1");

bool r_automap = false;

void R_ToggleAutomap (void)
{
	r_automap = !r_automap;
}


cmd_t R_ToggleAutomap_Cmd ("toggleautomap", R_ToggleAutomap);

/*
=================
R_CullBox

Returns true if the box is completely outside the frustom
=================
*/
bool R_CullBox (vec3_t mins, vec3_t maxs)
{
	int		i;

	for (i=0 ; i<4 ; i++)
		if (BoxOnPlaneSide (mins, maxs, &frustum[i]) == 2)
			return true;
	return false;
}


void GL_RotateForEntity (entity_t *e, bool shadow = false)
{
	// calculate transforms
	GL_TranslateLocal (e->origin[0], e->origin[1], e->origin[2]);

	GL_RotateAxisLocal (glm::vec3 (0, 0, 1), glm::radians (e->angles[1]));

	if (!shadow)
	{
		GL_RotateAxisLocal (glm::vec3 (0, 1, 0), glm::radians (-e->angles[0]));
		GL_RotateAxisLocal (glm::vec3 (1, 0, 0), glm::radians (e->angles[2]));
	}
}


//==================================================================================

int SignbitsForPlane (mplane_t *out)
{
	int	bits, j;

	// for fast box on planeside test

	bits = 0;
	for (j=0 ; j<3 ; j++)
	{
		if (out->normal[j] < 0)
			bits |= 1<<j;
	}
	return bits;
}


void R_SetFrustum (void)
{
	int		i;

	if (r_refdef.fov_x == 90) 
	{
		// front side is visible
		VectorAdd (vpn, vright, frustum[0].normal);
		VectorSubtract (vpn, vright, frustum[1].normal);

		VectorAdd (vpn, vup, frustum[2].normal);
		VectorSubtract (vpn, vup, frustum[3].normal);
	}
	else
	{
		// rotate VPN right by FOV_X/2 degrees
		RotatePointAroundVector (frustum[0].normal, vup, vpn, -(90 - r_refdef.fov_x / 2));

		// rotate VPN left by FOV_X/2 degrees
		RotatePointAroundVector (frustum[1].normal, vup, vpn, 90 - r_refdef.fov_x / 2);

		// rotate VPN up by FOV_X/2 degrees
		RotatePointAroundVector (frustum[2].normal, vright, vpn, 90 - r_refdef.fov_y / 2);

		// rotate VPN down by FOV_X/2 degrees
		RotatePointAroundVector (frustum[3].normal, vright, vpn, -(90 - r_refdef.fov_y / 2));
	}

	for (i = 0; i < 4; i++)
	{
		frustum[i].type = PLANE_ANYZ;
		frustum[i].dist = DotProduct (r_origin, frustum[i].normal);
		frustum[i].signbits = SignbitsForPlane (&frustum[i]);
	}
}


/*
===============
R_SetupFrame
===============
*/
void R_SetupFrame (void)
{
	// don't allow cheats in multiplayer
	if (cl.maxclients > 1) Cvar_Set ("r_fullbright", "0");

	R_AnimateLight ();

	r_framecount++;

	// build the transformation matrix for the given view angles
	VectorCopy (r_refdef.vieworg, r_origin);

	AngleVectors (r_refdef.viewangles, vpn, vright, vup);

	// current viewleaf
	r_oldviewleaf = r_viewleaf;
	r_viewleaf = Mod_PointInLeaf (r_origin, cl.worldmodel);

	V_SetContentsColor (r_viewleaf->contents);
	V_CalcBlend ();

	r_cache_thrash = false;

	c_brush_polys = 0;
	c_alias_polys = 0;
}


/*
=============
R_SetupGL

Builds the projection and view matrices with GLM and sets the GL state for 3D
rendering.  Kept in the same place in the frame as the old D3D_SetupD3D.
=============
*/
// need to store this so that we can hack it for the gun and restore it after warp updates
float FovYRadians = 0;

void GL_BackfaceCull (int cullmode)
{
	if (!gl_cull.value || r_automap) GL_SetCull (0);
	else GL_SetCull (cullmode);
}


void R_SetupGL (void)
{
	// clear the zbuffer (and the colour buffer if we want)
	//
	// unlike D3D, glClear is masked by the depth and colour write masks, so a leftover
	// "depth writes off" from the 2D pass would silently leave last frame's depth buffer
	// in place and the entire world would fail the depth test
	GL_SetDepthWrite (true);
	glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDisable (GL_SCISSOR_TEST);

	glClearDepth (1.0);
	glClear ((gl_clear.value || r_automap) ? (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT) : GL_DEPTH_BUFFER_BIT);

	// get dimensions of viewport
	int vx = r_refdef.vrect.x * glwidth / vid.width;
	int vw = r_refdef.vrect.width * glwidth / vid.width;
	// the D3D viewport origin was top-down, glViewport is bottom-up, so the vertical
	// origin has to be flipped or the 3D view lands over the sbar
	int vy = glheight - (r_refdef.vrect.y + r_refdef.vrect.height) * glheight / vid.height;
	int vh = r_refdef.vrect.height * glheight / vid.height;

	// adjust for rounding errors by expanding the viewport by 1 in each direction
	if (vx > 0) vx--;
	if (vy > 0) vy--;
	if (vw < glwidth) vw++;
	if (vh < glheight) vh++;

	// set the viewport
	glViewport (vx, vy, vw, vh);

	// inconsequential in terms of optimization but may help prevent bugs elsewhere...
	FovYRadians = glm::radians (r_refdef.fov_y);

	gl_ViewMatrix = glm::mat4 (1.0f);
	gl_ModelMatrix = glm::mat4 (1.0f);

	if (r_automap)
	{
		float pw = cl.worldmodel->maxs[0] - cl.worldmodel->mins[0];
		float ph = cl.worldmodel->maxs[1] - cl.worldmodel->mins[1];

		// projection matrix - orthographic top-down view
		gl_ProjMatrix = glm::ortho (0.0f, pw, 0.0f, ph, cl.worldmodel->mins[2] - 1000.0f, cl.worldmodel->maxs[2] + 1000.0f);

		// world matrix
		gl_ViewMatrix = glm::translate (glm::mat4 (1.0f), glm::vec3 (-cl.worldmodel->mins[0], -cl.worldmodel->mins[1], 0.0f));
	}
	else
	{
		// projection matrix
		gl_ProjMatrix = glm::perspective (FovYRadians, (float) r_refdef.vrect.width / (float) r_refdef.vrect.height, 4.0f, 4096.0f);

		// make the far plane infinite (the GL equivalent of D3D_InfiniteProjectionRH in d3d_rmain.cpp).
		// without this the sky sphere, which is drawn 8000 units away, is clipped by the far plane
		// and the sky never appears.
		gl_ProjMatrix[2][2] = -1.0f;
		gl_ProjMatrix[3][2] = -2.0f * 4.0f;

		// put z going up, then rotate by angles, then translate by origin
		gl_ViewMatrix = glm::rotate (glm::mat4 (1.0f), glm::radians (-90.0f), glm::vec3 (1, 0, 0));
		gl_ViewMatrix = glm::rotate (gl_ViewMatrix, glm::radians (90.0f), glm::vec3 (0, 0, 1));
		gl_ViewMatrix = glm::rotate (gl_ViewMatrix, glm::radians (-r_refdef.viewangles[2]), glm::vec3 (1, 0, 0));
		gl_ViewMatrix = glm::rotate (gl_ViewMatrix, glm::radians (-r_refdef.viewangles[0]), glm::vec3 (0, 1, 0));
		gl_ViewMatrix = glm::rotate (gl_ViewMatrix, glm::radians (-r_refdef.viewangles[1]), glm::vec3 (0, 0, 1));
		gl_ViewMatrix = glm::translate (gl_ViewMatrix, glm::vec3 (-r_refdef.vieworg[0], -r_refdef.vieworg[1], -r_refdef.vieworg[2]));
	}


	// depth testing and writing
	GL_SetDepthTest (true);
	GL_SetDepthWrite (true);
	glDepthFunc (GL_LEQUAL);

	// backface culling
	GL_BackfaceCull (CULL_BACK);

	// disable all alpha ops
	GL_SetAlphaBlend (false);
}


void R_SetupRenderState (void)
{
	texture_t *t;
	extern msurface_t *skychain;
	int i;

	for (i = 0; i < cl.worldbrush->numtextures; i++)
	{
		// e2m3 gets this
		if (!(t = cl.worldbrush->textures[i])) continue;

		// null it
		t->texturechain = NULL;
		t->visframe = -1;
	}

	// renderflags
	r_renderflags = 0;

	// sky as well
	skychain = NULL;

	// now check the entities and merge into r_renderflags
	// so that we know in advance what we need to render
	for (i = 0; i < cl_numvisedicts; i++)
	{
		if (cl_visedicts[i]->model->type == mod_alias)
			r_renderflags |= R_RENDERALIAS;
		else if (cl_visedicts[i]->model->type == mod_sprite)
			r_renderflags |= R_RENDERSPRITE;
		else if (cl_visedicts[i]->model->type == mod_brush)
		{
			// two different types of brush model - yuck yuck yuck
			if (cl_visedicts[i]->model->name[0] == '*')
				r_renderflags |= R_RENDERINLINEBRUSH;
			else r_renderflags |= R_RENDERINSTANCEDBRUSH;
		}
		else
		{
			// it's a content error if this happens
			Sys_Error ("R_SetupRenderState: Unimplemented Model Type");
			return;
		}
	}
}


/*
================
R_RenderScene

r_refdef must be set before the first call
================
*/
void R_RenderScene (void)
{
	GL_BeginUnderwaterWarp ();

	// setup to draw
	R_SetupGL ();
	R_SetupRenderState ();

	// adds static entities to the list
	R_DrawWorld ();

	// don't let sound get messed up if going slow
	S_ExtraUpdate ();

	// draw entities
	// note - sprites need to be drawn the same time as particles
	GL_DrawAliasModels ();
	GL_DrawInstancedBrushModels ();

	// draw everything else
	R_DrawWaterSurfaces ();
	R_DrawParticles ();

	// sprites deferred to same time as particles as they have similar properties & characteristics
	GL_DrawSpriteModels ();

	// required by render to texture...
	glUseProgram (0);

	GL_EndUnderwaterWarp ();
}


/*
================
R_RenderView

r_refdef must be set before the first call
================
*/
void R_RenderView (void)
{
	// get frametime
	r_frametime = cl.time - cl.oldtime;

	double	time1, time2;

	if (r_norefresh.value)
		return;

	if (!r_worldentity.model || !cl.worldmodel)
		Sys_Error ("R_RenderView: NULL worldmodel");

	if (r_speeds.value)
	{
		time1 = Sys_FloatTime ();
		c_brush_polys = 0;
		c_alias_polys = 0;
	}

	// set up to draw
	R_SetupFrame ();

	R_SetFrustum ();

	// done here so we know if we're in water
	R_MarkLeaves ();

	// render normal view
	GL_UpdateDynamicLightBlock ();
	R_RenderScene ();

	if (r_speeds.value)
	{
		time2 = Sys_FloatTime ();
		Con_Printf ("%3i ms  %4i wpoly %4i epoly %4i draws\n", (int) ((time2 - time1) * 1000), c_brush_polys, c_alias_polys, c_drawcalls_3d);
	}
}
