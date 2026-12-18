// gl_rlight.cpp -- lightmap building, lightstyles and light sampling
//
// Port of d3d_rlight.cpp.  The lightmap atlas allocator, the 16 bit per channel
// encoding and the "modulate 4x" brightness model are unchanged; the D3D texture
// lock/unlock becomes a CPU side copy of the atlas plus glTexSubImage2D.

#include "quakedef.h"
#include "gl_quake.h"
#include "gl_batchcore.h"

// 256 might be more efficient for rendering, but it will mean that most lightmaps are
// hit in any given frame.  128 seems a good balance.
#define LIGHTMAP_SIZE	128

cvar_t r_lerplightstyle ("r_lerplightstyle", "1", CVAR_ARCHIVE);
cvar_t r_monolight ("r_monolight", "1", CVAR_ARCHIVE);

// An animated lightstyle changes d_lightstylevalue[] every single frame once
// r_lerplightstyle is on, which used to rebuild (and re-upload) the lightmap of every
// surface that carries an animated style on every frame.  Rebuilding only when the
// value has moved by more than this many 8.8 units (264 = full brightness) is
// invisible - it is the same quantization the software renderer applied - and it cuts
// the number of rebuilds by whatever the framerate is.  0 restores the old behaviour.
cvar_t r_lightmapstep ("r_lightmapstep", "8", CVAR_ARCHIVE);

int r_numlightmaps = 0;

// lightmap upload statistics (shown by r_speeds)
int r_lightmap_uploads = 0;
int r_lightmap_texels = 0;

// 16 bit lights stored as RGBA (the shader multiplies by LightScale to get overbright)
#define LIGHTMAP_SCALE	4.0f

typedef struct gl_lightmap_s
{
	// the texture object
	gltexture_t lm_Texture;

	// the CPU side mirror of the atlas (RGBA16)
	unsigned short *lm_Pixels;

	// size of allocations
	int allocated[LIGHTMAP_SIZE];

	// dirty region
	int DirtyLeft, DirtyTop, DirtyRight, DirtyBottom;

	// 1 or 2 (byte or short) - always 2 in the GL port (we always use RGBA16)
	int lmbytes;

	// lightmap number
	int lmnum;

	// next lightmap in the chain
	struct gl_lightmap_s *next;
} gl_lightmap_t;

gl_lightmap_t *gl_Lightmaps = NULL;

// unbounded
unsigned int **gl_blocklights;

static void GL_DirtyLightmap (gl_lightmap_t *lm)
{
	// only the region that actually changed is sent to the card; the CPU mirror is a
	// tightly packed RGBA16 atlas, so the dirty rect is uploaded in one call with
	// GL_UNPACK_ROW_LENGTH doing the striding (no temporary copy)
	int x, y, w, h, ofs;

	if (!GL_LightmapUploadRect (LIGHTMAP_SIZE, lm->DirtyLeft, lm->DirtyTop, lm->DirtyRight, lm->DirtyBottom, &x, &y, &w, &h, &ofs))
		return;

	// bind on unit 0 explicitly: glActiveTexture is sticky, and binding this atlas on
	// whatever unit the last draw happened to leave active would silently clobber the
	// luma (unit 2) binding while the unit cache still believed it was correct
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, lm->lm_Texture);

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei (GL_UNPACK_ROW_LENGTH, LIGHTMAP_SIZE);

	unsigned short *src = lm->lm_Pixels + ofs;

	glTexSubImage2D
	(
		GL_TEXTURE_2D, 0,
		x, y, w, h,
		GL_RGBA, GL_UNSIGNED_SHORT, src
	);

	glPixelStorei (GL_UNPACK_ROW_LENGTH, 0);

	GL_SetCurrentTexture (0, lm->lm_Texture);

	r_lightmap_uploads++;
	r_lightmap_texels += w * h;
}


// size of the blocklight scratch buffers, in ints per channel.  GL_BuildLightMap must
// never write past this, so GL_BuildLightmaps sizes it from the surfaces it is about to
// build.  It used to be sized from the MaxExtents global, which the previous
// GL_BuildLightmaps call resets, so building the same map twice without reloading it
// (the client re-signing on to a live server does exactly that) allocated one int per
// channel and every surface then wrote its ~1 kB lightmap block over whatever followed
// them in the heap.
static int gl_blocklights_ints = 1;

