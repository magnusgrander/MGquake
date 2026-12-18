// gl_texture.cpp -- texture loading, caching and upload
//
// Replaces d3d_texture.cpp.  The image description, the MD5 based duplicate
// detection and the "hacked texture" name fixups are kept exactly as they were; only
// the upload path changed (glTexImage2D/glGenerateMipmap instead of D3DX), and
// D3DXCreateTextureFromFileInMemoryEx is replaced by stb_image plus a PCX loader.

#include "quakedef.h"
#include "gl_quake.h"
#include "gl_texcompress.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

gl_texture_t *gl_Textures = NULL;

// the currently bound texture, per unit (avoids redundant binds)
static gltexture_t gl_CurrentTexture[8] = {GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE, GLTEX_NONE};

void GL_ReleaseLightmaps (void);
void GL_KillUnderwaterTexture (void);

// other textures we use
extern gltexture_t playertextures[16];
extern gltexture_t char_texture;

// external textures directory - note - this should be registered before any textures
// are loaded, otherwise we will attempt to load them from /textures
cvar_t gl_texturedir ("gl_texturedir", "textures", CVAR_ARCHIVE);
cvar_t gl_texture_compress ("gl_texture_compress", "1", CVAR_ARCHIVE);


/*
================================================================================

MD5

Only used to identify textures whose *content* we want to recognise (so that the
external texture packs can supply replacement art for a few ambiguous Quake textures).

================================================================================
*/

typedef struct md5_ctx_s
{
	unsigned int state[4];
	unsigned int count[2];
	unsigned char buffer[64];
} md5_ctx_t;

#define MD5_F(x,y,z) (((x) & (y)) | (~(x) & (z)))
#define MD5_G(x,y,z) (((x) & (z)) | ((y) & ~(z)))
#define MD5_H(x,y,z) ((x) ^ (y) ^ (z))
#define MD5_I(x,y,z) ((y) ^ ((x) | ~(z)))
#define MD5_ROTL(x,n) (((x) << (n)) | ((x) >> (32-(n))))
#define MD5_STEP(f,a,b,c,d,x,t,s) { (a) += f((b),(c),(d)) + (x) + (unsigned)(t); (a) = MD5_ROTL((a),(s)); (a) += (b); }

