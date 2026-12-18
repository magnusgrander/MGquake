// gl_batchcore.h -- pure CPU helpers shared by the 2D batcher (gl_shader.cpp) and the
// lightmap up-loader (gl_rlight.cpp).
//
// These are the two pieces of arithmetic in items 1 and 2 that can silently corrupt
// output if they are wrong (wrong triangle winding, wrong sub-rect offset), so they
// live here, free of any GL or engine state, and are exercised by tools/test_batch.cpp.

#ifndef __GL_BATCHCORE_H
#define __GL_BATCHCORE_H

#include <stdint.h>
#include <stdlib.h>

// posstcolvert_t lives here (rather than in gl_quake.h) so that this header is
// completely standalone and can be unit tested without a GL context or engine state.
typedef struct posstcolvert_s
{
	float xyz[3];
	float st[2];
	unsigned int color;			// RGBA, byte order r,g,b,a
} posstcolvert_t;

// ---------------------------------------------------------------------------
// 2D quads
//
// A 2D quad is submitted as a 4 vertex triangle fan.  The batcher needs triangles, so
// the fan (0,1,2,3) becomes (0,1,2) + (0,2,3) - exactly what the driver would have
// generated, in the same order, so winding and coverage are unchanged.
// ---------------------------------------------------------------------------

#define GL2D_VERTS_PER_QUAD	6

static inline void GL2D_ExpandQuad (const posstcolvert_t *v, posstcolvert_t *out)
{
	out[0] = v[0];
	out[1] = v[1];
	out[2] = v[2];
	out[3] = v[0];
	out[4] = v[2];
	out[5] = v[3];
}


// ---------------------------------------------------------------------------
// lightmap sub-rect uploads
//
// The lightmap atlas is a tightly packed RGBA16 image of size*size texels, 4 components
// per texel.  Only the dirty rectangle is uploaded; because the rows of the sky are not
// contiguous within the rect, the upload uses GL_UNPACK_ROW_LENGTH = size and a pointer
// to the first dirty texel.
//
// Returns false if the rectangle is empty (nothing to do).  "ofs" is in components, as
// GL wants it.
// ---------------------------------------------------------------------------

static inline bool GL_LightmapUploadRect
(
	int size,
	int dirtyleft, int dirtytop, int dirtyright, int dirtybottom,
	int *x, int *y, int *w, int *h, int *ofs
)
{
	int left = dirtyleft;
	int top = dirtytop;
	int right = dirtyright;
	int bottom = dirtybottom;

	// the dirty rect can be the "nothing dirty" sentinel (left/bottom = size, right/top = 0)
	if (left < 0) left = 0;
	if (top < 0) top = 0;
	if (right > size) right = size;
	if (bottom > size) bottom = size;

	int width = right - left;
	int height = bottom - top;

	if (width <= 0 || height <= 0) return false;

	*x = left;
	*y = top;
	*w = width;
	*h = height;
	*ofs = ((top * size) + left) * 4;

	return true;
}

// ---------------------------------------------------------------------------
// animated lightstyles
//
// A lightstyle value is 8.8 fixed point (264 = full brightness).  With interpolated
// lightstyles the value changes every frame; rebuilding the lightmap for a change
// smaller than "step" is wasted work nobody can see.  Returns true when a surface that
// last used "cached" must be rebuilt for "value".
// ---------------------------------------------------------------------------

static inline bool GL_LightstyleChanged (int step, int value, int cached)
{
	int delta = value - cached;

	if (delta < 0) delta = -delta;

	if (step < 1) step = 1;

	return delta >= step;
}

	// ---------------------------------------------------------------------------
	// World brush batching
	//
	// The world pass draws one texture chain at a time.  Inside a chain the surfaces that
	// share a lightmap page are grouped, so each page is bound once and the group goes out
	// in one glMultiDrawArrays.  Only the grouping lives here: it is plain arithmetic over
	// (key, first, count), so tools/test_worldbatch.cpp checks it without a GL context.
	// ---------------------------------------------------------------------------

	typedef struct glbatch_item_s
	{
		const void *key;        // lightmap page; equal keys form one group
		int         first;      // first vertex in the world VBO
		int         count;      // vertices in the fan
	} glbatch_item_t;

	static inline int GLBatch_CmpKey (const void *a, const void *b)
	{
		uintptr_t ka = (uintptr_t) ((const glbatch_item_t *) a)->key;
		uintptr_t kb = (uintptr_t) ((const glbatch_item_t *) b)->key;

		return (ka > kb) - (ka < kb);
	}

	// Sorts so that equal keys are contiguous.  Groups come out in key order.  The order inside
	// a group is unspecified: the faces of a BSP model do not overlap, so draw order does not
	// change the picture.
	static inline void GLBatch_SortByKey (glbatch_item_t *items, int n)
	{
		if (n > 1) qsort (items, (size_t) n, sizeof (glbatch_item_t), GLBatch_CmpKey);
	}

#endif
