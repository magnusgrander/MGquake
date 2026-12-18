#version 450 core
// sky sphere / skybox - simple textured geometry (the DirectQ version reused Brush.fx)
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

uniform mat4 WorldProjMatrix;

out vec2 v_TexCoord;

void main ()
{
	gl_Position = WorldProjMatrix * vec4 (a_Position, 1.0);
	v_TexCoord = a_TexCoord;
}
