// vid_probe.cpp -- first-start hardware probe and "recommended" video settings.
//
//   vid_autoconfig     1 (default) probes the machine on the first start, 0 disables it
//   vid_autoconfigured set once the probe has run, so it only ever happens once
//   vid_probe          console command: measure again and re-apply the preset
//
// The probe draws a fixed synthetic workload into a 640x360 offscreen target - a
// fullscreen quad with a texture-fetch loop in the fragment shader, eight times per
// pass, which is roughly the shape of this renderer's load (fill rate, texture fetches,
// overdraw) - and turns the timing into a fill rate in megapixels per second.  That
// number picks a preset, and the preset sets the cvars that actually matter: window
// size, MSAA, anisotropy, dynamic lights, shadows, warp effects and
// the frame cap.
//
// Everything it sets is an ordinary cvar, so the player can change any of it and the
// change sticks: the probe runs once, and only the cvars it owns are touched.

#include "quakedef.h"
#include "gl_quake.h"
#include "winquake.h"
#include <SDL.h>

extern cvar_t	vid_mode, vid_windowed, vid_maxfps, gl_multisample, r_anisotropicfilter,
				r_lightmapstep;


cvar_t	vid_autoconfig ("vid_autoconfig", "1", CVAR_ARCHIVE);
cvar_t	vid_autoconfigured ("vid_autoconfigured", "0", CVAR_ARCHIVE);


#define PROBE_W			640
#define PROBE_H			360
#define PROBE_OVERDRAW	8		// fullscreen quads per pass
#define PROBE_ITERS		8		// texture fetches per pixel
#define PROBE_BUDGET	0.12f	// seconds of drawing to time


static const char *probe_vs =
	"#version 450 core\n"
	"layout (location = 0) in vec2 aPos;\n"
	"layout (location = 1) in vec2 aUV;\n"
	"out vec2 vUV;\n"
	"void main (void) { vUV = aUV; gl_Position = vec4 (aPos, 0.0, 1.0); }\n";

static const char *probe_fs =
	"#version 450 core\n"
	"in vec2 vUV;\n"
	"out vec4 fragColor;\n"
	"uniform sampler2D uTex;\n"
	"uniform int uIters;\n"
	"void main (void)\n"
	"{\n"
	"	vec2 uv = vUV;\n"
	"	vec4 acc = vec4 (0.0);\n"
	"	for (int i = 0 ; i < uIters ; i++)\n"
	"	{\n"
	"		acc += texture (uTex, uv);\n"
	"		uv = fract (uv * 1.0009 + acc.xy * 0.01);\n"
	"	}\n"
	"	fragColor = acc / float (uIters);\n"
	"}\n";


static double probe_time (void)
{
	return (double) SDL_GetPerformanceCounter () / (double) SDL_GetPerformanceFrequency ();
}


static GLuint probe_shader (GLenum type, const char *src)
{
	GLuint sh = glCreateShader (type);

	glShaderSource (sh, 1, &src, NULL);
	glCompileShader (sh);

	GLint ok = 0;
	glGetShaderiv (sh, GL_COMPILE_STATUS, &ok);

	if (!ok)
	{
		char log[1024];

		glGetShaderInfoLog (sh, sizeof (log), NULL, log);
		Con_DPrintf ("probe: %s shader failed: %s\n",
			(type == GL_VERTEX_SHADER) ? "vertex" : "fragment", log);
		glDeleteShader (sh);
		return 0;
	}

	return sh;
}


static GLuint probe_program (void)
{
	GLuint vs = probe_shader (GL_VERTEX_SHADER, probe_vs);
	GLuint fs = probe_shader (GL_FRAGMENT_SHADER, probe_fs);
	GLuint prog = 0;

	if (vs && fs)
	{
		prog = glCreateProgram ();
		glAttachShader (prog, vs);
		glAttachShader (prog, fs);
		glLinkProgram (prog);

		GLint ok = 0;
		glGetProgramiv (prog, GL_LINK_STATUS, &ok);

		if (!ok)
		{
			char log[1024];

			glGetProgramInfoLog (prog, sizeof (log), NULL, log);
			Con_DPrintf ("probe: link failed: %s\n", log);
			glDeleteProgram (prog);
			prog = 0;
		}
	}

	if (vs) glDeleteShader (vs);
	if (fs) glDeleteShader (fs);

	return prog;
}


