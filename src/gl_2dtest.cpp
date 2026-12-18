// gl_2dtest.cpp -- deterministic 2D regression harness.
//
//   ./bin/glquake -basedir . -windowed -width 640 -height 480 -2dtest
//
// Draws a fixed sequence of HUD-style primitives (strings, pics, fills, alpha pics,
// tiled quads) through exactly the calls the HUD/console use, reads the framebuffer
// back and writes it out as a TGA, then quits.  Because nothing in it depends on the
// game, on time or on a map, two builds of the engine must produce byte-identical
// images - which is how the 2D batching change was verified against the previous
// immediate-mode path.
//
// The image is written unflipped and top-down (row 0 = top of the screen) so that a
// byte compare needs no post-processing.

#include "quakedef.h"
#include "gl_quake.h"

extern int glwidth, glheight;
extern qpic_t *conback;

void Draw_Fill (int x, int y, int w, int h, int c, int alpha);

extern cvar_t scr_screenshotdir, scr_screenshotformat;
void SCR_ScreenShot_f (void);
void Draw_TileClear (int x, int y, int w, int h);
void Draw_AlphaPic (int x, int y, qpic_t *pic, float alpha);
void Draw_Pic (int x, int y, qpic_t *pic);

static void WriteTGATopDown (const char *name, int width, int height, const byte *rgba)
{
	FILE *f = fopen (name, "wb");

	if (!f) return;

	byte header[18];
	memset (header, 0, 18);
	header[2] = 2;						// uncompressed truecolour
	header[12] = width & 255;
	header[13] = (byte) (width >> 8);
	header[14] = height & 255;
	header[15] = (byte) (height >> 8);
	header[16] = 24;
	header[17] = 0x20;					// top-left origin

	fwrite (header, 18, 1, f);

	byte *line = (byte *) malloc (width * 3);

	for (int y = 0; y < height; y++)
	{
		// glReadPixels hands back the bottom row first; write it back top-down
		const byte *src = rgba + (height - 1 - y) * width * 4;

		for (int x = 0; x < width; x++, src += 4)
		{
			line[x * 3 + 0] = src[2];
			line[x * 3 + 1] = src[1];
			line[x * 3 + 2] = src[0];
		}

		fwrite (line, width * 3, 1, f);
	}

	free (line);
	fclose (f);
}


/*
==================
ShotSelfTest

Fills the top half of the screen with one palette colour and the bottom half with
another, takes a screenshot through the user facing command, then reads the file back
and checks where the colours ended up.  glReadPixels returns the bottom row first, so
without the flip in GL_GrabFramebuffer the written image comes out upside down and this
fails - which is the point of it.
==================
*/
static void ShotSelfTest (void)
{
	const int topcolour = 8;
	const int bottomcolour = 200;

	// a clean directory so the file name is predictable
	Sys_mkdir (va ("%s/shottest", com_gamedir));

	for (int i = 0; i < 32; i++)
		remove (va ("%s/shottest/quake%04i.tga", com_gamedir, i));

	char saveddir[64], savedformat[16];

	strncpy (saveddir, scr_screenshotdir.string, sizeof (saveddir) - 1);
	saveddir[sizeof (saveddir) - 1] = 0;
	strncpy (savedformat, scr_screenshotformat.string, sizeof (savedformat) - 1);
	savedformat[sizeof (savedformat) - 1] = 0;

	Cvar_Set (&scr_screenshotdir, "shottest");
	Cvar_Set (&scr_screenshotformat, "tga");

	// top half / bottom half in 2D coordinates (y 0 is the top of the screen)
	Draw_Fill (0, 0, vid.width, vid.height / 2, topcolour, 255);
	Draw_Fill (0, vid.height / 2, vid.width, vid.height - vid.height / 2, bottomcolour, 255);

	GL2D_Flush ();

	SCR_ScreenShot_f ();

	// read the file back and look at the rows
	char name[MAX_OSPATH];

	snprintf (name, sizeof (name), "%s/shottest/quake0000.tga", com_gamedir);

	FILE *f = fopen (name, "rb");
	byte header[18];

	int failures = 0;

	if (!f)
	{
		Con_Printf ("shottest: FAIL (no file %s)\n", name);
		failures++;
	}
	else
	{
		memset (header, 0, sizeof (header));

		if (fread (header, 1, 18, f) != 18)
		{
			Con_Printf ("shottest: FAIL (short header)\n");
			failures++;
		}

		int width = header[12] | (header[13] << 8);
		int height = header[14] | (header[15] << 8);

		// the descriptor must say "top-left origin, 24bpp, uncompressed"
		if (header[2] != 2 || header[16] != 24 || !(header[17] & 0x20))
		{
			Con_Printf ("shottest: FAIL (header 2=%i bpp=%i desc=0x%02x)\n", header[2], header[16], header[17]);
			failures++;
		}

		if (width != glwidth || height != glheight)
		{
			Con_Printf ("shottest: FAIL (size %ix%i, expected %ix%i)\n", width, height, glwidth, glheight);
			failures++;
		}

		// helper: compare one row against a palette colour, in TGA's BGR order
		byte *expected[2];
		long offsets[2];
		byte row[3];

		expected[0] = (byte *) &d_8to24table[topcolour];			// first row of the file
		expected[1] = (byte *) &d_8to24table[bottomcolour];			// last row of the file

		offsets[0] = 18;
		offsets[1] = 18 + (long) (height - 1) * width * 3;

		for (int r = 0; r < 2; r++)
		{
			// sample the middle of the row
			long offset = offsets[r] + (long) (width / 2) * 3;

			if (fseek (f, offset, SEEK_SET) != 0 || fread (row, 1, 3, f) != 3)
			{
				Con_Printf ("shottest: FAIL (short row %i)\n", r);
				failures++;
				continue;
			}

			// the framebuffer colour is written as (R,G,B,A); a 24bpp TGA stores BGR,
			// so byte 0 of the file is byte 2 of the framebuffer pixel
			if (row[0] != expected[r][2] || row[1] != expected[r][1] || row[2] != expected[r][0])
			{
				Con_Printf ("shottest: FAIL (row %s reads %i,%i,%i expected %i,%i,%i)\n",
					r ? "bottom" : "top", row[0], row[1], row[2], expected[r][2], expected[r][1], expected[r][0]);
				failures++;
			}
		}

		fclose (f);
	}

	Cvar_Set (&scr_screenshotdir, saveddir);
	Cvar_Set (&scr_screenshotformat, savedformat);

	Con_Printf ("shottest: %s (%ix%i, top=%i bottom=%i)\n",
		failures ? "FAIL" : "all tests passed", glwidth, glheight, topcolour, bottomcolour);
}