static void MD5_Transform (unsigned int state[4], const unsigned char block[64])
{
	unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
	unsigned int x[16];

	for (int i = 0; i < 16; i++)
		x[i] = (unsigned int) block[i * 4] | ((unsigned int) block[i * 4 + 1] << 8) | ((unsigned int) block[i * 4 + 2] << 16) | ((unsigned int) block[i * 4 + 3] << 24);

	MD5_STEP (MD5_F, a, b, c, d, x[ 0], 0xd76aa478, 7)
	MD5_STEP (MD5_F, d, a, b, c, x[ 1], 0xe8c7b756, 12)
	MD5_STEP (MD5_F, c, d, a, b, x[ 2], 0x242070db, 17)
	MD5_STEP (MD5_F, b, c, d, a, x[ 3], 0xc1bdceee, 22)
	MD5_STEP (MD5_F, a, b, c, d, x[ 4], 0xf57c0faf, 7)
	MD5_STEP (MD5_F, d, a, b, c, x[ 5], 0x4787c62a, 12)
	MD5_STEP (MD5_F, c, d, a, b, x[ 6], 0xa8304613, 17)
	MD5_STEP (MD5_F, b, c, d, a, x[ 7], 0xfd469501, 22)
	MD5_STEP (MD5_F, a, b, c, d, x[ 8], 0x698098d8, 7)
	MD5_STEP (MD5_F, d, a, b, c, x[ 9], 0x8b44f7af, 12)
	MD5_STEP (MD5_F, c, d, a, b, x[10], 0xffff5bb1, 17)
	MD5_STEP (MD5_F, b, c, d, a, x[11], 0x895cd7be, 22)
	MD5_STEP (MD5_F, a, b, c, d, x[12], 0x6b901122, 7)
	MD5_STEP (MD5_F, d, a, b, c, x[13], 0xfd987193, 12)
	MD5_STEP (MD5_F, c, d, a, b, x[14], 0xa679438e, 17)
	MD5_STEP (MD5_F, b, c, d, a, x[15], 0x49b40821, 22)

	MD5_STEP (MD5_G, a, b, c, d, x[ 1], 0xf61e2562, 5)
	MD5_STEP (MD5_G, d, a, b, c, x[ 6], 0xc040b340, 9)
	MD5_STEP (MD5_G, c, d, a, b, x[11], 0x265e5a51, 14)
	MD5_STEP (MD5_G, b, c, d, a, x[ 0], 0xe9b6c7aa, 20)
	MD5_STEP (MD5_G, a, b, c, d, x[ 5], 0xd62f105d, 5)
	MD5_STEP (MD5_G, d, a, b, c, x[10], 0x02441453, 9)
	MD5_STEP (MD5_G, c, d, a, b, x[15], 0xd8a1e681, 14)
	MD5_STEP (MD5_G, b, c, d, a, x[ 4], 0xe7d3fbc8, 20)
	MD5_STEP (MD5_G, a, b, c, d, x[ 9], 0x21e1cde6, 5)
	MD5_STEP (MD5_G, d, a, b, c, x[14], 0xc33707d6, 9)
	MD5_STEP (MD5_G, c, d, a, b, x[ 3], 0xf4d50d87, 14)
	MD5_STEP (MD5_G, b, c, d, a, x[ 8], 0x455a14ed, 20)
	MD5_STEP (MD5_G, a, b, c, d, x[13], 0xa9e3e905, 5)
	MD5_STEP (MD5_G, d, a, b, c, x[ 2], 0xfcefa3f8, 9)
	MD5_STEP (MD5_G, c, d, a, b, x[ 7], 0x676f02d9, 14)
	MD5_STEP (MD5_G, b, c, d, a, x[12], 0x8d2a4c8a, 20)

	MD5_STEP (MD5_H, a, b, c, d, x[ 5], 0xfffa3942, 4)
	MD5_STEP (MD5_H, d, a, b, c, x[ 8], 0x8771f681, 11)
	MD5_STEP (MD5_H, c, d, a, b, x[11], 0x6d9d6122, 16)
	MD5_STEP (MD5_H, b, c, d, a, x[14], 0xfde5380c, 23)
	MD5_STEP (MD5_H, a, b, c, d, x[ 1], 0xa4beea44, 4)
	MD5_STEP (MD5_H, d, a, b, c, x[ 4], 0x4bdecfa9, 11)
	MD5_STEP (MD5_H, c, d, a, b, x[ 7], 0xf6bb4b60, 16)
	MD5_STEP (MD5_H, b, c, d, a, x[10], 0xbebfbc70, 23)
	MD5_STEP (MD5_H, a, b, c, d, x[13], 0x289b7ec6, 4)
	MD5_STEP (MD5_H, d, a, b, c, x[ 0], 0xeaa127fa, 11)
	MD5_STEP (MD5_H, c, d, a, b, x[ 3], 0xd4ef3085, 16)
	MD5_STEP (MD5_H, b, c, d, a, x[ 6], 0x04881d05, 23)
	MD5_STEP (MD5_H, a, b, c, d, x[ 9], 0xd9d4d039, 4)
	MD5_STEP (MD5_H, d, a, b, c, x[12], 0xe6db99e5, 11)
	MD5_STEP (MD5_H, c, d, a, b, x[15], 0x1fa27cf8, 16)
	MD5_STEP (MD5_H, b, c, d, a, x[ 2], 0xc4ac5665, 23)

	MD5_STEP (MD5_I, a, b, c, d, x[ 0], 0xf4292244, 6)
	MD5_STEP (MD5_I, d, a, b, c, x[ 7], 0x432aff97, 10)
	MD5_STEP (MD5_I, c, d, a, b, x[14], 0xab9423a7, 15)
	MD5_STEP (MD5_I, b, c, d, a, x[ 5], 0xfc93a039, 21)
	MD5_STEP (MD5_I, a, b, c, d, x[12], 0x655b59c3, 6)
	MD5_STEP (MD5_I, d, a, b, c, x[ 3], 0x8f0ccc92, 10)
	MD5_STEP (MD5_I, c, d, a, b, x[10], 0xffeff47d, 15)
	MD5_STEP (MD5_I, b, c, d, a, x[ 1], 0x85845dd1, 21)
	MD5_STEP (MD5_I, a, b, c, d, x[ 8], 0x6fa87e4f, 6)
	MD5_STEP (MD5_I, d, a, b, c, x[15], 0xfe2ce6e0, 10)
	MD5_STEP (MD5_I, c, d, a, b, x[ 6], 0xa3014314, 15)
	MD5_STEP (MD5_I, b, c, d, a, x[13], 0x4e0811a1, 21)
	MD5_STEP (MD5_I, a, b, c, d, x[ 4], 0xf7537e82, 6)
	MD5_STEP (MD5_I, d, a, b, c, x[11], 0xbd3af235, 10)
	MD5_STEP (MD5_I, c, d, a, b, x[ 2], 0x2ad7d2bb, 15)
	MD5_STEP (MD5_I, b, c, d, a, x[ 9], 0xeb86d391, 21)

	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
}


static void MD5_Init (md5_ctx_t *ctx)
{
	ctx->count[0] = ctx->count[1] = 0;
	ctx->state[0] = 0x67452301;
	ctx->state[1] = 0xefcdab89;
	ctx->state[2] = 0x98badcfe;
	ctx->state[3] = 0x10325476;
}


static void MD5_Update (md5_ctx_t *ctx, const unsigned char *input, unsigned int len)
{
	unsigned int index = (ctx->count[0] >> 3) & 0x3F;

	if ((ctx->count[0] += len << 3) < (len << 3)) ctx->count[1]++;

	ctx->count[1] += (len >> 29);

	unsigned int partlen = 64 - index;
	unsigned int i = 0;

	if (len >= partlen)
	{
		memcpy (&ctx->buffer[index], input, partlen);

		MD5_Transform (ctx->state, ctx->buffer);

		for (i = partlen; i + 63 < len; i += 64)
			MD5_Transform (ctx->state, &input[i]);

		index = 0;
	}

	memcpy (&ctx->buffer[index], &input[i], len - i);
}


