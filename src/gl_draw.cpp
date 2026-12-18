// gl_draw.cpp -- 2D drawing (chars, pics, fills, blends)
//
// Port of d3d_draw.cpp.  The three Flat2D.fx passes are folded into one program
// with a mode uniform; the 2D "texture * BaseColor" pass means the D3D crosshair
// texture translation hack is no longer needed.

#include "quakedef.h"
#include "gl_quake.h"
#include "stb_image.h"

cvar_t		gl_nobind ("gl_nobind", "0");
cvar_t		gl_conscale ("gl_conscale", "0", CVAR_ARCHIVE);

byte		*draw_chars;				// 8*8 graphic characters
qpic_t		*draw_disc;
qpic_t		*draw_backtile;

gltexture_t	char_texture = GLTEX_NONE;
gltexture_t	R_PaletteTexture = GLTEX_NONE;
gltexture_t	crosshairtexture = GLTEX_NONE;

// faster lookup for char and palette coords
typedef struct quadcood_s
{
	float s;
	float t;
	float smax;
	float tmax;
} quadcoord_t;

quadcoord_t quadcoords[256];

typedef struct
{
	gltexture_t tex;
	float	sl, tl, sh, th;
} glpic_t;


qpic_t *conback;

int		texels;


//=============================================================================
/* Support Routines */

typedef struct cachepic_s
{
	char		name[MAX_QPATH];
	qpic_t		pic;
	byte		padding[32];	// for appended glpic
} cachepic_t;

#define	MAX_CACHED_PICS		256
cachepic_t	menu_cachepics[MAX_CACHED_PICS];
int			menu_numcachepics;

byte		menuplyr_pixels[4096];

int			pic_texels;
int			pic_count;

// failsafe pic for when a load from the wad fails
// (prevent crashes here during mod dev cycles)
byte *failsafedata = NULL;
qpic_t *draw_failsafe = NULL;

extern int glwidth, glheight;


/*
================================================================================
PICTURES

A picture such as gfx/conback.lmp can be supplied as any of these files, tried in
this order inside one search location:

	png, jpg, jpeg, bmp, tga	full colour, decoded by stb_image
	txt				plain text grid, see Pic_LoadText
	lmp				the original Quake picture format

Search path priority still comes first: a loose file beats a zip and a zip beats a
pak. A menu/ picture falls back to gfx/ when menu/ has none. gfx.wad is the last
fallback and is only read when no file of that name exists.

Text picture (name.txt):
	# lines starting with # are comments
	<width> <height>
	width * height entries row by row: a palette index 0-255, or . for transparent
================================================================================
*/

#define PIC_MAX_SIZE	2048

typedef struct
{
	int		width, height;
	byte		*indexed;	// palette indices (lmp, txt), or NULL
	unsigned int	*argb;		// 0xAARRGGBB (png, jpg, bmp, tga), or NULL
	byte		*heap;		// allocation released by Pic_Free, or NULL
} pic_pixels_t;

static char *pic_exts[] = {"png", "jpg", "jpeg", "bmp", "tga", "txt", "lmp", NULL};


/*
================
Pic_HasExt
================
*/
static bool Pic_HasExt (char *name, char *ext)
{
	int namelen = strlen (name);
	int extlen = strlen (ext);

	if (namelen <= extlen + 1) return false;
	if (name[namelen - extlen - 1] != '.') return false;

	return !strcmp (name + namelen - extlen, ext);
}


/*
================
Pic_FindFile

the file that holds a picture path such as "gfx/conback.lmp", false if there is none
================
*/
static bool Pic_FindFile (char *path, char *found, int foundsize)
{
	char stem[MAX_QPATH];
	char gfxstem[MAX_QPATH];
	int len = strlen (path);

	if (len > 4 && !strcmp (path + len - 4, ".lmp")) len -= 4;
	if (len <= 0 || len >= MAX_QPATH - 8) return false;

	memcpy (stem, path, len);
	stem[len] = 0;

	if (COM_FindFirstOf (stem, pic_exts, found, foundsize)) return true;

	// menu pictures fall back to gfx/
	if (!strncmp (stem, "menu/", 5))
	{
		sprintf (gfxstem, "gfx/%s", stem + 5);
		return COM_FindFirstOf (gfxstem, pic_exts, found, foundsize);
	}

	return false;
}


/*
================
Pic_Free
================
*/
static void Pic_Free (pic_pixels_t *pic)
{
	if (pic->heap) Heap_QFreeFull (pic->heap);

	memset (pic, 0, sizeof (*pic));
}


/*
================
Pic_LoadLmp

the original Quake picture format: palette indices in temp memory
================
*/
static bool Pic_LoadLmp (char *name, pic_pixels_t *pic)
{
	qpic_t *dat = (qpic_t *) COM_LoadTempFile (name);

	if (!dat) return false;

	SwapPic (dat);

	pic->width = dat->width;
	pic->height = dat->height;
	pic->indexed = dat->data;

	return true;
}