void GL_CreateBlockLights (int maxextents0, int maxextents1)
{
	// get max blocklight size
	int blsize = ((maxextents0 >> 4) + 1) * ((maxextents1 >> 4) + 1);

	if (blsize < 1) blsize = 1;

	gl_blocklights_ints = blsize;

	// rgb array
	gl_blocklights = (unsigned int **) Heap_TagAlloc (TAG_BRUSHMODELS, sizeof (int *) * 3);

	// each component
	gl_blocklights[0] = (unsigned int *) Heap_TagAlloc (TAG_BRUSHMODELS, sizeof (int) * blsize);
	gl_blocklights[1] = (unsigned int *) Heap_TagAlloc (TAG_BRUSHMODELS, sizeof (int) * blsize);
	gl_blocklights[2] = (unsigned int *) Heap_TagAlloc (TAG_BRUSHMODELS, sizeof (int) * blsize);
}


void GL_ReleaseLightmaps (void)
{
	for (gl_lightmap_t *lm = gl_Lightmaps; lm; lm = lm->next)
	{
		if (lm->lm_Texture)
		{
			glDeleteTextures (1, &lm->lm_Texture);
			lm->lm_Texture = GLTEX_NONE;
		}

		if (lm->lm_Pixels)
		{
			Heap_QFreeFull (lm->lm_Pixels);
			lm->lm_Pixels = NULL;
		}

		memset (lm->allocated, 0, sizeof (lm->allocated));
	}

	r_numlightmaps = 0;
}


static void GL_CreateLightmapTexture (gl_lightmap_t *lm)
{
	if (lm->lm_Texture) return;

	lm->lm_Pixels = (unsigned short *) Heap_QMalloc (LIGHTMAP_SIZE * LIGHTMAP_SIZE * 4 * sizeof (unsigned short));

	glGenTextures (1, &lm->lm_Texture);

	// same as GL_DirtyLightmap: this texture must land on unit 0 or the unit cache lies
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, lm->lm_Texture);
	GL_SetCurrentTexture (0, lm->lm_Texture);

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA16, LIGHTMAP_SIZE, LIGHTMAP_SIZE, 0, GL_RGBA, GL_UNSIGNED_SHORT, lm->lm_Pixels);

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	lm->lmbytes = 2;
}


static gl_lightmap_t *GL_LMAllocBlock (int w, int h, byte *x, byte *y)
{
	int		i, j;
	int		best, best2;
	gl_lightmap_t *lm;

	// a block that cannot fit in an atlas at all would send the allocator below into
	// adding atlases for ever (each one fails the same way), so refuse it up front and
	// let the surface render unlit instead of blowing the stack
	if (w < 1 || h < 1 || w > LIGHTMAP_SIZE || h > LIGHTMAP_SIZE)
	{
		Con_DPrintf ("GL_LMAllocBlock: a %ix%i lightmap block does not fit a %i x %i atlas\n", w, h, LIGHTMAP_SIZE, LIGHTMAP_SIZE);
		return NULL;
	}

	for (lm = gl_Lightmaps; lm; lm = lm->next)
	{
		best = LIGHTMAP_SIZE;

		for (i = 0; i < LIGHTMAP_SIZE - w; i++)
		{
			best2 = 0;

			for (j = 0; j < w; j++)
			{
				if (lm->allocated[i + j] >= best) break;
				if (lm->allocated[i + j] > best2) best2 = lm->allocated[i + j];
			}

			if (j == w)
			{
				// this is a valid spot
				*x = i;
				*y = best = best2;
			}
		}

		if (best + h > LIGHTMAP_SIZE)
			continue;

		for (i = 0; i < w; i++)
			lm->allocated[*x + i] = best + h;

		if (!lm->lm_Texture) GL_CreateLightmapTexture (lm);

		return lm;
	}

	// didn't find a lightmap so allocate a new one
	lm = (gl_lightmap_t *) Heap_QMalloc (sizeof (gl_lightmap_t));

	lm->next = gl_Lightmaps;
	gl_Lightmaps = lm;

	lm->lm_Texture = GLTEX_NONE;
	lm->lm_Pixels = NULL;
	lm->lmnum = r_numlightmaps++;

	memset (lm->allocated, 0, sizeof (lm->allocated));

	// call recursively to get the new one we've just allocated
	return GL_LMAllocBlock (w, h, x, y);
}



unsigned short GL_AddBlockLight16 (unsigned int bl)
{
	// we can't just store it in as they can sometimes exceed 65535
	// this still gives 2^6 * GLQuake granularity, but it needs a modulate 4x blend
	return (bl > 131071) ? 65535 : bl >> 1;
}


