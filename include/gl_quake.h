// gl_quake.h -- private renderer definitions for the OpenGL 4.5 port
//
// Replaces d3d_quake.h.  Everything that was a Direct3D object becomes either a
// GLuint (textures, buffers, VAOs) or a GLM matrix; the structure of the renderer
// (world vertex buffer + per-surface offsets, lightmap atlas, model cache) is
// deliberately kept identical to DirectQ.

#ifndef __GL_QUAKE_H
#define __GL_QUAKE_H

#include "glad.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include "Shader.h"
#include "gl_batchcore.h"

// ---------------------------------------------------------------------------
extern bool vid_initialized;

// texture handles
// ---------------------------------------------------------------------------

typedef GLuint gltexture_t;

#define GLTEX_NONE	0

// ---------------------------------------------------------------------------
// image description (as passed to the texture loader)
// ---------------------------------------------------------------------------

#define IMAGE_MIPMAP	1
#define IMAGE_ALPHA		2
#define IMAGE_32BIT		4
#define IMAGE_PRESERVE	8
#define IMAGE_LIQUID	16
#define IMAGE_BSP		32
#define IMAGE_ALIAS		64
#define IMAGE_SPRITE	128
#define IMAGE_LUMA		256
#define IMAGE_COMPRESS	512	// BC1/BC3 when the cvar and the GPU allow it (world and alias diffuse, never luma)

typedef struct image_s
{
	char identifier[64];
	int width;
	int height;
	unsigned int *palette;
	byte *data;
	byte hash[16];
	int flags;
} image_t;

typedef struct gl_texture_s
{
	gltexture_t TexNum;
	image_t TexImage;
	int LastUsage;

	struct gl_texture_s *next;
} gl_texture_t;

// texture management
void GL_InitTextures (void);
void GL_PaletteChanged (void);
void GL_BindTexture (int unit, gltexture_t tex);
void GL_SetCurrentTexture (int unit, gltexture_t tex);
gltexture_t GL_GetBoundTexture (int unit);
void GL_DeleteTexture (gltexture_t texnum);
void GL_BindTexture (gltexture_t tex);
void GL_ReleaseTexture (gltexture_t *tex);
gltexture_t GL_CreateRGBA8Texture (gltexture_t tex, int width, int height, byte *rgba, bool mipmap);
gltexture_t GL_LoadTexture (image_t *image);
gltexture_t GL_LoadTexture (char *identifier, int width, int height, byte *data, bool mipmap, bool alpha);
gltexture_t GL_LoadTexture (char *identifier, int width, int height, byte *data, int flags);
gltexture_t GL_LoadTexture (miptex_t *mt, int flags);
void GL_LoadTexture (gltexture_t *tex, image_t *image);
void GL_LoadTexture (gltexture_t *tex, int width, int height, byte *data, unsigned int *palette, bool mipmap, bool alpha);
void GL_LoadPictureARGB (gltexture_t *tex, int width, int height, unsigned int *argb);
void GL_MakeLumaTexture (gltexture_t tex);
void GL_TranslateAlphaTexture (int r, int g, int b, gltexture_t tex);
bool GL_LoadExternalTexture (gltexture_t *tex, char *filename, int flags);
void GL_ReleaseTextures (void);
void GL_FlushTextures (void);
void GL_ReleaseAliasGPUData (void);

extern gltexture_t r_notexture;

// ---------------------------------------------------------------------------
// lightmaps
// ---------------------------------------------------------------------------

void GL_CreateSurfaceLightmap (msurface_t *surf);
void GL_UploadLightmaps (void);
void GL_ReleaseLightmaps (void);
void GL_BindLightmap (int unit, struct gl_lightmap_s *lm);
void GL_CheckLightmapModification (msurface_t *surf);
void GL_UnlockLightmaps (void);
void GL_CreateBlockLights (int maxextents0, int maxextents1);

void GL_BuildLightMap (msurface_t *surf, int dataofs, int stride);
extern int gl_maxanisotropy;
void GL_MakeLightmapTexCoords (msurface_t *surf, float *v, float *st);

// ---------------------------------------------------------------------------
// matrices
// ---------------------------------------------------------------------------

extern glm::mat4 gl_ViewMatrix;			// camera
extern glm::mat4 gl_ProjMatrix;			// projection
extern glm::mat4 gl_WorldMatrix;
extern glm::mat4 gl_ModelMatrix;		// current object transform
extern glm::mat4 gl_OrthoMatrix;		// 2D projection

void GL_LoadIdentity (void);
void GL_PushMatrix (void);
void GL_PopMatrix (void);
void GL_TranslateLocal (float x, float y, float z);
void GL_RotateAxisLocal (const glm::vec3 &axis, float radians);
void GL_ScaleLocal (float x, float y, float z);
void GL_LoadMatrix (const glm::mat4 &m);