static GLuint probe_texture (void)
{
	static byte	data[256 * 256 * 4];

	for (int y = 0 ; y < 256 ; y++)
	{
		for (int x = 0 ; x < 256 ; x++)
		{
			byte *p = &data[(y * 256 + x) * 4];

			p[0] = (byte) (x ^ y);
			p[1] = (byte) ((x * 3) & 255);
			p[2] = (byte) ((y * 5) & 255);
			p[3] = 255;
		}
	}

	GLuint tex = 0;

	glGenTextures (1, &tex);
	glBindTexture (GL_TEXTURE_2D, tex);
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
	glGenerateMipmap (GL_TEXTURE_2D);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	return tex;
}


/*
==================
VID_ProbeFillRate

Megapixels per second of shaded, textured, overdrawn output.  0 means the probe could
not run (no framebuffer objects, shader failed), in which case the caller leaves the
settings alone rather than guessing.
==================
*/
static float VID_ProbeFillRate (void)
{
	GLint	savedvp[4], savedfbo, savedprog, savedvao, savedactive;
	bool	savedblend, saveddepth, savedcull;
	float	result = 0.0f;

	glGetIntegerv (GL_VIEWPORT, savedvp);
	glGetIntegerv (GL_FRAMEBUFFER_BINDING, &savedfbo);
	glGetIntegerv (GL_CURRENT_PROGRAM, &savedprog);
	glGetIntegerv (GL_VERTEX_ARRAY_BINDING, &savedvao);
	glGetIntegerv (GL_ACTIVE_TEXTURE, &savedactive);

	savedblend = glIsEnabled (GL_BLEND) != 0;
	saveddepth = glIsEnabled (GL_DEPTH_TEST) != 0;
	savedcull = glIsEnabled (GL_CULL_FACE) != 0;

	GLuint	prog = probe_program ();
	GLuint	tex = prog ? probe_texture () : 0;
	GLuint	fbotex = 0, fboid = 0, vao = 0, vbo = 0;

	if (prog && tex)
	{
		glActiveTexture (GL_TEXTURE1);		// unit 0 is the sampler, don't clobber it
		glGenTextures (1, &fbotex);
		glBindTexture (GL_TEXTURE_2D, fbotex);
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, PROBE_W, PROBE_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

		glGenFramebuffers (1, &fboid);
		glBindFramebuffer (GL_FRAMEBUFFER, fboid);
		glFramebufferTexture2D (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbotex, 0);
		glBindTexture (GL_TEXTURE_2D, 0);		// never leave the target bound while drawing

		if (glCheckFramebufferStatus (GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
		{
			float verts[] =
			{
				-1.0f, -1.0f, 0.0f, 0.0f,	1.0f, -1.0f, 1.0f, 0.0f,	1.0f, 1.0f, 1.0f, 1.0f,
				-1.0f, -1.0f, 0.0f, 0.0f,	1.0f, 1.0f, 1.0f, 1.0f,	-1.0f, 1.0f, 0.0f, 1.0f
			};

			glGenVertexArrays (1, &vao);
			glBindVertexArray (vao);
			glGenBuffers (1, &vbo);
			glBindBuffer (GL_ARRAY_BUFFER, vbo);
			glBufferData (GL_ARRAY_BUFFER, sizeof (verts), verts, GL_STATIC_DRAW);
			glEnableVertexAttribArray (0);
			glVertexAttribPointer (0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), (void *) 0);
			glEnableVertexAttribArray (1);
			glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof (float), (void *) (2 * sizeof (float)));

			glUseProgram (prog);
			glUniform1i (glGetUniformLocation (prog, "uTex"), 0);
			glUniform1i (glGetUniformLocation (prog, "uIters"), PROBE_ITERS);

			glActiveTexture (GL_TEXTURE0);
			glBindTexture (GL_TEXTURE_2D, tex);

			glViewport (0, 0, PROBE_W, PROBE_H);
			glDisable (GL_BLEND);
			glDisable (GL_DEPTH_TEST);
			glDisable (GL_CULL_FACE);
			glClearColor (0.0f, 0.0f, 0.0f, 1.0f);
			glClear (GL_COLOR_BUFFER_BIT);

			// warm up: first pass pulls in the program, the texture and the shader cache
			for (int i = 0 ; i < PROBE_OVERDRAW ; i++)
				glDrawArrays (GL_TRIANGLES, 0, 6);

			glFinish ();

			int		passes = 0;
			double	t0 = probe_time ();
			double	elapsed;

			do
			{
				for (int i = 0 ; i < PROBE_OVERDRAW ; i++)
					glDrawArrays (GL_TRIANGLES, 0, 6);

				glFinish ();		// drivers defer queued work; time only what really ran

				passes++;
				elapsed = probe_time () - t0;
			}
			while (elapsed < PROBE_BUDGET && passes < 20000);

			Con_DPrintf ("probe: %i passes in %.3f s\n", passes, elapsed);
			if (elapsed > 0.0 && passes > 0)
				result = (float) ((double) passes * PROBE_OVERDRAW * PROBE_W * PROBE_H / 1e6 / elapsed);

			glDeleteBuffers (1, &vbo);
			glDeleteVertexArrays (1, &vao);
		}

		glDeleteFramebuffers (1, &fboid);
		glDeleteTextures (1, &fbotex);
	}

	if (tex) glDeleteTextures (1, &tex);
	if (prog) glDeleteProgram (prog);

	// put everything back the way the renderer expects to find it
	glActiveTexture (savedactive);
	glBindFramebuffer (GL_FRAMEBUFFER, (GLuint) savedfbo);
	glUseProgram ((GLuint) savedprog);
	glBindVertexArray ((GLuint) savedvao);
	glViewport (savedvp[0], savedvp[1], savedvp[2], savedvp[3]);

	if (savedblend) glEnable (GL_BLEND); else glDisable (GL_BLEND);
	if (saveddepth) glEnable (GL_DEPTH_TEST); else glDisable (GL_DEPTH_TEST);
	if (savedcull) glEnable (GL_CULL_FACE); else glDisable (GL_CULL_FACE);

	// nothing here should annoy the driver; say so rather than leaving it to surface later
	{
		int errors = 0;
		GLenum err;

		while ((err = glGetError ()) != GL_NO_ERROR && errors < 8)
		{
			Con_DPrintf ("probe: GL error 0x%04x\n", err);
			errors++;
		}
	}

	return result;
}


