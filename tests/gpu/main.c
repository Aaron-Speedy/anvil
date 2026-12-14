// The GPU tests: every kernel and the instanced draw on Vulkan and on the
// CPU device, compared (integers exactly, floats within a relative 1e-5,
// images within a pixel threshold), timed at a bigger size; and the
// launches recorded for tests/gpu/web.mjs to replay on WebGPU and WebGL2.
//   main [-dump dir] [-web dir] [-time]
#define _POSIX_C_SOURCE 200809L
#define GPU_IMPLEMENTATION
#include "../../gpu/gpu.h"
#include "kernels.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

GPU_EXTERN(saxpy);
GPU_EXTERN(reduce);
GPU_EXTERN(histogram);
GPU_EXTERN(blur);
GPU_EXTERN(simulate);
GPU_EXTERN(sphere_vertex);
GPU_EXTERN(sphere_pixel);
static gpu_fn const *fns[] = {GPU_FN(saxpy), GPU_FN(reduce), GPU_FN(histogram), GPU_FN(blur), GPU_FN(simulate),
                              GPU_FN(sphere_vertex), GPU_FN(sphere_pixel)};

// random kernels (tests/gpu/kgen.c): rk_args {in, out, n}, 4 words out per item
typedef struct { unsigned *in, *out; int n; } rk_args;
extern gpu_fn const *const rk_fns[];
extern int const rk_count;

// the functions the tests run: fns, or the hand-written GLSL references
// (-ref dir: glslangValidator's SPIR-V of tests/gpu/ref, in fns' order)
static gpu_fn const *cur[7];
static gpu_fn refs[7];
#define F(k) cur[k]

static int failed, passed;
static char const *webdir;   // record the CPU's runs here
static char const *refdir;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec * 1e-6;
}

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }
static float rndf(void) { return (float)(rnd() & 0xffff) / 65536.0f; }

static void check(char const *what, char const *why)
{
    if (why) { printf("  FAIL %s: %s\n", what, why); failed++; }
}

// ---- recording for the browser: memory before, the step, the result

static FILE *jf;
static int njobs;

static void jstr(FILE *f, char const *s)
{
    fputc('"', f);
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(f, "\\%c", *s);
        else if (*s == '\n') fputs("\\n", f);
        else if ((unsigned char)*s < 32) fprintf(f, "\\u%04x", *s);
        else fputc(*s, f);
    }
    fputc('"', f);
}

static void savebin(char const *name, void const *p, size_t n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", webdir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n) { printf("  FAIL cannot write %s\n", path); failed++; }
    if (f) fclose(f);
}

// a job: the memory image (used part) before, a launch or draw, and the
// region to compare after (kind 0 u32 exact, 1 f32 relative, 2 an image)
typedef struct { char const *name; gpu_fn const *fn, *fn2; int64_t n; int32_t count, instances, w, h;
                 size_t args, at, len; int kind, steps; size_t size; } job;

static size_t used(gpu *g) { size_t top = 0; for (int k = 0; k < g->nused; k++) if (g->used[k].off + g->used[k].size > top) top = (size_t)(g->used[k].off + g->used[k].size); return top; }

static void jobbegin(gpu *g, job *j)
{
    j->size = used(g);
    if (!webdir) return;
    char name[128];
    snprintf(name, sizeof name, "%s.before", j->name);
    savebin(name, g->mem, used(g));
}

static void jobend(gpu *g, job const *j, void const *result)
{
    if (!webdir) return;
    char name[128];
    snprintf(name, sizeof name, "%s.after", j->name);
    savebin(name, result, j->len);
    uintptr_t base = (uintptr_t)g->mem;
    fprintf(jf, "%s{\"name\":\"%s\",\"fn\":\"%s\",\"fn2\":\"%s\",\"n\":%lld,\"count\":%d,\"instances\":%d,"
            "\"w\":%d,\"h\":%d,\"args\":%zu,\"at\":%zu,\"len\":%zu,\"kind\":%d,\"steps\":%d,\"size\":%zu,"
            "\"base_lo\":%u,\"base_hi\":%u}\n", njobs++ ? "," : "", j->name, j->fn->name, j->fn2 ? j->fn2->name : "",
            (long long)j->n, j->count, j->instances, j->w, j->h, j->args, j->at, j->len, j->kind, j->steps ? j->steps : 1, j->size,
            (unsigned)base, (unsigned)((uint64_t)base >> 32));
}