void GL_BuildLightMap (msurface_t *surf, int dataofs, int stride)
{
	int			i, j, size;
	byte		*lightmap;
	unsigned	scale;
	int			maps;
	unsigned	*bl;

	gl_lightmap_t *lm = surf->gl_Lightmap;

	if (!lm || !lm->lm_Pixels) return;


	size = surf->smax * surf->tmax;

	// never write past the scratch buffers: a surface that needs more texels than
	// GL_BuildLightmaps sized them for is corrupt data, and running off the end of
	// them corrupts the heap (the crash then shows up somewhere else entirely)
	if (size > gl_blocklights_ints)
	{
		static bool warned = false;

		if (!warned)
		{
			warned = true;
			Con_Printf ("GL_BuildLightMap: surface wants %i lightmap texels, scratch buffers hold %i - left unlit\n",
				size, gl_blocklights_ints);
		}

		return;
	}

	lightmap = surf->samples;

	// set to full bright if no light data
	if (r_fullbright.value || !cl.worldbrush->lightdata)
	{
		for (i = 0; i < size; i++)
		{
			gl_blocklights[0][i] = 255 * 256;
			gl_blocklights[1][i] = 255 * 256;
			gl_blocklights[2][i] = 255 * 256;
		}

		goto store;
	}

	// clear to no light
	for (i = 0; i < size; i++)
	{
		gl_blocklights[0][i] = 0;
		gl_blocklights[1][i] = 0;
		gl_blocklights[2][i] = 0;
	}

	// add all the lightmaps
	if (lightmap)
	{
		for (maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != 255; maps++)
		{
			scale = d_lightstylevalue[surf->styles[maps]];
			surf->cached_light[maps] = scale;

			for (i = 0; i < size; i++)
			{
				gl_blocklights[0][i] += *lightmap++ * scale;
				gl_blocklights[1][i] += *lightmap++ * scale;
				gl_blocklights[2][i] += *lightmap++ * scale;
			}
		}
	}

store:;
	// retrieve pointers to the blocklights
	unsigned int *blr = gl_blocklights[0];
	unsigned int *blg = gl_blocklights[1];
	unsigned int *blb = gl_blocklights[2];

	// both are 4 component
	stride -= (surf->smax << 2);

	unsigned short *dest = lm->lm_Pixels + dataofs;

	for (i = 0; i < surf->tmax; i++, dest += stride)
	{
		for (j = 0; j < surf->smax; j++)
		{
			dest[0] = GL_AddBlockLight16 (*blr++);
			dest[1] = GL_AddBlockLight16 (*blg++);
			dest[2] = GL_AddBlockLight16 (*blb++);
			dest[3] = 65535;

			dest += 4;
		}
	}
}


void GL_ModifySurfaceLightmap (msurface_t *surf);

void GL_CreateSurfaceLightmap (msurface_t *surf)
{
	if (surf->flags & SURF_DRAWSKY) return;
	if (surf->flags & SURF_DRAWTURB) return;

	// fill in lightmap extents
	surf->smax = (surf->extents[0] >> 4) + 1;
	surf->tmax = (surf->extents[1] >> 4) + 1;

	// create a lightmap for the surf (also fills in light_l and light_t)
	surf->gl_Lightmap = GL_LMAllocBlock (surf->smax, surf->tmax, &surf->light_l, &surf->light_t);

	// too big for any atlas - draw it unlit rather than writing outside the atlas
	if (!surf->gl_Lightmap)
	{
		surf->light_l = surf->light_t = 0;
		surf->light_r = (byte) surf->smax;
		surf->light_b = (byte) surf->tmax;
		return;
	}

	// fill in lightmap right and bottom
	surf->light_r = surf->light_l + surf->smax;
	surf->light_b = surf->light_t + surf->tmax;

	// data offset in components, not in bits or bytes!
	int dataofs = (surf->light_t * LIGHTMAP_SIZE + surf->light_l) * 4;

	// build the lightmap (and mark it for upload - the atlas starts out black, so
	// without this nothing would ever be sent to the card and every surface would be unlit)
	GL_ModifySurfaceLightmap (surf);
}


void GL_UploadLightmaps (void)
{
	// statistics for r_speeds (the frame that is about to be drawn)
	r_lightmap_uploads = 0;
	r_lightmap_texels = 0;

	// upload all lightmaps
	for (gl_lightmap_t *lm = gl_Lightmaps; lm; lm = lm->next)
	{
		// only dirty lightmaps need re-uploading
		if (lm->DirtyRight > lm->DirtyLeft && lm->DirtyBottom > lm->DirtyTop)
			GL_DirtyLightmap (lm);

		// dirty region is nothing at the start
		lm->DirtyLeft = LIGHTMAP_SIZE;
		lm->DirtyRight = 0;
		lm->DirtyTop = LIGHTMAP_SIZE;
		lm->DirtyBottom = 0;
	}
}


