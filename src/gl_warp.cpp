// gl_warp.cpp -- sky, water and the underwater warp
//
// Port of d3d_warp.cpp.  The sky-sphere z-fail trick, the tessellated underwater warp
// quad and the liquid pass are unchanged; the render target becomes an FBO and the
// D3D effect calls become Shader binds.

#include "quakedef.h"
#include "gl_quake.h"

extern	model_t	*loadmodel;
extern int r_renderflags;
extern bool r_automap;

// render target used for the underwater warp
static gltexture_t	underwatertexture = GLTEX_NONE;
static GLuint		underwaterfbo = 0;
static GLuint		underwaterdepth = 0;
static int			underwaterwidth = 0;
static int			underwaterheight = 0;

gltexture_t solidskytexture = GLTEX_NONE;
gltexture_t alphaskytexture = GLTEX_NONE;
gltexture_t skyboxtextures[6] = {GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE};

bool SkyboxValid = false;

// the sky sphere
static GLuint sky_VAO = 0;
static GLuint sky_VBO = 0;

// the underwater warp grid
static GLuint warp_VAO = 0;
static GLuint warp_VBO = 0;
static int warp_NumVerts = 0;

bool UnderwaterValid = false;
cvar_t r_waterwarp ("r_waterwarp", 1, CVAR_ARCHIVE);
static bool gl_UpdateWarp = false;


float CompressST (float in)
{
	// compress the texture slightly so that the edges of the screen look right
	float out = in;

	// 0 to 1
	out /= 32.0f;

	// 1 to 99
	out *= 98.0f;
	out += 1.0f;

	// back to 0 to 1 scale
	out /= 100.0f;

	// back to 0 to 32 scale
	out *= 32.0f;

	return out;
}


/*
================================================================================

UNDERWATER RENDER TARGET

================================================================================
*/

void GL_InitUnderwaterTexture (void)
{
	GL_KillUnderwaterTexture ();

	underwaterwidth = glwidth;
	underwaterheight = glheight;

	// colour buffer
	glGenTextures (1, &underwatertexture);
	glBindTexture (GL_TEXTURE_2D, underwatertexture);
	GL_SetCurrentTexture (0, underwatertexture);

	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, underwaterwidth, underwaterheight, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	// depth buffer, without which the scene has no depth testing inside the FBO
	glGenRenderbuffers (1, &underwaterdepth);
	glBindRenderbuffer (GL_RENDERBUFFER, underwaterdepth);
	glRenderbufferStorage (GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, underwaterwidth, underwaterheight);

	glGenFramebuffers (1, &underwaterfbo);
	glBindFramebuffer (GL_FRAMEBUFFER, underwaterfbo);
	glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, underwatertexture, 0);
	glFramebufferRenderbuffer (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, underwaterdepth);

	// we're good now
	UnderwaterValid = (glCheckFramebufferStatus (GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

	glBindFramebuffer (GL_FRAMEBUFFER, 0);

	if (!UnderwaterValid)
	{
		Con_Printf ("GL_InitUnderwaterTexture: framebuffer incomplete, water warp disabled\n");
		return;
	}

	// tessellated full screen grid; 32 columns of triangle strips
	float tessw = (float) underwaterwidth / 32.0f;
	float tessh = (float) underwaterheight / 32.0f;

	static posstcolvert_t *wv = NULL;
	static int warp_alloc = 0;
	int needed = 32 * 66;

	if (warp_alloc < needed)
	{
		if (wv) Heap_QFreeFull (wv);
		wv = (posstcolvert_t *) Heap_QMalloc (needed * sizeof (posstcolvert_t));
		warp_alloc = needed;
	}

	int numverts = 0;

	for (float x = 0, s = 0; x < underwaterwidth; x += tessw, s++)
	{
		for (float y = 0, t = 0; y <= underwaterheight; y += tessh, t++)
		{
			if (numverts + 1 >= needed) break;

			wv[numverts].xyz[0] = x;
			wv[numverts].xyz[1] = y;
			wv[numverts].xyz[2] = 0;
			wv[numverts].st[0] = CompressST (s);
			wv[numverts].st[1] = CompressST (t);
			wv[numverts].color = 0xffffffff;
			numverts++;

			wv[numverts].xyz[0] = (x + tessw);
			wv[numverts].xyz[1] = y;
			wv[numverts].xyz[2] = 0;
			wv[numverts].st[0] = CompressST (s + 1);
			wv[numverts].st[1] = CompressST (t);
			wv[numverts].color = 0xffffffff;
			numverts++;
		}
	}

	warp_NumVerts = numverts;

	if (!warp_VAO)
	{
		glGenVertexArrays (1, &warp_VAO);
		glGenBuffers (1, &warp_VBO);

		glBindVertexArray (warp_VAO);
		glBindBuffer (GL_ARRAY_BUFFER, warp_VBO);

		glEnableVertexAttribArray (0);
		glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, xyz));

		glEnableVertexAttribArray (1);
		glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, st));

		glBindVertexArray (0);
	}

	// the grid is static
	glBindVertexArray (warp_VAO);
	glBindBuffer (GL_ARRAY_BUFFER, warp_VBO);
	glBufferData (GL_ARRAY_BUFFER, numverts * sizeof (posstcolvert_t), wv, GL_STATIC_DRAW);
	glBindVertexArray (0);
}


