// gl_shader.cpp -- GL context, shader programs, matrices and render state
//
// Replaces d3d_hlsl.cpp (effect loading), d3d_state.cpp (state blocks) and the
// device/matrix-stack parts of d3d_vidnt.cpp.  The eight .fx files become GLSL
// programs; the pass structure inside each .fx survives as a uniform (`uMode`) so the
// callers keep selecting the same passes they always did.

#include "quakedef.h"
#include "winquake.h"
#include "gl_quake.h"
#include "gl_batchcore.h"

extern cvar_t gl_cull;
extern bool r_automap;

#include <cstddef>

// ---------------------------------------------------------------------------
// programs
// ---------------------------------------------------------------------------

Shader *sh_Brush = NULL;
Shader *sh_InstancedBrush = NULL;
Shader *sh_Liquid = NULL;
Shader *sh_Alias = NULL;
Shader *sh_Flat2D = NULL;
Shader *sh_Sprite = NULL;
Shader *sh_Particle = NULL;
Shader *sh_Underwater = NULL;
Shader *sh_Sky = NULL;

static bool gl_ProgramsInitialized = false;

// ---------------------------------------------------------------------------
// buffers / vertex arrays
// ---------------------------------------------------------------------------

GLuint gl_VAO_World = 0;
GLuint gl_VAO_PosStCol = 0;

GLuint gl_VBO_World = 0;
GLuint gl_VBO_PosStCol = 0;

int gl_WorldVerts = 0;

// ---------------------------------------------------------------------------
// matrices
// ---------------------------------------------------------------------------

glm::mat4 gl_ViewMatrix (1.0f);
glm::mat4 gl_ProjMatrix (1.0f);
glm::mat4 gl_WorldMatrix (1.0f);
glm::mat4 gl_ModelMatrix (1.0f);
glm::mat4 gl_OrthoMatrix (1.0f);

glm::vec3 XVECTOR (1, 0, 0);
glm::vec3 YVECTOR (0, 1, 0);
glm::vec3 ZVECTOR (0, 0, 1);

static glm::mat4 gl_MatrixStack[32];
static int gl_MatrixStackDepth = 0;


void GL_LoadIdentity (void)
{
	gl_WorldMatrix = glm::mat4 (1.0f);
}


void GL_PushMatrix (void)
{
	if (gl_MatrixStackDepth == 31)
		Sys_Error ("GL_PushMatrix: stack overflow");

	gl_MatrixStack[gl_MatrixStackDepth++] = gl_WorldMatrix;
}


void GL_PopMatrix (void)
{
	if (gl_MatrixStackDepth == 0)
		Sys_Error ("GL_PopMatrix: stack underflow");

	gl_WorldMatrix = gl_MatrixStack[--gl_MatrixStackDepth];
}


void GL_LoadMatrix (const glm::mat4 &m)
{
	gl_WorldMatrix = m;
}


void GL_TranslateLocal (float x, float y, float z)
{
	gl_WorldMatrix = glm::translate (gl_WorldMatrix, glm::vec3 (x, y, z));
}


void GL_RotateAxisLocal (const glm::vec3 &axis, float radians)
{
	gl_WorldMatrix = glm::rotate (gl_WorldMatrix, radians, axis);
}


void GL_ScaleLocal (float x, float y, float z)
{
	gl_WorldMatrix = glm::scale (gl_WorldMatrix, glm::vec3 (x, y, z));
}


glm::mat4 GL_ModelViewProj (void)
{
	return gl_ProjMatrix * gl_ViewMatrix * gl_WorldMatrix;
}


void GL_SetMVP (Shader *sh, const char *name)
{
	if (sh) sh->set_mat4 (name, GL_ModelViewProj ());
}


void GL_Set2DMVP (Shader *sh, const char *name)
{
	// a new 2D matrix means a new batch
	GL2D_Flush ();

	if (sh) sh->set_mat4 (name, gl_OrthoMatrix * gl_WorldMatrix);
}


// ---------------------------------------------------------------------------
// state
//
// Core GL has no state blocks and no alpha test; the tiny state cache below gives
// the same *semantics* as d3d_EnableAlphaTest / d3d_EnableAlphaBlend / the D3D render
// state calls the old code made directly.
// ---------------------------------------------------------------------------