/*
================
Pic_LoadImage

png, jpg, bmp or tga, decoded by stb_image to 0xAARRGGBB
================
*/
static bool Pic_LoadImage (char *name, pic_pixels_t *pic)
{
	FILE *f = NULL;
	int len = COM_FOpenFile (name, &f);
	byte *filebuf;
	byte *rgba;
	unsigned int *argb;
	int w, h, comp, i;

	if (!f) return false;

	if (len <= 0)
	{
		fclose (f);
		return false;
	}

	filebuf = (byte *) Heap_QMalloc (len);

	if (fread (filebuf, len, 1, f) != 1)
	{
		fclose (f);
		Heap_QFreeFull (filebuf);
		return false;
	}

	fclose (f);

	stbi_set_flip_vertically_on_load (0);
	rgba = stbi_load_from_memory (filebuf, len, &w, &h, &comp, 4);
	Heap_QFreeFull (filebuf);

	if (!rgba)
	{
		Con_Printf ("%s: can't decode picture (%s)\n", name, stbi_failure_reason ());
		return false;
	}

	if (w < 1 || h < 1 || w > PIC_MAX_SIZE || h > PIC_MAX_SIZE)
	{
		Con_Printf ("%s: picture size %dx%d is out of range\n", name, w, h);
		stbi_image_free (rgba);
		return false;
	}

	argb = (unsigned int *) Heap_QMalloc (w * h * 4);

	for (i = 0; i < w * h; i++)
		argb[i] = ((unsigned int) rgba[i * 4 + 3] << 24) | ((unsigned int) rgba[i * 4] << 16)
			| ((unsigned int) rgba[i * 4 + 1] << 8) | (unsigned int) rgba[i * 4 + 2];

	stbi_image_free (rgba);

	pic->width = w;
	pic->height = h;
	pic->argb = argb;
	pic->heap = (byte *) argb;

	return true;
}


/*
================
Pic_NextToken

the next blank separated token; # starts a comment that runs to the end of the line
================
*/
static bool Pic_NextToken (char **cursor, char *tok, int toksize)
{
	char *s = *cursor;
	int n = 0;

	for (;;)
	{
		while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;

		if (*s != '#') break;

		while (*s && *s != '\n') s++;
	}

	if (!*s)
	{
		*cursor = s;
		return false;
	}

	while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && *s != '#')
	{
		if (n < toksize - 1) tok[n++] = *s;
		s++;
	}

	tok[n] = 0;
	*cursor = s;

	return true;
}


/*
================
Pic_ParseNumber

a plain decimal number from 0 to max
================
*/
static bool Pic_ParseNumber (char *tok, int max, int *value)
{
	int v = 0;
	char *c;

	if (!tok[0] || strlen (tok) > 6) return false;

	for (c = tok; *c; c++)
	{
		if (*c < '0' || *c > '9') return false;
		v = v * 10 + (*c - '0');
	}

	if (v > max) return false;

	*value = v;
	return true;
}


/*
================
Pic_LoadText

plain text picture: "<width> <height>", then width * height palette indices row by row,
with . for transparent; # comments are ignored
================
*/
static bool Pic_LoadText (char *name, pic_pixels_t *pic)
{
	FILE *f = NULL;
	int len = COM_FOpenFile (name, &f);
	char *text;
	char *cursor;
	char tok[16];
	const char *error = NULL;
	int w = 0, h = 0, total, count = 0, value = 0;

	if (!f) return false;

	if (len <= 0)
	{
		fclose (f);
		return false;
	}

	text = (char *) Heap_QMalloc (len + 1);

	if (fread (text, len, 1, f) != 1)
	{
		fclose (f);
		Heap_QFreeFull (text);
		return false;
	}

	fclose (f);
	text[len] = 0;
	cursor = text;

	if (!Pic_NextToken (&cursor, tok, sizeof (tok)) || !Pic_ParseNumber (tok, PIC_MAX_SIZE, &w) || w < 1
		|| !Pic_NextToken (&cursor, tok, sizeof (tok)) || !Pic_ParseNumber (tok, PIC_MAX_SIZE, &h) || h < 1)
	{
		Con_Printf ("%s: the first line must be \"<width> <height>\"\n", name);
		Heap_QFreeFull (text);
		return false;
	}

	total = w * h;

	pic->width = w;
	pic->height = h;
	pic->heap = (byte *) Heap_QMalloc (total);
	pic->indexed = pic->heap;

	while (Pic_NextToken (&cursor, tok, sizeof (tok)))
	{
		if (count == total)
		{
			error = "more entries than width * height";
			break;
		}

		if (!strcmp (tok, ".")) value = 255;
		else if (!Pic_ParseNumber (tok, 255, &value))
		{
			error = "an entry is neither a palette index (0-255) nor .";
			break;
		}

		pic->indexed[count++] = (byte) value;
	}

	Heap_QFreeFull (text);

	if (!error && count != total) error = "fewer entries than width * height";

	if (error)
	{
		Con_Printf ("%s: %s\n", name, error);
		Pic_Free (pic);
		return false;
	}

	return true;
}


/*
================
Pic_Load

loads the picture for a path such as "gfx/conback.lmp" in whatever form it exists
================
*/
static bool Pic_Load (char *path, pic_pixels_t *pic)
{
	char name[MAX_OSPATH];

	memset (pic, 0, sizeof (*pic));

	if (!Pic_FindFile (path, name, sizeof (name))) return false;

	if (Pic_HasExt (name, "lmp")) return Pic_LoadLmp (name, pic);
	if (Pic_HasExt (name, "txt")) return Pic_LoadText (name, pic);

	return Pic_LoadImage (name, pic);
}