void GL_KillUnderwaterTexture (void)
{
	if (underwatertexture)
	{
		glDeleteTextures (1, &underwatertexture);
		underwatertexture = GLTEX_NONE;
	}

	if (underwaterdepth)
	{
		glDeleteRenderbuffers (1, &underwaterdepth);
		underwaterdepth = 0;
	}

	if (underwaterfbo)
	{
		glDeleteFramebuffers (1, &underwaterfbo);
		underwaterfbo = 0;
	}

	UnderwaterValid = false;
}


void GL_BeginUnderwaterWarp (void)
{
	// couldn't create the underwater texture or we don't want to warp
	if (!UnderwaterValid || !r_waterwarp.value) return;

	// no warps present on these leafs (unless we run the super secret always warp mode)
	if ((r_viewleaf->contents == CONTENTS_EMPTY || r_viewleaf->contents == CONTENTS_SOLID) && r_waterwarp.integer != 666) return;

	// set the underwater surface as the rendertarget
	glBindFramebuffer (GL_FRAMEBUFFER, underwaterfbo);

	// flag that we need to draw the warp update
	gl_UpdateWarp = true;
}


void GL_EndUnderwaterWarp (void)
{
	// no warps
	if (!gl_UpdateWarp) return;

	// restore backbuffer
	glBindFramebuffer (GL_FRAMEBUFFER, 0);
}


void GL_DrawUnderwaterWarp (void)
{
	// no warps
	if (!gl_UpdateWarp) return;

	// for the next frame
	gl_UpdateWarp = false;

	if (!UnderwaterValid) return;

	// the warp grid is in screen pixels
	glm::mat4 ortho = glm::ortho (0.0f, (float) underwaterwidth, (float) underwaterheight, 0.0f, -1.0f, 1.0f);

	Shader *sh = sh_Underwater;

	sh->Use ();
	sh->set_mat4 ("WorldProjMatrix", ortho);
	sh->set_float ("WarpTime", (float) (cl.time * 2));

	GL_BindTexture (underwatertexture);

	GL_SetDepthTest (false);
	GL_SetDepthWrite (false);
	GL_SetCull (0);
	GL_SetAlphaBlend (false);

	glBindVertexArray (warp_VAO);

	// 32 strips of 64 triangles
	for (int i = 0; i < 32; i++)
		glDrawArrays (GL_TRIANGLE_STRIP, i * 66, 64);

	glBindVertexArray (0);

	glUseProgram (0);
}


/*
================================================================================

WATER WARP RENDERING

Surface subdivision and warpsin updates are removed, water uses a dynamically updating
warp texture.

================================================================================
*/

/*
================
R_DrawWaterSurfaces
================
*/
cvar_t r_lavaalpha ("r_lavaalpha", 1, CVAR_ARCHIVE);
cvar_t r_telealpha ("r_telealpha", 1, CVAR_ARCHIVE);
cvar_t r_slimealpha ("r_slimealpha", 1, CVAR_ARCHIVE);
cvar_t r_warpspeed ("r_warpspeed", 4, CVAR_ARCHIVE);

// lock water/slime/tele/lava alpha sliders
cvar_t r_lockalpha ("r_lockalpha", "1", CVAR_ARCHIVE);

