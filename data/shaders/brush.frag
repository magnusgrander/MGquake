#version 450 core
// Brush.fx :: PSWithLuma / PSWithoutLuma
in vec2 v_TexCoord0;
in vec2 v_TexCoord1;
in vec3 v_WorldPos;
in vec3 v_Normal;
in vec3 v_SAxis;
in vec3 v_TAxis;

uniform sampler2D baseMap;
uniform sampler2D lightMap;
uniform sampler2D lumaMap;
uniform float LightScale;
uniform int uMode;			// 0 = no luma, 1 = luma
uniform int uAlphaTest;		// 1 = masked texture ('{' textures)

// dynamic lights, uploaded once a frame by GL_UpdateDynamicLightBlock (gl_rlight.cpp)
// std140 layout must match dlightblock_t in gl_quake.h
#define MAX_DLIGHTS 128
layout (std140, binding = 0) uniform DLights
{
	ivec4 dlCount;				// x = lights for world surfaces, y = lights for models
	vec4 dlPosRad[MAX_DLIGHTS];	// xyz = origin, w = radius
	vec4 dlColMin[MAX_DLIGHTS];	// rgb = colour (0-255), w = minlight
};

out vec4 FragColor;

// Per-pixel form of the old CPU pass (GL_AddDynamicLights, now removed). The light is projected
// onto the surface plane, and the distance is the diamond measured along the texinfo s/t axes
// in texture units, the same measure the lightmap samples used.
vec3 DynamicLightBrush (vec3 p, vec3 n, vec3 s, vec3 t)
{
	vec3 acc = vec3 (0.0);
	int count = min (dlCount.x, MAX_DLIGHTS);

	for (int i = 0; i < count; i++)
	{
		vec3 u = p - dlPosRad[i].xyz;		// light -> surface point
		float planeDist = dot (u, n);		// signed distance of the light from the plane
		float rad = dlPosRad[i].w - abs (planeDist);
		float minlight = dlColMin[i].w;

		if (rad < minlight) continue;

		vec3 w = u - n * planeDist;		// in-plane offset from the light's impact point
		float sd = abs (dot (w, s));
		float td = abs (dot (w, t));
		float dist = (sd > td) ? (sd + td * 0.5) : (td + sd * 0.5);

		if (dist < rad - minlight)
			acc += (rad - dist) * dlColMin[i].rgb;
	}

	// the lightmap factor is blocklight / 32767.5 (blocklight >> 1 in a 16-bit map, times LightScale)
	return acc / 32767.5;
}

void main ()
{
	vec4 base = texture (baseMap, v_TexCoord0);

	// masked textures ('{') carry palette index 255 as fully transparent texels; the
	// depth buffer is still written so the world behind them isn't drawn over
	if (uAlphaTest != 0 && base.a < 0.5) discard;

	// static lightmap, in LightScale units
	vec4 light = texture (lightMap, v_TexCoord1) * LightScale;

	if (dlCount.x > 0)
	{
		light.rgb += DynamicLightBrush (v_WorldPos, normalize (v_Normal), v_SAxis, v_TAxis);

		// the lightmap was clamped as one value, static and dynamic together
		light.rgb = min (light.rgb, vec3 (LightScale));
	}

	vec4 color = light * base;

	// fullbright luma is added after modulation (not multiplied by the base texture or
	// LightScale), so glowing texels keep their true colour
	if (uMode == 1)
	{
		vec4 luma = texture (lumaMap, v_TexCoord0);

		color.rgb += luma.rgb;
	}

	FragColor = color;
}
