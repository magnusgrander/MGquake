#version 450 core
// Liquid.fx :: LiquidPS
in vec2 v_TexCoord;
in vec2 v_WarpCoord;

uniform sampler2D baseMap;
uniform float warptime;
uniform float Alpha;

out vec4 FragColor;

void main ()
{
	vec2 stwarp = v_TexCoord;

	stwarp.x += sin (v_WarpCoord.y + warptime);
	stwarp.y += sin (v_WarpCoord.x + warptime);

	stwarp.xy *= 0.0625;

	vec4 color;
	color.rgb = texture (baseMap, stwarp).rgb;
	color.a = Alpha;

	FragColor = color;
}