void GL_BindLightmap (int unit, gl_lightmap_t *lm)
{
	if (!lm) return;

	GL_BindTexture (unit, lm->lm_Texture);
}


void GL_UnlockLightmaps (void)
{
	GL_UploadLightmaps ();
}


void GL_ModifySurfaceLightmap (msurface_t *surf)
{
	gl_lightmap_t *lm = surf->gl_Lightmap;

	if (!lm || !lm->lm_Pixels) return;

	// get the region to make dirty for this update
	if (surf->light_l < lm->DirtyLeft) lm->DirtyLeft = surf->light_l;
	if (surf->light_t < lm->DirtyTop) lm->DirtyTop = surf->light_t;
	if (surf->light_r > lm->DirtyRight) lm->DirtyRight = surf->light_r;
	if (surf->light_b > lm->DirtyBottom) lm->DirtyBottom = surf->light_b;

	// data offset in components, not in bits or bytes!
	int dataofs = (surf->light_t * LIGHTMAP_SIZE + surf->light_l) * 4;

	// rebuild the lightmap
	GL_BuildLightMap (surf, dataofs, LIGHTMAP_SIZE * 4);
}


void GL_CheckLightmapModification (msurface_t *surf)
{
	// no lightmaps
	if (surf->flags & SURF_DRAWSKY) return;
	if (surf->flags & SURF_DRAWTURB) return;

	// no lightmap modifications
	if (!r_dynamic.value) return;

	// check for lightmap modification - cached lightstyle change
	//
	// An animated style with r_lerplightstyle changes d_lightstylevalue[] on every
	// frame, so an exact comparison rebuilds and re-uploads these surfaces 60+ times a
	// second for a change nobody can see.  Only rebuild once the value has moved by
	// r_lightmapstep (in 8.8 fixed point, so 8 is about 3% of full brightness).
	int step = (int) r_lightmapstep.value;

	for (int maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != 255; maps++)
	{
		if (GL_LightstyleChanged (step, d_lightstylevalue[surf->styles[maps]], surf->cached_light[maps]))
		{
			GL_ModifySurfaceLightmap (surf);
			return;
		}
	}

}


void GL_MakeLightmapTexCoords (msurface_t *surf, float *v, float *st)
{
	st[0] = DotProduct (v, surf->texinfo->vecs[0]) + surf->texinfo->vecs[0][3];
	st[0] -= surf->texturemins[0];
	st[0] += (int) surf->light_l * 16;
	st[0] += 8;
	st[0] /= (float) (LIGHTMAP_SIZE * 16);

	st[1] = DotProduct (v, surf->texinfo->vecs[1]) + surf->texinfo->vecs[1][3];
	st[1] -= surf->texturemins[1];
	st[1] += (int) surf->light_t * 16;
	st[1] += 8;
	st[1] /= (float) (LIGHTMAP_SIZE * 16);
}


/*
==================
R_AnimateLight
==================
*/
void R_AnimateLight (void)
{
	// made this cvar-controllable!
	if (r_lerplightstyle.value)
	{
		// interpolated light animations
		int			j, k;
		float		l;
		int			flight;
		int			clight;
		float		lerpfrac;
		float		backlerp;

		// light animations
		// 'm' is normal light, 'a' is no light, 'z' is double bright
		flight = (int) floor (cl.time * 10);
		clight = (int) ceil (cl.time * 10);
		lerpfrac = (cl.time * 10) - flight;
		backlerp = 1.0f - lerpfrac;

		for (j = 0; j < MAX_LIGHTSTYLES; j++)
		{
			if (!cl_lightstyle[j].length)
			{
				// was 256, changed to 264 for consistency
				d_lightstylevalue[j] = 264;
				continue;
			}
			else if (cl_lightstyle[j].length == 1)
			{
				// single length style so don't bother interpolating
				d_lightstylevalue[j] = 22 * (cl_lightstyle[j].map[0] - 'a');
				continue;
			}

			// interpolate animating light
			// frame just gone
			k = flight % cl_lightstyle[j].length;
			k = cl_lightstyle[j].map[k] - 'a';
			l = (float) (k * 22) * backlerp;

			// upcoming frame
			k = clight % cl_lightstyle[j].length;
			k = cl_lightstyle[j].map[k] - 'a';
			l += (float) (k * 22) * lerpfrac;

			d_lightstylevalue[j] = (int) l;
		}
	}
	else
	{
		// old light animation
		int			i, j, k;

		i = (int) (cl.time * 10);

		for (j = 0; j < MAX_LIGHTSTYLES; j++)
		{
			if (!cl_lightstyle[j].length)
			{
				d_lightstylevalue[j] = 264;
				continue;
			}

			k = i % cl_lightstyle[j].length;
			k = cl_lightstyle[j].map[k] - 'a';
			k = k * 22;
			d_lightstylevalue[j] = k;
		}
	}
}