void R_DrawWaterSurfaces (void)
{
	if (!(r_renderflags & R_RENDERWATERSURFACE)) return;

	int i;
	msurface_t *surf;
	texture_t *t;
	float wateralpha;
	float lavaalpha;
	float slimealpha;
	float telealpha;
	bool transon = false;
	bool allowtrans = false;

	// check if translucency is allowed on this map/scene
	if (!cl.worldbrush->transwater) allowtrans = true;
	if (!r_novis.value) allowtrans = true;
	if (!(r_renderflags & R_RENDERUNDERWATER) || !(r_renderflags & R_RENDERABOVEWATER)) allowtrans = false;

	// check for turning translucency on
	if ((r_wateralpha.value < 1.0f || r_lavaalpha.value < 1.0f || r_slimealpha.value < 1.0f || r_telealpha.value < 1.0f) && allowtrans)
	{
		// store alpha values
		if (r_lockalpha.value)
		{
			// locked sliders
			wateralpha = r_wateralpha.value;
			lavaalpha = r_wateralpha.value;
			slimealpha = r_wateralpha.value;
			telealpha = r_wateralpha.value;
		}
		else
		{
			// independent sliders
			wateralpha = r_wateralpha.value;
			lavaalpha = r_lavaalpha.value;
			slimealpha = r_slimealpha.value;
			telealpha = r_telealpha.value;
		}

		// don't go < 0
		if (wateralpha < 0) wateralpha = 0;
		if (lavaalpha < 0) lavaalpha = 0;
		if (slimealpha < 0) slimealpha = 0;
		if (telealpha < 0) telealpha = 0;

		// enable translucency
		GL_SetAlphaBlend (true);
		GL_SetDepthWrite (false);

		transon = true;
	}
	else wateralpha = lavaalpha = slimealpha = telealpha = 1.0f;

	// bound speed
	if (r_warpspeed.value < 1) Cvar_Set (&r_warpspeed, 1);
	if (r_warpspeed.value > 10) Cvar_Set (&r_warpspeed, 10);

	Shader *sh = sh_Liquid;

	sh->Use ();
	GL_SetMVP (sh);
	sh->set_float ("warptime", (cl.time * r_warpspeed.value) / 4);

	for (i = 0; i < cl.worldbrush->numtextures; i++)
	{
		if (!(t = cl.worldbrush->textures[i])) continue;

		// nothing to draw for this texture
		if (!(surf = t->texturechain)) continue;

		// skip over
		if (!(surf->flags & SURF_DRAWTURB)) continue;

		// set the alpha
		if (surf->flags & SURF_UNDERWATER) sh->set_float ("Alpha", wateralpha);
		else
		{
			// determine which liquid it is
			if (!Q_strncmp (t->name, "*lava", 5)) sh->set_float ("Alpha", lavaalpha);
			else if (!Q_strncmp (t->name, "*tele", 5)) sh->set_float ("Alpha", telealpha);
			else if (!Q_strncmp (t->name, "*slime", 6)) sh->set_float ("Alpha", slimealpha);
			else sh->set_float ("Alpha", wateralpha);
		}

		// bind the texture
		GL_BindTexture (0, t->gl_Texture);

		for (surf = t->texturechain; surf; surf = surf->texturechain)
		{
			// check automap exclusion before anything else at all...!
			if (r_automap && surf->maxs[2] > r_refdef.vieworg[2] + 100) continue;

			if (!(surf->flags & SURF_DRAWTURB)) continue;

			c_brush_polys++;

			GL_DrawStaticWorld (surf->vboffset, surf->numedges, GL_TRIANGLE_FAN);
		}
	}

	glUseProgram (0);

	// turn it off if it was turned on
	if (transon)
	{
		GL_SetAlphaBlend (false);
		GL_SetDepthWrite (true);
	}
}


/*
================================================================================

SKY WARP RENDERING

Sky is rendered as a full sphere.  An initial "clipping" pass (writing to the depth
buffer only) is made to establish the baseline area covered by the sky.  The old sky
surfs are used for this.

The depth test is then inverted and the sky sphere is rendered as a "Z-fail" pass,
meaning that areas where the depth buffer was rendered to in the previous pass are the
only ones updated.

================================================================================
*/

typedef struct glskyvert_s
{
	// sky verts are only used for clipping the sky sphere, so they don't need texcoords
	float xyz[3];
	float xyz2[3];
} glskyvert_t;

