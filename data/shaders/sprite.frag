#version 450 core
// Sprite.fx :: PSSprite
in vec2 v_Texcoord;

uniform sampler2D baseMap;

out vec4 FragColor;

void main ()
{
	FragColor = texture (baseMap, v_Texcoord);
}
