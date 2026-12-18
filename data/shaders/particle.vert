#version 450 core
// Particle.fx :: VSParticle

layout(location = 0) in uint a_Slot; // record index, per instance

uniform mat4 WorldProjMatrix;
uniform vec3 uViewOrigin;
uniform vec3 uVpn;
uniform vec3 uVup;
uniform vec3 uVright;
uniform float uTime; // cl.time
uniform float uGravity; // sv_gravity * 0.05, units/s^2

layout(std430, binding = 3) readonly buffer ParticlePalette
{
    vec4 palette[256];
    float ramps[24];
};

layout(std430, binding = 4) readonly buffer ParticleRecords
{
    vec4 recs[];
};

out vec4 v_Color;
out vec2 v_Texcoord;

const int PT_GRAV = 2;
const int PT_SLOWGRAV = 3;
const int PT_FIRE = 4;
const int PT_EXPLODE = 5;
const int PT_EXPLODE2 = 6;
const int PT_BLOB = 7;
const int PT_BLOB2 = 8;

const vec2 partv[6] = vec2[6] (
    vec2(-1.0, -1.0), 
    vec2(-1.0, 1.0), 
    vec2(1.0, -1.0), 
    vec2(-1.0, 1.0), 
    vec2(1.0, 1.0), 
    vec2(1.0, -1.0)
);
const vec2 partst[6] = vec2[6] (
    vec2(0.0, 0.0), 
    vec2(1.0, 0.0), 
    vec2(0.0, 1.0), 
    vec2(1.0, 0.0), 
    vec2(1.0, 1.0), 
    vec2(0.0, 1.0)
);

// Function to calculate particle position based on type and time
vec3 ParticleOrigin(vec3 org, vec3 vel, int type, float t, float G)
{
    vec3 p = org + vel * t;

    if (type == PT_FIRE)
    {
        p.z += 0.5 * G * t * t;
    }
    else if (type == PT_GRAV || type == PT_SLOWGRAV)
    {
        // matches R_ParticleOrigin on the CPU, which the clip test uses
        p.z -= 0.5 * G * t * t;
    }
    else if (type == PT_EXPLODE || type == PT_BLOB)
    {
        float e = exp(min(4.0 * t, 30.0));
        p.xy = org.xy + vel.xy * (e - 1.0) * 0.25;
        p.z = org.z + (vel.z - G * 0.25) * (e - 1.0) * 0.25 + G * t * 0.25;
    }
    else if (type == PT_EXPLODE2)
    {
        float d = exp(-t);
        p.xy = org.xy + vel.xy * (1.0 - d);
        p.z = org.z + (vel.z + G) * (1.0 - d) - G * t;
    }
    else if (type == PT_BLOB2)
    {
        float d = exp(-4.0 * t);
        p.xy = org.xy + vel.xy * (1.0 - d) * 0.25;
        p.z = org.z + vel.z * t - 0.5 * G * t * t;
    }

    return p;
}

void main ()
{
    uint base = a_Slot * 4u;

    vec4 r0 = recs[base + 0u];
    vec4 r1 = recs[base + 1u];
    vec4 r2 = recs[base + 2u];
    vec4 r3 = recs[base + 3u];

    int type = int(r1.w + 0.5);
    float t = max(uTime - r0.w, 0.0);

    // Check if the particle is past its lifetime
    if (t >= r3.w)
    {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
        v_Color = vec4(0.0);
        v_Texcoord = vec2(0.0);
        return;
    }

    vec3 org = ParticleOrigin(r0.xyz, r1.xyz, type, t, uGravity);

    // Determine color based on particle type and age
    float idx = r2.x;
    if (type == PT_FIRE) 
        idx = ramps[16 + clamp(int(r2.w + 5.0 * t), 0, 5)];
    else if (type == PT_EXPLODE) 
        idx = ramps[clamp(int(r2.w + 10.0 * t), 0, 7)];
    else if (type == PT_EXPLODE2) 
        idx = ramps[8 + clamp(int(r2.w + 15.0 * t), 0, 7)];

    float alpha = clamp(r2.y - r2.z * t, 0.0, 255.0) / 255.0;
    float size = r3.x + r3.y * t;

    // Scale particles based on distance from the viewer
    if (r3.z != 0.0)
    {
        float d = dot(org - uViewOrigin, uVpn);
        size *= (d < 20.0) ? 1.0 : (1.0 + d * r3.z);
    }

    vec3 corner = org + (uVup * partv[gl_VertexID].x + uVright * partv[gl_VertexID].y) * size;

    gl_Position = WorldProjMatrix * vec4(corner, 1.0);
    v_Color = vec4(palette[clamp(int(idx), 0, 255)].rgb, alpha);
    v_Texcoord = partst[gl_VertexID];
}