void R_ColourDLight (dlight_t *dl, unsigned short r, unsigned short g, unsigned short b)
{
	// leave dlight with white value it had at allocation
	if (r_monolight.value) return;

	dl->rgb[0] = r;
	dl->rgb[1] = g;
	dl->rgb[2] = b;
}


/*
=============================================================================

DYNAMIC LIGHTS

=============================================================================
*/

/*
=============
GL_UpdateDynamicLightBlock

Dynamic lights are no longer added to the lightmaps on the CPU, so a moving light costs no
lightmap rebuilds or uploads. Once a frame the live cl_dlights are copied into the DLights
uniform block and the brush, instanced brush and alias fragment shaders light each pixel.
=============
*/
GLuint gl_UBO_DLights = 0;
void GL_UpdateDynamicLightBlock (void)
{
	static dlightblock_t block;
	int n = 0;

	for (int i = 0; i < MAX_DLIGHTS; i++)
	{
		dlight_t *l = &cl_dlights[i];

		if (l->die < cl.time || !l->radius)
			continue;

		block.posrad[n][0] = l->origin[0];
		block.posrad[n][1] = l->origin[1];
		block.posrad[n][2] = l->origin[2];
		block.posrad[n][3] = l->radius;

		block.colmin[n][0] = l->rgb[0];
		block.colmin[n][1] = l->rgb[1];
		block.colmin[n][2] = l->rgb[2];
		block.colmin[n][3] = l->minlight;

		n++;
	}

	// same gates as before: world surfaces need lightmaps, r_dynamic and r_fullbright off;
	// models only ever needed the world lightdata (R_LightPoint returns early without it)
	bool haveLighting = cl.worldbrush && cl.worldbrush->lightdata;

	block.count[0] = (haveLighting && r_dynamic.value && !r_fullbright.value) ? n : 0;
	block.count[1] = haveLighting ? n : 0;
	block.count[2] = 0;
	block.count[3] = 0;

	glBindBuffer (GL_UNIFORM_BUFFER, gl_UBO_DLights);
	glBufferSubData (GL_UNIFORM_BUFFER, 0, sizeof (block), &block);
	glBindBufferBase (GL_UNIFORM_BUFFER, 0, gl_UBO_DLights);
	glBindBuffer (GL_UNIFORM_BUFFER, 0);
}



/*
=============================================================================

LIGHT SAMPLING

=============================================================================
*/

mplane_t	*lightplane;
vec3_t		lightspot;

