// vid_gl.cpp -- SDL2 window + OpenGL 4.5 core context, video modes, palette and gamma
//
// Replacement for d3d_vidnt.cpp.  The Direct3D device setup, mode enumeration and
// device-lost recovery all disappear; the mode list comes from SDL and the context is
// created once and then only resized, so GL objects survive a vid_restart.

#include "quakedef.h"
#include "winquake.h"
#include "gl_quake.h"
#include "gl_quake.h"

#include "glad.h"

// global video state
viddef_t	vid;
unsigned	d_8to24table[256];

bool		vid_initialized = false;
bool		vid_canalttab = false;
bool		DDActive = true;
bool		scr_skipupdate = false;
bool		ActiveApp = true;
bool		Minimized = false;
bool		mouseinitialized = false;

SDL_Window		*vid_Window = NULL;
SDL_GLContext	 vid_GLContext = NULL;

modestate_t	modestate = MS_UNINIT;

int window_center_x, window_center_y, window_x, window_y, window_width, window_height;

unsigned int uiWheelMessage = 0;

// video cvars
cvar_t		vid_mode ("vid_mode", "666", CVAR_ARCHIVE);
cvar_t		vid_windowed ("vid_windowed", "0", CVAR_ARCHIVE);
cvar_t		vid_wait ("vid_wait", "0");
cvar_t		vid_maxfps ("vid_maxfps", "0", CVAR_ARCHIVE);	// 0 = uncapped; vsync still applies
cvar_t		v_gamma ("gamma", "1", CVAR_ARCHIVE);
cvar_t		r_gamma ("r_gamma", "1", CVAR_ARCHIVE);
cvar_t		g_gamma ("g_gamma", "1", CVAR_ARCHIVE);
cvar_t		b_gamma ("b_gamma", "1", CVAR_ARCHIVE);
cvar_t		r_anisotropicfilter ("gl_texture_anisotropy", "16", CVAR_ARCHIVE);

int			gl_maxanisotropy = 1;

/*
================================================================================

VIDEO MODES

================================================================================
*/

typedef struct glmode_s
{
	int		width, height, bpp, refreshrate;
	bool	windowed;
	int		modenum;

	char	desc[64];

	struct glmode_s *next;
} glmode_t;

glmode_t	*gl_ModeList = NULL;
int			gl_NumModes = 0;

glmode_t	gl_CurrentMode;
glmode_t	gl_DesktopMode;

static void VID_AddMode (int width, int height, int bpp, int refreshrate, bool windowed)
{
	// don't add duplicates of the same resolution
	for (glmode_t *mode = gl_ModeList; mode; mode = mode->next)
		if (mode->width == width && mode->height == height && mode->windowed == windowed)
			return;

	glmode_t *mode = (glmode_t *) Heap_QMalloc (sizeof (glmode_t));

	mode->width = width;
	mode->height = height;
	mode->bpp = bpp;
	mode->refreshrate = refreshrate;
	mode->windowed = windowed;
	mode->modenum = gl_NumModes++;

	if (windowed)
		Q_strcpy (mode->desc, "Desktop");
	else mode->desc[0] = 0;

	// append (keeping the list ordered)
	if (!gl_ModeList)
	{
		gl_ModeList = mode;
	}
	else
	{
		glmode_t *m = gl_ModeList;

		while (m->next) m = m->next;
		m->next = mode;
	}
}


// the screen sizes we offer.  the driver usually reports dozens of modes, most of them
// duplicates of these at some odd refresh rate; a short list is all anyone needs
static const struct { int width, height; } commonmodes[] =
{
	{ 640, 480 },
	{ 800, 600 },
	{ 1024, 768 },
	{ 1280, 720 },
	{ 1366, 768 },
	{ 1600, 900 },
	{ 1920, 1080 },
	{ 2560, 1440 },
	{ 3840, 2160 }
};


