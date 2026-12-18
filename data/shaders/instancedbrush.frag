#version 450 core
// InstancedBrush.fx :: PSWithLuma / PSWithoutLuma / PSLiquid
in vec2 v_TexCoord;
in vec3 v_WorldPos;

uniform sampler2D baseMap;
uniform sampler2D lumaMap;
uniform vec3 Light;
uniform float warptime;
uniform int uMode;			// 0 = with luma, 1 = without luma, 2 = liquid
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
	if (uMode == 2)
	{
		vec2 stwarp;
		vec4 color;

		stwarp.x = v_TexCoord.x + sin ((v_TexCoord.y + warptime) / 4.0);
		stwarp.y = v_TexCoord.y + sin ((v_TexCoord.x + warptime) / 4.0);

		stwarp.xy *= 0.0625;
		color.rgb = texture (baseMap, stwarp).rgb;
		color.a = 1.0;

		FragColor = color;
		return;
	}

	vec4 texColor = texture (baseMap, v_TexCoord);

	if (uAlphaTest != 0 && texColor.a < 0.5) discard;

	// static light from the entity sample plus the dynamic lights at this pixel
	vec3 light = Light;

	if (dlCount.y > 0)
		light += DynamicLightModel (v_WorldPos);

	// lit base: (Light + tex*tex) * tex, per channel. The old scalar adds hit all four
	// channels (alpha included) and pushed alpha above 1.
	vec4 color;
	color.r = (light.r + texColor.r * texColor.r) * texColor.r;
	color.g = (light.g + texColor.g * texColor.g) * texColor.g;
	color.b = (light.b + texColor.b * texColor.b) * texColor.b;
	color.a = texColor.a;

	// fullbright luma is added after modulation so it isn't tinted by the base texture
	if (uMode == 0)
	{
		vec4 luma = texture (lumaMap, v_TexCoord);

		color.rgb += luma.rgb;
	}

	FragColor = color;
}