void SCR_2DRegressionTest (void)
{
	int x, y, w, h;

	GL_BeginRendering (&x, &y, &w, &h);

	glViewport (0, 0, glwidth, glheight);
	glDisable (GL_SCISSOR_TEST);
	glClearColor (0.0f, 0.0f, 0.0f, 1.0f);
	glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	// lightmaps are a separate GL path; check that here while a context exists
	GL_LightmapSelfTest ();

	// the normal 2D setup (ortho, flat2d program, blending on)
	GL_Set2D ();

	// anything printed so far may have redrawn the console; start the counters clean
	GL2D_BeginFrame ();

	// 1. a full screen colour fill (colour pass, blending)
	Draw_Fill (0, 0, vid.width, vid.height, 24, 255);

	// 2. a lot of characters: one batch, one draw call after the change
	for (int i = 0; i < 24; i++)
	{
		char line[128];
		sprintf (line, "line %02i: the quick brown fox jumps over 0123456789 wxyz", i);
		Draw_String (8, 8 + i * 8, line);
	}

	// 3. a pic (texture change breaks the batch, then the next string batches again)
	Draw_Pic (8, 208, conback);

	// 4. tiled 2D quad (sub-tile texture coordinates)
	Draw_TileClear (336, 208, 128, 128);

	// 5. alpha pic (BaseColor pass + blending) over the pic
	Draw_AlphaPic (40, 240, conback, 0.5f);

	// 6. text on top of the blended pic - this draws with blending left enabled by the
	//    previous call, exactly like the console does
	Draw_String (48, 400, "abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789");
	Draw_String (48, 408, "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~");

	// 7. a translucent fill (colour pass inside the textured pass)
	Draw_Fill (400, 380, 200, 80, 8, 128);

	// 8. and more text after it
	Draw_String (408, 400, "after the fill pass");

	// 9. a final pic to force another texture change
	Draw_Pic (400, 16, conback);

	GL2D_Flush ();

	// read it back and dump it
	int width = glwidth, height = glheight;
	byte *rgba = (byte *) malloc (width * height * 4);

	if (rgba)
	{
		glPixelStorei (GL_PACK_ALIGNMENT, 1);
		glReadPixels (0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

		WriteTGATopDown (va ("%s/2dtest.tga", com_gamedir), width, height, rgba);

		Con_Printf ("2dtest: %i draw calls (%i 2D, %i quads), image %ix%i\n",
			c_drawcalls_2d + c_drawcalls_3d, c_drawcalls_2d, c_quads_2d, width, height);

		free (rgba);
	}

	// the screenshot path writes its own file, so run it after the scene dump
	ShotSelfTest ();

	Sys_Quit ();
}
