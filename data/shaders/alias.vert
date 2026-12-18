#version 450 core
// AliasModel.fx :: VSAlias
// GPU vertex morph. The poses live in a storage buffer, so a draw only sends the frame
// indices, the lerp weights and the lighting parameters. Mirrors GL_DrawAliasFrame's old
// CPU path (lerpvert handling, shade dot lerp and lightlerpoffset) exactly.

layout(location = 0) in int a_VertIndex;	// pose vertex index (command order)
layout(location = 1) in vec2 a_Tex;

uniform mat4 WorldProjMatrix;
uniform mat4 ModelMatrix;

uniform int uPoseBase1;			// pose1 * poseverts
uniform int uPoseBase2;			// pose2 * poseverts
uniform float uFrontLerp;
uniform float uBackLerp;
uniform int uDot1;				// shade dot table row (ang_ceil)
uniform int uDot2;				// shade dot table row (ang_floor)
uniform float uLightLerpOffset;
uniform vec3 uShadeLight;
uniform float uAlpha;

// one uvec4 per pose vertex: x, y, z bytes, lightnormalindex | lerpvert << 8
layout(std430, binding = 1) readonly buffer AliasPose
{
	uvec4 pose[];
};

// r_avertexnormal_dots[16][256]
layout(std430, binding = 2) readonly buffer AliasShadeDots
{
	float shadeDot[];
};

out vec4 v_Color;
out vec2 v_Tex;
out vec3 v_WorldPos;
out float v_Shade;

void main ()
{
	uvec4 p1 = pose[uint (uPoseBase1 + a_VertIndex)];
	uvec4 p2 = pose[uint (uPoseBase2 + a_VertIndex)];

	uint n1 = p1.w & 0xffu;
	uint n2 = p2.w & 0xffu;
	bool lerpvert = (p1.w & 0x100u) != 0u;

	int row1 = uDot1 * 256;
	int row2 = uDot2 * 256;

	float l1, l2;

	if (lerpvert)
	{
		l1 = shadeDot[row1 + int (n1)] * uFrontLerp + shadeDot[row1 + int (n2)] * uBackLerp;
		l2 = shadeDot[row2 + int (n1)] * uFrontLerp + shadeDot[row2 + int (n2)] * uBackLerp;
	}
	else if (uBackLerp > uFrontLerp)
	{
		l1 = shadeDot[row1 + int (n2)];
		l2 = shadeDot[row2 + int (n2)];
	}
	else
	{
		l1 = shadeDot[row1 + int (n1)];
		l2 = shadeDot[row2 + int (n1)];
	}

	float l = l1;

	if (l1 > l2) l = l1 - (l1 - l2) * uLightLerpOffset;
	else if (l1 < l2) l = l1 + (l2 - l1) * uLightLerpOffset;

	vec2 w;

	if (lerpvert) w = vec2 (uFrontLerp, uBackLerp);
	else if (uBackLerp > uFrontLerp) w = vec2 (0.0, 1.0);
	else w = vec2 (1.0, 0.0);

	vec3 pos = vec3 (p1.xyz) * w.x + vec3 (p2.xyz) * w.y;

	// BYTE_CLAMP (l * shadelight) truncated to a byte, as the vertex colour used to be
	vec3 lit = floor (clamp (l * uShadeLight, 0.0, 255.0)) / 255.0;

	v_Color = vec4 (lit, uAlpha);
	v_Tex = a_Tex;
	v_Shade = max (l, 0.0);
	v_WorldPos = (ModelMatrix * vec4 (pos, 1.0)).xyz;

	gl_Position = WorldProjMatrix * vec4 (pos, 1.0);
}