bool R_RecursiveLightPoint (vec3_t color, mnode_t *node, vec3_t start, vec3_t end)
{
	float		front, back, frac;
	vec3_t		mid;

loc0:
	// didn't hit anything
	if (node->contents < 0) return false;

	// calculate mid point
	if (node->plane->type < 3)
	{
		front = start[node->plane->type] - node->plane->dist;
		back = end[node->plane->type] - node->plane->dist;
	}
	else
	{
		front = DotProduct (start, node->plane->normal) - node->plane->dist;
		back = DotProduct (end, node->plane->normal) - node->plane->dist;
	}

	// LordHavoc: optimized recursion
	if ((back < 0) == (front < 0))
	{
		node = node->children[front < 0];
		goto loc0;
	}

	frac = front / (front - back);
	mid[0] = start[0] + (end[0] - start[0]) * frac;
	mid[1] = start[1] + (end[1] - start[1]) * frac;
	mid[2] = start[2] + (end[2] - start[2]) * frac;

	// go down front side
	if (R_RecursiveLightPoint (color, node->children[front < 0], start, mid))
	{
		// hit something
		return true;
	}
	else
	{
		int i, ds, dt;
		msurface_t *surf;

		// check for impact on this node
		VectorCopy (mid, lightspot);
		lightplane = node->plane;

		surf = cl.worldbrush->surfaces + node->firstsurface;

		for (i = 0; i < node->numsurfaces; i++, surf++)
		{
			// no lightmaps
			if (surf->flags & SURF_DRAWTILED) continue;

			ds = (int) ((float) DotProduct (mid, surf->texinfo->vecs[0]) + surf->texinfo->vecs[0][3]);
			dt = (int) ((float) DotProduct (mid, surf->texinfo->vecs[1]) + surf->texinfo->vecs[1][3]);

			// out of range
			if (ds < surf->texturemins[0] || dt < surf->texturemins[1]) continue;

			ds -= surf->texturemins[0];
			dt -= surf->texturemins[1];

			// out of range
			if (ds > surf->extents[0] || dt > surf->extents[1]) continue;

			if (surf->samples)
			{
				// LordHavoc: enhanced to interpolate lighting
				byte *lightmap;
				int maps, line3, dsfrac = ds & 15, dtfrac = dt & 15;
				int r00 = 0, g00 = 0, b00 = 0;
				int r01 = 0, g01 = 0, b01 = 0;
				int r10 = 0, g10 = 0, b10 = 0;
				int r11 = 0, g11 = 0, b11 = 0;
				float scale;

				line3 = ((surf->extents[0] >> 4) + 1) * 3;

				// LordHavoc: *3 for color
				lightmap = surf->samples + ((dt >> 4) * ((surf->extents[0] >> 4) + 1) + (ds >> 4)) * 3;

				for (maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != 255; maps++)
				{
					scale = (float) d_lightstylevalue[surf->styles[maps]] * 1.0 / 256.0;

					r00 += (float) lightmap[0] * scale;
					g00 += (float) lightmap[1] * scale;
					b00 += (float) lightmap[2] * scale;

					r01 += (float) lightmap[3] * scale;
					g01 += (float) lightmap[4] * scale;
					b01 += (float) lightmap[5] * scale;

					r10 += (float) lightmap[line3 + 0] * scale;
					g10 += (float) lightmap[line3 + 1] * scale;
					b10 += (float) lightmap[line3 + 2] * scale;

					r11 += (float) lightmap[line3 + 3] * scale;
					g11 += (float) lightmap[line3 + 4] * scale;
					b11 += (float) lightmap[line3 + 5] * scale;

					// LordHavoc: *3 for colored lighting
					lightmap += ((surf->extents[0] >> 4) + 1) * ((surf->extents[1] >> 4) + 1) * 3;
				}

				color[0] += (float) ((int) ((((((((r11 - r10) * dsfrac) >> 4) + r10) -
					((((r01 - r00) * dsfrac) >> 4) + r00)) * dtfrac) >> 4) + ((((r01 - r00) * dsfrac) >> 4) + r00)));

				color[1] += (float) ((int) ((((((((g11 - g10) * dsfrac) >> 4) + g10) -
					((((g01 - g00) * dsfrac) >> 4) + g00)) * dtfrac) >> 4) + ((((g01 - g00) * dsfrac) >> 4) + g00)));

				color[2] += (float) ((int) ((((((((b11 - b10) * dsfrac) >> 4) + b10) -
					((((b01 - b00) * dsfrac) >> 4) + b00)) * dtfrac) >> 4) + ((((b01 - b00) * dsfrac) >> 4) + b00)));
			}

			// success
			return true;
		}

		// go down back side
		return R_RecursiveLightPoint (color, node->children[front >= 0], mid, end);
	}
}


void R_LightPoint (entity_t *e, float *c)
{
	vec3_t		start;
	vec3_t		end;
	int			lnum;
	float		add;
	vec3_t		dist;

	if (!cl.worldbrush->lightdata)
	{
		// no light data
		if (e->model->type == mod_brush)
			c[0] = c[1] = c[2] = 1.0f;
		else c[0] = c[1] = c[2] = 255.0f;

		return;
	}

	// set start point
	if (e->model->type == mod_brush)
	{
		// pick top-center point as these can have their origins at one bottom corner
		start[0] = ((e->origin[0] + e->model->mins[0]) + (e->origin[0] + e->model->maxs[0])) / 2;
		start[1] = ((e->origin[1] + e->model->mins[1]) + (e->origin[1] + e->model->maxs[1])) / 2;
		start[2] = e->origin[2] + e->model->maxs[2];
	}
	else
	{
		// same as entity origin
		start[0] = e->origin[0];
		start[1] = e->origin[1];
		start[2] = e->origin[2];
	}

	// set end point
	end[0] = e->origin[0];
	end[1] = e->origin[1];
	end[2] = e->origin[2] - 8192;

	// initially nothing
	c[0] = c[1] = c[2] = 0;

	// get lighting
	R_RecursiveLightPoint (c, cl.worldbrush->nodes, start, end);

	// minimum light value on gun (24)
	if (e == &cl.viewent)
	{
		add = 72.0f - (c[0] + c[1] + c[2]);

		if (add > 0.0f)
		{
			c[0] += add / 3.0f;
			c[1] += add / 3.0f;
			c[2] += add / 3.0f;
		}
	}

	// minimum light value on players (8)
	if (e->entnum >= 1 && e->entnum <= cl.maxclients)
	{
		add = 24.0f - (c[0] + c[1] + c[2]);

		if (add > 0.0f)
		{
			c[0] += add / 3.0f;
			c[1] += add / 3.0f;
			c[2] += add / 3.0f;
		}
	}

	// always highlight pickups (24)
	if (e->model->flags & EF_ROTATE)
	{
		add = 72.0f - (c[0] + c[1] + c[2]);

		if (add > 0.0f)
		{
			c[0] += add / 3.0f;
			c[1] += add / 3.0f;
			c[2] += add / 3.0f;
		}
	}

	// if a brush model we divide by 255
	if (e->model->type == mod_brush)
	{
		c[0] /= 255;
		c[1] /= 255;
		c[2] /= 255;
	}
}