static void MD5_Final (unsigned char digest[16], md5_ctx_t *ctx)
{
	static unsigned char padding[64] = { 0x80 };
	unsigned char bits[8];
	unsigned int index, padlen;

	for (int i = 0; i < 4; i++)
	{
		bits[i] = (unsigned char) ((ctx->count[0] >> (i * 8)) & 0xff);
		bits[i + 4] = (unsigned char) ((ctx->count[1] >> (i * 8)) & 0xff);
	}

	index = (ctx->count[0] >> 3) & 0x3f;
	padlen = (index < 56) ? (56 - index) : (120 - index);

	MD5_Update (ctx, padding, padlen);
	MD5_Update (ctx, bits, 8);

	for (int i = 0; i < 4; i++)
	{
		digest[i * 4 + 0] = (unsigned char) (ctx->state[i] & 0xff);
		digest[i * 4 + 1] = (unsigned char) ((ctx->state[i] >> 8) & 0xff);
		digest[i * 4 + 2] = (unsigned char) ((ctx->state[i] >> 16) & 0xff);
		digest[i * 4 + 3] = (unsigned char) ((ctx->state[i] >> 24) & 0xff);
	}
}


void GL_HashTexture (image_t *image)
{
	int datalen = image->height * image->width;

	if (image->flags & IMAGE_32BIT) datalen *= 4;

	md5_ctx_t ctx;

	MD5_Init (&ctx);
	MD5_Update (&ctx, image->data, datalen);
	MD5_Final (image->hash, &ctx);
}


/*
================================================================================

UPLOAD

================================================================================
*/

void GL_BindTexture (int unit, gltexture_t tex)
{
	// no change
	if (tex == gl_CurrentTexture[unit]) return;

	glActiveTexture (GL_TEXTURE0 + unit);
	glBindTexture (GL_TEXTURE_2D, tex);

	gl_CurrentTexture[unit] = tex;
}


/*
================
GL_ReleaseTexture

drop a texture (deletes the GL object if it's one we own)
================
*/
void GL_ReleaseTexture (gltexture_t *tex)
{
	if (!tex || !*tex) return;

	GLuint id = *tex;

	// remove it from the cache if it's in there
	for (gl_texture_t *t = gl_Textures; t; t = t->next)
	{
		if (t->TexNum == id)
		{
			t->TexNum = GLTEX_NONE;
			break;
		}
	}

	glDeleteTextures (1, &id);

	for (int i = 0; i < 8; i++)
		if (gl_CurrentTexture[i] == id) gl_CurrentTexture[i] = GLTEX_NONE;

	*tex = GLTEX_NONE;
}


/*
================
GL_CreateRGBA8Texture

create or replace a texture from raw RGBA data (no cache, no palette)
================
*/
gltexture_t GL_CreateRGBA8Texture (gltexture_t tex, int width, int height, byte *rgba, bool mipmap)
{
	if (!tex) glGenTextures (1, &tex);

	// bind on unit 0 and keep the unit cache honest (glActiveTexture is sticky, so
	// binding on whatever unit the last draw left active would poison the cache)
	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, tex);
	GL_SetCurrentTexture (0, tex);

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);

	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

	if (mipmap)
	{
		glGenerateMipmap (GL_TEXTURE_2D);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	}
	else glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	return tex;
}


void GL_BindTexture (gltexture_t tex)
{
	GL_BindTexture (0, tex);
}


// used when a texture is (re)created or bound behind GL_BindTexture's back
void GL_SetCurrentTexture (int unit, gltexture_t tex)
{
	gl_CurrentTexture[unit] = tex;
}


// what GL_BindTexture thinks is bound on a unit (0-7)
gltexture_t GL_GetBoundTexture (int unit)
{
	if (unit < 0 || unit > 7) return GLTEX_NONE;

	return gl_CurrentTexture[unit];
}


static void GL_ApplyTextureParams (int flags)
{
	// DirectQ used linear filtering everywhere; mipmaps were generated by D3DX
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (flags & IMAGE_MIPMAP) ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	// the gl_texture_anisotropy cvar, clamped to what the card reports (gl_maxanisotropy)
	{
		extern cvar_t r_anisotropicfilter;
		float aniso = r_anisotropicfilter.value;

		if (aniso > gl_maxanisotropy) aniso = (float) gl_maxanisotropy;
		if (aniso >= 2) glTexParameterf (GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY_EXT */, aniso);
	}
}


