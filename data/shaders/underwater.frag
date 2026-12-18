#version 450 core
// Underwater.fx :: PSUnderwater
in vec2 v_TexCoord;

uniform sampler2D baseMap;

out vec4 FragColor;

void main ()
{
	// the warp grid is generated in top-down screen space (as in D3D) but a GL render
	// target samples bottom-up, so flip V here or the whole screen comes out upside down
	FragColor = texture (baseMap, vec2 (v_TexCoord.x, 1.0 - v_TexCoord.y));
}
