#version 450 core
// sky sphere / skybox
in vec2 v_TexCoord;

uniform sampler2D baseMap;

out vec4 FragColor;

void main ()
{
	FragColor = texture (baseMap, v_TexCoord);
}
