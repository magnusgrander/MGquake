#version 450 core
// Brush.fx :: VSBrush
layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec2 a_TexCoord0;
layout(location = 2) in vec2 a_TexCoord1;
layout(location = 3) in vec3 a_Normal;	// surface plane normal
layout(location = 4) in vec3 a_SAxis;	// texinfo s axis
layout(location = 5) in vec3 a_TAxis;	// texinfo t axis

uniform mat4 WorldProjMatrix;

out vec2 v_TexCoord0;
out vec2 v_TexCoord1;
out vec3 v_WorldPos;
out vec3 v_Normal;
out vec3 v_SAxis;
out vec3 v_TAxis;

void main ()
{
	gl_Position = WorldProjMatrix * vec4 (a_Position, 1.0);
	v_TexCoord0 = a_TexCoord0;
	v_TexCoord1 = a_TexCoord1;
	v_WorldPos = a_Position;
	v_Normal = a_Normal;
	v_SAxis = a_SAxis;
	v_TAxis = a_TAxis;
}
