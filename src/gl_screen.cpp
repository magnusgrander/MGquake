// screen.c -- master for refresh, status bar, console, chat, notify, etc

#include "quakedef.h"
#include "gl_quake.h"
#include "gl_quake.h"

/*

background clear
rendering
turtle/net/ram icons
sbar
centerprint / slow centerprint
notify lines
intermission / finale overlay
loading plaque
console
menu

required background clears
required update regions


syncronous draw mode or async
One off screen buffer, with updates either copied or xblited
Need to double buffer?


async draw will require the refresh area to be cleared, because it will be
xblited, but sync draw can just ignore it.

sync
draw

CenterPrint ()
SlowPrint ()
Screen_Update ();
Con_Printf ();

net 
turn off messages option

the refresh is allways rendered, unless the console is full screen


console is:
	notify lines
	half
	full
	

*/


int			glx, gly, glwidth, glheight;

float		scr_con_current;
float		scr_conlines;		// lines of console to display

// timeout when loading plaque is up
#define SCR_DEFTIMEOUT 60
float		scr_timeout;

float		oldscreensize, oldfov, oldconscale, oldhudbgfill;
extern cvar_t		gl_conscale;
cvar_t		scr_viewsize ("viewsize","100", CVAR_ARCHIVE);
cvar_t		scr_fov ("fov","90");	// 10 - 170
cvar_t		scr_fovcompat ("fov_compatible", "1", CVAR_ARCHIVE);
cvar_t		scr_conspeed ("scr_conspeed","3000");
cvar_t		scr_centertime ("scr_centertime","2");
cvar_t		scr_showram ("showram","1");
cvar_t		scr_showturtle ("showturtle","0");
cvar_t		scr_showpause ("showpause","1");
cvar_t		scr_printspeed ("scr_printspeed","20");

cvar_t		scr_screenshotformat ("scr_screenshotformat", "tga", CVAR_ARCHIVE);
cvar_t		scr_screenshotdir ("scr_screenshotdir", "screenshot", CVAR_ARCHIVE);

cvar_t	r_automapshot ("r_automapshot", "0", CVAR_ARCHIVE);

extern	cvar_t	crosshair;

bool	scr_initialized;		// ready to draw

qpic_t		*scr_ram;
qpic_t		*scr_net;
qpic_t		*scr_turtle;

int			clearconsole;
int			clearnotify;

vrect_t		scr_vrect;

bool	scr_disabled_for_loading;
bool	scr_drawloading;
bool	scr_drawmapshot;
float	saved_viewsize = 0;

float		scr_disabled_time;

bool	block_drawing;

void SCR_ScreenShot_f (void);
void HUD_DrawHUD (void);

/*
===============================================================================

CENTER PRINTING

===============================================================================
*/

char		scr_centerstring[1024];
float		scr_centertime_start;	// for slow victory printing
float		scr_centertime_off;
int			scr_center_lines;
int			scr_erase_lines;
int			scr_erase_center;
int			scr_center_width;

/*
==============
SCR_CenterPrint

Called for important messages that should stay in the center of the screen
for a few moments
==============
*/
void SCR_CenterPrint (char *str)
{
	// the server sends a blank centerstring in some places.  this must be el-obscuro bug number 666, as i have
	// no recollection of any references to it anywhere else, whatsoever.  i only noticed it while experimenting
	// with putting a textbox around the center string!
	if (!str[0]) return;

	strncpy (scr_centerstring, str, sizeof (scr_centerstring) - 1);
	scr_centertime_off = scr_centertime.value;
	scr_centertime_start = cl.time;

	// count the number of lines for centering
	scr_center_lines = 1;
	scr_center_width = 0;
	int widthcount = 0;

	while (*str)
	{
		if (*str == '\n')
		{
			scr_center_lines++;

			if (widthcount > scr_center_width) scr_center_width = widthcount;

			widthcount = 0;
		}

		str++;
		widthcount++;
	}

	// single line
	if (widthcount > scr_center_width) scr_center_width = widthcount;
}