static bool gl_AlphaBlend = false;
static bool gl_DepthWrite = true;
static bool gl_DepthTest = true;
static GLenum gl_DepthFunc = GL_LEQUAL;
static int gl_CullMode = 1;			// 0 = none, 1 = back, 2 = front
static bool gl_FrontFaceCW = true;


void GL_SetAlphaBlend (bool enable)
{
	if (gl_AlphaBlend == enable) return;
	gl_AlphaBlend = enable;

	if (enable)
	{
		glEnable (GL_BLEND);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	else
	{
		glDisable (GL_BLEND);
	}
}


void GL_SetDepthWrite (bool enable)
{
	if (gl_DepthWrite == enable) return;
	gl_DepthWrite = enable;
	glDepthMask (enable ? GL_TRUE : GL_FALSE);
}


void GL_SetDepthTest (bool enable)
{
	if (gl_DepthTest == enable) return;
	gl_DepthTest = enable;

	if (enable) glEnable (GL_DEPTH_TEST);
	else glDisable (GL_DEPTH_TEST);
}


bool GL_DepthTestEnabled (void)
{
	return gl_DepthTest;
}


void GL_SetDepthFunc (GLenum func)
{
	if (gl_DepthFunc == func) return;
	gl_DepthFunc = func;
	glDepthFunc (func);
}


void GL_SetCull (int mode)
{
	gl_CullMode = mode;

	if (mode == 0)
	{
		glDisable (GL_CULL_FACE);
		return;
	}

	glEnable (GL_CULL_FACE);
	glCullFace (mode == 2 ? GL_FRONT : GL_BACK);
}


// ---------------------------------------------------------------------------
// programs
// ---------------------------------------------------------------------------

typedef struct shaderdef_s
{
	Shader	**prog;
	const char *vert;
	const char *frag;
} shaderdef_t;

static char gl_shaderFailure[128];	// first program that failed to build, for the error message

// Shader sources: a loose file next to the executable (or the working directory) wins,
// so a fixed shader can be dropped in without touching the game data; otherwise the
// engine's search path (game dir or a pak) is used.  The loose file is tried first and
// silently, because COM_LoadTempFile reports every miss on the console and a normal
// install would print eighteen "can't find shaders/..." lines before falling back.
static bool GL_ReadShaderSource (const char *name, std::string &out)
{
	char path[256];
	snprintf (path, sizeof (path), "shaders/%s", name);

	out.clear ();

	FILE *f = fopen (path, "rb");
	if (f)
	{
		char buf[4096];
		size_t n;

		while ((n = fread (buf, 1, sizeof (buf), f)) > 0)
			out.append (buf, n);

		fclose (f);
	}

	if (!out.empty ())
		return true;

	byte *data = COM_LoadTempFile (path);	// NUL-terminated, copied out at once
	if (data)
	{
		out = (const char *) data;
		return !out.empty ();
	}

	return false;
}

// Builds one program in place. If anything fails the previously built program stays in use.
static bool GL_BuildProgram (Shader *sh, const char *vert, const char *frag)
{
	std::string vsrc, fsrc;

	if (!GL_ReadShaderSource (vert, vsrc) || !GL_ReadShaderSource (frag, fsrc))
	{
		Con_Printf ("GLSL %s / %s: missing or empty (looked under shaders/ in the game path and the working directory)\n", vert, frag);
		if (!gl_shaderFailure[0]) snprintf (gl_shaderFailure, sizeof (gl_shaderFailure), "%s / %s", vert, frag);
		return false;
	}

	if (!sh->LoadSources (vsrc, fsrc))
	{
		Con_Printf ("GLSL %s / %s failed:\n%s\n", vert, frag, sh->errorLog.c_str ());
		if (!gl_shaderFailure[0]) snprintf (gl_shaderFailure, sizeof (gl_shaderFailure), "%s / %s", vert, frag);
		return false;
	}

	// sampler units are fixed per program, so they are set once after every successful build
	sh->Use ();
	if (sh->loc ("baseMap") >= 0)  sh->set_int ("baseMap", 0);
	if (sh->loc ("lightMap") >= 0) sh->set_int ("lightMap", 1);
	if (sh->loc ("lumaMap") >= 0)  sh->set_int ("lumaMap", (sh == sh_Brush) ? 2 : 1);	// brush has a lightmap and a luma map
	return true;
}

// Builds all nine programs. Returns false if any of them failed; the others are still updated.
static bool GL_BuildAllPrograms (void)
{
	shaderdef_t defs[] =
	{
		{ &sh_Brush,          "brush.vert",          "brush.frag" },
		{ &sh_InstancedBrush, "instancedbrush.vert", "instancedbrush.frag" },
		{ &sh_Liquid,         "liquid.vert",         "liquid.frag" },
		{ &sh_Alias,          "alias.vert",          "alias.frag" },
		{ &sh_Flat2D,         "flat2d.vert",         "flat2d.frag" },
		{ &sh_Sprite,         "sprite.vert",         "sprite.frag" },
		{ &sh_Particle,       "particle.vert",       "particle.frag" },
		{ &sh_Underwater,     "underwater.vert",     "underwater.frag" },
		{ &sh_Sky,            "sky.vert",            "sky.frag" }
	};

	gl_shaderFailure[0] = 0;
	bool ok = true;

	for (int i = 0; i < (int) (sizeof (defs) / sizeof (defs[0])); i++)
	{
		if (!*defs[i].prog)
			*defs[i].prog = new Shader ();

		if (!GL_BuildProgram (*defs[i].prog, defs[i].vert, defs[i].frag))
			ok = false;
	}

	glUseProgram (0);
	return ok;
}

void GL_InitPrograms (void)
{
	if (GL_BuildAllPrograms ())
	{
		gl_ProgramsInitialized = true;
		return;
	}

	// there is no fallback rendering path, so a shader that doesn't build stops the start-up
	if (!gl_ProgramsInitialized)
		Sys_Error ("GL_InitPrograms: %s did not build, the GLSL errors are in the console", gl_shaderFailure);
}

static void GL_ReloadShaders_f (void)
{
	if (!gl_ProgramsInitialized)
	{
		Con_Printf ("shaders are not initialised yet\n");
		return;
	}

	if (GL_BuildAllPrograms ())
		Con_Printf ("shaders reloaded\n");
	else
		Con_Printf ("shader reload failed (%s): the programs that built are updated, the others keep their previous version\n", gl_shaderFailure);
}

// registered at file scope, the same way the other engine commands are added
cmd_t GL_ReloadShaders_Cmd ("gl_reloadshaders", GL_ReloadShaders_f);


void GL_ShutdownPrograms (void)
{
	Shader **programs[] = { &sh_Brush, &sh_InstancedBrush, &sh_Liquid, &sh_Alias, &sh_Flat2D, &sh_Sprite, &sh_Particle, &sh_Underwater, &sh_Sky };

	for (int i = 0; i < 9; i++)
	{
		if (!*programs[i]) continue;

		glDeleteProgram ((*programs[i])->id ());
		delete *programs[i];
		*programs[i] = NULL;
	}

	gl_ProgramsInitialized = false;
}


// ---------------------------------------------------------------------------
// 2D batching
//
// One streaming buffer, filled from a CPU staging array and submitted with a single
// glDrawArrays each time a batch has to break.  The ring is orphaned once per frame
// (and again if it runs out), so a flush never waits on the GPU.
// ---------------------------------------------------------------------------

#define GL2D_MAX_VERTS	16384							// 6 verts per quad
#define GL2D_MAX_BYTES	(GL2D_MAX_VERTS * (int) sizeof (posstcolvert_t))

static GLuint gl_VBO_2D = 0;
static GLuint gl_VAO_2D = 0;

static posstcolvert_t gl_2DVerts[GL2D_MAX_VERTS];
static int gl_2DNumVerts = 0;
static int gl_2DWriteOfs = 0;							// in verts, into the GPU ring

static int gl_2DCurMode = -1;
static glm::vec4 gl_2DCurColor (0.0f);

int c_drawcalls_3d = 0;
int c_drawcalls_2d = 0;
int c_quads_2d = 0;


void GL2D_Flush (void)
{
	if (!gl_2DNumVerts) return;

	// A flush can be triggered from inside a 3D draw (GL_DrawDynamic/GL_DrawStaticWorld
	// guard vertex buffer recycling by flushing first), where a different program is
	// already bound.  Draw with the flat 2D program - its own uniforms still hold the 2D
	// MVP, because 3D code only ever sets uniforms on its own programs - and put the
	// caller's program back afterwards.
	GLint saved = 0;

	glGetIntegerv (GL_CURRENT_PROGRAM, &saved);

	bool switched = false;

	if (sh_Flat2D && (GLuint) saved != sh_Flat2D->id ())
	{
		sh_Flat2D->Use ();
		switched = true;
	}

	int bytes = gl_2DNumVerts * (int) sizeof (posstcolvert_t);

	glBindVertexArray (gl_VAO_2D);
	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_2D);

	// out of room in what's left of the ring - orphan it and start again
	if (gl_2DWriteOfs + gl_2DNumVerts > GL2D_MAX_VERTS)
	{
		glBufferData (GL_ARRAY_BUFFER, GL2D_MAX_BYTES, NULL, GL_STREAM_DRAW);
		gl_2DWriteOfs = 0;
	}

	glBufferSubData (GL_ARRAY_BUFFER, (GLintptr) gl_2DWriteOfs * (GLintptr) sizeof (posstcolvert_t), bytes, gl_2DVerts);
	glDrawArrays (GL_TRIANGLES, gl_2DWriteOfs, gl_2DNumVerts);

	gl_2DWriteOfs += gl_2DNumVerts;
	gl_2DNumVerts = 0;

	if (switched) glUseProgram ((GLuint) saved);

	c_drawcalls_2d++;
}