/*
================
Pic_IsNamed

true if the file name of path (no folder, no extension) is name
================
*/
static bool Pic_IsNamed (char *path, char *name)
{
	char *base = strrchr (path, '/');
	int n = strlen (name);

	base = base ? base + 1 : path;

	return !strncmp (base, name, n) && base[n] == '.';
}


/*
================
Pic_NearestIndex

the palette entry closest to a full colour pixel (255 is the transparent entry)
================
*/
static byte Pic_NearestIndex (unsigned int argb)
{
	int i, best = 0;
	int bestdist = 0x7fffffff;

	for (i = 0; i < 255; i++)
	{
		unsigned int p = d_8to24table[i];
		int dr = (int) ((argb >> 16) & 255) - (int) ((p >> 16) & 255);
		int dg = (int) ((argb >> 8) & 255) - (int) ((p >> 8) & 255);
		int db = (int) (argb & 255) - (int) (p & 255);
		int dist = dr * dr + dg * dg + db * db;

		if (dist < bestdist)
		{
			bestdist = dist;
			best = i;
		}
	}

	return (byte) best;
}


/*
================
Pic_KeepMenuPlyr

the translatable player picture keeps palette indices for the setup dialog. A full
colour version is mapped to the nearest palette entry; alpha below 128 is transparent.
================
*/
static void Pic_KeepMenuPlyr (pic_pixels_t *pic)
{
	int i, n = pic->width * pic->height;

	if (n > (int) sizeof (menuplyr_pixels)) n = sizeof (menuplyr_pixels);

	if (pic->indexed)
	{
		memcpy (menuplyr_pixels, pic->indexed, n);
		return;
	}

	for (i = 0; i < n; i++)
		menuplyr_pixels[i] = ((pic->argb[i] >> 24) < 128) ? 255 : Pic_NearestIndex (pic->argb[i]);
}


/*
================
Pic_Upload

palette pictures go through the palette as before; full colour pictures are uploaded
as 32-bit RGBA
================
*/
static gltexture_t Pic_Upload (char *path, pic_pixels_t *pic)
{
	gltexture_t tex = GLTEX_NONE;

	if (pic->argb)
	{
		GL_LoadPictureARGB (&tex, pic->width, pic->height, pic->argb);
		return tex;
	}

	return GL_LoadTexture (path, pic->width, pic->height, pic->indexed, false, true);
}


/*
================
Pic_LoadConchars

the wad's conchars is raw palette bytes with no header, so only a picture file or a text
picture can replace it; a loose conchars.lmp is ignored. Must be 128 x 128.
================
*/
static bool Pic_LoadConchars (pic_pixels_t *cc)
{
	char found[MAX_OSPATH];

	if (!Pic_FindFile ("gfx/conchars.lmp", found, sizeof (found))) return false;
	if (Pic_HasExt (found, "lmp")) return false;
	if (!Pic_Load ("gfx/conchars.lmp", cc)) return false;

	if (cc->width != 128 || cc->height != 128)
	{
		Con_Printf ("%s must be 128x128 (it is %dx%d), using gfx.wad\n", found, cc->width, cc->height);
		Pic_Free (cc);
		return false;
	}

	return true;
}


/*
================
Draw_PicFromWad

a picture file with the same name (gfx/<name>.png, .lmp, ...) takes the place of the wad lump
================
*/
qpic_t *Draw_PicFromWad (char *name)
{
	qpic_t	*p;
	glpic_t	*gl;
	char	path[MAX_QPATH];
	char	found[MAX_OSPATH];
	char	*c;

	snprintf (path, sizeof (path), "gfx/%s.lmp", name);

	for (c = path; *c; c++)
		if (*c >= 'A' && *c <= 'Z') *c += 32;

	if (Pic_FindFile (path, found, sizeof (found)))
		return Draw_CachePic (path);

	p = (qpic_t *) W_GetLumpName (name);

	if (!p) p = draw_failsafe;

	gl = (glpic_t *) p->data;

	gl->tex = GL_LoadTexture (name, p->width, p->height, p->data, false, true);
	gl->sl = 0;
	gl->sh = 1;
	gl->tl = 0;
	gl->th = 1;

	return p;
}


/*
================
Draw_CachePic
================
*/
qpic_t	*Draw_CachePic (char *path)
{
	cachepic_t	*pic;
	int		i;
	glpic_t		*gl;
	pic_pixels_t	px;

	for (pic = menu_cachepics, i = 0; i < menu_numcachepics; pic++, i++)
		if (!strcmp (path, pic->name))
			return &pic->pic;

	if (menu_numcachepics == MAX_CACHED_PICS)
		Sys_Error ("menu_numcachepics == MAX_CACHED_PICS");

	// load the pic from whichever file holds it
	if (!Pic_Load (path, &px))
		Sys_Error ("Draw_CachePic: failed to load %s", path);

	menu_numcachepics++;
	strcpy (pic->name, path);

	// the translatable player picture keeps its palette indices for the setup dialog
	if (Pic_IsNamed (path, "menuplyr")) Pic_KeepMenuPlyr (&px);

	pic->pic.width = px.width;
	pic->pic.height = px.height;

	gl = (glpic_t *) pic->pic.data;

	gl->tex = Pic_Upload (path, &px);
	gl->sl = 0;
	gl->sh = 1;
	gl->tl = 0;
	gl->th = 1;

	Pic_Free (&px);

	return &pic->pic;
}