void SCR_DrawCenterString (void)
{
	char	*start;
	int		l;
	int		j;
	int		x, y;
	int		remaining;

	// the finale prints the characters one at a time
	if (cl.intermission)
		remaining = scr_printspeed.value * (cl.time - scr_centertime_start);
	else
		remaining = 9999;

	scr_erase_center = 0;
	start = scr_centerstring;

	y = (vid.height - (scr_center_lines * 10)) / 3;

	do
	{
		// scan the width of the line
		for (l = 0; l < 70; l++)
			if (start[l] == '\n' || !start[l])
				break;

		x = (vid.width - l * 8) / 2;

		for (j = 0; j < l; j++, x += 8)
		{
			Draw_Character (x, y, start[j]);
			if (!remaining--)
				return;
		}
			
		y += 10;

		while (*start && *start != '\n')
			start++;

		if (!*start)
			break;

		// skip the \n
		start++;
	} while (1);
}

void SCR_CheckDrawCenterString (void)
{
	if (scr_center_lines > scr_erase_lines)
		scr_erase_lines = scr_center_lines;

	scr_centertime_off -= host_frametime;
	
	if (scr_centertime_off <= 0 && !cl.intermission)
		return;
	if (key_dest != key_game)
		return;

	SCR_DrawCenterString ();
}

//=============================================================================

/*
====================
SCR_CalcFovY
====================
*/
float SCR_CalcFovX (float fov_y, float width, float height)
{
	float   a;
	float   y;

	// bound, don't crash
	if (fov_y < 1) fov_y = 1;
	if (fov_y > 179) fov_y = 179;

	y = height / tan (fov_y / 360 * M_PI);

	a = atan (width / y);

    a = a * 360 / M_PI;

    return a;
}


float SCR_CalcFovY (float fov_x, float width, float height)
{
	float   a;
	float   x;

	// bound, don't crash
	if (fov_x < 1) fov_x = 1;
	if (fov_x > 179) fov_x = 179;

	x = width / tan (fov_x / 360 * M_PI);

	a = atan (height / x);

    a = a * 360 / M_PI;

    return a;
}


/*
=================
SCR_CalcRefdef

Must be called whenever vid changes
Internal use only
=================
*/
extern cvar_t hud_overlay;

static void SCR_CalcRefdef (void)
{
	float		size;
	int		h;
	bool		full = false;

	vid.recalc_refdef = 0;

	// bound viewsize
	if (scr_viewsize.value < 30) Cvar_Set ("viewsize","30");
	if (scr_viewsize.value > 120) Cvar_Set ("viewsize","120");

	// bound field of view
	if (scr_fov.value < 10) Cvar_Set ("fov","10");
	if (scr_fov.value > 170) Cvar_Set ("fov","170");

	// intermission is always full screen
	if (cl.intermission)
		size = 120;
	else
		size = scr_viewsize.value;

	if (size >= 120)
		sb_lines = 0;		// no status bar at all
	else if (size >= 110)
		sb_lines = 24;		// no inventory
	else
		sb_lines = 24 + 16 + 8;

	if (scr_viewsize.value >= 100.0)
	{
		full = true;
		size = 100.0;
	}
	else size = scr_viewsize.value;

	if (cl.intermission)
	{
		full = true;
		size = 100;
		sb_lines = 0;
	}

	// draw HUD as an overlay rather than as a separate component
	if (hud_overlay.value) sb_lines = 0;

	size /= 100.0;

	// bound console scale
	if (gl_conscale.value < 0) Cvar_Set ("gl_conscale", "0");
	if (gl_conscale.value > 1) Cvar_Set ("gl_conscale", "1");

	// recalculate vid.width and vid.height
	vid.width = (glwidth - vid.conwidth) * gl_conscale.value + vid.conwidth;
	vid.height = (glheight - vid.conheight) * gl_conscale.value + vid.conheight;

	h = vid.height - sb_lines;

	r_refdef.vrect.width = vid.width * size;

	if (r_refdef.vrect.width < 96)
	{
		size = 96.0 / r_refdef.vrect.width;
		r_refdef.vrect.width = 96;	// min for icons
	}

	r_refdef.vrect.height = vid.height * size;
	if (r_refdef.vrect.height > vid.height - sb_lines) r_refdef.vrect.height = vid.height - sb_lines;
	if (r_refdef.vrect.height > vid.height) r_refdef.vrect.height = vid.height;

	r_refdef.vrect.x = (vid.width - r_refdef.vrect.width) / 2;

	if (full)
		r_refdef.vrect.y = 0;
	else 
		r_refdef.vrect.y = (h - r_refdef.vrect.height) / 2;

	// x fov is initially the selected value
	r_refdef.fov_x = scr_fov.value;

	if (scr_fov.integer == 90 || !scr_fovcompat.integer)
	{
		// calculate y fov as if the screen was 640 x 432; this ensures that the top and bottom
		// doesn't get clipped off if we have a widescreen display (also keeps the same amount of the viewmodel visible)
		// use 640 x 432 to keep fov_y constant for different values of scr_viewsize too. ;)
		r_refdef.fov_y = SCR_CalcFovY (r_refdef.fov_x, 640, 432);

		// now recalculate fov_x so that it's correctly proportioned for fov_y
		r_refdef.fov_x = SCR_CalcFovX (r_refdef.fov_y, r_refdef.vrect.width, r_refdef.vrect.height);
	}
	else
	{
		// the user wants their own FOV.  this may not be correct in terms of yfov, but it's at least
		// consistent with GLQuake and other engines
		r_refdef.fov_y = SCR_CalcFovY (r_refdef.fov_x, r_refdef.vrect.width, r_refdef.vrect.height);
	}

	scr_vrect = r_refdef.vrect;
}