void GL2D_BeginFrame (void)
{
	// safety net - a batch should never survive a frame boundary
	GL2D_Flush ();

	gl_2DWriteOfs = 0;
	gl_2DNumVerts = 0;

	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_2D);
	glBufferData (GL_ARRAY_BUFFER, GL2D_MAX_BYTES, NULL, GL_STREAM_DRAW);

	c_drawcalls_3d = 0;
	c_drawcalls_2d = 0;
	c_quads_2d = 0;
}


void GL2D_SetMode (int mode)
{
	if (mode == gl_2DCurMode) return;

	GL2D_Flush ();

	gl_2DCurMode = mode;

	if (sh_Flat2D) sh_Flat2D->set_int ("uMode", mode);
}


void GL2D_SetColor (const glm::vec4 &color)
{
	// the "uMode 2" pass multiplies by BaseColor, so this is part of the batch key
	if (memcmp (&color, &gl_2DCurColor, sizeof (glm::vec4)) == 0) return;

	GL2D_Flush ();

	gl_2DCurColor = color;

	if (sh_Flat2D) sh_Flat2D->set_vec4 ("BaseColor", color);
}


void GL2D_SetTexture (gltexture_t tex)
{
	// GL_BindTexture is cache driven; if unit 0 already has this texture we can keep
	// batching (this is what makes a string of characters a single draw call)
	if (GL_GetBoundTexture (0) == tex) return;

	GL2D_Flush ();

	GL_BindTexture (0, tex);
}