typedef struct glskypoly_s
{
	int numverts;
	glskyvert_t *verts;
} glskypoly_t;

typedef struct skysphere_s
{
	float xyz[3];
	float st[2];
} skysphere_t;

msurface_t	*warpface;

void GL_DontSubdivideSky (msurface_t *surf)
{
	int			i;
	int			lindex;
	float		*vec;

	if (surf->flags & SURF_DRAWTURB)
	{
		Sys_Error ("GL_DontSubdivideSky with (surf->flags & SURF_DRAWTURB)");
		return;
	}

	// alloc the poly in memory
	glskypoly_t *poly = (glskypoly_t *) Heap_TagAlloc (TAG_BRUSHMODELS, sizeof (glskypoly_t));
	poly->verts = (glskyvert_t *) Heap_TagAlloc (TAG_BRUSHMODELS, surf->numedges * sizeof (glskyvert_t));
	poly->numverts = surf->numedges;

	// link it into the chain (there is no chain!)
	surf->polys = poly;

	for (i = 0; i < poly->numverts; i++)
	{
		lindex = loadmodel->bh->surfedges[surf->firstedge + i];

		if (lindex > 0)
			vec = loadmodel->bh->vertexes[loadmodel->bh->edges[lindex].v[0]].position;
		else vec = loadmodel->bh->vertexes[loadmodel->bh->edges[-lindex].v[1]].position;

		// take a second copy for transformations
		poly->verts[i].xyz[0] = poly->verts[i].xyz2[0] = vec[0];
		poly->verts[i].xyz[1] = poly->verts[i].xyz2[1] = vec[1];
		poly->verts[i].xyz[2] = poly->verts[i].xyz2[2] = vec[2];
	}
}


void GL_TransformWarpSurface (msurface_t *surf, const glm::mat4 &m)
{
	if (surf->flags & SURF_DRAWTURB)
		return;

	glskypoly_t *p = (glskypoly_t *) surf->polys;
	glskyvert_t *v = p->verts;

	for (int i = 0; i < p->numverts; i++, v++)
	{
		glm::vec4 pos = m * glm::vec4 (v->xyz2[0], v->xyz2[1], v->xyz2[2], 1.0f);

		v->xyz[0] = pos.x;
		v->xyz[1] = pos.y;
		v->xyz[2] = pos.z;
	}
}


void R_ClipSky (msurface_t *skychain)
{
	// write to the depth buffer only
	glColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	GL_SetDepthWrite (true);
	GL_SetAlphaBlend (false);

	Shader *sh = sh_Sky;

	sh->Use ();
	GL_SetMVP (sh);
	GL_BindTexture (solidskytexture ? solidskytexture : r_notexture);

	for (msurface_t *surf = skychain; surf; surf = surf->texturechain)
	{
		c_brush_polys++;

		glskypoly_t *p = (glskypoly_t *) surf->polys;

		if (!p) continue;

		// build a fan of pos+st verts for the card (st is unused for a depth pass)
		static posstcolvert_t *verts = NULL;
		static int alloc = 0;

		if (alloc < p->numverts)
		{
			if (verts) Heap_QFreeFull (verts);
			verts = (posstcolvert_t *) Heap_QMalloc (p->numverts * sizeof (posstcolvert_t));
			alloc = p->numverts;
		}

		for (int i = 0; i < p->numverts; i++)
		{
			verts[i].xyz[0] = p->verts[i].xyz[0];
			verts[i].xyz[1] = p->verts[i].xyz[1];
			verts[i].xyz[2] = p->verts[i].xyz[2];
			verts[i].st[0] = verts[i].st[1] = 0;
			verts[i].color = 0xffffffff;
		}

		GL_DrawDynamic (gl_VAO_PosStCol, verts, p->numverts, GL_TRIANGLE_FAN);
	}

	// revert state
	glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	glUseProgram (0);
}