// level 0 and its mips for both upload paths: BC1/BC3 when the texture asked for it (IMAGE_COMPRESS),
// the gl_texture_compress cvar is on and the size fits; otherwise plain RGBA8 as before
static void GL_UploadImageLevels (const byte *rgba, int width, int height, int flags)
{
	if ((flags & IMAGE_COMPRESS) && gl_texture_compress.value && GLTex_CanCompress (width, height) && GLTex_HaveS3TC ())
	{
		GLTex_UploadCompressed (rgba, width, height, (flags & IMAGE_MIPMAP) != 0);
		return;
	}

	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

	if (flags & IMAGE_MIPMAP)
		glGenerateMipmap (GL_TEXTURE_2D);
}


// upload raw RGBA (or BGRA) level 0 and generate mips if asked for
static gltexture_t GL_CreateTexture (int width, int height, const byte *rgba, int flags)
{
	gltexture_t texnum = GLTEX_NONE;

	glGenTextures (1, &texnum);
	glBindTexture (GL_TEXTURE_2D, texnum);
	gl_CurrentTexture[0] = texnum;

	// DirectQ's images are uploaded as X8R8G8B8/A8R8G8B8, i.e. bytes are b,g,r,a in
	// memory.  Everything in this port converts to RGBA before we get here, so we just
	// use RGBA8 and let the driver do the conversion.
	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	GL_UploadImageLevels (rgba, width, height, flags);

	GL_ApplyTextureParams (flags);

	return texnum;
}


void GL_DeleteTexture (gltexture_t texnum)
{
	if (!texnum) return;

	glDeleteTextures (1, &texnum);

	for (int i = 0; i < 8; i++)
		if (gl_CurrentTexture[i] == texnum) gl_CurrentTexture[i] = GLTEX_NONE;
}


void GL_ResampleTexture (image_t *src, image_t *dst)
{
	// take an unsigned pointer to the dest data that we'll actually fill
	unsigned int *dstdata = (unsigned int *) dst->data;

	// easier access to src data for 32 bit resampling
	unsigned int *srcdata = (unsigned int *) src->data;

	// nearest neighbour (as in DirectQ)
	for (int y = 0, dstpos = 0; y < dst->height; y++)
	{
		int srcbase = (y * src->height / dst->height) * src->width;

		for (int x = 0; x < dst->width; x++, dstpos++)
		{
			int srcpos = srcbase + (x * src->width / dst->width);

			if (src->flags & IMAGE_32BIT)
				dstdata[dstpos] = srcdata[srcpos];
			else if (src->palette)
				dstdata[dstpos] = src->palette[src->data[srcpos]];
			else Sys_Error ("GL_ResampleTexture: !(flags & IMAGE_32BIT) without palette set");
		}
	}
}


/*
================================================================================

EXTERNAL TEXTURES

================================================================================
*/

typedef struct pcx_s
{
	char	manufacturer;
	char	version;
	char	encoding;
	char	bits_per_pixel;
	unsigned short	xmin, ymin, xmax, ymax;
	unsigned short	hres, vres;
	unsigned char	palette[48];
	char	reserved;
	char	color_planes;
	unsigned short	bytes_per_line;
	unsigned short	palette_type;
	char	filler[58];
} pcx_t;


bool GL_LoadPCX (FILE *f, gltexture_t *tex, int flags, int len)
{
	pcx_t pcx;
	byte *pcx_rgb;
	byte palette[768];

	// seek to end of file (or end of file in PAK)
	fseek (f, len, SEEK_CUR);
	fseek (f, -768, SEEK_CUR);

	// now we can read the palette
	fread (palette, 1, 768, f);

	// rewind to start pos (essential for PAK support)
	fseek (f, -len, SEEK_CUR);

	// and now we can read the header in
	fread (&pcx, sizeof (pcx_t), 1, f);

	// the caller must handle fclose here
	if (pcx.manufacturer != 0x0a || pcx.version != 5 || pcx.encoding != 1 || pcx.bits_per_pixel != 8) return false;

	pcx_rgb = (byte *) Heap_QMalloc ((pcx.xmax + 1) * (pcx.ymax + 1) * 4);

	for (int y = 0; y <= pcx.ymax; y++)
	{
		byte *pix = pcx_rgb + 4 * y * (pcx.xmax + 1);

		for (int x = 0; x <= pcx.xmax;)
		{
			int dataByte = fgetc (f);
			int runLength;

			if (dataByte < 0) break;

			if ((dataByte & 0xC0) == 0xC0)
			{
				runLength = dataByte & 0x3F;
				dataByte = fgetc (f);
				if (dataByte < 0) break;
			}
			else runLength = 1;

			while (runLength-- > 0)
			{
				pix[0] = palette[dataByte * 3 + 0];
				pix[1] = palette[dataByte * 3 + 1];
				pix[2] = palette[dataByte * 3 + 2];
				pix[3] = 255;

				pix += 4;

				if (++x > pcx.xmax) break;
			}
		}
	}

	*tex = GL_CreateTexture (pcx.xmax + 1, pcx.ymax + 1, pcx_rgb, flags);

	Heap_QFreeFull (pcx_rgb);

	fclose (f);
	return true;
}


// NOTE - link MUST be first in this list!
char *TextureExtensions[] = {"link", "tga", "png", "jpg", "jpeg", "bmp", "pcx", NULL};