void GL2D_AddQuad (const posstcolvert_t *v)
{
	if (gl_2DNumVerts + GL2D_VERTS_PER_QUAD > GL2D_MAX_VERTS) GL2D_Flush ();

	// a triangle fan of 4 verts becomes the two triangles the driver would have made
	GL2D_ExpandQuad (v, &gl_2DVerts[gl_2DNumVerts]);

	gl_2DNumVerts += GL2D_VERTS_PER_QUAD;

	c_quads_2d++;
}


// ---------------------------------------------------------------------------
// vertex arrays
// ---------------------------------------------------------------------------

static void GL_SetupVAO_PosStCol (GLuint vao, GLuint vbo)
{
	glBindVertexArray (vao);
	glBindBuffer (GL_ARRAY_BUFFER, vbo);

	// posstcolvert_t: xyz[3], st[2], color (RGBA bytes)
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, xyz));

	glEnableVertexAttribArray (1);
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, st));

	glEnableVertexAttribArray (2);
	glVertexAttribPointer (2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof (posstcolvert_t), (void *) offsetof (posstcolvert_t, color));

	glBindVertexArray (0);
}


static void GL_SetupVAO_World (GLuint vao, GLuint vbo)
{
	glBindVertexArray (vao);
	glBindBuffer (GL_ARRAY_BUFFER, vbo);

	// brushvert_t: xyz[3], st[2], lm[2], normal[3], saxis[3], taxis[3]
	glEnableVertexAttribArray (0);
	glVertexAttribPointer (0, 3, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, xyz));

	glEnableVertexAttribArray (1);
	glVertexAttribPointer (1, 2, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, st));

	glEnableVertexAttribArray (2);
	glVertexAttribPointer (2, 2, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, lm));

	glEnableVertexAttribArray (3);
	glVertexAttribPointer (3, 3, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, normal));

	glEnableVertexAttribArray (4);
	glVertexAttribPointer (4, 3, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, saxis));

	glEnableVertexAttribArray (5);
	glVertexAttribPointer (5, 3, GL_FLOAT, GL_FALSE, sizeof (brushvert_t), (void *) offsetof (brushvert_t, taxis));

	glBindVertexArray (0);
}