/*
================
Draw_SpaceOutCharSetT

spaces the 16 x 16 grid of a 128 x 128 charset out to 256 x 256. The result is zeroed
wherever no glyph is copied. Shared by the palette charset and the full colour one.
================
*/
template <typename T>
static T *Draw_SpaceOutCharSetT (T *buf, int w, int h)
{
	T	*newchars;
	int	i, j, c;

	// allocate memory for a new charset
	newchars = (T *) Heap_QMalloc (w * h * 4 * sizeof (T));

	// clear to all alpha
	memset (newchars, 0, w * h * 4 * sizeof (T));

	// copy them in with better spacing
	for (i = 0, j = 0; i < w * h; )
	{
		int small_stride = w >> 4;
		int big_stride = w >> 3;
		int imodtest;
		int jstride;

		imodtest = w * small_stride;
		jstride = imodtest * 2;

		// jump down a row
		if (i && !(i % imodtest)) j += jstride;

		for (c = 0; c < small_stride; c++)
		{
			newchars[j + c] = buf[i + c];
		}

		i += small_stride;
		j += big_stride;
	}

	// original individual char size
	c = w / 16;

	// lock the new size
	w *= 2;
	h *= 2;

	// some of the chars are meant as consecutive dividers and the like, so we
	// don't want them spaced
	for (i = (c * 2); i < (c * 3); i++)
	{
		for (j = (c * 28); j < (c * 29); j++)
		{
			newchars[i * w + j - c] = newchars[i * w + j];
			newchars[i * w + j + c] = newchars[i * w + j];
		}
	}

	for (i = (c * 18); i < (c * 19); i++)
	{
		for (j = (c * 28); j < (c * 29); j++)
		{
			newchars[i * w + j - c] = newchars[i * w + j];
			newchars[i * w + j + c] = newchars[i * w + j];
		}
	}

	for (i = (c * 16); i < (c * 17); i++)
	{
		for (j = (c * 2); j < (c * 3); j++)
		{
			newchars[i * w + j - c] = newchars[i * w + j];
			newchars[i * w + j + c] = newchars[i * w + j];
		}
	}

	for (i = (c * 16); i < (c * 17); i++)
	{
		newchars[i * w + (c * 6) - 1] = newchars[i * w + (c * 3) - 1];
		newchars[i * w + (c * 7)] = newchars[i * w + (c * 2)];
	}

	return newchars;
}


/*
================
Draw_SpaceOutCharSet

palette charset: index 0 is transparent
================
*/
void Draw_SpaceOutCharSet (byte *data, int w, int h)
{
	byte *newchars = Draw_SpaceOutCharSetT (data, w, h);

	// set proper alpha colour
	for (int i = 0; i < (256 * 256); i++)
		if (newchars[i] == 0)
			newchars[i] = 255;

	// now turn them into textures
	char_texture = GL_LoadTexture ("charset", 256, 256, newchars, false, true);

	// free the working memory we used
	Heap_QFreeFull (newchars);
}


/*
================
Draw_SpaceOutCharSetARGB

full colour charset (0xAARRGGBB): unused cells stay transparent black and glyphs keep
their own alpha
================
*/
static void Draw_SpaceOutCharSetARGB (unsigned int *data, int w, int h)
{
	unsigned int *newchars = Draw_SpaceOutCharSetT (data, w, h);

	GL_LoadPictureARGB (&char_texture, 256, 256, newchars);

	Heap_QFreeFull (newchars);
}


/*
===============
Draw_Init
===============
*/
extern cvar_t gl_texturedir;

void Draw_Init (void)
{
	qpic_t	*cb;
	byte	*dest;
	int		x, y;
	char	ver[40];
	glpic_t	*gl;
	int		start;
	byte	*ncdata;

	// no cached pics
	menu_numcachepics = 0;

	// setup failsafe pic
	// free previous allocation (on game change)
	if (failsafedata) Heap_QFreeFast (failsafedata);

	failsafedata = (byte *) Heap_QMalloc (sizeof (int) * 2 + (8 * 8));
	draw_failsafe = (qpic_t *) failsafedata;
	draw_failsafe->height = 8;
	draw_failsafe->width = 8;

	// lookup table for charset and palette texcoords
	for (int i = 0; i < 256; i++)
	{
		int row, col;
		float frow, fcol, size;

		// get position in the grid
		row = i >> 4;
		col = i & 15;

		// base texcoords relative to grid
		frow = row * 0.0625f;
		fcol = col * 0.0625f;

		// half size because we space out the chars to prevent bilerp overlap
		size = 0.03125f;

		quadcoords[i].s = fcol;
		quadcoords[i].t = frow;
		quadcoords[i].smax = fcol + size;
		quadcoords[i].tmax = frow + size;
	}

	// conchars: a loose picture file (gfx/conchars.png, .txt) takes the place of the wad lump
	pic_pixels_t cc;

	if (Pic_LoadConchars (&cc))
	{
		if (cc.argb) Draw_SpaceOutCharSetARGB (cc.argb, 128, 128);
		else Draw_SpaceOutCharSet (cc.indexed, 128, 128);

		Pic_Free (&cc);
	}
	else
	{
		draw_chars = (byte *) W_GetLumpName ("conchars");

		if (!draw_chars)
		{
			Sys_Error ("Draw_Init: failed to load draw_chars");
			return;
		}

		Draw_SpaceOutCharSet (draw_chars, 128, 128);
	}

	// load the console background
	conback = Draw_CachePic ("gfx/conback.lmp");

	// set it's correct dimensions
	conback->width = vid.width;
	conback->height = vid.height;

	// get the other pics we need
	draw_disc = Draw_PicFromWad ("disc");
	draw_backtile = Draw_PicFromWad ("backtile");
}


