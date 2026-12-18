#version 450 core
// Flat2D.fx :: VSFlat2DTextured / VSFlat2DUntextured
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

uniform mat4 WorldProjMatrix;

out vec2 v_Texcoord;

void main ()
{
	gl_Position = WorldProjMatrix * vec4 (a_Position, 1.0);
	v_Texcoord = a_TexCoord;
}
