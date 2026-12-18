#version 450 core
// Liquid.fx :: LiquidVS
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;
layout(location = 2) in vec2 a_WarpCoord;   // the world format's lightmap slot carries the warp coords

uniform mat4 WorldProjMatrix;

out vec2 v_TexCoord;
out vec2 v_WarpCoord;

void main ()
{
	gl_Position = WorldProjMatrix * vec4 (a_Position, 1.0);
	v_TexCoord = a_TexCoord;
	v_WarpCoord = a_WarpCoord;
}