// draws an axis-aligned quad of the given texture
static void Draw_2DQuad (gltexture_t tex, int w, int h, int mode)
{
	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (mode);

	if (tex) GL2D_SetTexture (tex);

	posstcolvert_t verts[4] =
	{
		{{0, 0, 0}, {0, 0}, 0xffffffff},
		{{(float) w, 0, 0}, {1, 0}, 0xffffffff},
		{{(float) w, (float) h, 0}, {1, 1}, 0xffffffff},
		{{0, (float) h, 0}, {0, 1}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


/*
================
Draw_Character

Draws one 8*8 graphics character with 0 being transparent.
It can be clipped to the top of the screen to allow the console to be
smoothly scrolled off.
================
*/
void Draw_Character (int x, int y, int num)
{
	num &= 255;

	// don't draw spaces
	if (num == 32) return;

	// check for offscreen
	if (y <= -8) return;
	if (y >= vid.height) return;
	if (x <= -8) return;
	if (x >= vid.width) return;

	GL2D_SetTexture (char_texture);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {quadcoords[num].s, quadcoords[num].t}, 0xffffffff},
		{{(float) (x + 8), (float) y, 0}, {quadcoords[num].smax, quadcoords[num].t}, 0xffffffff},
		{{(float) (x + 8), (float) (y + 8), 0}, {quadcoords[num].smax, quadcoords[num].tmax}, 0xffffffff},
		{{(float) x, (float) (y + 8), 0}, {quadcoords[num].s, quadcoords[num].tmax}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_InvertCharacter (int x, int y, int num)
{
	num &= 255;

	if (num == 32) return;

	if (y <= -8) return;
	if (y >= vid.height) return;
	if (x <= -8) return;
	if (x >= vid.width) return;

	GL2D_SetTexture (char_texture);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {quadcoords[num].s, quadcoords[num].tmax}, 0xffffffff},
		{{(float) (x + 8), (float) y, 0}, {quadcoords[num].smax, quadcoords[num].tmax}, 0xffffffff},
		{{(float) (x + 8), (float) (y + 8), 0}, {quadcoords[num].smax, quadcoords[num].t}, 0xffffffff},
		{{(float) x, (float) (y + 8), 0}, {quadcoords[num].s, quadcoords[num].t}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_BackwardsCharacter (int x, int y, int num)
{
	num &= 255;

	if (num == 32) return;

	if (y <= -8) return;
	if (y >= vid.height) return;
	if (x <= -8) return;
	if (x >= vid.width) return;

	GL2D_SetTexture (char_texture);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {quadcoords[num].smax, quadcoords[num].t}, 0xffffffff},
		{{(float) (x + 8), (float) y, 0}, {quadcoords[num].s, quadcoords[num].t}, 0xffffffff},
		{{(float) (x + 8), (float) (y + 8), 0}, {quadcoords[num].s, quadcoords[num].tmax}, 0xffffffff},
		{{(float) x, (float) (y + 8), 0}, {quadcoords[num].smax, quadcoords[num].tmax}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_RotateCharacter (int x, int y, int num)
{
	num &= 255;

	if (num == 32) return;

	if (y <= -8) return;
	if (y >= vid.height) return;
	if (x <= -8) return;
	if (x >= vid.width) return;

	GL2D_SetTexture (char_texture);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {quadcoords[num].s, quadcoords[num].tmax}, 0xffffffff},
		{{(float) (x + 8), (float) y, 0}, {quadcoords[num].s, quadcoords[num].t}, 0xffffffff},
		{{(float) (x + 8), (float) (y + 8), 0}, {quadcoords[num].smax, quadcoords[num].t}, 0xffffffff},
		{{(float) x, (float) (y + 8), 0}, {quadcoords[num].smax, quadcoords[num].tmax}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_VScrollBar (int x, int y, int height, int pos, int scale)
{
	int i;
	float f;

	// take to next lowest multiple of 8
	int h = height & 0xfff8;

	// body
	for (i = y; i < (y + h); i += 8)
		Draw_RotateCharacter (x, i, 129);

	// fill in the last if necessary
	if (h < height) Draw_RotateCharacter (x, y + height - 8, 129);

	// nothing in the list
	if (scale < 2) return;

	// get the position
	f = (height - 8) * pos;
	f /= (float) (scale - 1);
	f += (y);

	// position indicator
	Draw_RotateCharacter (x, f, 131);
}


/*
================
Draw_String
================
*/
void Draw_String (int x, int y, char *str)
{
	while (*str)
	{
		Draw_Character (x, y, *str);
		str++;
		x += 8;
	}
}

/*
================
Draw_DebugChar
================
*/
void Draw_DebugChar (char num)
{
}

/*
=============
Draw_AlphaPic
=============
*/
void Draw_AlphaPic (int x, int y, qpic_t *pic, float alpha)
{
	glpic_t *gl = (glpic_t *) pic->data;

	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (FLAT2D_PASS_TEXCOLOR);
	GL2D_SetColor (glm::vec4 (1.0f, 1.0f, 1.0f, alpha));

	GL_SetAlphaBlend (true);

	GL2D_SetTexture (gl->tex);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {gl->sl, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width), (float) y, 0}, {gl->sh, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width), (float) (y + pic->height), 0}, {gl->sh, gl->th}, 0xffffffff},
		{{(float) x, (float) (y + pic->height), 0}, {gl->sl, gl->th}, 0xffffffff}
	};

	GL2D_AddQuad (verts);

	// back to the plain textured pass
	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
}


/*
=============
Draw_Pic
=============
*/
void Draw_Pic (int x, int y, qpic_t *pic)
{
	glpic_t *gl = (glpic_t *) pic->data;

	GL2D_SetTexture (gl->tex);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {gl->sl, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width), (float) y, 0}, {gl->sh, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width), (float) (y + pic->height), 0}, {gl->sh, gl->th}, 0xffffffff},
		{{(float) x, (float) (y + pic->height), 0}, {gl->sl, gl->th}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_Crosshair (int x, int y, int size)
{
	// we don't know about these cvars
	extern cvar_t crosshair;
	extern cvar_t scr_crosshaircolor;

	if (scr_crosshaircolor.integer != 666)
	{
		// bound colour
		if (scr_crosshaircolor.integer < 0) scr_crosshaircolor.integer = 0;
		if (scr_crosshaircolor.integer > 13) scr_crosshaircolor.integer = 13;

		// set back
		Cvar_Set (&scr_crosshaircolor, scr_crosshaircolor.integer);
	}

	// pick the rgb from the palette; the D3D build had to translate the crosshair
	// texture with this colour because it had no texture * colour 2D vertex format.
	// we do have one, so we just pass it through as BaseColor instead.
	int cindex = scr_crosshaircolor.integer * 16 + (scr_crosshaircolor.integer < 8 ? 15 : 0);
	byte *col = (byte *) &d_8to24table[cindex];

	// 1 and 2 are the regular '+' symbols
	int xhairimage = crosshair.integer - 2;

	// 0 to 7 scale
	while (xhairimage > 8) xhairimage -= 8;
	while (xhairimage < 0) xhairimage += 8;

	// full texcoords for each value
	float xhairs[] = {0, 0.25f, 0.5f, 0.75f, 0, 0.25f, 0.5f, 0.75f};
	float xhairt[] = {0, 0, 0, 0, 0.5f, 0.5f, 0.5f, 0.5f};

	// actual coords we'll use
	float s = xhairs[xhairimage];
	float t = xhairt[xhairimage];

	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (FLAT2D_PASS_TEXCOLOR);
	GL2D_SetColor (glm::vec4 (col[0] / 255.0f, col[1] / 255.0f, col[2] / 255.0f, 1.0f));

	GL2D_SetTexture (crosshairtexture);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {s, t}, 0xffffffff},
		{{(float) (x + size), (float) y, 0}, {s + 0.25f, t}, 0xffffffff},
		{{(float) (x + size), (float) (y + size), 0}, {s + 0.25f, t + 0.5f}, 0xffffffff},
		{{(float) x, (float) (y + size), 0}, {s, t + 0.5f}, 0xffffffff}
	};

	GL2D_AddQuad (verts);

	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
}