static void GL_DrawSkySphere (float rotatefactor, float scale, gltexture_t skytexture)
{
	GL_PushMatrix ();
	GL_ScaleLocal (scale, scale, scale / 2);
	GL_RotateAxisLocal (XVECTOR, glm::radians (90.0f));
	GL_RotateAxisLocal (YVECTOR, glm::radians (22.0f));
	GL_RotateAxisLocal (ZVECTOR, glm::radians (rotatefactor));

	Shader *sh = sh_Sky;

	sh->Use ();
	GL_SetMVP (sh);
	GL_BindTexture (skytexture);

	glBindVertexArray (sky_VAO);

	// each ring of the sphere is 11 pairs of vertices (22 verts, the last pair wraps
	// back to theta 0), so the strip has to be 22 long; 20 left a 36 degree wedge of
	// the sky undrawn, and because the sphere rotates the hole swept across the
	// view: the sky was black whenever the wedge was over the sky surfaces
	for (int i = 0; i < 220; i += 22)
		glDrawArrays (GL_TRIANGLE_STRIP, i, 22);

	glBindVertexArray (0);

	glUseProgram (0);

	GL_PopMatrix ();
}


int	st_to_vec[6][3] =
{
	{3, -1, 2},
	{-3, 1, 2},

	{1, 3, 2},
	{-1, -3, 2},

	{-2, -1, 3},
	{2, -1, -3}
};

float sky_min, sky_max;

typedef struct skyboxquad_s
{
	float v[3];
	float st[2];
} skyboxquad_t;

skyboxquad_t sbquad[4];

void MakeSkyVec (float s, float t, int axis, int vert)
{
	vec3_t b;
	int j, k;

	// fill in verts
	b[0] = s * 100000;
	b[1] = t * 100000;
	b[2] = 100000;

	for (j = 0; j < 3; j++)
	{
		k = st_to_vec[axis][j];

		if (k < 0)
			sbquad[vert].v[j] = -b[-k - 1];
		else sbquad[vert].v[j] = b[k - 1];

		// center it on the player's position
		sbquad[vert].v[j] += r_origin[j];
	}

	// fill in texcoords
	// avoid bilerp seam
	sbquad[vert].st[0] = (s + 1) * 0.5;
	sbquad[vert].st[1] = (t + 1) * 0.5;

	// clamp
	if (sbquad[vert].st[0] < sky_min) sbquad[vert].st[0] = sky_min;
	else if (sbquad[vert].st[0] > sky_max) sbquad[vert].st[0] = sky_max;

	if (sbquad[vert].st[1] < sky_min) sbquad[vert].st[1] = sky_min;
	else if (sbquad[vert].st[1] > sky_max) sbquad[vert].st[1] = sky_max;

	// invert t
	sbquad[vert].st[1] = 1.0 - sbquad[vert].st[1];
}


void R_DrawSkybox (void)
{
	int i;
	float skymins[2] = {-1, -1};
	float skymaxs[2] = {1, 1};
	int skytexorder[6] = {0, 2, 1, 3, 4, 5};

	sky_min = 1.0 / 512;
	sky_max = 511.0 / 512;

	Shader *sh = sh_Sky;

	sh->Use ();
	GL_SetMVP (sh);

	for (i = 0; i < 6; i++)
	{
		// we allowed the skybox to load if any of the components were not found, so we
		// must account for that here
		if (!skyboxtextures[skytexorder[i]]) continue;

		GL_BindTexture (skyboxtextures[skytexorder[i]]);

		MakeSkyVec (skymins[0], skymins[1], i, 0);
		MakeSkyVec (skymins[0], skymaxs[1], i, 1);
		MakeSkyVec (skymaxs[0], skymaxs[1], i, 2);
		MakeSkyVec (skymaxs[0], skymins[1], i, 3);

		posstcolvert_t verts[4];

		for (int v = 0; v < 4; v++)
		{
			verts[v].xyz[0] = sbquad[v].v[0];
			verts[v].xyz[1] = sbquad[v].v[1];
			verts[v].xyz[2] = sbquad[v].v[2];
			verts[v].st[0] = sbquad[v].st[0];
			verts[v].st[1] = sbquad[v].st[1];
			verts[v].color = 0xffffffff;
		}

		GL_DrawDynamic (gl_VAO_PosStCol, verts, 4, GL_TRIANGLE_FAN);
	}

	glUseProgram (0);
}


