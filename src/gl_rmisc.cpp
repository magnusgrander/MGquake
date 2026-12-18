// gl_rmisc.cpp -- renderer init, player skins, per-map setup
//
// Port of d3d_rmisc.cpp.  The bitmap resources that used to be compiled into the exe
// (particle dot, crosshair, palette) are generated procedurally here.

#include "quakedef.h"
#include "gl_quake.h"

void R_InitParticles (void);
void R_ClearParticles (void);
void GL_BuildLightmaps (void);
void R_LoadSkyBox (char *basename, bool feedback);

gltexture_t r_notexture = GLTEX_NONE;
extern gltexture_t crosshairtexture;
extern gltexture_t playertextures[];
extern gltexture_t particletexture;
extern gltexture_t R_PaletteTexture;
gltexture_t r_blacktexture = GLTEX_NONE;


/*
==================
R_InitTextures
==================
*/
void R_InitTextures (void)
{
	int		x, y, m;
	byte	*dest;

	// create a simple checkerboard texture for the default
	r_notexture_mip = (texture_t *) Heap_TagAlloc (TAG_STARTUP, sizeof (texture_t) + 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2);

	r_notexture_mip->width = r_notexture_mip->height = 16;
	r_notexture_mip->offsets[0] = sizeof (texture_t);
	r_notexture_mip->offsets[1] = r_notexture_mip->offsets[0] + 16 * 16;
	r_notexture_mip->offsets[2] = r_notexture_mip->offsets[1] + 8 * 8;
	r_notexture_mip->offsets[3] = r_notexture_mip->offsets[2] + 4 * 4;

	for (m = 0; m < 4; m++)
	{
		dest = (byte *) r_notexture_mip + r_notexture_mip->offsets[m];

		for (y = 0; y < (16 >> m); y++)
			for (x = 0; x < (16 >> m); x++)
			{
				if ((y < (8 >> m)) ^ (x < (8 >> m)))
					*dest++ = 0;
				else *dest++ = 0xff;
			}
	}
}


/*
==================
R_InitParticleTexture

the old build loaded this from an exe bitmap resource; we just make a soft dot
==================
*/
static void R_InitParticleTexture (void)
{
	#define PARTICLE_TEX_SIZE	16
	static byte pixels[PARTICLE_TEX_SIZE * PARTICLE_TEX_SIZE * 4];

	for (int y = 0; y < PARTICLE_TEX_SIZE; y++)
	{
		for (int x = 0; x < PARTICLE_TEX_SIZE; x++)
		{
			float dx = (x + 0.5f) - PARTICLE_TEX_SIZE / 2.0f;
			float dy = (y + 0.5f) - PARTICLE_TEX_SIZE / 2.0f;
			float dist = sqrt (dx * dx + dy * dy) / (PARTICLE_TEX_SIZE / 2.0f);

			byte *p = &pixels[(y * PARTICLE_TEX_SIZE + x) * 4];
			byte value = 255;

			if (dist > 1.0f) value = 0;
			else if (dist > 0.6f) value = (byte) (255.0f * (1.0f - (dist - 0.6f) / 0.4f));

			p[0] = p[1] = p[2] = p[3] = value;
		}
	}

	particletexture = GL_LoadTexture ("particledot", PARTICLE_TEX_SIZE, PARTICLE_TEX_SIZE, pixels, false, false);
}