static void GL_ReportExternalTexture (char *name)
{
	static bool announced = false;

	if (!announced)
	{
		announced = true;
		Con_Printf ("External textures: using %s/\n", gl_texturedir.string);
	}

	Con_DPrintf ("External texture: %s\n", name);
}


bool GL_LoadExternalTexture (gltexture_t *tex, char *filename, int flags)
{
	// dedicated servers go through here so don't crash them
	if (isDedicated) return false;

	char workingname[256];

	// copy the name out so that we can safely modify it
	strncpy (workingname, filename, 255);
	workingname[255] = 0;

	// ensure that we have some kind of extension on it - anything will do
	COM_DefaultExtension (workingname, ".blah");

	// change * to #
	for (int c = 0; ; c++)
	{
		if (workingname[c] == 0) break;
		if (workingname[c] == '*') workingname[c] = '#';
	}

	// probing for these is a normal thing to do, so don't spam the console with a
	// "can't find" line for every extension of every texture
	bool wasquiet = com_quietfile;
	com_quietfile = true;

	for (int i = 0; ; i++)
	{
		// ran out of extensions
		if (!TextureExtensions[i]) break;

		// set the correct extension
		for (int c = strlen (workingname) - 1; c > 0; c--)
		{
			if (workingname[c] == '.')
			{
				strcpy (&workingname[c + 1], TextureExtensions[i]);
				break;
			}
		}

		FILE *f;
		int filelen = COM_FOpenFile (workingname, &f);

		if (!f) continue;

		if (!strcmp (TextureExtensions[i], "link"))
		{
			// handle link format: the file holds the name of the real texture.  the name
			// is read into its own buffer and copied in with a bound - the old code let
			// fscanf write straight into workingname, so a long line in a .link file
			// walked off the end of a 256 byte stack array
			char linkname[256];

			linkname[0] = 0;

			if (fscanf (f, "%255s", linkname) == 1 && linkname[0])
			{
				for (int c = strlen (workingname) - 1; c; c--)
				{
					if (workingname[c] == '/' || workingname[c] == '\\')
					{
						int room = (int) sizeof (workingname) - (c + 1) - 1;

						if (room > 0)
						{
							strncpy (&workingname[c + 1], linkname, room);
							workingname[c + 1 + room] = 0;
						}

						break;
					}
				}
			}

			fclose (f);
			continue;
		}
		else if (!strcmp (TextureExtensions[i], "pcx"))
		{
			// stb_image can't handle PCX, so we have our own loader
			if (GL_LoadPCX (f, tex, flags, filelen))
			{
				com_quietfile = wasquiet;
				GL_ReportExternalTexture (workingname);
				return true;
			}

			fclose (f);
			continue;
		}

		// read the whole file into memory and hand it to stb_image
		byte *filebuf = (byte *) Heap_QMalloc (filelen + 1);

		if (fread (filebuf, filelen, 1, f) != 1)
		{
			Heap_QFreeFull (filebuf);
			fclose (f);
			continue;
		}

		fclose (f);

		int width, height, components;

		// the TGA loader wants to flip if the origin bit isn't set; let stb decide
		stbi_set_flip_vertically_on_load (0);

		byte *pixels = stbi_load_from_memory (filebuf, filelen, &width, &height, &components, 4);

		Heap_QFreeFull (filebuf);

		if (!pixels) continue;

		*tex = GL_CreateTexture (width, height, pixels, flags);

		stbi_image_free (pixels);

		com_quietfile = wasquiet;
		GL_ReportExternalTexture (workingname);

		return true;
	}

	com_quietfile = wasquiet;

	// didn't find it
	return false;
}


/*
================================================================================

IMAGE -> TEXTURE

================================================================================
*/


/*
================
GL_ResampleRGBA

nearest neighbour scale of finished RGBA pixels (same as DirectQ, but operating on
real colour rather than palette words)
================
*/
static void GL_ResampleRGBA (const byte *src, int srcw, int srch, byte *dst, int dstw, int dsth)
{
	for (int y = 0; y < dsth; y++)
	{
		const byte *srow = src + (y * srch / dsth) * srcw * 4;

		for (int x = 0; x < dstw; x++)
			memcpy (dst + (y * dstw + x) * 4, srow + (x * srcw / dstw) * 4, 4);
	}
}