void Draw_HalfPic (int x, int y, qpic_t *pic)
{
	glpic_t *gl = (glpic_t *) pic->data;

	GL2D_SetTexture (gl->tex);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {gl->sl, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width / 2), (float) y, 0}, {gl->sh, gl->tl}, 0xffffffff},
		{{(float) (x + pic->width / 2), (float) (y + pic->height / 2), 0}, {gl->sh, gl->th}, 0xffffffff},
		{{(float) x, (float) (y + pic->height / 2), 0}, {gl->sl, gl->th}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_TextBox (int x, int y, int width, int height)
{
	// cache the frequently used qpic_t's for faster access
	qpic_t *box_ml = Draw_CachePic ("menu/box_ml.lmp");
	qpic_t *box_mr = Draw_CachePic ("menu/box_mr.lmp");
	qpic_t *box_tm = Draw_CachePic ("menu/box_tm.lmp");
	qpic_t *box_bm = Draw_CachePic ("menu/box_bm.lmp");
	qpic_t *box_mm2 = Draw_CachePic ("menu/box_mm2.lmp");

	// corners
	Draw_Pic (x, y, Draw_CachePic ("menu/box_tl.lmp"));
	Draw_Pic (x + width + 8, y, Draw_CachePic ("menu/box_tr.lmp"));
	Draw_Pic (x, y + height + 8, Draw_CachePic ("menu/box_bl.lmp"));
	Draw_Pic (x + width + 8, y + height + 8, Draw_CachePic ("menu/box_br.lmp"));

	// left and right sides
	for (int i = 8; i < height; i += 8)
	{
		Draw_Pic (x, y + i, box_ml);
		Draw_Pic (x + width + 8, y + i, box_mr);
	}

	// top and bottom sides
	for (int i = 16; i < width; i += 8)
	{
		Draw_Pic (x + i - 8, y, box_tm);
		Draw_Pic (x + i - 8, y + height + 8, box_bm);
	}

	// finish off
	Draw_Pic (x + width - 8, y, box_tm);
	Draw_Pic (x + width - 8, y + height + 8, box_bm);
	Draw_Pic (x, y + height, box_ml);
	Draw_Pic (x + width + 8, y + height, box_mr);

	// fill
	for (int i = 16; i < width; i += 8)
	{
		for (int j = 8; j < height; j += 8)
		{
			if (i == 16)
				Draw_Pic (x + width - 8, y + j, box_mm2);

			Draw_Pic (x + i - 8, y + j, box_mm2);
		}

		Draw_Pic (x + i - 8, y + height, box_mm2);
	}

	Draw_Pic (x + width - 8, y + height, box_mm2);
}


char cached_name[256] = {0};
gltexture_t gl_MapshotTexture = GLTEX_NONE;

void Draw_InvalidateMapshot (void)
{
	// just invalidate the cached name to force a reload in case the shot changes
	cached_name[0] = 0;
}


void Draw_MapshotTexture (gltexture_t mstex, int x, int y)
{
	Draw_TextBox (x - 8, y - 8, 128, 128);

	GL2D_SetTexture (mstex);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {0, 0}, 0xffffffff},
		{{(float) (x + 128), (float) y, 0}, {1, 0}, 0xffffffff},
		{{(float) (x + 128), (float) (y + 128), 0}, {1, 1}, 0xffffffff},
		{{(float) x, (float) (y + 128), 0}, {0, 1}, 0xffffffff}
	};

	GL2D_AddQuad (verts);
}