// Model * View * Proj, which is what every 3D shader wants
glm::mat4 GL_ModelViewProj (void);

// upload the current MVP to a program
void GL_SetMVP (Shader *sh, const char *name = "WorldProjMatrix");
// upload the 2D ortho * world matrix
void GL_Set2DMVP (Shader *sh, const char *name = "WorldProjMatrix");

// ---------------------------------------------------------------------------
// vertex formats
// ---------------------------------------------------------------------------

// world / bmodel surfaces: position, texture st, lightmap st
typedef struct brushvert_s
{
	float xyz[3];
	float st[2];
	float lm[2];
	// per-pixel dynamic lights: the surface plane normal and texinfo s/t axes
	float normal[3];
	float saxis[3];
	float taxis[3];
} brushvert_t;

// everything else drawn in 3D space or 2D: position, st, colour
// (posstcolvert_t is defined in gl_batchcore.h, which also holds the pure helpers the
// 2D batcher and the lightmap uploader share)

// alias models: two positions, colour, st, lerp

// dynamic lights, uploaded once a frame to uniform block binding 0 (GL_UpdateDynamicLightBlock)
// must match the std140 block DLights in brush.frag, instancedbrush.frag and alias.frag
typedef struct dlightblock_s
{
	int count[4];				// x = lights for world surfaces, y = lights for models
	float posrad[MAX_DLIGHTS][4];	// xyz = origin, w = radius
	float colmin[MAX_DLIGHTS][4];	// rgb = colour (0-255), w = minlight
} dlightblock_t;
extern GLuint gl_UBO_DLights;
void GL_UpdateDynamicLightBlock (void);

// dynamic geometry helpers (one buffer per format, orphaned on upload)
void GL_DrawDynamic (GLuint vao, const void *data, int numverts, GLenum mode = GL_TRIANGLES);
void GL_DrawStaticWorld (int vboffset, int numverts, GLenum mode = GL_TRIANGLE_FAN);
void GL_DrawStaticWorldMulti (const GLint *firsts, const GLsizei *counts, int numdraws, GLenum mode = GL_TRIANGLE_FAN);

// ---------------------------------------------------------------------------
// 2D batching
//
// Everything drawn by gl_draw.cpp used to be one glBufferData + glBufferSubData +
// glDrawArrays per quad (the console alone is a few thousand quads per frame).  Quads
// now accumulate in a streaming buffer and are submitted as one GL_TRIANGLES draw per
// *state change* (texture, shader pass, BaseColor).  The batch is flushed automatically
// by the setters below, before any 3D draw, at the start of the 2D pass and at the end
// of the frame, so draw order is preserved exactly.
//
// Preconditions when adding a quad: sh_Flat2D must be current and the caller has set
// the 2D MVP (GL_Set2D does this once per frame; GL_Set2DMVP forces a flush).
// ---------------------------------------------------------------------------

void GL2D_BeginFrame (void);						// reset the ring; called at frame start
void GL2D_Flush (void);								// submit anything pending
void GL2D_SetTexture (gltexture_t tex);				// flush if the unit 0 binding changes
void GL2D_SetMode (int mode);						// flush if the Flat2D pass changes
void GL2D_SetColor (const glm::vec4 &color);		// flush if BaseColor changes
void GL2D_AddQuad (const posstcolvert_t *v);		// 4 verts in fan order

// lightmap upload self test (defined in gl_rlight.cpp, run by the -2dtest harness)
void GL_LightmapSelfTest (void);

// draw call counters (for r_speeds)
extern int c_drawcalls_3d;
extern int c_drawcalls_2d;
extern int c_quads_2d;

// vertex arrays (set up once at init)
extern GLuint gl_VAO_World;			// brushvert_t, static world buffer
extern GLuint gl_VAO_PosStCol;		// posstcolvert_t, streaming
extern GLuint gl_SSBO_ShadeDots;			// alias shade dot table, shader storage binding 2
extern GLuint gl_VBO_World;			// the whole world + inline bmodels
extern int gl_WorldVerts;			// number of verts in it

// ---------------------------------------------------------------------------
// global renderer state
// ---------------------------------------------------------------------------

extern glm::vec3 XVECTOR;			// kept for source compatibility with DirectQ
extern glm::vec3 YVECTOR;
extern glm::vec3 ZVECTOR;

extern float r_frametime;

// renderflags for global updates
#define R_RENDERABOVEWATER			(1 << 0)
#define R_RENDERUNDERWATER			(1 << 1)
#define R_RENDERWATERSURFACE		(1 << 2)
#define R_RENDERALIAS				(1 << 3)
#define R_RENDERSPRITE				(1 << 4)
#define R_RENDERINSTANCEDBRUSH		(1 << 5)
#define R_RENDERINLINEBRUSH			(1 << 6)
#define R_RENDERLUMA				(1 << 7)
#define R_RENDERNOLUMA				(1 << 8)