/*
=================
SCR_SizeUp_f

Keybinding command
=================
*/
void SCR_SizeUp_f (void)
{
	Cvar_Set ("viewsize",scr_viewsize.value+10);
	vid.recalc_refdef = 1;
}


/*
=================
SCR_SizeDown_f

Keybinding command
=================
*/
void SCR_SizeDown_f (void)
{
	Cvar_Set ("viewsize",scr_viewsize.value-10);
	vid.recalc_refdef = 1;
}


//============================================================================

/*
==================
SCR_Init
==================
*/
cmd_t SCR_ScreenShot_f_Cmd ("screenshot", SCR_ScreenShot_f);
cmd_t SCR_SizeUp_f_Cmd ("sizeup", SCR_SizeUp_f);
cmd_t SCR_SizeDown_f_Cmd ("sizedown", SCR_SizeDown_f);

void SCR_Init (void)
{
	scr_ram = Draw_PicFromWad ("ram");
	scr_net = Draw_PicFromWad ("net");
	scr_turtle = Draw_PicFromWad ("turtle");

	scr_initialized = true;
}



/*
==============
SCR_DrawRam
==============
*/
void SCR_DrawRam (void)
{
	if (!scr_showram.value)
		return;

	if (!r_cache_thrash)
		return;

	Draw_Pic (scr_vrect.x+32, scr_vrect.y, scr_ram);
}


/*
==============
SCR_DrawTurtle
==============
*/
void SCR_DrawTurtle (void)
{
	static int	count;
	
	if (!scr_showturtle.value)
		return;

	if (host_frametime < 0.1)
	{
		count = 0;
		return;
	}

	count++;
	if (count < 3)
		return;

	Draw_Pic (scr_vrect.x, scr_vrect.y, scr_turtle);
}

/*
==============
SCR_DrawNet
==============
*/
void SCR_DrawNet (void)
{
	if (realtime - cl.last_received_message < 0.3)
		return;
	if (cls.demoplayback)
		return;

	Draw_Pic (scr_vrect.x+64, scr_vrect.y, scr_net);
}

/*
==============
DrawPause
==============
*/
void SCR_DrawPause (void)
{
	qpic_t	*pic;

	if (!scr_showpause.value)		// turn off for screenshots
		return;

	if (!cl.paused)
		return;

	pic = Draw_CachePic ("gfx/pause.lmp");
	Draw_Pic ( (vid.width - pic->width)/2, 
		(vid.height - 48 - pic->height)/2, pic);
}



/*
==============
SCR_DrawLoading
==============
*/
void SCR_DrawLoading (void)
{
	qpic_t	*pic;

	if (!scr_drawloading)
		return;
		
	pic = Draw_CachePic ("gfx/loading.lmp");
	Draw_Pic ( (vid.width - pic->width)/2, 
		(vid.height - 48 - pic->height)/2, pic);
}



//=============================================================================


/*
==================
SCR_SetUpToDrawConsole
==================
*/
void SCR_SetUpToDrawConsole (void)
{
	Con_CheckResize ();
	
	if (scr_drawloading)
		return;		// never a console with loading plaque
		
// decide on the height of the console
	con_forcedup = !cl.worldmodel || cls.signon != SIGNONS;

	if (con_forcedup)
	{
		scr_conlines = vid.height;		// full screen
		scr_con_current = scr_conlines;
	}
	else if (key_dest == key_console)
		scr_conlines = vid.height/2;	// half screen
	else
		scr_conlines = 0;				// none visible
	
	if (scr_conlines < scr_con_current)
	{
		scr_con_current -= scr_conspeed.value*host_frametime;
		if (scr_conlines > scr_con_current)
			scr_con_current = scr_conlines;

	}
	else if (scr_conlines > scr_con_current)
	{
		scr_con_current += scr_conspeed.value*host_frametime;
		if (scr_conlines < scr_con_current)
			scr_con_current = scr_conlines;
	}

	if (clearconsole++ < vid.numpages)
	{
	}
	else if (clearnotify++ < vid.numpages)
	{
	}
	else
		con_notifylines = 0;
}