void VID_EnumerateModes (void)
{
	glmode_t *mode, *next;

	// clear the old list
	for (mode = gl_ModeList; mode; mode = next)
	{
		next = mode->next;
		Heap_QFreeFull (mode);
	}

	gl_ModeList = NULL;
	gl_NumModes = 0;

	// desktop mode - always first, so "Desktop" is the default choice
	SDL_DisplayMode desktop;

	if (SDL_GetDesktopDisplayMode (0, &desktop) != 0)
		Sys_Error ("Couldn't get desktop display mode: %s", SDL_GetError ());

	gl_DesktopMode.width = desktop.w;
	gl_DesktopMode.height = desktop.h;
	gl_DesktopMode.refreshrate = desktop.refresh_rate;
	gl_DesktopMode.bpp = SDL_BITSPERPIXEL (desktop.format);
	gl_DesktopMode.windowed = true;

	VID_AddMode (gl_DesktopMode.width, gl_DesktopMode.height, gl_DesktopMode.bpp, gl_DesktopMode.refreshrate, true);

	// the common resolutions that actually fit on this display, largest last
	for (int i = 0; i < (int) (sizeof (commonmodes) / sizeof (commonmodes[0])); i++)
	{
		if (commonmodes[i].width > desktop.w || commonmodes[i].height > desktop.h) continue;
		if (commonmodes[i].width == desktop.w && commonmodes[i].height == desktop.h) continue;

		VID_AddMode (commonmodes[i].width, commonmodes[i].height, 32, desktop.refresh_rate, false);
	}
}


// how the selected mode should be presented
typedef enum
{
	PRESENT_WINDOW,			// a normal window at the mode's size
	PRESENT_BORDERLESS,		// fullscreen at the desktop resolution (window is just the size of the screen)
	PRESENT_FULLSCREEN		// a real mode switch to the mode's size
} presentmode_t;


static presentmode_t VID_PresentMode (glmode_t *mode)
{
	// "windowed" in the mode list means the desktop entry; the vid_windowed cvar turns
	// every entry into a plain window instead
	if (vid_windowed.integer) return PRESENT_WINDOW;

	return mode->windowed ? PRESENT_BORDERLESS : PRESENT_FULLSCREEN;
}


/*
==============
VID_FindMode

Index of the mode whose size and shape are closest to want_w x want_h, or -1 if the
mode list is empty.  Used by the startup probe to pick a window size.
==============
*/
int VID_FindMode (int want_w, int want_h)
{
	int			best = -1;
	double		bestcost = 0.0;
	double		wantratio = (double) want_w / (double) want_h;

	for (glmode_t *mode = gl_ModeList ; mode ; mode = mode->next)
	{
		double sizecost = fabs (log ((double) mode->width / (double) want_w));
		double atiocost = fabs (log (((double) mode->width / (double) mode->height) / wantratio));
		double cost = sizecost + atiocost * 3.0;		// shape matters more than a few pixels

		if (best < 0 || cost < bestcost)
		{
			best = mode->modenum;
			bestcost = cost;
		}
	}

	return best;
}


static void VID_DescribeModes_f (void)
{
	int count = 0;

	for (glmode_t *mode = gl_ModeList; mode; mode = mode->next, count++)
	{
		Con_Printf ("%3i: %4i x %4i (%s)%s\n",
			count, mode->width, mode->height, mode->desc,
			(mode->width == glwidth && mode->height == glheight) ? " <current>" : "");
	}
}


static void VID_DescribeCurrentMode_f (void)
{
	Con_Printf ("%i x %i %s\n", glwidth, glheight, modestate == MS_WINDOWED ? "(windowed)" : "(fullscreen)");
}


static void VID_NumModes_f (void)
{
	Con_Printf ("%i modes\n", gl_NumModes);
}


/*
================================================================================

GAMMA

================================================================================
*/

static int Video_AdjustGamma (float gammaval, int baseval)
{
	int inf = 255 * pow ((float) ((baseval + 0.5) / 255.5), (float) gammaval) + 0.5;

	return BYTE_CLAMP (inf);
}