void GL_LoadTexture (gltexture_t *tex, image_t *image)
{
	// dedicated servers go through here so don't crash them
	if (isDedicated) return;

	// scaled image
	image_t scaled;

	int maxtexsize = 0;
	glGetIntegerv (GL_MAX_TEXTURE_SIZE, &maxtexsize);

	// check scaling here first
	for (scaled.width = 1; scaled.width < image->width; scaled.width *= 2);
	for (scaled.height = 1; scaled.height < image->height; scaled.height *= 2);

	// clamp to max texture size
	if (scaled.width > maxtexsize) scaled.width = maxtexsize;
	if (scaled.height > maxtexsize) scaled.height = maxtexsize;

	if (image->flags & IMAGE_LIQUID)
	{
		// ensure liquid textures are square
		if (scaled.width > scaled.height) scaled.height = scaled.width;
		if (scaled.height > scaled.width) scaled.width = scaled.height;
	}

	// convert the source image to RGBA first, at its native size, and scale finished
	// pixels; the old code resampled through the palette and left 0xAARRGGBB words in
	// the buffer, which the GL then read as RGBA - swapping red and blue for every
	// texture that was not already a power of two (i.e. every alias model skin)
	byte *srcrgba = (byte *) Heap_QMalloc (image->width * image->height * 4);

	for (int i = 0; i < (image->width * image->height); i++)
	{
		unsigned int p;

		// retrieve the correct texel - this will either be direct or a palette lookup
		if (image->flags & IMAGE_32BIT)
			p = ((unsigned *) image->data)[i];
		else if (image->palette)
			p = image->palette[image->data[i]];
		else
		{
			Heap_QFreeFull (srcrgba);
			Sys_Error ("GL_LoadTexture: !(flags & IMAGE_32BIT) without palette set");
			return;
		}

		// fullbright maps: the texels that aren't glowing were zeroed above and get no colour
		// or alpha, so the luma pass adds nothing for them
		if ((image->flags & IMAGE_LUMA) && !(image->flags & IMAGE_32BIT) && image->data[i] == 0)
			p = 0;

		byte a = (byte) ((p >> 24) & 0xff);

		// masked textures ('{' textures and sprites) use palette index 255 as their
		// transparent texel; without this the mask is drawn as part of the texture and
		// the discard in the brush shaders has nothing to test against
		if ((image->flags & IMAGE_ALPHA) && !(image->flags & IMAGE_32BIT) && image->data[i] == 255)
			a = 0;

		srcrgba[i * 4 + 0] = (byte) ((p >> 16) & 0xff);
		srcrgba[i * 4 + 1] = (byte) ((p >> 8) & 0xff);
		srcrgba[i * 4 + 2] = (byte) ((p >> 0) & 0xff);
		srcrgba[i * 4 + 3] = a;
	}

	// build the final buffer at the scaled size
	byte *rgba = (byte *) Heap_QMalloc (scaled.width * scaled.height * 4);

	if (scaled.width == image->width && scaled.height == image->height)
		memcpy (rgba, srcrgba, scaled.width * scaled.height * 4);
	else GL_ResampleRGBA (srcrgba, image->width, image->height, rgba, scaled.width, scaled.height);

	Heap_QFreeFull (srcrgba);

	glGenTextures (1, tex);

	glActiveTexture (GL_TEXTURE0);
	glBindTexture (GL_TEXTURE_2D, *tex);
	GL_SetCurrentTexture (0, *tex);

	glPixelStorei (GL_UNPACK_ALIGNMENT, 1);
	GL_UploadImageLevels (rgba, scaled.width, scaled.height, image->flags);

	GL_ApplyTextureParams (image->flags);

	Heap_QFreeFull (rgba);
}


void GL_LoadTexture (gltexture_t *tex, int width, int height, byte *data, unsigned int *palette, bool mipmap, bool alpha)
{
	// create an image struct for it
	image_t image;

	image.data = data;
	image.flags = 0;
	image.height = height;
	image.width = width;
	image.palette = palette;

	if (mipmap) image.flags |= IMAGE_MIPMAP;
	if (alpha) image.flags |= IMAGE_ALPHA;
	if (!palette) image.flags |= IMAGE_32BIT;

	// upload direct without going through the texture cache, as we already have a
	// texture object for this
	if (*tex) GL_DeleteTexture (*tex);

	GL_LoadTexture (tex, &image);
}


void GL_MakeLumaTexture (gltexture_t tex)
{
	// luma comes straight from the palette in GL_LoadTexture; this exists only so
	// that any code that used to call it still links
	UNUSED (tex);
}


void GL_TranslateAlphaTexture (int r, int g, int b, gltexture_t tex)
{
	// player skins used to have their transparent texels colour-shifted here.  The
	// alias shader blends with the vertex alpha instead, so there is nothing to do.
	UNUSED (r); UNUSED (g); UNUSED (b); UNUSED (tex);
}


/*
================================================================================

TEXTURE HACKS

================================================================================
*/