/*
=================
GL_DrawSkyChain
=================
*/
void GL_DrawSkyChain (msurface_t *skychain)
{
	// no sky to draw!
	if (!skychain) return;
	if (r_automap) return;

	// approximately replicate the speed of the old sky warp
	float rotateBack = anglemod (cl.time * 2.0f);
	float rotateFore = anglemod (cl.time * 4.0f);

	// write the regular sky polys into the depth buffer to get a baseline
	R_ClipSky (skychain);

	// flip the depth func so that the regular polys will prevent sphere polys outside
	// their area reaching the framebuffer; also disable writing to Z
	GL_SetDepthFunc (GL_GEQUAL);
	GL_SetDepthWrite (false);

	if (SkyboxValid)
	{
		// skybox drawing
		R_DrawSkybox ();
	}
	else
	{
		// sky layer drawing state
		GL_BackfaceCull (CULL_NONE);

		GL_PushMatrix ();
		GL_TranslateLocal (r_origin[0], r_origin[1], r_origin[2]);
		GL_TranslateLocal (0, 0, -8000);

		// draw back layer
		GL_DrawSkySphere (rotateBack, 10, solidskytexture);

		// draw front layer
		GL_SetAlphaBlend (true);
		GL_DrawSkySphere (rotateFore, 8, alphaskytexture);
		GL_SetAlphaBlend (false);

		GL_PopMatrix ();
	}

	// restore the depth func
	GL_SetDepthFunc (GL_LEQUAL);
	GL_SetDepthWrite (true);

	// the sphere is viewed from the inside; its winding depends on the rotation above
	GL_BackfaceCull (CULL_BACK);
}


/*
================================================================================

SKY INITIALIZATION

The sphere is drawn from a vertex buffer.  The sky texture is in two layers, top and
bottom, contained in the same texture.

================================================================================
*/

void GL_InitSkySphere (void)
{
	// already initialized
	if (sky_VAO) return;

	skysphere_t verts[220];

	float drho = 0.3141592653589f;
	float dtheta = 0.6283185307180f;

	float ds = 0.1f;
	float dt = 0.1f;

	float t = 1.0f;
	float s = 0.0f;

	int i;
	int j;

	int vertnum = 0;

	for (i = 0; i < 10; i++)
	{
		float rho = (float) i * drho;
		float srho = (float) (sin (rho));
		float crho = (float) (cos (rho));
		float srhodrho = (float) (sin (rho + drho));
		float crhodrho = (float) (cos (rho + drho));

		s = 0.0f;

		for (j = 0; j <= 10; j++)
		{
			float theta = (j == 10) ? 0.0f : j * dtheta;
			float stheta = (float) (-sin (theta));
			float ctheta = (float) (cos (theta));

			verts[vertnum].st[0] = s * 24;
			verts[vertnum].st[1] = t * 12;

			verts[vertnum].xyz[0] = stheta * srho * 4096.0;
			verts[vertnum].xyz[1] = ctheta * srho * 4096.0;
			verts[vertnum].xyz[2] = crho * 4096.0;

			vertnum++;

			verts[vertnum].st[0] = s * 24;
			verts[vertnum].st[1] = (t - dt) * 12;

			verts[vertnum].xyz[0] = stheta * srhodrho * 4096.0;
			verts[vertnum].xyz[1] = ctheta * srhodrho * 4096.0;
			verts[vertnum].xyz[2] = crhodrho * 4096.0;

			vertnum++;
			s += ds;
		}

		t -= dt;
	}

	// convert to the general pos/st/colour format and upload it
	posstcolvert_t out[220];

	for (i = 0; i < 220; i++)
	{
		out[i].xyz[0] = verts[i].xyz[0];
		out[i].xyz[1] = verts[i].xyz[1];
		out[i].xyz[2] = verts[i].xyz[2];
		out[i].st[0] = verts[i].st[0];
		out[i].st[1] = verts[i].st[1];
		out[i].color = 0xffffffff;
	}

	glGenVertexArrays (1, &sky_VAO);
	glGenBuffers (1, &sky_VBO);

	glBindVertexArray (sky_VAO);
	glBindBuffer (GL_ARRAY_BUFFER, sky_VBO);

	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, xyz));

	glEnableVertexAttribArray (1);
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, st));

	glBufferData (GL_ARRAY_BUFFER, sizeof (out), out, GL_STATIC_DRAW);

	glBindVertexArray (0);
}