// ---- the tests: each sets up on device g, runs, returns a copy of its result

static float *t_saxpy(gpu *g, int n, int copy, double *ms, job *j)
{
    float *x = gpu_alloc(g, sizeof(float) * (size_t)n), *y = gpu_alloc(g, sizeof(float) * (size_t)n);
    saxpy_args *a = gpu_alloc(g, sizeof *a);
    if (!x || !y || !a) { check("saxpy", "out of GPU memory"); return 0; }
    rng = 1;
    for (int i = 0; i < n; i++) { x[i] = rndf() * 2 - 1; y[i] = rndf(); }
    a->a = 2.5f; a->x = x; a->y = y;
    job jj = {"saxpy", F(0), 0, n, 0, 0, 0, 0, (size_t)((uint8_t *)a - g->mem), (size_t)((uint8_t *)y - g->mem),
              sizeof(float) * (size_t)n, 1, 1};
    *j = jj;
    jobbegin(g, j);
    double t = now();
    saxpy_args ac = *a;
    check("saxpy launch", gpu_launch(g, F(0), n, copy ? (void *)&ac : (void *)a));
    check("saxpy wait", gpu_wait(g));
    *ms = now() - t;
    float *r = malloc(sizeof(float) * (size_t)n);
    memcpy(r, y, sizeof(float) * (size_t)n);
    gpu_free(g, x); gpu_free(g, y); gpu_free(g, a);
    return r;
}

static int *t_reduce(gpu *g, int n, double *ms, job *j)
{
    int groups = (n + 63) / 64;
    int *in = gpu_alloc(g, sizeof(int) * (size_t)n), *out = gpu_alloc(g, sizeof(int) * (size_t)groups);
    reduce_args *a = gpu_alloc(g, sizeof *a);
    if (!in || !out || !a) { check("reduce", "out of GPU memory"); return 0; }
    rng = 2;
    for (int i = 0; i < n; i++) in[i] = (int)(rnd() % 2001) - 1000;
    a->in = in; a->out = out; a->n = n;
    job jj = {"reduce", F(1), 0, n, 0, 0, 0, 0, (size_t)((uint8_t *)a - g->mem), (size_t)((uint8_t *)out - g->mem),
              sizeof(int) * (size_t)groups, 0, 1};
    *j = jj;
    jobbegin(g, j);
    double t = now();
    check("reduce launch", gpu_launch(g, F(1), n, a));
    check("reduce wait", gpu_wait(g));
    *ms = now() - t;
    int *r = malloc(sizeof(int) * (size_t)groups);
    memcpy(r, out, sizeof(int) * (size_t)groups);
    long long want = 0, got = 0;
    for (int i = 0; i < n; i++) want += in[i];
    for (int k = 0; k < groups; k++) got += out[k];
    if (want != got) { printf("  FAIL reduce: total %lld, not %lld\n", got, want); failed++; }
    gpu_free(g, in); gpu_free(g, out); gpu_free(g, a);
    return r;
}

static unsigned *t_hist(gpu *g, int n, double *ms, job *j)
{
    unsigned *d = gpu_alloc(g, sizeof(unsigned) * (size_t)n), *h = gpu_alloc(g, sizeof(unsigned) * HIST_BINS);
    hist_args *a = gpu_alloc(g, sizeof *a);
    if (!d || !h || !a) { check("histogram", "out of GPU memory"); return 0; }
    rng = 3;
    for (int i = 0; i < n; i++) d[i] = rnd();
    memset(h, 0, sizeof(unsigned) * HIST_BINS);
    a->data = d; a->hist = h;
    job jj = {"histogram", F(2), 0, n, 0, 0, 0, 0, (size_t)((uint8_t *)a - g->mem), (size_t)((uint8_t *)h - g->mem),
              sizeof(unsigned) * HIST_BINS, 0, 1};
    *j = jj;
    jobbegin(g, j);
    double t = now();
    check("histogram launch", gpu_launch(g, F(2), n, a));
    check("histogram wait", gpu_wait(g));
    *ms = now() - t;
    unsigned *r = malloc(sizeof(unsigned) * HIST_BINS);
    memcpy(r, h, sizeof(unsigned) * HIST_BINS);
    unsigned total = 0;
    for (int k = 0; k < HIST_BINS; k++) total += h[k];
    if (total != (unsigned)n) { printf("  FAIL histogram: %u counted, not %d\n", total, n); failed++; }
    gpu_free(g, d); gpu_free(g, h); gpu_free(g, a);
    return r;
}

