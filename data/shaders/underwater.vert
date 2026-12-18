#version 450 core
// Underwater.fx :: VSUnderwater
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

uniform mat4 WorldProjMatrix;
uniform float WarpTime;

out vec2 v_TexCoord;

void main ()
{
	gl_Position = WorldProjMatrix * vec4 (a_Position, 1.0);

	v_TexCoord.x = a_TexCoord.x + sin (a_TexCoord.y + WarpTime) / 8.0;
	v_TexCoord.y = a_TexCoord.y + sin (a_TexCoord.x + WarpTime) / 8.0;
	v_TexCoord.xy *= 0.03125;
}