/*
=============
R_InitSky

A sky texture is 256*128, with the right side being a masked overlay
=============
*/
void R_InitSky (miptex_t *mt)
{
	// dedicated servers go through here so don't crash them
	if (isDedicated) return;

	// create the sky sphere (one time only)
	GL_InitSkySphere ();

	int			i, j, p;
	byte		*src;
	unsigned	trans[128 * 128];
	unsigned	transpix;
	int			r, g, b;
	unsigned	*rgba;

	// destroy any current textures we might have
	if (solidskytexture) GL_DeleteTexture (solidskytexture);
	if (alphaskytexture) GL_DeleteTexture (alphaskytexture);

	solidskytexture = alphaskytexture = GLTEX_NONE;

	src = (byte *) mt + mt->offsets[0];

	// make an average value for the back to avoid a fringe on the top level
	for (i = 0, r = 0, g = 0, b = 0; i < 128; i++)
	{
		for (j = 0; j < 128; j++)
		{
			p = src[i * 256 + j + 128];

			rgba = &d_8to24table[p];

			trans[(i * 128) + j] = *rgba;

			// d_8to24table is 0xAARRGGBB, so in memory the bytes are B, G, R, A
			r += ((byte *) rgba)[0];
			g += ((byte *) rgba)[1];
			b += ((byte *) rgba)[2];
		}
	}

	// the average colour of the solid sky, with zero alpha: the transparent texels of
	// the cloud layer then filter towards the sky colour instead of black (no fringe)
	// while still being fully transparent.  Reading [1],[2],[3] here took G,R and the
	// alpha byte instead, and wrote the result into [0],[1],[2] - so the holes came out
	// opaque, green-red swapped and with no blue at all
	((byte *) &transpix)[0] = r / (128 * 128);
	((byte *) &transpix)[1] = g / (128 * 128);
	((byte *) &transpix)[2] = b / (128 * 128);
	((byte *) &transpix)[3] = 0;

	// upload it
	GL_LoadTexture (&solidskytexture, 128, 128, (byte *) trans, NULL, false, false);

	// bottom layer
	for (i = 0; i < 128; i++)
	{
		for (j = 0; j < 128; j++)
		{
			p = src[i * 256 + j];

			if (p == 0)
				trans[(i * 128) + j] = transpix;
			else trans[(i * 128) + j] = d_8to24table[p];
		}
	}

	// upload it
	GL_LoadTexture (&alphaskytexture, 128, 128, (byte *) trans, NULL, false, true);
}


char *suf[6] = {"rt", "bk", "lf", "ft", "up", "dn"};
char *sbdir[] = {"env", "gfx/env", "gfx", NULL};

void R_LoadSkyBox (char *basename, bool feedback)
{
	// release any skybox textures we might already have
	for (int i = 0; i < 6; i++)
	{
		if (skyboxtextures[i]) GL_DeleteTexture (skyboxtextures[i]);
		skyboxtextures[i] = GLTEX_NONE;
	}

	// the skybox is invalid now so revert to regular warps
	SkyboxValid = false;

	// there's no standard for where to keep skyboxes so we try all of /gfx/env, /env
	// and /gfx, all of which have been used at some time in the past.
	for (int i = 0; ; i++)
	{
		// out of directories
		if (!sbdir[i]) break;

		int numloaded = 0;

		for (int sb = 0; sb < 6; sb++)
		{
			// attempt to load it (sometimes an underscore is expected)
			if (!GL_LoadExternalTexture (&skyboxtextures[sb], va ("%s/%s%s", sbdir[i], basename, suf[sb]), 0))
				if (!GL_LoadExternalTexture (&skyboxtextures[sb], va ("%s/%s_%s", sbdir[i], basename, suf[sb]), 0)) continue;

			// loaded OK
			numloaded++;
		}

		if (numloaded)
		{
			// as FQ is the behaviour modders expect let's allow partial skyboxes
			Con_Printf ("Loaded %i skybox components\n", numloaded);

			// the skybox is valid now, no need to search any more
			SkyboxValid = true;
			return;
		}
	}

	Con_Printf ("Failed to load skybox\n");
}


void R_Loadsky (void)
{
	if (Cmd_Argc () != 2)
	{
		Con_Printf ("loadsky <skybox> : loads a skybox\n");
		return;
	}

	// send through the common loader
	R_LoadSkyBox (Cmd_Argv (1), true);
}


cmd_t Loadsky_Cmd ("loadsky", R_Loadsky);