extern int r_renderflags;

// using byte colours and having the macros wrap may have seemed like a good idea to
// someone somewhere sometime, say in 1996, when every single byte or cpu cycle was
// precious...
#define BYTE_CLAMP(i) (int) ((((i) > 255) ? 255 : (((i) < 0) ? 0 : (i))))

// ---------------------------------------------------------------------------
// state management (replaces the D3D state blocks)
// ---------------------------------------------------------------------------

void GL_Set2D (void);
void GL_SetDefaultStates (void);
void GL_InitState (void);
void GL_ShutdownState (void);

void GL_SetAlphaBlend (bool enable);
void GL_SetDepthWrite (bool enable);
void GL_SetDepthTest (bool enable);
bool GL_DepthTestEnabled (void);
void GL_SetDepthFunc (GLenum func);
void GL_SetCull (int mode);			// 0 = none, 1 = back faces, 2 = front faces
void GL_BackfaceCull (int mode);

// ---------------------------------------------------------------------------
// shaders
// ---------------------------------------------------------------------------

void GL_InitPrograms (void);
void GL_ShutdownPrograms (void);
void GL_ReloadAssets (void);
void GL_Init (void);
void GL_Shutdown (void);

// the programs (one per .fx file in the original)
extern Shader *sh_Brush;
extern Shader *sh_InstancedBrush;
extern Shader *sh_Liquid;
extern Shader *sh_Alias;
extern Shader *sh_Flat2D;
extern Shader *sh_Sprite;
extern Shader *sh_Particle;
extern Shader *sh_Underwater;
extern Shader *sh_Sky;

// instance brush pass selection (mirrors the InstancedBrush.fx passes)
#define IB_PASS_WITHLUMA	0
#define IB_PASS_WITHOUTLUMA	1
#define IB_PASS_LIQUID		2

// backface culling modes
#define CULL_NONE	0
#define CULL_BACK	1
#define CULL_FRONT	2

// brush pass selection (mirrors Brush.fx)
#define BRUSH_PASS_NOLUMA	0
#define BRUSH_PASS_LUMA		1

// alias pass selection (mirrors AliasModel.fx)
#define ALIAS_PASS_NOLUMA	0
#define ALIAS_PASS_LUMA		1

// flat2d pass selection (mirrors Flat2D.fx)
#define FLAT2D_PASS_TEXTURED			0
#define FLAT2D_PASS_COLOR				1
#define FLAT2D_PASS_TEXCOLOR			2

// ---------------------------------------------------------------------------
// warp / sky
// ---------------------------------------------------------------------------

void GL_InitUnderwaterTexture (void);
void GL_KillUnderwaterTexture (void);
void GL_BeginUnderwaterWarp (void);
void GL_EndUnderwaterWarp (void);
void GL_DrawUnderwaterWarp (void);

extern gltexture_t solidskytexture;
extern gltexture_t alphaskytexture;
extern gltexture_t skyboxtextures[6];
extern bool SkyboxValid;

void R_LoadSkyBox (char *basename, bool feedback);
void R_InitSky (miptex_t *mt);

// ---------------------------------------------------------------------------
// world surface building (gl_rsurf.cpp)
// ---------------------------------------------------------------------------

void GL_PutSurfacesInVertexBuffer (void);
void GL_BuildWarpSurfVB (msurface_t *surf, model_t *mod, brushvert_t *vdest);
void GL_BuildSurfaceVertexBuffer (msurface_t *surf, model_t *mod, brushvert_t *vdest);
void GL_InitSurfMinMaxs (msurface_t *surf);
void GL_CheckSurfMinMaxs (msurface_t *surf, float *v);

// ---------------------------------------------------------------------------
// misc renderer entry points kept from DirectQ
// ---------------------------------------------------------------------------

void GL_DrawAliasModels (void);
void GL_DrawInstancedBrushModels (void);
void GL_DrawSpriteModels (void);
void GL_DrawWorldGeometry (void);
void R_DrawWorld (void);
void R_DrawWaterSurfaces (void);
void GL_DrawParticles (void);
void GL_RenderParticles (void);
void GL_UpdateParticles (void);
void GL_InitParticles (void);
void GL_ClearParticles (void);
void GL_BuildLightmaps (void);
void GL_TranslatePlayerSkin (int playernum);
void GL_DontSubdivideSky (msurface_t *surf);

void GL_DrawSkyChain (msurface_t *skychain);

// 2D
void GL_TranslateAlphaTexture (int r, int g, int b, gltexture_t tex);
void Draw_MapshotTexture (gltexture_t mstex, int x, int y);

// screenshots and screen update
void GL_BeginRendering (int *x, int *y, int *width, int *height);
void GL_EndRendering (void);

#endif
