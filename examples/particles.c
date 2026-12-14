// Particles simulated by a kernel and drawn as lit, instanced spheres, on
// Vulkan if there is one, else on the CPU (docs/gpu.md).
//   avcc -O2 examples/particles.c -o particles -ldl -lpthread -lm
//   ./particles > particles.ppm
#define GPU_IMPLEMENTATION
#include "../gpu/gpu.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { float x, y, z, vx, vy, vz; } particle;
typedef struct { particle *p; float dt; } sim_args;
typedef struct { particle *p; float aspect; } draw_args;
typedef struct { float x, y, z, w, nx, ny, nz; int id; } vary;   // clip position first
typedef struct { float r, g, b, a; } color;
enum { N = 512, SEG = 12, W = 640, H = 480 };

static float bounce(float *x, float v)   // off the walls of a box from -1 to 1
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

// vertex v of sphere inst: SEG by SEG quads of latitude and longitude
__vertex__ vary sphere(draw_args *a, int v, int inst)
{
    int quad = v / 6, k = v % 6;
    int dr = k == 2 || k == 4 || k == 5, dc = k == 1 || k == 2 || k == 4;
    float th = 3.14159265f * (float)(quad / SEG + dr) / SEG;
    float ph = 6.2831853f * (float)(quad % SEG + dc) / SEG;
    vary o = {0, 0, 0, 0, sinf(th) * cosf(ph), cosf(th), sinf(th) * sinf(ph), inst};
    particle q = a->p[inst];
    float d = 3 - (q.z + 0.05f * o.nz);   // the camera at z = 3, looking down -z
    o.x = (q.x + 0.05f * o.nx) * 1.5f / a->aspect;
    o.y = (q.y + 0.05f * o.ny) * 1.5f;
    o.z = (d - 0.1f) * (10 / 9.9f);       // 0 at 0.1 away, 1 at 10
    o.w = d;
    return o;
}

__pixel__ color lit(draw_args *a, vary in)
{
    float l = in.nx * 0.4f + in.ny * 0.7f + in.nz * 0.6f;
    float s = 0.15f + 0.85f * (l > 0 ? l : 0);
    unsigned h = (unsigned)in.id * 2654435761u;
    (void)a;
    return (color){s * (float)(h >> 24) / 255, s * (float)(h >> 16 & 255) / 255,
                   s, 1};
}

GPU_EXTERN(simulate);
GPU_EXTERN(sphere);
GPU_EXTERN(lit);

int main(void)
{
    gpu *g = gpu_open(GPU_ANY, 0);
    if (!g) { fprintf(stderr, "%s\n", gpu_error(0)); return 1; }
    fprintf(stderr, "%s\n", gpu_name(g));
    particle *p = gpu_alloc(g, N * sizeof *p);
    for (int i = 0; i < N; i++) {
        float r[6];
        for (int k = 0; k < 6; k++) r[k] = (float)rand() / RAND_MAX * 2 - 1;
        p[i] = (particle){r[0] * .8f, r[1] * .8f, r[2] * .8f, r[3], r[4] + 1, r[5]};
    }
    sim_args s = {p, 1.0f / 120};
    for (int step = 0; step < 60; step++) {
        char const *why = gpu_launch(g, GPU_FN(simulate), N, &s);   // s is copied
        if (why) { fprintf(stderr, "%s\n", why); return 1; }
    }
    gpu_target *t = gpu_target_new(g, W, H);
    draw_args d = {p, (float)W / H};
    gpu_clear(g, t, 0.1f, 0.1f, 0.15f, 1);
    char const *why = gpu_draw(g, t, GPU_FN(sphere), GPU_FN(lit), SEG * SEG * 6, N, &d);
    if (why) { fprintf(stderr, "%s\n", why); return 1; }
    static unsigned char px[W * H * 4];
    gpu_read(g, t, px);   // waits for all of it
    printf("P6\n%d %d\n255\n", W, H);
    for (int k = 0; k < W * H; k++) fwrite(px + k * 4, 1, 3, stdout);
    gpu_close(g);
    return 0;
}