/*
==================
SCR_DrawConsole
==================
*/
void SCR_DrawConsole (void)
{
	if (scr_con_current)
	{
		Con_DrawConsole (scr_con_current, true);
		clearconsole = 0;
	}
	else
	{
		if (key_dest == key_game || key_dest == key_message)
			Con_DrawNotify ();	// only draw notify in game
	}
}


/* 
============================================================================== 
 
						SCREEN SHOTS 
 
============================================================================== 
*/ 


#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

// ---------------------------------------------------------------------------
// mapshot render target
// ---------------------------------------------------------------------------

static GLuint mapshot_FBO = 0, mapshot_Color = 0, mapshot_Depth = 0;
static int mapshot_Width = 0, mapshot_Height = 0;


void GL_BeginMapshot (int width, int height)
{
	if (!mapshot_FBO) glGenFramebuffers (1, &mapshot_FBO);

	if (mapshot_Width != width || mapshot_Height != height)
	{
		if (mapshot_Color) glDeleteTextures (1, &mapshot_Color);
		if (mapshot_Depth) glDeleteRenderbuffers (1, &mapshot_Depth);

		glGenTextures (1, &mapshot_Color);
		glBindTexture (GL_TEXTURE_2D, mapshot_Color);
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

		glGenRenderbuffers (1, &mapshot_Depth);
		glBindRenderbuffer (GL_RENDERBUFFER, mapshot_Depth);
		glRenderbufferStorage (GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, width, height);

		glBindFramebuffer (GL_FRAMEBUFFER, mapshot_FBO);
		glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, mapshot_Color, 0);
		glFramebufferRenderbuffer (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, mapshot_Depth);

		if (glCheckFramebufferStatus (GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
			Con_Printf ("GL_BeginMapshot: incomplete framebuffer\n");

		mapshot_Width = width;
		mapshot_Height = height;
	}

	glBindFramebuffer (GL_FRAMEBUFFER, mapshot_FBO);
	glViewport (0, 0, width, height);
}


byte *GL_EndMapshot (int width, int height)
{
	glBindFramebuffer (GL_FRAMEBUFFER, 0);

	byte *rgba = (byte *) malloc (width * height * 4);

	if (!rgba) return NULL;

	glBindFramebuffer (GL_READ_FRAMEBUFFER, mapshot_FBO);
	glPixelStorei (GL_PACK_ALIGNMENT, 1);
	glReadPixels (0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	glBindFramebuffer (GL_READ_FRAMEBUFFER, 0);

	return rgba;
}

static bool GL_WritePNG (char *filename, int width, int height, byte *rgba)
{
	return (stbi_write_png (filename, width, height, 4, rgba, width * 4) != 0);
}


/*
==================
GL_WriteTGA

write the current read buffer out as an uncompressed 24 bit TGA
==================
*/
static bool GL_WriteTGA (char *filename, int width, int height, byte *rgba)
{
	FILE *f = fopen (filename, "wb");

	if (!f) return false;

	// header
	byte header[18];
	memset (header, 0, 18);

	header[2] = 2;								// uncompressed truecolour
	header[12] = width & 255;
	header[13] = width >> 8;
	header[14] = height & 255;
	header[15] = height >> 8;
	header[16] = 24;							// 24 bpp
	header[17] = 0x20;							// top-left origin

	fwrite (header, 18, 1, f);

	// pixel data - TGA wants BGR
	byte *line = (byte *) malloc (width * 3);

	for (int y = 0; y < height; y++)
	{
		byte *src = rgba + y * width * 4;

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

	return true;
}


// grab the current framebuffer contents as RGBA, top row first
static byte *GL_GrabFramebuffer (int width, int height)
{
	// make sure anything the 2D pass has queued has actually been rasterized
	GL2D_Flush ();

	byte *rgba = (byte *) malloc (width * height * 4);

	if (!rgba) return NULL;

	glPixelStorei (GL_PACK_ALIGNMENT, 1);
	glReadPixels (0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

	// GL hands back the bottom row first while both of our writers (TGA with a top-left
	// origin descriptor, and PNG) expect the top row first, so screenshots used to come
	// out upside down.  Flip once here and every consumer gets it right.
	byte *line = (byte *) malloc (width * 4);

	if (line)
	{
		for (int y = 0; y < height / 2; y++)
		{
			byte *top = rgba + (size_t) y * width * 4;
			byte *bottom = rgba + (size_t) (height - 1 - y) * width * 4;

			memcpy (line, top, width * 4);
			memcpy (top, bottom, width * 4);
			memcpy (bottom, line, width * 4);
		}

		free (line);
	}

	return rgba;
}


/* 
================== 
SCR_ScreenShot_f
================== 
*/
void SCR_ScreenShot_f (void) 
{
	char	checkname[MAX_OSPATH];
	int		i;

	// check the screenshot directory
	COM_CheckContentDirectory (&scr_screenshotdir, true);

	// try the screenshot format
	if (scr_screenshotformat.string[0] == '.')
	{
		// allow them to prefix with a '.' but silently remove it if they do
		scr_screenshotformat.string[0] = scr_screenshotformat.string[1];
		scr_screenshotformat.string[1] = scr_screenshotformat.string[2];
		scr_screenshotformat.string[2] = scr_screenshotformat.string[3];
	}

	// truncate the format to 3 chars
	scr_screenshotformat.string[3] = 0;

	// we only write TGA/TGB from here (no D3DX to lean on any more); anything else falls back
	bool writepng = !stricmp (scr_screenshotformat.string, "png");
	bool writetga = !stricmp (scr_screenshotformat.string, "tga");

	if (!writepng && !writetga)
	{
		Con_Printf ("Unimplemented format \"%s\": defaulting to \"tga\"\n", scr_screenshotformat.string);
		Cvar_Set (&scr_screenshotformat, "tga");
		writetga = true;
	}

	// find a file name to save it to 
	for (i = 0; i <= 9999; i++)
	{
		snprintf (checkname, sizeof (checkname), "%s/%s/quake%04i.%s", com_gamedir, scr_screenshotdir.string, i, scr_screenshotformat.string);

		// file doesn't exist
		if (Sys_FileTime (checkname) == -1) break;
	} 

	if (i == 10000) 
	{
		Con_Printf ("SCR_ScreenShot_f: 9999 Screenshots exceeded.\n"); 
		return;
	}

	// a dedicated server has no GL context to read from
	if (isDedicated)
	{
		Con_Printf ("SCR_ScreenShot_f: no screen on a dedicated server\n");
		return;
	}

	// grab the framebuffer (note - this might be the underwater FBO contents if we're underwater)
	byte *rgba = GL_GrabFramebuffer (glwidth, glheight);

	if (!rgba) return;

	bool wrote;

	if (writepng)
	{
		wrote = (GL_WritePNG (checkname, glwidth, glheight, rgba) != 0);
	}
	else wrote = GL_WriteTGA (checkname, glwidth, glheight, rgba);

	free (rgba);

	// report
	if (wrote) Con_Printf ("Wrote %s\n", checkname);
	else Con_Printf ("Failed to write %s\n", checkname);
}


void R_RenderScene (void);
void Draw_InvalidateMapshot (void);
void GL_BeginMapshot (int width, int height);
byte *GL_EndMapshot (int width, int height);
void GL_EndRendering (void);

/*
==================
SCR_Mapshot_f

Renders a plain (no HUD) view of the world into an offscreen buffer, downsamples it
to 128*128 and writes it out.  The D3D version juggled render targets and StretchRect;
we render into an FBO and box-filter the readback.
==================
*/
void SCR_Mapshot_f (char *shotname, bool report, bool overwrite)
{
	char workingname[256];

	// copy the name out so that we can safely modify it (strncpy doesn't terminate a
	// name that is longer than the buffer, and everything below walks the string)
	strncpy (workingname, shotname, 255);
	workingname[255] = 0;

	// ensure that we have some kind of extension on it - anything will do
	COM_DefaultExtension (workingname, ".blah");

	// now put the correct extension on it
	for (int c = strlen (workingname) - 1; c; c--)
	{
		if (workingname[c] == '.')
		{
			// bounded so a pathological name can't run off the end of the buffer
			strncpy (&workingname[c + 1], "tga", sizeof (workingname) - (c + 1) - 1);
			workingname[sizeof (workingname) - 1] = 0;
			break;
		}
	}

	if (!overwrite)
	{
		// check does it exist
		FILE *f = fopen (workingname, "rb");

		if (f)
		{
			fclose (f);
			Con_DPrintf ("Overwrite of \"%s\" prevented\n", workingname);
			return;
		}
	}

	// make viewsize go fullscreen
	float vsv = scr_viewsize.value;
	scr_viewsize.value = 120;

	// go into mapshot mode
	scr_drawmapshot = true;

	// render into an offscreen buffer at full res
	GL_BeginMapshot (glwidth, glheight);

	// do a screen refresh to get rid of any UI/etc
	SCR_UpdateScreen ();

	// grab it and end mapshot mode
	byte *rgba = GL_EndMapshot (glwidth, glheight);

	scr_drawmapshot = false;

	// restore old viewsize
	scr_viewsize.value = vsv;

	if (rgba)
	{
		// box filter down to 128*128, cropping to a square
		static byte final[128 * 128 * 4];
		int srcsize = (glwidth > glheight) ? glheight : glwidth;
		int srcx = (glwidth - srcsize) / 2;
		int srcy = (glheight - srcsize) / 2;

		for (int y = 0; y < 128; y++)
		{
			for (int x = 0; x < 128; x++)
			{
				int sum[4] = {0, 0, 0, 0};
				int x0 = srcx + (x * srcsize) / 128;
				int x1 = srcx + ((x + 1) * srcsize) / 128;
				int y0 = srcy + (y * srcsize) / 128;
				int y1 = srcy + ((y + 1) * srcsize) / 128;

				if (x1 <= x0) x1 = x0 + 1;
				if (y1 <= y0) y1 = y0 + 1;

				for (int sy = y0; sy < y1; sy++)
				{
					byte *src = rgba + ((glheight - 1 - sy) * glwidth + x0) * 4;

					for (int sx = x0; sx < x1; sx++, src += 4)
					{
						sum[0] += src[0];
						sum[1] += src[1];
						sum[2] += src[2];
						sum[3] += src[3];
					}
				}

				int count = (x1 - x0) * (y1 - y0);
				byte *dest = &final[(y * 128 + x) * 4];

				dest[0] = sum[0] / count;
				dest[1] = sum[1] / count;
				dest[2] = sum[2] / count;
				dest[3] = 255;
			}
		}

		GL_WriteTGA (workingname, 128, 128, final);

		free (rgba);

		// invalidate the cached mapshot
		Draw_InvalidateMapshot ();

		// done
		if (report) Con_Printf ("Wrote mapshot \"%s\"\n", workingname);
	}
}


void SCR_Mapshot_cmd (void)
{
	if (!cl.worldmodel) return;
	if (cls.state != ca_connected) return;

	// first ensure we have a "maps" directory
	Sys_mkdir (va ("%s/maps", com_gamedir));

	// now take the mapshot; this is user initiated so always report and overwrite
	SCR_Mapshot_f (va ("%s/%s", com_gamedir, cl.worldmodel->name), true, true);
}


cmd_t Mapshot_Cmd ("mapshot", SCR_Mapshot_cmd);


//=============================================================================


/*
===============
SCR_BeginLoadingPlaque

================
*/
void SCR_SetTimeout (float timeout)
{
	scr_timeout = timeout;
}

void SCR_BeginLoadingPlaque (void)
{
	S_StopAllSounds (true);

	if (cls.state != ca_connected) return;
	if (cls.signon != SIGNONS) return;

	// redraw with no console and the loading plaque
	Con_ClearNotify ();
	scr_centertime_off = 0;
	scr_con_current = 0;

	// switch viewsize to 120
	// (value was saved out in SCR_CalcRefdef)
	saved_viewsize = scr_viewsize.value;
	Cvar_Set (&scr_viewsize, 120);

	scr_drawloading = true;
	SCR_UpdateScreen ();
	scr_drawloading = false;

	scr_disabled_for_loading = true;
	scr_disabled_time = realtime;
	SCR_SetTimeout (SCR_DEFTIMEOUT);
}


/*
===============
SCR_EndLoadingPlaque

================
*/
void SCR_EndLoadingPlaque (void)
{
	scr_disabled_for_loading = false;
	Con_ClearNotify ();

	// restore viewsize
	if (saved_viewsize) Cvar_Set (&scr_viewsize, saved_viewsize);
}

//=============================================================================

char	*scr_notifystring;
bool	scr_drawdialog;
int		scr_modallines;

void SCR_DrawNotifyString (void)
{
	char	*start;
	int		l;
	int		j;
	int		x, y;

	start = scr_notifystring;

	y = (vid.height - (scr_modallines * 10)) / 3;

	// draw y/n prompt
	Draw_String ((vid.width - 56) / 2, y, "Confirm");
	Draw_String ((vid.width - (strlen (DIVIDER_LINE) * 8)) / 2, y + 15, DIVIDER_LINE);

	y += 30;

	do
	{
		// scan the width of the line
		for (l = 0; l < 70; l++)
			if (start[l] == '\n' || !start[l])
				break;

		x = (vid.width - l * 8) / 2;

		for (j = 0; j < l; j++, x += 8)
			Draw_Character (x, y, start[j]);

		y += 10;

		while (*start && *start != '\n')
			start++;

		if (!*start) break;

		start++;		// skip the \n
	} while (1);

	// draw y/n prompt
	Draw_String ((vid.width - 40) / 2, y, "[Y/N]");
}


/*
==================
SCR_ModalMessage

Displays a text string in the center of the screen and waits for a Y or N
keypress.  
==================
*/
int SCR_ModalMessage (char *text)
{
	if (cls.state == ca_dedicated)
		return true;

	scr_modallines = 1;

	// count the number of lines
	for (int i = 0; ; i++)
	{
		// end
		if (text[i] == 0) break;

		// add a line
		if (text[i] == '\n') scr_modallines++;
	}

	// add extra lines for stuff around it
	scr_modallines += 4;

	scr_notifystring = text;

	// draw a fresh screen
	scr_drawdialog = true;
	SCR_UpdateScreen ();
	scr_drawdialog = false;

	S_ClearBuffer ();		// so dma doesn't loop current sound

	do
	{
		key_count = -1;		// wait for a key down and up
		Sys_SendKeyEvents ();
	} while (key_lastpress != 'y' && key_lastpress != 'n' && key_lastpress != K_ESCAPE);

	SCR_UpdateScreen ();

	return key_lastpress == 'y';
}


//=============================================================================

/*
===============
SCR_BringDownConsole

Brings the console down and fades the palettes back to normal
================
*/
void SCR_BringDownConsole (void)
{
	int		i;
	
	scr_centertime_off = 0;
	
	for (i=0 ; i<20 && scr_conlines != scr_con_current ; i++)
		SCR_UpdateScreen ();

	cl.cshifts[0].percent = 0;		// no area contents palette on next frame
	VID_SetPalette (host_basepal);
}

void SCR_TileClear (void)
{
	if (r_refdef.vrect.x > 0)
	{
		// left
		Draw_TileClear
		(
			0,
			0,
			r_refdef.vrect.x,
			vid.height - sb_lines
		);

		// right
		Draw_TileClear
		(
			r_refdef.vrect.x + r_refdef.vrect.width,
			0, 
			vid.width - r_refdef.vrect.x + r_refdef.vrect.width, 
			vid.height - sb_lines
		);
	}

	if (r_refdef.vrect.y > 0)
	{
		// top
		Draw_TileClear
		(
			r_refdef.vrect.x,
			0, 
			r_refdef.vrect.x + r_refdef.vrect.width, 
			r_refdef.vrect.y
		);

		// bottom
		Draw_TileClear
		(
			r_refdef.vrect.x,
			r_refdef.vrect.y + r_refdef.vrect.height, 
			r_refdef.vrect.width, 
			vid.height - sb_lines - (r_refdef.vrect.height + r_refdef.vrect.y)
		);
	}
}

/*
==================
SCR_UpdateScreen

This is called every frame, and can also be called explicitly to flush
text to the screen.

WARNING: be very careful calling this from elsewhere, because the refresh
needs almost the entire 256k of stack space!
==================
*/
void M_Draw (void);
void HUD_IntermissionOverlay (void);
void HUD_FinaleOverlay (void);

// ---------------------------------------------------------------------------
// headless test harness hook (-shot <frames> [<name>]): render, grab a few frames,
// write them out and quit.  Used by tools/run_headless.sh to verify the renderer.
// ---------------------------------------------------------------------------
extern int host_shotframes;
extern char host_shotname[MAX_QPATH];

extern int r_lightmap_uploads;
extern int r_lightmap_texels;


void SCR_UpdateScreen (void)
{
	if (block_drawing) return;

	// frames the console and notify text are redrawn for (was 2 + gl_triplebuffer, default 1)
	vid.numpages = 3;

	if (scr_disabled_for_loading)
	{
		if (realtime - scr_disabled_time > scr_timeout)
		{
			scr_disabled_for_loading = false;

			if (scr_timeout >= SCR_DEFTIMEOUT) Con_Printf ("load failed.\n");
		}
		else return;
	}

	// not initialized yet
	if (!scr_initialized || !con_initialized || !vid_initialized) return;

	// begin rendering; get the size of the refresh window and set up for the render
	// this is also used for lost device recovery mode
	GL_BeginRendering (&glx, &gly, &glwidth, &glheight);


	// determine size of refresh window
	if (oldfov != scr_fov.value)
	{
		oldfov = scr_fov.value;
		vid.recalc_refdef = true;
	}

	if (oldconscale != gl_conscale.value)
	{
		oldconscale = gl_conscale.value;
		vid.recalc_refdef = true;
	}

	if (oldscreensize != scr_viewsize.value)
	{
		oldscreensize = scr_viewsize.value;
		vid.recalc_refdef = true;
	}

	if (oldhudbgfill != hud_overlay.value)
	{
		oldhudbgfill = hud_overlay.value;
		vid.recalc_refdef = true;
	}

	if (vid.recalc_refdef) SCR_CalcRefdef ();

	// do 3D refresh drawing, and then update the screen
	SCR_SetUpToDrawConsole ();
	
	V_RenderView ();

	GL_Set2D ();

	// draw any areas not covered by the refresh
	SCR_TileClear ();

	if (scr_drawdialog)
	{
		HUD_DrawHUD ();
		Draw_FadeScreen ();
		SCR_DrawNotifyString ();
	}
	else if (scr_drawloading)
	{
		SCR_DrawLoading ();
		// removed because it looks WRONG
		// HUD_DrawHUD ();
	}
	else if (cl.intermission == 1 && key_dest == key_game)
	{
		HUD_IntermissionOverlay ();
	}
	else if (cl.intermission == 2 && key_dest == key_game)
	{
		HUD_FinaleOverlay ();
		SCR_CheckDrawCenterString ();
	}
	else if (!scr_drawmapshot)
	{
		SCR_DrawRam ();
		SCR_DrawNet ();
		SCR_DrawTurtle ();
		SCR_DrawPause ();
		SCR_CheckDrawCenterString ();
		HUD_DrawHUD ();
		SCR_DrawConsole ();	
		M_Draw ();
	}

	V_UpdatePalette ();

	if (host_shotframes)
	{
		static int shotcount = 0;

		// don't count the screen updates that happen while the engine is still setting
		// itself up (loading plaques, console output during init) - a shot of frame N
		// should be N frames of the game, not N updates of the boot sequence
		if (cls.state == ca_connected && cls.signon == SIGNONS && ++shotcount == host_shotframes)
		{
			SCR_ScreenShot_f ();

			// rename to the requested name so the harness knows what it got
			if (host_shotname[0])
			{
				char from[MAX_OSPATH], to[MAX_OSPATH];

				sprintf (from, "%s/%s/quake0000.tga", com_gamedir, scr_screenshotdir.string);
				sprintf (to, "%s/%s", com_gamedir, host_shotname);

				rename (from, to);
			}

			Con_Printf ("shot at frame %i\n", shotcount);
			Sys_Quit ();
		}
	}

	// the 2D pass is batched; submit it here so the counters below are complete (the
	// flush in GL_EndRendering is then a no-op)
	GL2D_Flush ();

	if (r_speeds.value)
		Con_Printf ("%i draws: %i 3D, %i 2D (%i quads), %i lightmap uploads (%i texels)\n",
			c_drawcalls_3d + c_drawcalls_2d, c_drawcalls_3d, c_drawcalls_2d, c_quads_2d,
			r_lightmap_uploads, r_lightmap_texels);

	glUseProgram (0);

	GL_EndRendering ();

	// take a mapshot on entry to the map, unless one already exists
	// unless we're already in mapshot mode, in which case we'll have an infinite loop!!!
	if (r_automapshot.value && r_framecount == 5 && !scr_drawmapshot)
	{
		// first ensure we have a "maps" directory
		Sys_mkdir (va ("%s/maps", com_gamedir));

		// now take the mapshot; don't overwrite if one is already there
		SCR_Mapshot_f (va ("%s/%s", com_gamedir, cl.worldmodel->name), false, false);
	}
}

