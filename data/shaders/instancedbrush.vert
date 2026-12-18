#version 450 core
// InstancedBrush.fx :: VSCommon
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord;

uniform mat4 WorldProjMatrix;
uniform mat4 ModelTransform;

out vec2 v_TexCoord;
out vec3 v_WorldPos;

void main ()
{
	vec4 world = ModelTransform * vec4 (a_Position, 1.0);

	gl_Position = WorldProjMatrix * world;
	v_TexCoord = a_TexCoord;
	v_WorldPos = world.xyz;
}
