#version 450 core
// Particle.fx :: PSParticle
in vec4 v_Color;
in vec2 v_Texcoord;

uniform sampler2D baseMap;

out vec4 FragColor;

void main ()
{
    FragColor = texture(baseMap, v_Texcoord) * v_Color;
}
