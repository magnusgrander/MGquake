	// gl_texcompress.h -- BC1/BC3 upload for the texture path.
	//
	// Included after glad (gl_quake.h).  Everything here is independent of engine state, so
	// tools/test_texcompress.cpp runs the same code the engine runs.
	//
	// Format: any texel with alpha below 255 -> BC3 (DXT5; its 8-bit alpha is exact for the
	// 0/255 masks of '{' textures); otherwise BC1 (DXT1, colour only).  Only power-of-two
	// textures of at least 4x4 are compressed, so every stored level is a whole number of
	// 4x4 blocks.  Levels below 4x4 are not stored and GL_TEXTURE_MAX_LEVEL ends the chain.
	//
	// The driver does the block compression from the RGBA we pass in.  Mips are built here
	// with a 2x2 box filter, the same filter glGenerateMipmap uses on RGBA8, because
	// glGenerateMipmap is not guaranteed on compressed formats.

	#ifndef __GL_TEXCOMPRESS_H
	#define __GL_TEXCOMPRESS_H

	#include <stdlib.h>
	#include <string.h>

	#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
	#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT  0x83F0
	#endif
	#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
	#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
	#endif
	#ifndef GL_TEXTURE_COMPRESSED
	#define GL_TEXTURE_COMPRESSED            0x86A1
	#endif

	static inline int GLTex_IsPow2 (int v)
	{
		return v > 0 && (v & (v - 1)) == 0;
	}

	static inline int GLTex_CanCompress (int w, int h)
	{
		return w >= 4 && h >= 4 && GLTex_IsPow2 (w) && GLTex_IsPow2 (h);
	}

	// levels that get stored: 1 without mips, otherwise every level that is still 4x4 or bigger
	static inline int GLTex_LevelCount (int w, int h, int mipmap)
	{
		int n = 1;

		if (mipmap)
			while ((w >> n) >= 4 && (h >> n) >= 4) n++;

		return n;
	}

	static inline int GLTex_HasAlpha (const unsigned char *rgba, int texels)
	{
		for (int i = 0; i < texels; i++)
			if (rgba[i * 4 + 3] != 255) return 1;

		return 0;
	}

	static inline GLenum GLTex_CompressedFormat (const unsigned char *rgba, int texels)
	{
		return GLTex_HasAlpha (rgba, texels) ? GL_COMPRESSED_RGBA_S3TC_DXT5_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
	}

	// 2x2 box filter, w and h even: dst is (w/2) x (h/2) RGBA
	static inline void GLTex_Downsample2x2 (const unsigned char *src, int w, int h, unsigned char *dst)
	{
		int dw = w / 2, dh = h / 2;

		for (int y = 0; y < dh; y++)
			for (int x = 0; x < dw; x++)
				for (int c = 0; c < 4; c++)
				{
					const unsigned char *p = src + ((y * 2) * w + x * 2) * 4 + c;
					int sum = p[0] + p[4] + p[w * 4] + p[w * 4 + 4];

					dst[(y * dw + x) * 4 + c] = (unsigned char) ((sum + 2) >> 2);
				}
	}

	// needs a current context
	static inline int GLTex_HaveS3TC (void)
	{
		static int have = -1;

		if (have < 0)
		{
			GLint n = 0;

			have = 0;
			glGetIntegerv (GL_NUM_EXTENSIONS, &n);

			for (GLint i = 0; i < n; i++)
				if (!strcmp ((const char *) glGetStringi (GL_EXTENSIONS, i), "GL_EXT_texture_compression_s3tc"))
					have = 1;
		}

		return have;
	}

	// uploads level 0 (and its mips when mipmap is set) into the texture bound to GL_TEXTURE_2D
	static inline void GLTex_UploadCompressed (const unsigned char *rgba, int width, int height, int mipmap)
	{
		GLenum format = GLTex_CompressedFormat (rgba, width * height);
		int nlevels = GLTex_LevelCount (width, height, mipmap);
		const unsigned char *cur = rgba;
		unsigned char *owned = NULL;        // the last mip we built; freed once the next one is made from it
		int lw = width, lh = height;

		for (int level = 0; level < nlevels; level++)
		{
			glTexImage2D (GL_TEXTURE_2D, level, format, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, cur);

			if (level + 1 < nlevels)
			{
				unsigned char *next = (unsigned char *) malloc ((lw / 2) * (lh / 2) * 4);

				GLTex_Downsample2x2 (cur, lw, lh, next);
				free (owned);
				owned = next;
				cur = next;
				lw /= 2;
				lh /= 2;
			}
		}

		free (owned);

		// levels below 4x4 are not stored, so the last stored level ends the chain.  Always set: a mip
		// filter needs every level up to MAX_LEVEL, so a one-level texture must say 0 or it is incomplete
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, nlevels - 1);
	}

	#endif