void VID_ApplyGamma (void)
{
	if (!vid_Window) return;

	Uint16 ramp[3][256];

	for (int i = 0; i < 256; i++)
	{
		// adjust each component, then the master
		int r = Video_AdjustGamma (r_gamma.value, i);
		int g = Video_AdjustGamma (g_gamma.value, i);
		int b = Video_AdjustGamma (b_gamma.value, i);

		r = Video_AdjustGamma (v_gamma.value, r);
		g = Video_AdjustGamma (v_gamma.value, g);
		b = Video_AdjustGamma (v_gamma.value, b);

		ramp[0][i] = (Uint16) (BYTE_CLAMP (r) * 257);
		ramp[1][i] = (Uint16) (BYTE_CLAMP (g) * 257);
		ramp[2][i] = (Uint16) (BYTE_CLAMP (b) * 257);
	}

	// this fails harmlessly on backends that can't change the ramp
	SDL_SetWindowGammaRamp (vid_Window, ramp[0], ramp[1], ramp[2]);
}


static void VID_CheckGamma (void)
{
	static int oldvgamma = 0;
	static int oldrgamma = 0;
	static int oldggamma = 0;
	static int oldbgamma = 0;

	if ((int) (v_gamma.value * 100) == oldvgamma &&
		(int) (r_gamma.value * 100) == oldrgamma &&
		(int) (g_gamma.value * 100) == oldggamma &&
		(int) (b_gamma.value * 100) == oldbgamma)
		return;

	oldvgamma = (int) (v_gamma.value * 100);
	oldrgamma = (int) (r_gamma.value * 100);
	oldggamma = (int) (g_gamma.value * 100);
	oldbgamma = (int) (b_gamma.value * 100);

	VID_ApplyGamma ();
}


/*
================================================================================

WINDOW / CONTEXT

================================================================================
*/

static void VID_RemoveWindow (void)
{
	if (vid_GLContext)
	{
		SDL_GL_DeleteContext (vid_GLContext);
		vid_GLContext = NULL;
	}

	if (vid_Window)
	{
		SDL_DestroyWindow (vid_Window);
		vid_Window = NULL;
	}
}


cvar_t gl_multisample ("gl_multisample", "0", CVAR_ARCHIVE);