// checksums of textures that need hacking...
byte ShotgunShells[] = {202, 6, 69, 163, 17, 112, 190, 234, 102, 56, 225, 242, 212, 175, 27, 187};
byte plat_top1_cable[] = {209, 191, 162, 164, 213, 63, 224, 73, 227, 251, 229, 137, 43, 60, 25, 138};
byte plat_top1_bolt[] = {52, 114, 210, 88, 38, 70, 116, 171, 89, 227, 115, 137, 102, 79, 193, 35};
byte metal5_2_arc[] = {35, 233, 88, 189, 135, 188, 152, 69, 221, 125, 104, 132, 51, 91, 22, 15};
byte metal5_2_x[] = {207, 93, 199, 54, 82, 58, 152, 177, 67, 18, 185, 231, 214, 4, 164, 99};
byte metal5_4_arc[] = {27, 95, 227, 196, 123, 235, 244, 145, 211, 222, 14, 190, 37, 255, 215, 107};
byte metal5_4_double[] = {47, 119, 108, 18, 244, 34, 166, 42, 207, 217, 179, 201, 114, 166, 199, 35};
byte metal5_8_back[] = {199, 119, 111, 184, 133, 111, 68, 52, 169, 1, 239, 142, 2, 233, 192, 15};
byte metal5_8_rune[] = {60, 183, 222, 11, 163, 158, 222, 195, 124, 161, 201, 158, 242, 30, 134, 28};
byte sky_blue_solid[] = {220, 67, 132, 212, 3, 131, 54, 160, 135, 4, 5, 86, 79, 146, 123, 89};
byte sky_blue_alpha[] = {163, 123, 35, 117, 154, 146, 68, 92, 141, 70, 253, 212, 187, 18, 112, 149};
byte sky_purp_solid[] = {196, 173, 196, 177, 19, 221, 134, 159, 208, 159, 158, 4, 108, 57, 10, 108};
byte sky_purp_alpha[] = {143, 106, 19, 206, 242, 171, 137, 86, 161, 74, 156, 217, 85, 10, 120, 149};


gltexture_t GL_LoadTexture (image_t *image)
{
	if ((image->flags & IMAGE_LUMA) && !(image->flags & IMAGE_32BIT))
	{
		// lumas only come from native data
		bool hasluma = false;

		for (int i = 0; i < image->width * image->height; i++)
		{
			if (image->data[i] > 223)
				hasluma = true;
			else image->data[i] = 0;
		}

		if (!hasluma) return GLTEX_NONE;

		// change the identifier so that we can load an external texture properly
		strcat (image->identifier, "_luma");
	}

	// take a hash of the image data
	GL_HashTexture (image);

	// stores a free texture slot
	gl_texture_t *freetex = NULL;

	// look for a match
	for (gl_texture_t *t = gl_Textures; t; t = t->next)
	{
		// look for a free slot
		if (!t->TexNum)
		{
			freetex = t;
			continue;
		}

		// it's not beyond the bounds of possibility that we might have 2 textures with
		// the same data but different usage, so here we check for it and accommodate it
		if (image->flags != t->TexImage.flags) continue;

		// compare the hash and reuse if it matches
		if (!memcmp (image->hash, t->TexImage.hash, 16))
		{
			t->LastUsage = 0;
			return t->TexNum;
		}
	}

	// the actual texture we're going to load
	gl_texture_t *tex = NULL;

	if (!freetex)
	{
		tex = (gl_texture_t *) Heap_QMalloc (sizeof (gl_texture_t));

		tex->next = gl_Textures;
		gl_Textures = tex;
	}
	else tex = freetex;

	// fill in the struct
	tex->LastUsage = 0;
	tex->TexNum = GLTEX_NONE;

	// copy the image
	memcpy (&tex->TexImage, image, sizeof (image_t));

	// detect water textures
	if (image->identifier[0] == '*')
		image->flags |= IMAGE_LIQUID;

	// check for textures that have the same name but different data, and amend the name
	// by the QRP standard
	if (!memcmp (image->hash, plat_top1_cable, 16))
		strcat (image->identifier, "_cable");
	else if (!memcmp (image->hash, plat_top1_bolt, 16))
		strcat (image->identifier, "_bolt");
	else if (!memcmp (image->hash, metal5_2_arc, 16))
		strcat (image->identifier, "_arc");
	else if (!memcmp (image->hash, metal5_2_x, 16))
		strcat (image->identifier, "_x");
	else if (!memcmp (image->hash, metal5_4_arc, 16))
		strcat (image->identifier, "_arc");
	else if (!memcmp (image->hash, metal5_4_double, 16))
		strcat (image->identifier, "_double");
	else if (!memcmp (image->hash, metal5_8_back, 16))
		strcat (image->identifier, "_back");
	else if (!memcmp (image->hash, metal5_8_rune, 16))
		strcat (image->identifier, "_rune");
	else if (!memcmp (image->hash, sky_blue_solid, 16))
		strcpy (image->identifier, "sky4_solid");
	else if (!memcmp (image->hash, sky_blue_alpha, 16))
		strcpy (image->identifier, "sky4_alpha");
	else if (!memcmp (image->hash, sky_purp_solid, 16))
		strcpy (image->identifier, "sky1_solid");
	else if (!memcmp (image->hash, sky_purp_alpha, 16))
		strcpy (image->identifier, "sky1_alpha");

	// hack the colour for certain models
	// fix white line at base of shotgun shells box
	if (!memcmp (image->hash, ShotgunShells, 16))
		memcpy (image->data, image->data + 32 * 31, 32);

	COM_CheckContentDirectory (&gl_texturedir, false);

	if (!GL_LoadExternalTexture (&tex->TexNum, va ("%s/%s", gl_texturedir.string, image->identifier), image->flags))
	{
		// upload it ourselves
		GL_LoadTexture (&tex->TexNum, image);
	}

	// return the texture we got
	return tex->TexNum;
}