// what the probe decides between; msaa/aniso are clamped to what the card reports
typedef struct
{
	const char	*name;
	int			msaa, aniso, dynamic, shadows, warp, maxfps, lmstep, wantw, wanth;
} vidpreset_t;

static const vidpreset_t	presets[] =
{
	//            msaa aniso dyn shd warp cap  lmstep  window
	{ "minimum",  0,   1,   0,  0,  0,  60,   16,    640,  480 },
	{ "low",      0,   2,   0,  0,  1,  72,   12,    800,  600 },
	{ "medium",   2,   4,   1,  0,  1, 144,    8,   1280,  720 },
	{ "high",     4,  16,   1,  1,  1, 240,    8,   1600,  900 },
};

#define NUM_PRESETS ((int) (sizeof (presets) / sizeof (presets[0])))


void VID_AutoConfigure (bool force)
{
	if (isDedicated) return;

	if (COM_CheckParm ("-noautoconfig")) return;

	if (!force)
	{
		if (vid_autoconfig.value == 0) return;

		// strictly one time: once vid_autoconfigured is in the config file the probe
		// never runs again, no matter how the game is started
		if (vid_autoconfigured.value != 0) return;

		if (COM_ConfigExisted ())
		{
			// this machine has been set up already (a config file from an older build,
			// or a config.cfg that ships with the game): the settings in it are the
			// player's own, so nothing here gets to replace them.  just remember that
			// the question has been settled, and leave "vid_probe" for a re-measure
			Cvar_Set (&vid_autoconfigured, 1.0f);

			Con_Printf ("Video settings: using the ones already saved (\"vid_probe\" measures this machine)\n");
			return;
		}
	}

	const char	*renderer = (const char *) glGetString (GL_RENDERER);
	const char	*version = (const char *) glGetString (GL_VERSION);
	int			cores = SDL_GetCPUCount ();
	int			ram = SDL_GetSystemRAM ();
	float		fill;

	Con_Printf ("Video probe: measuring this machine (one time)...\n");

	fill = VID_ProbeFillRate ();

	bool soft = renderer && (strstr (renderer, "llvmpipe") || strstr (renderer, "softpipe")
		|| strstr (renderer, "SwiftShader") || strstr (renderer, "Software")
		|| strstr (renderer, "Microsoft Basic Render"));

	int band;

	if (fill <= 0.0f || soft)	band = 0;
	else if (fill < 1200.0f)	band = 1;
	else if (fill < 9000.0f)	band = 2;
	else						band = 3;

	// a slow cpu is its own limit, no matter how fast the card is
	if (cores > 0 && cores <= 2 && band > 1) band = 1;
	if (ram > 0 && ram < 1024 && band > 1) band = 1;

	const vidpreset_t *p = &presets[band];

	// frame cap: follow the refresh rate when the machine can actually reach it
	int cap = p->maxfps;
	SDL_DisplayMode dm;

	if (band >= 2 && SDL_GetCurrentDisplayMode (0, &dm) == 0 && dm.refresh_rate >= 50)
		cap = dm.refresh_rate;

	// msaa has to fit the card
	GLint maxsamples = 0;

	glGetIntegerv (GL_MAX_SAMPLES, &maxsamples);

	int msaa = p->msaa;

	if (msaa > maxsamples) msaa = (maxsamples >= 2) ? 2 : 0;

	// an explicit size on the command line is a request, not a default: leave it alone
	int mode = -1;

	if (!COM_CheckParm ("-width") && !COM_CheckParm ("-height"))
		mode = VID_FindMode (p->wantw, p->wanth);

	if (mode >= 0) Cvar_Set (&vid_mode, (float) mode);

	Cvar_Set (&vid_windowed, 1.0f);
	Cvar_Set (&gl_multisample, (float) msaa);
	Cvar_Set (&r_anisotropicfilter, (float) p->aniso);
	Cvar_Set (&r_dynamic, (float) p->dynamic);
	Cvar_Set (&r_shadows, (float) p->shadows);
	Cvar_Set (&r_waterwarp, (float) p->warp);
	Cvar_Set (&r_lightmapstep, (float) p->lmstep);
	Cvar_Set (&vid_maxfps, (float) cap);
	Cvar_Set (&vid_autoconfigured, 1.0f);

	Con_Printf ("  renderer  : %s\n", renderer ? renderer : "?");
	Con_Printf ("  driver    : %s\n", version ? version : "?");
	Con_Printf ("  cpu       : %i core%s, %i MB ram\n", cores, (cores == 1) ? "" : "s", ram);

	if (fill > 0.0f)
		Con_Printf ("  fill rate : %.1f Mpx/s%s\n", fill,
			soft ? " (software OpenGL driver - this engine wants a real GPU)" : "");
	else	Con_Printf ("  fill rate : not measurable, using the safe preset\n");

	Con_Printf ("  preset    : %s\n", p->name);
	if (mode >= 0)
		Con_Printf ("  window    : mode %i (recommended %ix%i), windowed\n", mode, p->wantw, p->wanth);
	else	Con_Printf ("  window    : left alone (size given on the command line, or no matching mode)\n");

	Con_Printf ("  quality   : %ix msaa, anisotropy %i, dynamic lights %i, shadows %i,"
		" water warp %i, fps cap %i, lightmap step %i\n",
		msaa, p->aniso, p->dynamic, p->shadows, p->warp, cap, p->lmstep);
	Con_Printf ("  these are normal settings - change any of them and they stay changed;"
		" \"vid_probe\" measures again\n");

	// save the result right away.  The probe has now run on this machine, so if the
	// game is killed instead of quit (or the settings file is lost for any other
	// reason) it must not run a second time on the next start
	Host_WriteConfiguration ();
}


void VID_Probe_f (void)
{
	VID_AutoConfigure (true);
}

cmd_t	VID_Probe_f_Cmd ("vid_probe", VID_Probe_f);
