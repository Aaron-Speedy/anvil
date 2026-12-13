// The GPU tests' kernels and draw stages (tests/gpu.sh): avcc compiles
// them for Vulkan, WebGPU, WebGL2 and the CPU.
#include "../../gpu/gpu.h"
#include "kernels.h"
#include <math.h>

__kernel__ void saxpy(saxpy_args *p, int i)
{
    p->y[i] = p->a * p->x[i] + p->y[i];
}

// a sum per group of 64, in shared memory
__shared__ int partial[64];
__kernel__ void reduce(reduce_args *p, int i)
{
    int l = __gpu_local();
    partial[l] = i < p->n ? p->in[i] : 0;
    __gpu_barrier();
    for (int s = 32; s > 0; s >>= 1) {
        if (l < s) partial[l] += partial[l + s];
        __gpu_barrier();
    }
    if (l == 0) p->out[__gpu_group()] = partial[0];
}

// binned by a 64-bit hash (WebGPU and WebGL2 compute it in 32-bit pairs)
__kernel__ void histogram(hist_args *p, int i)
{
    unsigned v = p->data[i];
    unsigned long long x = v * 0x9e3779b97f4a7c15ull + (unsigned)i;
    x ^= x >> 31;
    x = (x << (v & 63)) - (x >> (v >> 26));
    unsigned bin = (unsigned)(x ^ x >> 40) + (x > 0x8000000000000000ull) + ((long long)x < -5);
    __atomic_fetch_add(&p->hist[bin % HIST_BINS], 1u, __ATOMIC_RELAXED);
}

// a 3x3 box blur of RGBA pixels (a word each)
__kernel__ void blur(image_args *p, int i)
{
    int x = i % p->w, y = i / p->w;
    unsigned r = 0, g = 0, b = 0, a = 0, n = 0;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int xx = x + dx, yy = y + dy;
            if (xx >= 0 && xx < p->w && yy >= 0 && yy < p->h) {
                unsigned px = p->src[yy * p->w + xx];
                r += px & 255;
                g += px >> 8 & 255;
                b += px >> 16 & 255;
                a += px >> 24;
                n++;
            }
        }
    }
    p->dst[i] = r / n | g / n << 8 | b / n << 16 | a / n << 24;
}

// particles falling in a box, bouncing off its walls
static float bounce(float *x, float v)
{
    if (*x < -1) { *x = -2 - *x; return -v * 0.9f; }
    if (*x > 1) { *x = 2 - *x; return -v * 0.9f; }
    return v;
}

__kernel__ void simulate(sim_args *a, int i)
{
    particle q = a->p[i];
    q.vy -= 9.8f * a->dt;
    q.x += q.vx * a->dt;
    q.y += q.vy * a->dt;
    q.z += q.vz * a->dt;
    q.vx = bounce(&q.x, q.vx);
    q.vy = bounce(&q.y, q.vy);
    q.vz = bounce(&q.z, q.vz);
    a->p[i] = q;
}

// lit spheres, one per particle: a latitude-longitude grid of SEG by SEG
// quads, two triangles each
__vertex__ vary sphere_vertex(draw_args *a, int v, int inst)
{
    int quad = v / 6, k = v % 6;
    int dr = k == 2 || k == 4 || k == 5, dc = k == 1 || k == 2 || k == 4;
    float th = 3.14159265f * (float)(quad / SEG + dr) / SEG;
    float ph = 6.2831853f * (float)(quad % SEG + dc) / SEG;
    vary o = {0, 0, 0, 0, sinf(th) * cosf(ph), cosf(th), sinf(th) * sinf(ph), inst};
    particle q = a->p[inst];
    float d = 3 - (q.z + a->radius * o.nz);   // the camera at z = 3, looking down -z
    o.x = (q.x + a->radius * o.nx) * 1.5f / a->aspect;
    o.y = (q.y + a->radius * o.ny) * 1.5f;
    o.z = (d - 0.1f) * (10 / 9.9f);   // 0 at 0.1 away, 1 at 10
    o.w = d;
    return o;
}

__pixel__ color sphere_pixel(draw_args *a, vary in)
{
    float l = in.nx * 0.4f + in.ny * 0.7f + in.nz * 0.6f;
    float lit = 0.15f + 0.85f * (l > 0 ? l : 0);
    int h = in.id * 2654435761u >> 16;
    color c;
    c.r = lit * (float)(h & 255) / 255;
    c.g = lit * (float)(h >> 8 & 255) / 255;
    c.b = lit * (0.5f + 0.5f * (float)(in.id % 7) / 6);
    c.a = 1;
    (void)a;
    return c;
}