static unsigned *t_blur(gpu *g, int w, int h, double *ms, job *j)
{
    unsigned *src = gpu_alloc(g, (size_t)w * (size_t)h * 4);
    unsigned *dst = gpu_alloc(g, (size_t)w * (size_t)h * 4);
    image_args *a = gpu_alloc(g, sizeof *a);
    if (!src || !dst || !a) { check("blur", "out of GPU memory"); return 0; }
    rng = 4;
    for (int i = 0; i < w * h; i++) src[i] = rnd() << 8 ^ rnd();
    a->src = src; a->dst = dst; a->w = w; a->h = h;
    job jj = {"blur", F(3), 0, (int64_t)w * h, 0, 0, w, h, (size_t)((uint8_t *)a - g->mem),
              (size_t)((uint8_t *)dst - g->mem), (size_t)w * (size_t)h * 4, 0, 1};
    *j = jj;
    jobbegin(g, j);
    double t = now();
    check("blur launch", gpu_launch(g, F(3), (int64_t)w * h, a));
    check("blur wait", gpu_wait(g));
    *ms = now() - t;
    unsigned *r = malloc((size_t)w * (size_t)h * 4);
    memcpy(r, dst, (size_t)w * (size_t)h * 4);
    gpu_free(g, src); gpu_free(g, dst); gpu_free(g, a);
    return r;
}

static particle *mkparticles(gpu *g, int n)
{
    particle *p = gpu_alloc(g, sizeof(particle) * (size_t)n);
    if (!p) return 0;
    rng = 5;
    for (int i = 0; i < n; i++) {
        particle q = {rndf() * 1.6f - 0.8f, rndf() * 1.6f - 0.8f, rndf() * 1.6f - 0.8f,
                      rndf() * 2 - 1, rndf() * 2, rndf() * 2 - 1};
        p[i] = q;
    }
    return p;
}

// steps simulation steps (each a launch); args copied at each launch
// (copy), or in GPU memory
static particle *t_sim(gpu *g, int n, int steps, int copy, double *ms, job *j)
{
    particle *p = mkparticles(g, n);
    sim_args *ag = gpu_alloc(g, sizeof *ag);
    if (!p || !ag) { check("simulate", "out of GPU memory"); return 0; }
    sim_args a = {p, 1.0f / 120};
    *ag = a;
    job jj = {"simulate", F(4), 0, n, 0, 0, 0, 0, (size_t)((uint8_t *)ag - g->mem),
              (size_t)((uint8_t *)p - g->mem), sizeof(particle) * (size_t)n, 1, steps};
    *j = jj;
    jobbegin(g, j);
    double t = now();
    for (int s = 0; s < steps; s++) check("simulate launch", gpu_launch(g, F(4), n, copy ? (void *)&a : (void *)ag));
    check("simulate wait", gpu_wait(g));
    *ms = now() - t;
    particle *r = malloc(sizeof(particle) * (size_t)n);
    memcpy(r, p, sizeof(particle) * (size_t)n);
    gpu_free(g, p);
    gpu_free(g, ag);
    return r;
}

static uint8_t *t_draw(gpu *g, int n, int w, int h, double *ms, job *j)
{
    particle *p = mkparticles(g, n);
    draw_args *a = gpu_alloc(g, sizeof *a);
    gpu_target *t = gpu_target_new(g, w, h);
    if (!p || !a || !t) { check("draw", "out of GPU memory, or no target"); return 0; }
    a->p = p; a->aspect = (float)w / (float)h; a->radius = n > 100 ? 0.03f : 0.12f;
    job jj = {"spheres", F(5), F(6), 0, SEG * SEG * 6, n, w, h,
              (size_t)((uint8_t *)a - g->mem), 0, (size_t)w * (size_t)h * 4, 2, 1};
    *j = jj;
    jobbegin(g, j);
    double t0 = now();
    check("clear", gpu_clear(g, t, 0.1f, 0.1f, 0.15f, 1));
    check("draw", gpu_draw(g, t, F(5), F(6), SEG * SEG * 6, n, a));
    uint8_t *r = malloc((size_t)w * (size_t)h * 4);
    check("read", gpu_read(g, t, r));
    *ms = now() - t0;
    gpu_target_free(g, t);
    gpu_free(g, p);
    gpu_free(g, a);
    return r;
}