void Draw_Mapshot (char *name, int x, int y)
{
	if (!name)
	{
		// no name supplied so display the console image instead
		glpic_t *gl = (glpic_t *) conback->data;

		// note - sl/tl/sh/th for the conback are correct 0 and 1 values
		Draw_MapshotTexture (gl->tex, x, y);
		return;
	}

	if (stricmp (name, cached_name))
	{
		// save to cached name
		strncpy (cached_name, name, 255);

		// texture has changed, release the existing one
		GL_ReleaseTexture (&gl_MapshotTexture);

		// attempt to load a new one
		if (!GL_LoadExternalTexture (&gl_MapshotTexture, cached_name, 0))
		{
			// ensure release
			GL_ReleaseTexture (&gl_MapshotTexture);

			// if we didn't load it, call recursively to display the console
			Draw_Mapshot (NULL, x, y);

			// done
			return;
		}
	}

	// ensure valid
	if (!gl_MapshotTexture)
	{
		// if we didn't load it, call recursively to display the console
		Draw_Mapshot (NULL, x, y);

		// return
		return;
	}

	// draw it
	Draw_MapshotTexture (gl_MapshotTexture, x, y);
}


/*
=============
Draw_PicTranslate

Only used for the player color selection menu
=============
*/
void Draw_PicTranslate (int x, int y, qpic_t *pic, byte *translation)
{
	int				v, u, p;
	byte			*pixels;

	glpic_t *gl = (glpic_t *) pic->data;

	static byte trans_pixels[64 * 64 * 4];

	pixels = trans_pixels;

	for (v = 0; v < 64; v++)
	{
		byte *src = &menuplyr_pixels[((v * pic->height) >> 6) * pic->width];

		for (u = 0; u < 64; u++, pixels += 4)
		{
			p = src[(u * pic->width) >> 6];

			if (p == 255)
			{
				// transparent
				pixels[0] = 0;
				pixels[1] = 0;
				pixels[2] = 0;
				pixels[3] = 0;
			}
			else
			{
				unsigned int col = d_8to24table[translation[p]];

				pixels[0] = (col >> 16) & 0xff;
				pixels[1] = (col >> 8) & 0xff;
				pixels[2] = col & 0xff;
				pixels[3] = 255;
			}
		}
	}

	// build the (already loaded) texture from the translated pixels
	gl->tex = GL_CreateRGBA8Texture (gl->tex, 64, 64, (byte *) trans_pixels, true);

	// draw it normally
	Draw_Pic (x, y, pic);
}


/*
================
Draw_ConsoleBackground

================
*/
void Draw_ConsoleBackground (int lines)
{
	int y = (vid.height * 3) >> 2;

	// ensure these are always valid
	conback->width = vid.width;
	conback->height = vid.height;

	if (lines <= y)
		Draw_AlphaPic (0, lines - vid.height, conback, (float) (1.2 * lines) / y);
	else Draw_Pic (0, lines - vid.height, conback);
}


