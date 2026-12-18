#version 450 core
// Flat2D.fx :: PSFlat2DTextured / PSFlat2DUntextured / PSFlat2DTexturedWithColor
in vec2 v_Texcoord;

uniform sampler2D baseMap;
uniform vec4 BaseColor;
uniform int uMode;			// 0 = textured, 1 = untextured, 2 = textured * colour

out vec4 FragColor;

void main ()
{
	if (uMode == 1)
	{
		FragColor = BaseColor;
		return;
	}

	vec4 color = texture (baseMap, v_Texcoord);

	if (uMode == 2) color *= BaseColor;

	FragColor = color;
}
