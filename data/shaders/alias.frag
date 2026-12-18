#version 450 core
// AliasModel.fx :: PSWithoutLuma / PSWithLuma
in vec4 v_Color;
in vec2 v_Tex;
in vec3 v_WorldPos;
in float v_Shade;

uniform sampler2D baseMap;
uniform sampler2D lumaMap;
uniform int uMode;			// 0 = no luma, 1 = luma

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

// (radius - distance) * colour summed over the lights, divided by 255 twice: once as the
// original byte light was, once for the 0-255 colour. Used by models and instanced brushes
vec3 DynamicLightModel (vec3 p)
{
	vec3 acc = vec3 (0.0);
	int count = min (dlCount.y, MAX_DLIGHTS);

	for (int i = 0; i < count; i++)
	{
		float add = dlPosRad[i].w - length (p - dlPosRad[i].xyz);

		if (add > 0.0)
			acc += add * dlColMin[i].rgb;
	}

	return acc / 65025.0;
}

void main ()
{
	vec4 texColor = texture (baseMap, v_Tex);

	// v_Color holds the static light. The dynamic lights are added per pixel, scaled by the
	// lambert factor the old per-vertex colour used
	vec4 lit = v_Color;

	if (dlCount.y > 0)
		lit.rgb = clamp (v_Color.rgb + v_Shade * DynamicLightModel (v_WorldPos), 0.0, 1.0);

	if (uMode == 0)
	{
		FragColor = lit * (texColor + (texColor * texColor));
		return;
	}

	vec4 color = lit * (texColor + (texColor * texColor));

	// fullbright luma is added after modulation so it isn't tinted by the base texture
	color.rgb += texture (lumaMap, v_Tex).rgb;

	// keep the vertex colour's alpha (the tone curve above would scale it)
	color.a = v_Color.a;

	FragColor = color;
}