// ---------------------------------------------------------------------------
// self test (item 2)
//
// Exercises the real atlas allocator, dirty-rect tracking and upload path against the
// driver, then reads the GPU copy back and compares it with the CPU mirror.  Run from
// the -2dtest harness (gl_2dtest.cpp).  This lives here because the lightmap atlas is
// file-static.
// ---------------------------------------------------------------------------

static int lm_failures = 0;

static void lm_check (bool cond, const char *what)
{
	if (!cond)
	{
		Con_Printf ("lightmaptest: FAIL %s\n", what);
		lm_failures++;
	}
}

// read the whole lightmap atlas of a surface back from the GPU and compare it with the
// CPU mirror
static void lm_verify_atlas (msurface_t *surf, const char *what)
{
	gl_lightmap_t *lm = surf->gl_Lightmap;

	unsigned short *back = (unsigned short *) Heap_QMalloc (LIGHTMAP_SIZE * LIGHTMAP_SIZE * 4 * sizeof (unsigned short));

	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, lm->lm_Texture);
	glPixelStorei (GL_PACK_ALIGNMENT, 1);
	glGetTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_SHORT, back);
	GL_SetCurrentTexture (0, lm->lm_Texture);

	int bad = 0;

	for (int i = 0; i < LIGHTMAP_SIZE * LIGHTMAP_SIZE * 4; i++)
		if (back[i] != lm->lm_Pixels[i]) bad++;

	if (bad)
	{
		lm_check (false, what);

		// report where the first mismatch is, which is usually enough to see whether it
		// is a rect or a pointer problem
		for (int i = 0; i < LIGHTMAP_SIZE * LIGHTMAP_SIZE * 4; i++)
		{
			if (back[i] != lm->lm_Pixels[i])
			{
				Con_Printf ("             first mismatch at component %i (texel %i,%i): gpu %i cpu %i\n",
					i, (i / 4) % LIGHTMAP_SIZE, (i / 4) / LIGHTMAP_SIZE, back[i], lm->lm_Pixels[i]);
				break;
			}
		}
	}

	Heap_QFreeFull (back);
}

// overwrite the texels of a surface's lightmap region in the CPU mirror and mark only
// that region dirty, exactly as GL_ModifySurfaceLightmap would
static void lm_touch_surface (msurface_t *surf, int colour)
{
	gl_lightmap_t *lm = surf->gl_Lightmap;

	for (int t = 0; t < surf->tmax; t++)
	{
		for (int s = 0; s < surf->smax; s++)
		{
			unsigned short *dest = lm->lm_Pixels + (((surf->light_t + t) * LIGHTMAP_SIZE) + surf->light_l + s) * 4;

			dest[0] = (unsigned short) colour;
			dest[1] = (unsigned short) (colour + 11);
			dest[2] = (unsigned short) (colour + 22);
			dest[3] = 65535;
		}
	}

	if (surf->light_l < lm->DirtyLeft) lm->DirtyLeft = surf->light_l;
	if (surf->light_t < lm->DirtyTop) lm->DirtyTop = surf->light_t;
	if (surf->light_r > lm->DirtyRight) lm->DirtyRight = surf->light_r;
	if (surf->light_b > lm->DirtyBottom) lm->DirtyBottom = surf->light_b;
}