static void GL_InitVertexArrays (void)
{
	// tear down anything from a previous init
	if (gl_VBO_World) glDeleteBuffers (1, &gl_VBO_World);
	if (gl_VBO_PosStCol) glDeleteBuffers (1, &gl_VBO_PosStCol);
	if (gl_VBO_2D) glDeleteBuffers (1, &gl_VBO_2D);
	if (gl_UBO_DLights) glDeleteBuffers (1, &gl_UBO_DLights);

	if (gl_VAO_World) glDeleteVertexArrays (1, &gl_VAO_World);
	if (gl_VAO_PosStCol) glDeleteVertexArrays (1, &gl_VAO_PosStCol);
	if (gl_VAO_2D) glDeleteVertexArrays (1, &gl_VAO_2D);

	glGenVertexArrays (1, &gl_VAO_World);
	glGenVertexArrays (1, &gl_VAO_PosStCol);
	glGenVertexArrays (1, &gl_VAO_2D);

	glGenBuffers (1, &gl_VBO_World);
	glGenBuffers (1, &gl_VBO_PosStCol);
	glGenBuffers (1, &gl_VBO_2D);

	// dynamic light block on binding point 0, refreshed by GL_UpdateDynamicLightBlock each frame
	glGenBuffers (1, &gl_UBO_DLights);
	glBindBuffer (GL_UNIFORM_BUFFER, gl_UBO_DLights);
	glBufferData (GL_UNIFORM_BUFFER, sizeof (dlightblock_t), NULL, GL_DYNAMIC_DRAW);
	glBindBufferBase (GL_UNIFORM_BUFFER, 0, gl_UBO_DLights);
	glBindBuffer (GL_UNIFORM_BUFFER, 0);

	GL_SetupVAO_World (gl_VAO_World, gl_VBO_World);
	GL_SetupVAO_PosStCol (gl_VAO_PosStCol, gl_VBO_PosStCol);
	GL_SetupVAO_PosStCol (gl_VAO_2D, gl_VBO_2D);

	// 2D batch state starts empty
	gl_2DNumVerts = 0;
	gl_2DWriteOfs = 0;
	gl_2DCurMode = -1;
	gl_2DCurColor = glm::vec4 (0.0f);

	glBindBuffer (GL_ARRAY_BUFFER, gl_VBO_2D);
	glBufferData (GL_ARRAY_BUFFER, GL2D_MAX_BYTES, NULL, GL_STREAM_DRAW);

	gl_WorldVerts = 0;
}


// ---------------------------------------------------------------------------
// dynamic geometry
// ---------------------------------------------------------------------------

static GLuint GL_BufferForVAO (GLuint vao)
{

	return gl_VBO_PosStCol;
}


static int GL_StrideForVAO (GLuint vao)
{
	if (vao == gl_VAO_World) return sizeof (brushvert_t);

	return sizeof (posstcolvert_t);
}