/*
==================
R_InitCrosshairTexture

8 crosshair styles layed out 4 across and 2 down (the draw code indexes it that way)
==================
*/
static void R_InitCrosshairTexture (void)
{
	#define CROSSHAIR_CELL		32
	#define CROSSHAIR_COLS		4
	#define CROSSHAIR_ROWS		2
	#define CROSSHAIR_W			(CROSSHAIR_CELL * CROSSHAIR_COLS)
	#define CROSSHAIR_H			(CROSSHAIR_CELL * CROSSHAIR_ROWS)

	static byte pixels[CROSSHAIR_W * CROSSHAIR_H * 4];

	memset (pixels, 0, sizeof (pixels));

	for (int style = 0; style < 8; style++)
	{
		int cellx = (style % CROSSHAIR_COLS) * CROSSHAIR_CELL;
		int celly = (style / CROSSHAIR_COLS) * CROSSHAIR_CELL;

		// the second row is the same styles, but thicker
		int thickness = (style >= 4) ? 5 : 1;
		int half = thickness / 2;

		for (int y = 0; y < CROSSHAIR_CELL; y++)
		{
			for (int x = 0; x < CROSSHAIR_CELL; x++)
			{
				bool set = false;

				int cx = x - CROSSHAIR_CELL / 2;
				int cy = y - CROSSHAIR_CELL / 2;

				switch (style & 3)
				{
				case 0:	// plus
					set = (abs (cx) <= half && cy >= -8 && cy <= 8) || (abs (cy) <= half && cx >= -8 && cx <= 8);
					break;

				case 1:	// dot
					set = (abs (cx) <= 1 + half && abs (cy) <= 1 + half);
					break;

				case 2:	// cross
					set = (abs (abs (cx) - abs (cy)) <= half && abs (cx) <= 8 && abs (cy) <= 8);
					break;
				default: // open square
					set = ((abs (cx) >= 6 - half && abs (cx) <= 7 + half && abs (cy) <= 7) ||
						   (abs (cy) >= 6 - half && abs (cy) <= 7 + half && abs (cx) <= 7));
					break;
				}

				if (!set) continue;

				byte *p = &pixels[((celly + y) * CROSSHAIR_W + cellx + x) * 4];
				p[0] = p[1] = p[2] = p[3] = 255;
			}
		}
	}

	crosshairtexture = GL_LoadTexture ("crosshair", CROSSHAIR_W, CROSSHAIR_H, pixels, false, false);
}


void R_InitResourceTextures (void)
{
	// load the textures that used to live in exe resources
	R_InitParticleTexture ();
	R_InitCrosshairTexture ();

	// create a texture for the palette
	// this is to save on state changes when a flat colour is needed; rather than
	// switching off texturing and other messing, we just draw this one.
	byte *paldata = (byte *) Heap_QMalloc (128 * 128);

	for (int i = 0; i < 256; i++)
	{
		int row = (i >> 4) * 8;
		int col = (i & 15) * 8;

		for (int x = col; x < col + 8; x++)
		{
			for (int y = row; y < row + 8; y++)
			{
				int p = y * 128 + x;

				paldata[p] = i;
			}
		}
	}

	GL_LoadTexture (&R_PaletteTexture, 128, 128, paldata, d_8to24table, false, false);

	// clear to black
	memset (paldata, 0, 128 * 128);

	// load the black texture - we must mipmap this and also load it as 32 bit
	// (in case palette index 0 isn't black). also load it really really small...
	GL_LoadTexture (&r_blacktexture, 4, 4, paldata, NULL, true, false);

	Heap_QFreeFull (paldata);

	// load the notexture properly
	GL_LoadTexture (&r_notexture, r_notexture_mip->width, r_notexture_mip->height, (byte *) (r_notexture_mip + 1), d_8to24table, true, false);
}


/*
===============
R_Init
===============
*/
cvar_t r_lerporient ("r_lerporient", "1", CVAR_ARCHIVE);
cvar_t r_lerpframe ("r_lerpframe", "1", CVAR_ARCHIVE);

extern cvar_t r_lerplightstyle;
extern cvar_t r_lightupdatefrequency;
void GL_InitTextures (void);

cmd_t R_TimeRefresh_f_Cmd ("timerefresh", R_TimeRefresh_f);
cmd_t R_ReadPointFile_f_Cmd ("pointfile", R_ReadPointFile_f);

void R_Init (void)
{
	extern cvar_t gl_finish;

	GL_InitTextures ();

	R_InitParticles ();
	R_InitResourceTextures ();

	for (int i = 0; i < 16; i++)
		GL_ReleaseTexture (&playertextures[i]);
}