void GL_LightmapSelfTest (void)
{
	static msurface_t surf[3];

	lm_failures = 0;

	// a fake world so GL_BuildLightMap has something to read (all-255 lightdata means
	// every texel comes out at full brightness, which is what we compare against)
	static brushhdr_t fakebrush;
	static byte lightdata[256 * 3];

	memset (&fakebrush, 0, sizeof (fakebrush));
	memset (lightdata, 255, sizeof (lightdata));

	fakebrush.lightdata = lightdata;

	brushhdr_t *savedbrush = cl.worldbrush;
	float savedfullbright = r_fullbright.value;

	cl.worldbrush = &fakebrush;
	r_fullbright.value = 0;

	// the lightmap builder writes into per-surface scratch that is normally created by
	// GL_BuildLightmaps when a map loads; hand it a private buffer for the duration of
	// the test instead of disturbing the engine's
	enum { TEST_BLOCKLIGHTS = 32 * 32 };

	unsigned int **savedblocklights = gl_blocklights;
	unsigned int *blocklights = (unsigned int *) Heap_QMalloc (sizeof (unsigned int) * 3 * TEST_BLOCKLIGHTS);
	unsigned int *blocklightsrows[3] = { blocklights, blocklights + TEST_BLOCKLIGHTS, blocklights + 2 * TEST_BLOCKLIGHTS };

	gl_blocklights = blocklightsrows;

	// three surfaces of different sizes, like a wall, a small trim and a floor
	for (int i = 0; i < 3; i++)
	{
		msurface_t *s = &surf[i];

		memset (s, 0, sizeof (*s));

		s->extents[0] = 16 * (7 + i * 5);			// 8, 13, 18 texels wide
		s->extents[1] = 16 * (5 + i * 3);
		s->smax = (s->extents[0] >> 4) + 1;
		s->tmax = (s->extents[1] >> 4) + 1;

		s->samples = (byte *) Heap_QMalloc (s->smax * s->tmax * 3 * MAXLIGHTMAPS);
		memset (s->samples, 255, s->smax * s->tmax * 3 * MAXLIGHTMAPS);

		s->styles[0] = 0;
		s->styles[1] = 255;


		d_lightstylevalue[0] = 264;

		// allocate the atlas slot and build the lightmap: this is the load-time path
		s->gl_Lightmap = GL_LMAllocBlock (s->smax, s->tmax, &s->light_l, &s->light_t);

		lm_check (s->gl_Lightmap != NULL, "lightmap allocation");
		if (!s->gl_Lightmap) return;

		s->light_r = s->light_l + s->smax;
		s->light_b = s->light_t + s->tmax;

		GL_ModifySurfaceLightmap (s);
	}

	// the load-time build must reach the card
	GL_UploadLightmaps ();

	for (int i = 0; i < 3; i++)
		lm_verify_atlas (&surf[i], "load-time lightmap upload");

	// now update one surface in place: only its rect may change on the card
	for (int pass = 0; pass < 4; pass++)
	{
		msurface_t *s = &surf[pass % 3];

		lm_touch_surface (s, 100 + pass * 1000);

		GL_UploadLightmaps ();

		for (int i = 0; i < 3; i++)
			lm_verify_atlas (&surf[i], "incremental lightmap upload");

		lm_check (r_lightmap_uploads > 0, "incremental upload reported");
	}

	// a style change below the threshold must not dirty the atlas, one above it must.
	// GL_CheckLightmapModification does nothing with r_dynamic off, and the vid probe turns it off
	// on software GL, so pin it on for this check and put it back afterwards.
	float saved_dynamic = r_dynamic.value;
	r_dynamic.value = 1;

	{
		msurface_t *s = &surf[0];

		int step = (int) r_lightmapstep.value;
		int saved = d_lightstylevalue[s->styles[0]];

		s->cached_light[0] = 264;

		d_lightstylevalue[s->styles[0]] = 264 + step - 1;
		r_lightmap_uploads = 0;
		GL_UploadLightmaps ();

		int before = r_lightmap_uploads;

		GL_CheckLightmapModification (s);
		GL_UploadLightmaps ();

		lm_check (r_lightmap_uploads == before, "sub-threshold style change does not rebuild");

		d_lightstylevalue[s->styles[0]] = 264 + step + 1;
		GL_CheckLightmapModification (s);
		GL_UploadLightmaps ();

		lm_check (r_lightmap_uploads > before, "above-threshold style change rebuilds");

	r_dynamic.value = saved_dynamic;

		d_lightstylevalue[s->styles[0]] = saved;
	}

	// clean up
	for (int i = 0; i < 3; i++)
	{
		if (surf[i].samples) Heap_QFreeFull (surf[i].samples);
	}

	GL_ReleaseLightmaps ();

	gl_blocklights = savedblocklights;
	Heap_QFreeFull (blocklights);

	cl.worldbrush = savedbrush;
	r_fullbright.value = savedfullbright;

	if (lm_failures)
		Con_Printf ("lightmaptest: %i FAILURES\n", lm_failures);
	else Con_Printf ("lightmaptest: all tests passed\n");
}