static bool VID_CreateWindow (glmode_t *mode)
{
	// ask for the buffer we actually need before the window (and so the context) exists,
	// otherwise the depth buffer can end up missing and nothing will pass the depth test
	SDL_GL_SetAttribute (SDL_GL_DOUBLEBUFFER, 1);
	SDL_GL_SetAttribute (SDL_GL_RED_SIZE, 8);
	SDL_GL_SetAttribute (SDL_GL_GREEN_SIZE, 8);
	SDL_GL_SetAttribute (SDL_GL_BLUE_SIZE, 8);
	SDL_GL_SetAttribute (SDL_GL_ALPHA_SIZE, 8);
	SDL_GL_SetAttribute (SDL_GL_DEPTH_SIZE, 24);
	SDL_GL_SetAttribute (SDL_GL_STENCIL_SIZE, 8);

	// the renderer is GL 4.5 core only (#version 450 core shaders, no fixed-function path),
	// so ask for exactly that: a driver that can't provide it fails here with a clear message
	SDL_GL_SetAttribute (SDL_GL_CONTEXT_MAJOR_VERSION, 4);
	SDL_GL_SetAttribute (SDL_GL_CONTEXT_MINOR_VERSION, 5);
	SDL_GL_SetAttribute (SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

	// multisampling, if the user asked for it
	if (gl_multisample.value > 1)
	{
		SDL_GL_SetAttribute (SDL_GL_MULTISAMPLEBUFFERS, 1);
		SDL_GL_SetAttribute (SDL_GL_MULTISAMPLESAMPLES, gl_multisample.integer);
	}
	else
	{
		SDL_GL_SetAttribute (SDL_GL_MULTISAMPLEBUFFERS, 0);
		SDL_GL_SetAttribute (SDL_GL_MULTISAMPLESAMPLES, 0);
	}

	Uint32 flags = SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN;

	switch (VID_PresentMode (mode))
	{
	case PRESENT_BORDERLESS: flags |= SDL_WINDOW_FULLSCREEN_DESKTOP; break;
	case PRESENT_FULLSCREEN: flags |= SDL_WINDOW_FULLSCREEN; break;
	default: break;
	}

	vid_Window = SDL_CreateWindow
	(
		"MGQuake (ModdableGame OpenGL 4.5)",
		SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
		mode->width, mode->height,
		flags
	);

	if (!vid_Window)
	{
		Con_Printf ("VID_CreateWindow: %s\n", SDL_GetError ());
		return false;
	}

	vid_GLContext = SDL_GL_CreateContext (vid_Window);

	if (!vid_GLContext)
	{
		Con_Printf ("VID_CreateWindow: no OpenGL 4.5 core context, the renderer needs one: %s\n", SDL_GetError ());
		SDL_DestroyWindow (vid_Window);
		vid_Window = NULL;
		return false;
	}

	SDL_GL_MakeCurrent (vid_Window, vid_GLContext);

	if (!gladLoadGLLoader ((GLADloadproc) SDL_GL_GetProcAddress))
	{
		Con_Printf ("VID_CreateWindow: failed to load OpenGL functions\n");
		return false;
	}

	// SDL refuses anything older on its own, but the shaders need 4.5: check what we actually got
	{
		GLint major = 0, minor = 0;
		glGetIntegerv (GL_MAJOR_VERSION, &major);
		glGetIntegerv (GL_MINOR_VERSION, &minor);
		if (major * 10 + minor < 45)
		{
			Con_Printf ("VID_CreateWindow: OpenGL %i.%i is too old, 4.5 core is needed\n", major, minor);
			return false;
		}
	}

	// a missing depth buffer means the depth test silently rejects everything, so say so
	{
		GLint depthbits = 0, stencilbits = 0;

		glGetFramebufferAttachmentParameteriv (GL_FRAMEBUFFER, GL_DEPTH, GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthbits);
		glGetFramebufferAttachmentParameteriv (GL_FRAMEBUFFER, GL_STENCIL, GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &stencilbits);

		if (depthbits < 16)
			Con_Printf ("WARNING: the window has only a %i bit depth buffer\n", depthbits);
	}

	return true;
}


void VID_UpdateWindowStatus (void)
{
	window_center_x = window_width / 2;
	window_center_y = window_height / 2;

	IN_UpdateClipCursor ();
}


static void VID_SetConSize (int modewidth, int modeheight)
{
	// adjust conwidth and conheight to match the mode aspect
	// they should be the same aspect as the mode, with width never less than 640 and
	// height never less than 480
	vid.conheight = 480;
	vid.conwidth = 480 * modewidth / modeheight;

	if (vid.conwidth < 640)
	{
		vid.conwidth = 640;
		vid.conheight = vid.conwidth * modeheight / modewidth;
	}

	vid.width = vid.conwidth;
	vid.height = vid.conheight;
}


void VID_SetMode (int modenum)
{
	glmode_t *mode = gl_ModeList;
	int count = 0;

	for (; mode; mode = mode->next, count++)
		if (count == modenum) break;

	if (!mode) mode = gl_ModeList;

	// suspend stuff that could mess us up while resizing
	bool temp = scr_disabled_for_loading;
	scr_disabled_for_loading = true;

	CDAudio_Pause ();

	if (!vid_Window)
	{
		// first time through: create the window and the GL context
		if (!VID_CreateWindow (mode))
			Sys_Error ("VID_SetMode: couldn't create the window/context");
	}
	else
	{
		// keep the context (and therefore every GL object) alive; just resize.
		// leave fullscreen first, otherwise SDL ignores the new window size
		SDL_SetWindowFullscreen (vid_Window, 0);

		SDL_SetWindowSize (vid_Window, mode->width, mode->height);
		SDL_SetWindowPosition (vid_Window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

		switch (VID_PresentMode (mode))
		{
		case PRESENT_BORDERLESS: SDL_SetWindowFullscreen (vid_Window, SDL_WINDOW_FULLSCREEN_DESKTOP); break;
		case PRESENT_FULLSCREEN: SDL_SetWindowFullscreen (vid_Window, SDL_WINDOW_FULLSCREEN); break;
		default: break;
		}
	}

	int drawable_w = mode->width, drawable_h = mode->height;

	SDL_GL_GetDrawableSize (vid_Window, &drawable_w, &drawable_h);

	glmode_t saved = gl_CurrentMode;
	UNUSED (saved);

	gl_CurrentMode = *mode;
	gl_CurrentMode.width = drawable_w;
	gl_CurrentMode.height = drawable_h;

	modestate = mode->windowed ? MS_WINDOWED : MS_FULLDIB;

	glx = 0;
	gly = 0;
	glwidth = drawable_w;
	glheight = drawable_h;

	window_x = 0;
	window_y = 0;
	window_width = glwidth;
	window_height = glheight;

	// max anisotropy
	GLfloat maxaniso = 1;
	glGetFloatv (0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &maxaniso);
	gl_maxanisotropy = (int) maxaniso;

	VID_SetConSize (glwidth, glheight);
	VID_UpdateWindowStatus ();

	if (!vid_initialized)
	{
		// first time: report what we got
		Con_Printf ("\nVideo: %s\n", glGetString (GL_RENDERER));
		Con_Printf ("OpenGL %s, GLSL %s\n\n", glGetString (GL_VERSION), glGetString (GL_SHADING_LANGUAGE_VERSION));
	}

	// apply the requested swap interval
	SDL_GL_SetSwapInterval (vid_wait.integer ? 1 : 0);

	// restore the messy-uppy stuff
	CDAudio_Resume ();
	scr_disabled_for_loading = temp;

	// discard any stale input state from the mode switch
	ClearAllStates ();

	vid.recalc_refdef = 1;
}


// the mode that is currently applied to the window; VID_CheckChanges compares these
// against the cvars and rebuilds the window when they differ
static int vid_appliedmode = -1;
static int vid_appliedwindowed = -1;

// mode chosen by -width/-height (if any).  config.cfg is exec'd again after the video
// system is up and would otherwise put the archived vid_mode back, so the command line
// gets to win once
static bool vid_cmdlineforce = false;
static int vid_cmdlinemode = -1;
static int vid_cmdlinewindowed = 0;
static bool vid_cmdlinechecked = false;


void VID_Restart (void)
{
	int want = vid_mode.integer;

	Con_DPrintf ("VID_Restart: mode %i, windowed %i\n", want, vid_windowed.integer);

	VID_EnumerateModes ();
	VID_SetMode (want);

	// re-upload everything that lives on the GPU
	GL_ReloadAssets ();

	VID_SetPalette (host_basepal);
	Cvar_Set (&vid_mode, (float) (gl_CurrentMode.modenum));

	vid_appliedmode = gl_CurrentMode.modenum;
	vid_appliedwindowed = vid_windowed.integer;
}


void VID_SetDefaultMode (void)
{
	if (vid_initialized) VID_SetMode (gl_CurrentMode.modenum);
}


void VID_Shutdown (void)
{
	if (vid_initialized)
	{
		vid_canalttab = false;

		GL_Shutdown ();

		vid_initialized = false;

		VID_RemoveWindow ();

		AppActivate (false, false);
	}
}


/*
================================================================================

PALETTE

================================================================================
*/

int VID_PaletteHack (int in)
{
	// bilinear filtering can result in a LOT of lost detail and brightness, so
	// here we hack the palette to *kinda* restore it.
	int out = in;
	int temp = in * in;

	temp /= 512;
	out += temp;

	return BYTE_CLAMP (out);
}


void VID_SetPalette (unsigned char *palette)
{
	byte	*pal = palette;
	unsigned r, g, b;
	unsigned v;
	unsigned short i;

	// 8 8 8 encoding, 0xAARRGGBB (the palette texture uses it as GL_BGRA directly)
	for (i = 0; i < 256; i++)
	{
		r = VID_PaletteHack (pal[0]);
		g = VID_PaletteHack (pal[1]);
		b = VID_PaletteHack (pal[2]);
		pal += 3;

		v = (255u << 24) + (r << 16) + (g << 8) + (b << 0);
		d_8to24table[i] = v;
	}

	// correct alpha colour to avoid pink fringes
	d_8to24table[255] = 0;

	// the 16 bit table is only used by a couple of code paths that mirror the
	// software renderer; keep it consistent anyway
	if (vid.colormap16)
	{
		for (i = 0; i < 256; i++)
		{
			r = VID_PaletteHack (palette[i * 3 + 0]);
			g = VID_PaletteHack (palette[i * 3 + 1]);
			b = VID_PaletteHack (palette[i * 3 + 2]);

			vid.colormap16[i] = (unsigned short) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
		}
	}

	// push the new palette into any texture that is palette based
	GL_PaletteChanged ();
}


static void VID_CheckPaletteParams (unsigned char *pal)
{
	int i;

	if ((i = COM_CheckParm ("-gamma")) == 0)
		return;

	v_gamma.value = Q_atof (com_argv[i + 1]);
}


/*
================================================================================

INIT / PRESENT

================================================================================
*/

void D3D_VidInit (byte *palette);

void VID_Init (byte *palette)
{
	// bring up the video subsystem before touching any display state
	if (SDL_InitSubSystem (SDL_INIT_VIDEO) != 0)
		Sys_Error ("VID_Init: %s", SDL_GetError ());

	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong (*((int *) vid.colormap + 2048));

	VID_CheckPaletteParams (palette);
	VID_SetPalette (palette);

	vid_canalttab = true;
	vid_initialized = true;

	// enumerate and pick a mode
	VID_EnumerateModes ();

	// command line: -window / -width / -height
	int mode = 0;

	if ((COM_CheckParm ("-width")) || (COM_CheckParm ("-height")))
	{
		int w = COM_CheckParm ("-width") ? Q_atoi (com_argv[COM_CheckParm ("-width") + 1]) : 640;
		int h = COM_CheckParm ("-height") ? Q_atoi (com_argv[COM_CheckParm ("-height") + 1]) : 480;

		// -width/-height asks for a window of that size, so don't go fullscreen behind it
		Cvar_Set (&vid_windowed, 1);

		glmode_t *found = NULL;

		for (glmode_t *m = gl_ModeList; m; m = m->next, mode++)
			if (m->width == w && m->height == h) { found = m; break; }

		if (!found)
		{
			// not an offered mode - add it as a windowed mode
			VID_AddMode (w, h, 32, 0, true);
			mode = gl_NumModes - 1;
		}
	}
	else if (vid_mode.integer < gl_NumModes)
	{
		mode = vid_mode.integer;
	}

	VID_SetMode (mode);

	Cvar_Set (&vid_mode, (float) gl_CurrentMode.modenum);

	vid_appliedmode = gl_CurrentMode.modenum;
	vid_appliedwindowed = vid_windowed.integer;

	if ((COM_CheckParm ("-width")) || (COM_CheckParm ("-height")))
	{
		vid_cmdlineforce = true;
		vid_cmdlinemode = gl_CurrentMode.modenum;
		vid_cmdlinewindowed = vid_windowed.integer;
	}

	// now that we have a context, build the renderer's GPU side
	GL_Init ();

	// the screen size list can only be filled in once we know what the display can do,
	// so this part of the video menu is added after the mode list exists
	Menu_VideoBuild ();
}


// the host still calls this name; there's no Direct3D left to initialise
void D3D_VidInit (byte *palette)
{
	VID_Init (palette);
}


/*
================
VID_UpdateDrawableSize

keep glwidth/glheight (and the 2D console resolution) in step with the actual
drawable size
================
*/
void VID_UpdateDrawableSize (void)
{
	if (!vid_Window) return;

	int w = 0, h = 0;

	SDL_GL_GetDrawableSize (vid_Window, &w, &h);

	if (w <= 0 || h <= 0) return;
	if (w == glwidth && h == glheight) return;

	glwidth = w;
	glheight = h;

	window_width = w;
	window_height = h;

	VID_SetConSize (glwidth, glheight);
	VID_UpdateWindowStatus ();

	// console and 2D layout depend on vid.width/height
	Con_CheckResize ();
	vid.recalc_refdef = true;

	GL_ReloadAssets ();
}


void VID_CheckChanges (void)
{
	// called once per frame from the host: applies gamma changes and new screen sizes
	VID_CheckGamma ();

	if (!vid_initialized) return;

	// -width/-height override the vid_mode/vid_windowed that config.cfg restores; veto
	// that once, on the first frame after the config files have been read
	if (vid_cmdlineforce && !vid_cmdlinechecked)
	{
		vid_cmdlinechecked = true;

		if ((int) vid_mode.value != vid_cmdlinemode || vid_windowed.integer != vid_cmdlinewindowed)
		{
			Cvar_Set (&vid_mode, (float) vid_cmdlinemode);
			Cvar_Set (&vid_windowed, (float) vid_cmdlinewindowed);
			return;
		}
	}

	// the menu and the console only write cvars, so this is where a new screen size (or
	// a switch between windowed and fullscreen) actually reaches the window
	if ((int) vid_mode.value == vid_appliedmode && vid_windowed.integer == vid_appliedwindowed) return;

	VID_Restart ();
}


void VID_UpdateWindowStatus_OnMove (void)
{
	if (vid_Window)
		SDL_GetWindowPosition (vid_Window, &window_x, &window_y);

	VID_UpdateWindowStatus ();
}


/*
================================================================================

VIDEO MENU

================================================================================
*/

#include "menu_common.h"

char **menu_videomodes = NULL;
int menu_videomodenum = 0;

char **menu_anisotropicmodes = NULL;
int menu_anisonum = 0;

extern cvar_t gl_conscale;
extern cvar_t scr_fov;
extern cvar_t scr_fovcompat;

int Menu_VideoCustomDraw (int y)
{
	glmode_t *mode;
	int nummodes;


	// ensure videomode num is valid
	for (mode = gl_ModeList, nummodes = 0; mode; mode = mode->next, nummodes++)
	{
		if (menu_videomodenum == nummodes)
		{
			// store to vid_mode cvar
			vid_mode.value = nummodes;
			Cvar_Set (&vid_mode, vid_mode.value);
			goto do_aniso;
		}
	}

	// invalid mode in vid_mode so force it to the current mode
	for (mode = gl_ModeList, nummodes = 0; mode; mode = mode->next, nummodes++)
	{
		if (mode->width == glwidth && mode->height == glheight)
		{
			menu_videomodenum = vid_mode.value = nummodes;
			Cvar_Set (&vid_mode, vid_mode.value);
			break;
		}
	}

do_aniso:
	// no anisotropic filtering available
	if (gl_maxanisotropy < 2) return y;

	// store the selected anisotropic filter into the r_aniso cvar
	for (int af = 1, i = 0; ; i++, af <<= 1)
	{
		if (i == menu_anisonum)
		{
			Con_DPrintf ("Setting r_anisotropicfilter to %i\n", af);
			Cvar_Set (&r_anisotropicfilter, af);
			break;
		}
	}

	return y;
}


void Menu_VideoCustomEnter (void)
{
	// take it from the vid_mode cvar
	menu_videomodenum = (int) vid_mode.value;

	int real_aniso;

	// no anisotropic filtering available
	if (gl_maxanisotropy < 2) return;

	// get the real value from the cvar - users may enter any old crap manually!!!
	for (real_aniso = 1; real_aniso < r_anisotropicfilter.value; real_aniso <<= 1);

	// clamp it
	if (real_aniso < 1) real_aniso = 1;
	if (real_aniso > gl_maxanisotropy) real_aniso = gl_maxanisotropy;

	// store it back
	Cvar_Set (&r_anisotropicfilter, real_aniso);

	// now derive the menu entry from it
	for (int i = 0, af = 1; ; i++, af <<= 1)
	{
		if (af == real_aniso)
		{
			menu_anisonum = i;
			break;
		}
	}
}


void Menu_VideoBuild (void)
{
	glmode_t *mode;
	int nummodes;

	// get the number of modes
	for (mode = gl_ModeList, nummodes = 0; mode; mode = mode->next, nummodes++);

	// add 1 for terminating NULL
	menu_videomodes = (char **) Heap_QMalloc ((nummodes + 1) * sizeof (char *));

	// now write them in - short labels, the list is only the common screen sizes
	for (mode = gl_ModeList, nummodes = 0; mode; mode = mode->next, nummodes++)
	{
		menu_videomodes[nummodes] = (char *) Heap_QMalloc (64);

		if (mode->desc[0])
			snprintf (menu_videomodes[nummodes], 64, "%i x %i (%s)", mode->width, mode->height, mode->desc);
		else snprintf (menu_videomodes[nummodes], 64, "%i x %i", mode->width, mode->height);

		// select current mode
		if (mode->width == gl_CurrentMode.width && mode->height == gl_CurrentMode.height)
			menu_videomodenum = nummodes;
	}

	// terminate with NULL
	menu_videomodes[nummodes] = NULL;



	menu_Video.AddOption (new CQMenuCustomDraw (Menu_VideoCustomDraw));
	menu_Video.AddOption (new CQMenuTitle ("Screen Size"));
	menu_Video.AddOption (new CQMenuSpinControl ("Size", &menu_videomodenum, menu_videomodes));
	menu_Video.AddOption (new CQMenuCvarToggle ("Windowed", &vid_windowed, 0, 1));

	// add the rest of the options to ensure that they're kept in order
	menu_Video.AddOption (new CQMenuSpacer ());
	menu_Video.AddOption (new CQMenuTitle ("Configure Video Options"));
	menu_Video.AddOption (new CQMenuCvarSlider ("HUD Size", &scr_viewsize, 30, 120, 10));
	menu_Video.AddOption (new CQMenuCvarSlider ("Console Size", &gl_conscale, 1, 0, 0.1));

	if (gl_maxanisotropy > 1)
	{
		// count the number of modes available
		for (int i = 1, m = 1; ; i++, m *= 2)
		{
			if (m == gl_maxanisotropy)
			{
				menu_anisotropicmodes = (char **) Heap_QMalloc ((i + 1) * sizeof (char *));

				for (int n = 0, f = 1; n < i; n++, f *= 2)
				{
					menu_anisotropicmodes[n] = (char *) Heap_QMalloc (32);

					if (f == 1)
						Q_strcpy (menu_anisotropicmodes[n], "Off");
					else snprintf (menu_anisotropicmodes[n], 32, "%i x Filtering", f);
				}

				menu_anisotropicmodes[i] = NULL;
				break;
			}
		}

		menu_Video.AddOption (new CQMenuSpinControl ("Anisotropic Filter", &menu_anisonum, menu_anisotropicmodes));
	}

	menu_Video.AddOption (new CQMenuCvarSlider ("Field of View", &scr_fov, 10, 170, 5));
	menu_Video.AddOption (new CQMenuCvarToggle ("Compatible FOV", &scr_fovcompat, 0, 1));
	menu_Video.AddOption (new CQMenuTitle ("Brightness Controls"));
	menu_Video.AddOption (new CQMenuCvarSlider ("Master", &v_gamma, 1.75, 0.25, 0.05));
	menu_Video.AddOption (new CQMenuCvarSlider ("Red", &r_gamma, 1.75, 0.25, 0.05));
	menu_Video.AddOption (new CQMenuCvarSlider ("Green", &g_gamma, 1.75, 0.25, 0.05));
	menu_Video.AddOption (new CQMenuCvarSlider ("Blue", &b_gamma, 1.75, 0.25, 0.05));
}


/*
================================================================================

COMMANDS

================================================================================
*/

static void VID_VidRestart_f (void)
{
	Cvar_Set (&vid_mode, (float) vid_mode.integer);
	VID_Restart ();
}

static void VID_DescribeMode_f (void)
{
	int mode = (int) vid_mode.value;
	int count = 0;

	for (glmode_t *m = gl_ModeList; m; m = m->next, count++)
	{
		if (count == mode)
		{
			Con_Printf ("%i x %i (%s)\n", m->width, m->height, m->desc);
			return;
		}
	}

	Con_Printf ("Invalid mode\n");
}

cmd_t VID_DescribeModes_f_Cmd ("vid_describemodes", VID_DescribeModes_f);
cmd_t VID_NumModes_f_Cmd ("vid_nummodes", VID_NumModes_f);
cmd_t VID_DescribeCurrentMode_f_Cmd ("vid_describecurrentmode", VID_DescribeCurrentMode_f);
cmd_t VID_DescribeMode_f_Cmd ("vid_describemode", VID_DescribeMode_f);
cmd_t VID_VidRestart_f_Cmd ("vid_restart", VID_VidRestart_f);