// ---- comparisons

static void cmpu(char const *what, void const *a, void const *b, size_t n)
{
    if (!a || !b) { failed++; return; }
    uint32_t const *x = a, *y = b;
    for (size_t k = 0; k < n; k++) {
        if (x[k] != y[k]) { printf("  FAIL %s: word %zu is %u on Vulkan, %u on the CPU\n", what, k, x[k], y[k]); failed++; return; }
    }
    passed++;
}

static void cmpf(char const *what, float const *a, float const *b, size_t n, double tol)
{
    if (!a || !b) { failed++; return; }
    double worst = 0;
    for (size_t k = 0; k < n; k++) {
        double d = fabs((double)a[k] - (double)b[k]) / (fabs((double)b[k]) > 1 ? fabs((double)b[k]) : 1);
        if (d > worst) worst = d;
    }
    if (worst > tol) { printf("  FAIL %s: relative difference %.3g\n", what, worst); failed++; return; }
    passed++;
}

// pixels whose channels differ by more than 24 levels: at most 0.5%
static void cmpimg(char const *what, uint8_t const *a, uint8_t const *b, int w, int h)
{
    if (!a || !b) { failed++; return; }
    int bad = 0;
    for (int k = 0; k < w * h; k++) {
        for (int c = 0; c < 4; c++) if (abs(a[k * 4 + c] - b[k * 4 + c]) > 24) { bad++; break; }
    }
    double frac = (double)bad / (w * h);
    if (frac > 0.005) { printf("  FAIL %s: %.2f%% of pixels differ\n", what, frac * 100); failed++; return; }
    passed++;
}

static unsigned *t_rk(gpu *g, int k, int n, job *j, char *name)
{
    rk_args *a = gpu_alloc(g, sizeof *a);
    unsigned *in = gpu_alloc(g, sizeof(unsigned) * (size_t)n), *out = gpu_alloc(g, sizeof(unsigned) * 4 * (size_t)n);
    if (!a || !in || !out) { check("random kernels", "out of GPU memory"); return 0; }
    rng = 7u + (uint32_t)k;
    for (int i = 0; i < n; i++) in[i] = rnd() << 8 ^ rnd();
    memset(out, 0, sizeof(unsigned) * 4 * (size_t)n);
    a->in = in; a->out = out; a->n = n;
    snprintf(name, 32, "%s", rk_fns[k]->name);
    job jj = {name, rk_fns[k], 0, n, 0, 0, 0, 0, (size_t)((uint8_t *)a - g->mem), (size_t)((uint8_t *)out - g->mem),
              sizeof(unsigned) * 4 * (size_t)n, 0, 1, 0};
    *j = jj;
    jobbegin(g, j);
    check(name, gpu_launch(g, rk_fns[k], n, a));
    check(name, gpu_wait(g));
    unsigned *r = malloc(sizeof(unsigned) * 4 * (size_t)n);
    memcpy(r, out, sizeof(unsigned) * 4 * (size_t)n);
    gpu_free(g, a); gpu_free(g, in); gpu_free(g, out);
    return r;
}