/*
===============
R_TranslatePlayerSkin

Translates a skin texture by the per-player color lookup
===============
*/
void R_TranslatePlayerSkin (int playernum)
{
	int		top, bottom;
	byte	translate[256];
	int		i, j, s;
	model_t	*model;
	aliashdr_t *paliashdr;
	byte	*original;

	top = cl.scores[playernum].colors & 0xf0;
	bottom = (cl.scores[playernum].colors & 15) << 4;

	for (i = 0; i < 256; i++)
		translate[i] = i;

	for (i = 0; i < 16; i++)
	{
		if (top < 128)	// the artists made some backwards ranges. sigh.
			translate[TOP_RANGE + i] = top + i;
		else translate[TOP_RANGE + i] = top + 15 - i;

		if (bottom < 128)
			translate[BOTTOM_RANGE + i] = bottom + i;
		else translate[BOTTOM_RANGE + i] = bottom + 15 - i;
	}

	//
	// locate the original skin pixels
	//
	currententity = cl_entities[1 + playernum];
	model = currententity->model;

	if (!model)
		return;		// player doesn't have a model yet
	if (model->type != mod_alias)
		return;		// only translate skins on alias models

	paliashdr = model->ah;

	s = paliashdr->skinwidth * paliashdr->skinheight;

	// the 8 bit skin data is a separate allocation; the header used to hold the
	// distance between the two, which is meaningless and points anywhere at all
	if (currententity->skinnum < 0 || currententity->skinnum >= paliashdr->numskins)
	{
		Con_Printf ("(%d): Invalid player skin #%d\n", playernum, currententity->skinnum);
		original = paliashdr->texels[0];
	}
	else original = paliashdr->texels[currententity->skinnum];

	if (!original)
		return;

	if (s & 3) Sys_Error ("R_TranslateSkin: s&3");

	// recreate the texture
	GL_ReleaseTexture (&playertextures[playernum]);

	byte *translated = (byte *) Heap_QMalloc (paliashdr->skinwidth * paliashdr->skinheight);

	for (i = 0; i < s; i += 4)
	{
		translated[i] = translate[original[i]];
		translated[i + 1] = translate[original[i + 1]];
		translated[i + 2] = translate[original[i + 2]];
		translated[i + 3] = translate[original[i + 3]];
	}

	// do mipmap these because it only happens when colour changes
	GL_LoadTexture (&playertextures[playernum], paliashdr->skinwidth, paliashdr->skinheight, translated, (unsigned int *) d_8to24table, true, false);

	Heap_QFreeFull (translated);
}


/*
===============
R_NewMap
===============
*/
void S_InitAmbients (void);

void R_ParseWorldSpawn (void)
{
	// get a pointer to the entities lump
	char *data = cl.worldbrush->entities;
	char key[40];

	// can never happen, otherwise we wouldn't have gotten this far
	if (!data) return;

	// parse the opening brace
	data = COM_Parse (data);

	// likewise can never happen
	if (!data) return;
	if (com_token[0] != '{') return;

	while (1)
	{
		// parse the key
		data = COM_Parse (data);

		// there is no key (end of worldspawn)
		if (!data) break;
		if (com_token[0] == '}') break;

		// allow keys with a leading _
		if (com_token[0] == '_')
			strncpy (key, &com_token[1], 39);
		else strncpy (key, com_token, 39);

		// remove trailing spaces
		while (key[strlen (key) - 1] == ' ') key[strlen (key) - 1] = 0;

		// parse the value
		data = COM_Parse (data);

		if (!data) return;

		// check the key for a sky
		if (!stricmp (key, "sky") || !stricmp (key, "skyname") || !stricmp (key, "q1sky") || !stricmp (key, "skybox"))
		{
			// attempt to load it (silently fail)
			R_LoadSkyBox (com_token, false);
		}
	}
}


void R_CheckTransWater (void);

void R_NewMap (void)
{
	int		i;

	// normal light value (consistency with 'm' * 22)
	for (i = 0; i < 256; i++)
		d_lightstylevalue[i] = 264;

	memset (&r_worldentity, 0, sizeof (r_worldentity));
	r_worldentity.model = cl.worldmodel;

	// clear out efrags in case the level hasn't been reloaded
	for (i = 0; i < cl.worldbrush->numleafs; i++)
		cl.worldbrush->leafs[i].efrags = NULL;

	r_viewleaf = NULL;
	R_ClearParticles ();

	GL_BuildLightmaps ();

	// flush unused textures from the cache
	GL_FlushTextures ();

	// parse worldspawn from the entities lump to determine any map-specific fields
	R_ParseWorldSpawn ();

	// check for translucent water in the map
	R_CheckTransWater ();

	// as sounds are now cleared between maps these sounds also need to be
	// reloaded otherwise the known_sfx will go out of sequence for them
	CL_InitTEnts ();
	S_InitAmbients ();
}


/*
====================
R_TimeRefresh_f

For program optimization
====================
*/
void R_TimeRefresh_f (void)
{
}


void D_FlushCaches (void)
{
}