void GL_DrawDynamic (GLuint vao, const void *data, int numverts, GLenum mode)
{
	if (!data || numverts <= 0) return;

	// anything queued for 2D must hit the framebuffer before 3D geometry
	GL2D_Flush ();

	GLuint vbo = GL_BufferForVAO (vao);
	int bytes = numverts * GL_StrideForVAO (vao);

	glBindVertexArray (vao);
	glBindBuffer (GL_ARRAY_BUFFER, vbo);

	// orphan the buffer so the driver doesn't stall on the previous frame's data
	glBufferData (GL_ARRAY_BUFFER, bytes, NULL, GL_STREAM_DRAW);
	glBufferSubData (GL_ARRAY_BUFFER, 0, bytes, data);

	glDrawArrays (mode, 0, numverts);

	c_drawcalls_3d++;
}


void GL_DrawStaticWorld (int vboffset, int numverts, GLenum mode)
{
	if (numverts <= 0) return;

	GL2D_Flush ();

	glBindVertexArray (gl_VAO_World);
	glDrawArrays (mode, vboffset, numverts);

	c_drawcalls_3d++;
}

	void GL_DrawStaticWorldMulti (const GLint *firsts, const GLsizei *counts, int numdraws, GLenum mode)
	{
		if (numdraws <= 0) return;

		GL2D_Flush ();

		glBindVertexArray (gl_VAO_World);
		glMultiDrawArrays (mode, firsts, counts, numdraws);

		c_drawcalls_3d++;
	}





// ---------------------------------------------------------------------------
// init / shutdown
// ---------------------------------------------------------------------------

void GL_Init (void)
{
	GL_InitVertexArrays ();
	GL_InitPrograms ();
	GL_InitState ();

	// global pipeline state that never changes for the life of the context
	glFrontFace (GL_CW);

	GL_InitTextures ();
	GL_InitUnderwaterTexture ();

	Con_Printf ("OpenGL renderer initialized\n");
}


void GL_InitState (void)
{
}


void GL_ShutdownState (void)
{
	GL_ShutdownPrograms ();
}


void GL_Shutdown (void)
{
	GL_ReleaseTextures ();
	GL_ReleaseLightmaps ();
	GL_KillUnderwaterTexture ();
	GL_ShutdownPrograms ();

	if (gl_VBO_World) glDeleteBuffers (1, &gl_VBO_World);
	if (gl_VBO_PosStCol) glDeleteBuffers (1, &gl_VBO_PosStCol);
	if (gl_VBO_2D) glDeleteBuffers (1, &gl_VBO_2D);
	if (gl_UBO_DLights) glDeleteBuffers (1, &gl_UBO_DLights);

	if (gl_VAO_World) glDeleteVertexArrays (1, &gl_VAO_World);
	if (gl_VAO_PosStCol) glDeleteVertexArrays (1, &gl_VAO_PosStCol);
	if (gl_VAO_2D) glDeleteVertexArrays (1, &gl_VAO_2D);

	gl_VBO_World = gl_VBO_PosStCol = 0;
	gl_VAO_World = gl_VAO_PosStCol = 0;
	gl_VBO_2D = gl_VAO_2D = 0;
}


// after a resolution change the underwater render target and the console textures must
// be rebuilt; everything else lives in VRAM unchanged
void GL_ReloadAssets (void)
{
	GL_KillUnderwaterTexture ();
	GL_InitUnderwaterTexture ();
}


void VID_UpdateDrawableSize (void);

void GL_BeginRendering (int *x, int *y, int *width, int *height)
{
	// the window can be resized behind our back (compositor, user, driver); trust the
	// drawable rather than what we asked for
	VID_UpdateDrawableSize ();

	*x = glx;
	*y = gly;
	*width = glwidth;
	*height = glheight;

	// fresh 2D batch (and per-frame draw call counters) for this frame
	GL2D_BeginFrame ();
}


void GL_EndRendering (void)
{
	// submit anything the 2D pass left queued before we present
	GL2D_Flush ();

	SDL_GL_SwapWindow (vid_Window);
}