static void writeppm(char const *path, uint8_t const *rgba, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int k = 0; k < w * h; k++) fwrite(rgba + k * 4, 1, 3, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    char const *dump = 0;
    int timing = 0;
    for (int k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "-dump") && k + 1 < argc) dump = argv[++k];
        else if (!strcmp(argv[k], "-web") && k + 1 < argc) webdir = argv[++k];
        else if (!strcmp(argv[k], "-time")) timing = 1;
        else if (!strcmp(argv[k], "-ref") && k + 1 < argc) refdir = argv[++k];
    }
    static char const *refname[7] = {"saxpy", "reduce", "histogram", "blur", "simulate", "sphere.vert", "sphere.frag"};
    for (int k = 0; k < 7; k++) {
        cur[k] = fns[k];
        if (!refdir) continue;
        char path[512];
        snprintf(path, sizeof path, "%s/%s.spv", refdir, refname[k]);
        FILE *f = fopen(path, "rb");
        if (!f) { printf("gpu: cannot read %s\n", path); return 1; }
        static unsigned char code[7][1 << 16];
        refs[k] = *fns[k];
        refs[k].spirv = code[k];
        refs[k].spirvsize = (int32_t)fread(code[k], 1, sizeof code[k], f);
        fclose(f);
    }
    if (dump) {   // every function's code, and why it cannot run
        size_t nf = sizeof fns / sizeof *fns;
        for (size_t k = 0; k < nf + (size_t)rk_count; k++) {
            gpu_fn const *f = k < nf ? fns[k] : rk_fns[k - nf];
            char path[512];
            snprintf(path, sizeof path, "%s/%s.spv", dump, f->name);
            FILE *o = fopen(path, "wb");
            if (o && f->spirv) fwrite(f->spirv, 1, (size_t)f->spirvsize, o);
            if (o) fclose(o);
            for (int l = 0; l < 3; l++) if (f->why[l]) printf("%s: %s: %s\n", f->name, l ? l == 1 ? "WebGPU" : "WebGL2" : "Vulkan", f->why[l]);
        }
    }
    gpu *dv[2] = {gpu_open(GPU_VULKAN, 1 << 30), gpu_open(GPU_CPU, 1 << 30)};
    if (!dv[0]) printf("gpu: no Vulkan device (%s)\n", gpu_error(0));
    if (!dv[1]) { printf("gpu: no CPU device (%s)\n", gpu_error(0)); return 1; }
    for (int d = 0; d < 2; d++) if (dv[d]) printf("device: %s\n", gpu_name(dv[d]));
    if (webdir) {   // the functions, then the jobs (the CPU's runs)
        char path[512];
        snprintf(path, sizeof path, "%s/jobs.json", webdir);
        jf = fopen(path, "w");
        fputs("{\"fns\":{", jf);
        size_t nf = sizeof fns / sizeof *fns;
        for (size_t k = 0; k < nf + (size_t)rk_count; k++) {
            gpu_fn const *f = k < nf ? fns[k] : rk_fns[k - nf];
            fprintf(jf, "%s\"%s\":{\"name\":\"%s\",\"stage\":%d,\"flags\":%d,\"vary\":%d,\"flat\":%llu,\"records\":%d,\"wgsl\":",
                    k ? "," : "", f->name, f->name, f->stage, f->flags, f->vary, (unsigned long long)f->flat, f->records);
            jstr(jf, f->wgsl);
            fputs(",\"glsl\":", jf);
            jstr(jf, f->glsl);
            fputs(",\"why\":[", jf);
            for (int l = 0; l < 3; l++) { if (l) fputc(',', jf); if (f->why[l]) jstr(jf, f->why[l]); else fputs("null", jf); }
            fputs("]}\n", jf);
        }
        fputs("},\"jobs\":[\n", jf);
    }
    // correctness: Vulkan (anvil's code, and the GLSL references) against
    // the CPU, at small sizes; the CPU's runs recorded
    int N = 100003, W = 173, H = 131;
    double ms[3];
    void *r[3][6];
    job jb;
    memset(r, 0, sizeof r);
    for (int d = 1; d >= 0; d--) {
        for (int ref = 0; ref <= (d == 0 && refdir); ref++) {
            gpu *g = dv[d];
            if (!g) continue;
            int at = ref ? 2 : d;
            for (int k = 0; k < 7; k++) cur[k] = ref ? &refs[k] : fns[k];
            char const *saved = webdir;
            if (d == 0) webdir = 0;
            r[at][0] = t_saxpy(g, N, d == 0, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][0]);
            r[at][1] = t_reduce(g, N, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][1]);
            r[at][2] = t_hist(g, N, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][2]);
            r[at][3] = t_blur(g, W, H, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][3]);
            r[at][4] = t_sim(g, 4099, 10, d == 0, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][4]);
            r[at][5] = t_draw(g, 37, 320, 240, &ms[d], &jb); if (webdir) jobend(g, &jb, r[at][5]);
            webdir = saved;
        }
    }
    for (int k = 0; k < 7; k++) cur[k] = fns[k];
    for (int k = 0; k < rk_count; k++) {   // random kernels: the CPU's run recorded
        char name[2][32];
        unsigned *x[2] = {0, 0};
        for (int d = 1; d >= 0; d--) {
            if (!dv[d]) continue;
            char const *saved = webdir;
            if (d == 0) webdir = 0;
            x[d] = t_rk(dv[d], k, 1031, &jb, name[d]);
            if (webdir && x[d]) jobend(dv[d], &jb, x[d]);
            webdir = saved;
        }
        if (dv[0] && x[0] && x[1]) cmpu(rk_fns[k]->name, x[0], x[1], 4 * 1031);
        free(x[0]);
        free(x[1]);
    }
    if (jf) { fputs("]}\n", jf); fclose(jf); }
    if (dump && r[1][5]) {   // (and the reference's)
        if (r[2][5]) { char rp[512]; snprintf(rp, sizeof rp, "%s/spheres-glsl.ppm", dump); writeppm(rp, r[2][5], 320, 240); }
        char path[512];
        snprintf(path, sizeof path, "%s/spheres-cpu.ppm", dump);
        writeppm(path, r[1][5], 320, 240);
        if (r[0][5]) { snprintf(path, sizeof path, "%s/spheres-vulkan.ppm", dump); writeppm(path, r[0][5], 320, 240); }
    }
    for (int at = 0; at <= 2; at += 2) {
        if (!dv[0] || (at == 2 && !refdir)) continue;
        char const *sfx = at ? " (GLSL reference)" : "";
        char nm[6][64];
        static char const *tn[6] = {"saxpy", "reduce", "histogram", "blur", "simulate", "spheres"};
        for (int k = 0; k < 6; k++) snprintf(nm[k], sizeof nm[k], "%s%s", tn[k], sfx);
        cmpf(nm[0], r[at][0], r[1][0], (size_t)N, 1e-5);
        cmpu(nm[1], r[at][1], r[1][1], (size_t)(N + 63) / 64);
        cmpu(nm[2], r[at][2], r[1][2], HIST_BINS);
        cmpu(nm[3], r[at][3], r[1][3], (size_t)W * H);
        cmpf(nm[4], r[at][4], r[1][4], 4099 * 6, 1e-4);
        cmpimg(nm[5], r[at][5], r[1][5], 320, 240);
    }
    if (timing && dv[0]) {   // bigger: the best of 5, ms (Vulkan includes submitting and waiting)
        webdir = 0;
        printf("%-36s %9s %9s %6s %9s\n", "", "anvil", "GLSL", "a/G", "CPU");
        static char const *rows[6] = {"saxpy, 16M floats", "reduce, 16M ints", "histogram, 16M", "blur, 2048x2048 RGBA",
                                      "particles, 1M x 20 steps", "spheres, 4096 x 864 verts, 1024x768"};
        for (int t = 0; t < 6; t++) {
            double best[3] = {1e30, 1e30, 1e30};
            for (int c = 0; c < 3; c++) {
                int d = c == 1 ? 1 : 0;
                if (c == 2 && !refdir) continue;
                for (int k = 0; k < 7; k++) cur[k] = c == 2 ? &refs[k] : fns[k];
                for (int rep = 0; rep < (d ? 2 : 5); rep++) {
                    double m = 0;
                    void *x = 0;
                    switch (t) {
                    case 0: x = t_saxpy(dv[d], 16 << 20, 0, &m, &jb); break;
                    case 1: x = t_reduce(dv[d], 16 << 20, &m, &jb); break;
                    case 2: x = t_hist(dv[d], 16 << 20, &m, &jb); break;
                    case 3: x = t_blur(dv[d], 2048, 2048, &m, &jb); break;
                    case 4: x = t_sim(dv[d], 1 << 20, 20, 1, &m, &jb); break;
                    case 5: x = t_draw(dv[d], 4096, 1024, 768, &m, &jb); break;
                    }
                    free(x);
                    if (m < best[c]) best[c] = m;
                }
            }
            if (refdir) printf("%-36s %9.2f %9.2f %6.2f %9.2f\n", rows[t], best[0], best[2], best[0] / best[2], best[1]);
            else printf("%-36s %9.2f %9s %6s %9.2f\n", rows[t], best[0], "-", "-", best[1]);
        }
        for (int k = 0; k < 7; k++) cur[k] = fns[k];
    }
    for (int d = 0; d < 3; d++) for (int k = 0; k < 6; k++) free(r[d][k]);
    for (int d = 0; d < 2; d++) if (dv[d] && gpu_error(dv[d])) { printf("  FAIL device: %s\n", gpu_error(dv[d])); failed++; }
    gpu_close(dv[0]);
    gpu_close(dv[1]);
    printf("gpu tests: %d passed, %d failed\n", passed, failed);
    return failed != 0;
}