gltexture_t GL_LoadTexture (char *identifier, int width, int height, byte *data, bool mipmap, bool alpha)
{
	image_t image;

	image.data = data;
	image.flags = 0;
	image.height = height;
	image.width = width;
	image.palette = d_8to24table;

	strcpy (image.identifier, identifier);

	if (mipmap) image.flags |= IMAGE_MIPMAP;
	if (alpha) image.flags |= IMAGE_ALPHA;

	// this overload is only used for things that hold on to the texture number for the
	// rest of the session - the console background and every other picture out of the
	// wad/gfx, the charset, the particle dot, the crosshair.  They are not map data, so
	// GL_FlushTextures must never take them away (the handle would keep a dead number
	// and the next picture to get that number would be drawn in their place).
	image.flags |= IMAGE_PRESERVE;

	return GL_LoadTexture (&image);
}


/*
================
GL_LoadPictureARGB

a full colour picture (0xAARRGGBB) that keeps its texture for the whole session, like the
palette pictures from the overload above: IMAGE_PRESERVE stops GL_FlushTextures taking it
================
*/
void GL_LoadPictureARGB (gltexture_t *tex, int width, int height, unsigned int *argb)
{
	image_t image;

	image.data = (byte *) argb;
	image.flags = IMAGE_32BIT | IMAGE_PRESERVE;
	image.height = height;
	image.width = width;
	image.palette = NULL;

	strcpy (image.identifier, "picture");

	GL_LoadTexture (tex, &image);
}


gltexture_t GL_LoadTexture (char *identifier, int width, int height, byte *data, int flags)
{
	image_t image;

	image.data = data;
	image.flags = flags;
	image.height = height;
	image.width = width;
	image.palette = d_8to24table;

	strcpy (image.identifier, identifier);

	// detect water textures
	if (identifier[0] == '*') image.flags |= IMAGE_LIQUID;

	return GL_LoadTexture (&image);
}


gltexture_t GL_LoadTexture (miptex_t *mt, int flags)
{
	image_t image;

	image.data = (byte *) (mt + 1);
	image.flags = flags;
	image.height = mt->height;
	image.width = mt->width;
	image.palette = d_8to24table;

	strcpy (image.identifier, mt->name);

	return GL_LoadTexture (&image);
}


/*
================================================================================

CACHE MANAGEMENT

================================================================================
*/

void GL_InitTextures (void)
{
	gl_Textures = NULL;

	for (int i = 0; i < 8; i++)
		gl_CurrentTexture[i] = GLTEX_NONE;

}


void GL_PaletteChanged (void)
{
	// palette based textures are converted to RGBA at load time, so a palette change
	// only matters for texture data that is re-uploaded (player skins are rebuilt by
	// R_TranslatePlayerSkin) - nothing to do here
}


void GL_ReleaseTextures (void)
{
	for (gl_texture_t *t = gl_Textures; t; t = t->next)
	{
		if (t->TexNum)
		{
			GL_DeleteTexture (t->TexNum);
			t->TexNum = GLTEX_NONE;
		}
	}
}


void GL_FlushTextures (void)
{
	// This is called once per map load (R_NewMap), not once per frame, so "the last
	// few frames" is not what LastUsage counts here - it counts map loads.  It used to
	// only drop a texture after it had gone unused for 8 of them, which meant every
	// map's textures stayed resident for the next 8 maps: ~50 MB of texture memory per
	// level, so by the sixth or seventh level of an episode the driver was running out
	// of room (the card starts dropping and mixing up textures - the "distorted screen"
	// - and things go downhill from there).
	//
	// A texture is loaded (or found in the cache) with LastUsage 0 during the map load
	// that needs it, so anything with a non-zero count is a leftover from an earlier
	// map and can go.  Textures with a long-lived handle (IMAGE_PRESERVE - pics,
	// charset, particle dot, crosshair) are never freed: the engine keeps their
	// number, not a cache lookup, so dropping one means that picture silently turns
	// into whatever texture is created next.  Textures that the next map shares with
	// this one are found by hash and keep their LastUsage at 0, so cross-map reuse
	// still works.
	for (gl_texture_t *t = gl_Textures; t; t = t->next)
	{
		if (!t->TexNum) continue;
		if (t->TexImage.flags & IMAGE_PRESERVE) continue;

		// a texture that this map needs was loaded (or found in the cache) with
		// LastUsage 0 just before this call, so anything with a count above zero is a
		// leftover from an earlier map.  The counter has to be bumped *after* the test:
		// bumping first made the brand new textures of the map that is loading fail it
		// immediately, and the deleted names then came back out of glGenTextures for the
		// next texture that was created - which is how world surfaces ended up sampling
		// the charset
		if (t->LastUsage > 0)
		{
			GL_DeleteTexture (t->TexNum);
			t->TexNum = GLTEX_NONE;
			continue;
		}

		t->LastUsage++;
	}
}