/*
=============
Draw_TileClear

This repeats a 64*64 tile graphic to fill the screen around a sized down
refresh window.
=============
*/
void Draw_TileClear (int x, int y, int w, int h)
{
	glpic_t *gl = (glpic_t *) draw_backtile->data;

	GL2D_SetTexture (gl->tex);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {x / 64.0f, y / 64.0f}, 0xffffffff},
		{{(float) (x + w), (float) y, 0}, {(x + w) / 64.0f, y / 64.0f}, 0xffffffff},
		{{(float) (x + w), (float) (y + h), 0}, {(x + w) / 64.0f, (y + h) / 64.0f}, 0xffffffff},
		{{(float) x, (float) (y + h), 0}, {x / 64.0f, (y + h) / 64.0f}, 0xffffffff},
	};

	GL2D_AddQuad (verts);
}


/*
=============
Draw_Fill

Fills a box of pixels with a single color
=============
*/
void Draw_Fill (int x, int y, int w, int h, int c, int alpha)
{
	byte *bgra = (byte *) &d_8to24table[c];

	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (FLAT2D_PASS_COLOR);
	GL2D_SetColor (glm::vec4 (bgra[0] / 255.0f, bgra[1] / 255.0f, bgra[2] / 255.0f, alpha / 255.0f));

	GL_SetAlphaBlend (true);

	posstcolvert_t verts[] =
	{
		{{(float) x, (float) y, 0}, {0, 0}, 0xffffffff},
		{{(float) (x + w), (float) y, 0}, {0, 0}, 0xffffffff},
		{{(float) (x + w), (float) (y + h), 0}, {0, 0}, 0xffffffff},
		{{(float) x, (float) (y + h), 0}, {0, 0}, 0xffffffff}
	};

	GL2D_AddQuad (verts);

	// back to the plain textured pass
	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
}


//=============================================================================

/*
================
Draw_FadeScreen

================
*/
void Draw_FadeScreen (void)
{
	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (FLAT2D_PASS_COLOR);
	GL2D_SetColor (glm::vec4 (0, 0, 0, 0.8f));

	GL_SetAlphaBlend (true);

	posstcolvert_t verts[] =
	{
		{{0, 0, 0}, {0, 0}, 0xffffffff},
		{{(float) vid.width, 0, 0}, {0, 0}, 0xffffffff},
		{{(float) vid.width, (float) vid.height, 0}, {0, 0}, 0xffffffff},
		{{0, (float) vid.height, 0}, {0, 0}, 0xffffffff}
	};

	GL2D_AddQuad (verts);

	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
}


//=============================================================================

/*
================
Draw_BeginDisc
================
*/
void Draw_BeginDisc (void)
{
}

/*
================
Draw_EndDisc
================
*/
void Draw_EndDisc (void)
{
}


/*
============
Draw_PolyBlend
============
*/
void Draw_PolyBlend (void)
{
	if (!gl_polyblend.value) return;
	if (!v_blend[3]) return;

	Shader *sh = sh_Flat2D;

	sh->Use ();
	GL_Set2DMVP (sh);
	GL2D_SetMode (FLAT2D_PASS_COLOR);
	GL2D_SetColor (glm::vec4 (v_blend[0] / 255.0f, v_blend[1] / 255.0f, v_blend[2] / 255.0f, v_blend[3] / 255.0f));

	GL_SetAlphaBlend (true);

	posstcolvert_t verts[] =
	{
		{{0, 0, 0}, {0, 0}, 0xffffffff},
		{{(float) vid.width, 0, 0}, {0, 0}, 0xffffffff},
		{{(float) vid.width, (float) vid.height, 0}, {0, 0}, 0xffffffff},
		{{0, (float) vid.height, 0}, {0, 0}, 0xffffffff}
	};

	GL2D_AddQuad (verts);

	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
}


/*
================
GL_Set2D

Switch to a fullscreen viewport for 2D drawing, blit the underwater warp if needed
and set up the ortho projection with the origin at the top left.
================
*/
void GL_Set2D (void)
{
	// anything still queued belongs to the previous pass
	GL2D_Flush ();

	// switch to a fullscreen viewport for 2D drawing
	glViewport (0, 0, glwidth, glheight);


	// disable depth testing and writing
	GL_SetDepthTest (false);
	GL_SetDepthWrite (false);

	// no backface culling
	GL_SetCull (0);

	// draw the underwater warp here - it uses its own orthographic matrix
	GL_DrawUnderwaterWarp ();

	// projection matrix - top left origin, y down
	gl_OrthoMatrix = glm::ortho (0.0f, (float) vid.width, (float) vid.height, 0.0f, -1.0f, 1.0f);
	gl_ProjMatrix = gl_OrthoMatrix;
	gl_ViewMatrix = glm::mat4 (1.0f);
	gl_ModelMatrix = glm::mat4 (1.0f);

	// enable alpha blending
	GL_SetAlphaBlend (true);

	// the flat 2D program is the default for everything drawn from here on
	sh_Flat2D->Use ();
	GL2D_SetMode (FLAT2D_PASS_TEXTURED);
	GL_Set2DMVP (sh_Flat2D);
}
