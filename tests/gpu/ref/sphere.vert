#version 450
// draw_args { particle *p; float aspect, radius; }: a lit sphere per
// instance, a latitude-longitude grid of 12 by 12 quads (y up: Vulkan's
// is down, so it is negated)
layout(std430, set = 0, binding = 0) readonly buffer Mem { uint w[]; };
layout(std430, set = 0, binding = 0) readonly buffer MemF { float f[]; };
layout(push_constant) uniform Push { uint args, n, base_lo, base_hi, gx, memw; };
layout(location = 0) out vec3 normal;
layout(location = 1) flat out int id;
void main()
{
    int v = gl_VertexIndex, inst = gl_InstanceIndex, quad = v / 6, k = v % 6;
    int dr = k == 2 || k == 4 || k == 5 ? 1 : 0, dc = k == 1 || k == 2 || k == 4 ? 1 : 0;
    float th = 3.14159265 * float(quad / 12 + dr) / 12.0, ph = 6.2831853 * float(quad % 12 + dc) / 12.0;
    normal = vec3(sin(th) * cos(ph), cos(th), sin(th) * sin(ph));
    uint p = (w[args >> 2] - base_lo) / 4u + uint(inst) * 6u;
    float aspect = f[(args + 8u) >> 2], radius = f[(args + 12u) >> 2];
    vec3 q = vec3(f[p], f[p + 1u], f[p + 2u]) + radius * normal;
    float d = 3.0 - q.z;
    gl_Position = vec4(q.x * 1.5 / aspect, -q.y * 1.5, (d - 0.1) * (10.0 / 9.9), d);
    id = inst;
}
