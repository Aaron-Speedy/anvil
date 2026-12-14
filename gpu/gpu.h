// gpu.h: anvil's GPU runtime. Public domain (see anvil.h).
//
// Kernels and draw stages are ordinary C functions marked __kernel__,
// __vertex__ or __pixel__ (shared data: __shared__), compiled by avcc
// (which emits each one's descriptor, name__gpu: its code for Vulkan,
// WebGPU and WebGL2, or why it cannot run there, and its CPU entry
// point). The program allocates GPU
// memory, fills it through plain pointers, launches and draws, and waits.
// docs/gpu.md has the whole story. One file includes it with
// GPU_IMPLEMENTATION defined (that file is compiled by any C99 compiler;
// it needs dlopen and pthreads):
//
//   gpu *g = gpu_open(GPU_ANY, 0);
//   float *x = gpu_alloc(g, n * sizeof(float));
//   ...
//   char const *why = gpu_launch(g, GPU_FN(saxpy), n, &args);
//   gpu_wait(g);
//
// Devices: GPU_VULKAN (libvulkan, loaded at run time), GPU_CPU (the same
// functions run natively on threads: the reference, and debuggable),
// GPU_WEBGPU and GPU_WEBGL2 (in a browser: gpu.js). GPU_ANY is Vulkan if
// it opens, else the CPU; gpu_kind tells which. Nothing falls back
// silently: a function that cannot run on the device is an error naming
// why, at launch. GPU_DEVICE=cpu (or vulkan) makes GPU_ANY that device;
// GPU_CPU_THREADS=1 runs the CPU device's items in order on one thread
// (for gdb).
#ifndef GPU_H
#define GPU_H
#include <stddef.h>
#include <stdint.h>

#if defined(__AVCC__)
#define __kernel__ __attribute__((kernel))
#define __vertex__ __attribute__((vertex))
#define __pixel__  __attribute__((pixel))
#define __shared__ __attribute__((shared))
#else   // another compiler: plain functions and data (no descriptors)
#define __kernel__
#define __vertex__
#define __pixel__
#define __shared__ __thread
#endif
// The item's index in its group of 64, and the group's; wait for the
// whole group (in a kernel launched for whole groups: see gpu_launch).
int32_t __gpu_local(void);
int32_t __gpu_group(void);
void __gpu_barrier(void);

enum { GPU_ANY, GPU_VULKAN, GPU_WEBGPU, GPU_WEBGL2, GPU_CPU };
enum { GPU_KERNEL, GPU_VERTEX, GPU_PIXEL };
enum { GPU_BARRIER = 1, GPU_ATOMIC = 2 };

// A function's descriptor, as avcc emits it (anvil's av_gpuout, for each
// language, and the CPU's entry point).
typedef struct gpu_fn {
    char const *name;
    void *cpu;                  // kernel: the function; vertex, pixel: name__cpu
    unsigned char const *spirv; // Vulkan's code, or null
    char const *wgsl, *glsl;    // WebGPU's and WebGL2's
    char const *why[3];         // Vulkan, WebGPU, WebGL2: why it cannot run there
    int32_t spirvsize, stage, flags, vary;
    uint64_t flat;              // integer (not interpolated) words of V
    int32_t records, argsize;   // WebGL2's stores per item; bytes of *args
} gpu_fn;
#define GPU_FN(name) (&name##__gpu)
#define GPU_EXTERN(name) extern gpu_fn name##__gpu

typedef struct gpu gpu;
typedef struct gpu_target gpu_target;

// Open a device with memory bytes of GPU memory (0: 256 MiB). Null if it
// cannot; gpu_error(0) then says why.
gpu *gpu_open(int32_t kind, int64_t memory);
void gpu_close(gpu *);
int32_t gpu_kind(gpu *);
char const *gpu_name(gpu *);
// GPU memory, which the host reads and writes through the pointer (16
// bytes aligned); null when full. Pointers inside it may be stored in it.
void *gpu_alloc(gpu *, size_t);
void gpu_free(gpu *, void *);
// Run kernel fn for items 0 to n-1 (with GPU_BARRIER in fn->flags: for n
// rounded up to whole groups of 64; the kernel checks its index). args is
// passed as the kernel's first parameter: in GPU memory, or copied at the
// launch (fn->argsize bytes). Null, or why it cannot run (nothing runs).
char const *gpu_launch(gpu *, gpu_fn const *fn, int64_t n, void const *args);
// A render target: w by h RGBA 8-bit color and a 32-bit float depth.
gpu_target *gpu_target_new(gpu *, int32_t w, int32_t h);
void gpu_target_free(gpu *, gpu_target *);
// Clear color to rgba (0 to 1) and depth to 1.
char const *gpu_clear(gpu *, gpu_target *, float r, float gr, float b, float a);
// Draw count/3 triangles, instances times: vertex stage v for each
// vertex, pixel stage p for each covered pixel nearer than the depth
// there (it is written).
char const *gpu_draw(gpu *, gpu_target *, gpu_fn const *v, gpu_fn const *p, int32_t count,
                     int32_t instances, void const *args);
// Wait for everything launched and drawn: memory then holds the results.
char const *gpu_wait(gpu *);
// The target's pixels, top row first, 4 bytes each (waits).
char const *gpu_read(gpu *, gpu_target *, uint8_t *rgba);
// The first error since the device opened (or gpu_open's), else null.
char const *gpu_error(gpu *);
#endif

#ifdef GPU_IMPLEMENTATION
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

// ---------------------------------------------------------------- memory

// First fit over the device's one block: free ranges sorted by address.
typedef struct { uint64_t off, size; } gpu_range_;
typedef struct { gpu_range_ *v; int32_t n, cap; } gpu_ranges_;

static void gpu_rput_(gpu_ranges_ *r, int32_t at, uint64_t off, uint64_t size)
{
    if (r->n == r->cap) {
        r->cap = r->cap * 2 + 16;
        r->v = (gpu_range_ *)realloc(r->v, sizeof(gpu_range_) * (size_t)r->cap);
    }
    memmove(r->v + at + 1, r->v + at, sizeof(gpu_range_) * (size_t)(r->n - at));
    r->v[at].off = off;
    r->v[at].size = size;
    r->n++;
}

typedef struct { uint64_t off, size; } gpu_used_;

struct gpu_target {
    int32_t w, h;
    // CPU
    uint8_t *color;
    float *depth;
    // Vulkan
    uint64_t img[2], view[2], fb, rbuf;
    uint64_t mem[3];
    void *rmap;
};

typedef struct {
    gpu_fn const *v, *p;     // p null: a compute pipeline of v
    uint64_t pipe;
} gpu_pipe_;

struct gpu {
    int32_t kind;
    char name[256];
    char err[512], msg[512];
    int32_t haserr;
    uint8_t *mem;            // the host's view of GPU memory
    uint64_t size;
    gpu_ranges_ free;
    gpu_used_ *used; int32_t nused, cused;
    void **pending; int32_t npending, cpending;   // args copies, freed at wait
    // Vulkan
    void *lib;
    void *inst, *phys, *dev, *queue, *cmd;
    uint64_t vmem, buf, dsl, layout, pool, set, cpool, fence, rpass;
    gpu_pipe_ *pipes; int32_t npipes, cpipes;
    int32_t recording, maxgx;
    uint32_t memtypes;       // device-local memory types (for images)
    // CPU
    int32_t nthreads;
    void *cpubase;
};

static char gpu_openerr_[512];

static void gpu_seterr_(gpu *g, char const *msg)
{
    if (!g) { snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", msg); return; }
    if (!g->haserr) { snprintf(g->err, sizeof g->err, "%s", msg); g->haserr = 1; }
}

char const *gpu_error(gpu *g)
{
    if (!g) return gpu_openerr_[0] ? gpu_openerr_ : 0;
    return g->haserr ? g->err : 0;
}

int32_t gpu_kind(gpu *g) { return g->kind; }
char const *gpu_name(gpu *g) { return g->name; }

void *gpu_alloc(gpu *g, size_t n)
{
    uint64_t size = ((uint64_t)n + 15) & ~(uint64_t)15;
    if (!size) size = 16;
    for (int32_t k = 0; k < g->free.n; k++) {
        gpu_range_ *r = &g->free.v[k];
        if (r->size < size) continue;
        uint64_t off = r->off;
        r->off += size;
        r->size -= size;
        if (!r->size) {
            memmove(r, r + 1, sizeof(*r) * (size_t)(g->free.n - k - 1));
            g->free.n--;
        }
        if (g->nused == g->cused) {
            g->cused = g->cused * 2 + 16;
            g->used = (gpu_used_ *)realloc(g->used, sizeof(gpu_used_) * (size_t)g->cused);
        }
        g->used[g->nused].off = off;
        g->used[g->nused++].size = size;
        return g->mem + off;
    }
    return 0;
}

void gpu_free(gpu *g, void *p)
{
    if (!p) return;
    uint64_t off = (uint64_t)((uint8_t *)p - g->mem);
    int32_t u = 0;
    while (u < g->nused && g->used[u].off != off) u++;
    if (u == g->nused) { gpu_seterr_(g, "gpu_free: not a block of this device"); return; }
    uint64_t size = g->used[u].size;
    g->used[u] = g->used[--g->nused];
    int32_t at = 0;
    while (at < g->free.n && g->free.v[at].off < off) at++;
    gpu_rput_(&g->free, at, off, size);
    if (at + 1 < g->free.n && g->free.v[at].off + g->free.v[at].size == g->free.v[at + 1].off) {
        g->free.v[at].size += g->free.v[at + 1].size;
        memmove(g->free.v + at + 1, g->free.v + at + 2, sizeof(gpu_range_) * (size_t)(g->free.n - at - 2));
        g->free.n--;
    }
    if (at > 0 && g->free.v[at - 1].off + g->free.v[at - 1].size == g->free.v[at].off) {
        g->free.v[at - 1].size += g->free.v[at].size;
        memmove(g->free.v + at, g->free.v + at + 1, sizeof(gpu_range_) * (size_t)(g->free.n - at - 1));
        g->free.n--;
    }
}

static int gpu_inmem_(gpu *g, void const *p)
{
    return (uint8_t const *)p >= g->mem && (uint8_t const *)p < g->mem + g->size;
}

// args as an offset into GPU memory: in it, or copied (freed at wait)
static char const *gpu_args_(gpu *g, gpu_fn const *fn, void const *args, uint32_t *off)
{
    if (!args) { *off = 0; return 0; }
    if (gpu_inmem_(g, args)) { *off = (uint32_t)((uint8_t const *)args - g->mem); return 0; }
    if (fn->argsize <= 0) {
        snprintf(g->msg, sizeof g->msg, "%s: args is not in GPU memory, and its size is not known", fn->name);
        return g->msg;
    }
    void *c = gpu_alloc(g, (size_t)fn->argsize);
    if (!c) { snprintf(g->msg, sizeof g->msg, "%s: GPU memory is full", fn->name); return g->msg; }
    memcpy(c, args, (size_t)fn->argsize);
    if (g->npending == g->cpending) {
        g->cpending = g->cpending * 2 + 16;
        g->pending = (void **)realloc(g->pending, sizeof(void *) * (size_t)g->cpending);
    }
    g->pending[g->npending++] = c;
    *off = (uint32_t)((uint8_t *)c - g->mem);
    return 0;
}

static char const *gpu_cannot_(gpu *g, gpu_fn const *fn, int32_t stage, int32_t lang)
{
    static char const *const stages[] = {"a kernel", "a vertex stage", "a pixel stage"};
    static char const *const langs[] = {"Vulkan", "WebGPU", "WebGL2"};
    if (!fn) return "no function";
    if (fn->stage != stage) {
        snprintf(g->msg, sizeof g->msg, "%s is not %s", fn->name, stages[stage]);
        return g->msg;
    }
    if (lang >= 0 && fn->why[lang]) {
        snprintf(g->msg, sizeof g->msg, "%s cannot run on %s: %s", fn->name, langs[lang], fn->why[lang]);
        return g->msg;
    }
    if (lang < 0 && !fn->cpu) {
        snprintf(g->msg, sizeof g->msg, "%s has no CPU entry point", fn->name);
        return g->msg;
    }
    return 0;
}

// ---------------------------------------------------------------- CPU

// Items run on a pool of threads, a group of 64 at a time on one thread
// (shared data is thread-local there). A kernel with barriers runs its
// group's 64 items as fibers, switching at each barrier: on x86-64 by a
// switch of the callee-saved registers and the stack, elsewhere by
// swapcontext (which also saves the signal mask: a system call each).
static __thread int32_t gpu_local_, gpu_group_, gpu_fiber_;   // fiber: 1 + its index
static __thread uint8_t gpu_waiting_[64];   // 1 at a barrier, 2 done
typedef void (*gpu_kfn_)(void *, int32_t);
static __thread gpu_kfn_ gpu_fk_;
static __thread void *gpu_fargs_;
static __thread int64_t gpu_fbase_;

#if defined(__x86_64__) && !defined(_WIN32)
#define GPU_FIBERS_ASM 1
void gpu_swap_(void **save, void *to);   // save this stack, continue on to's
__asm__(".text\n.globl gpu_swap_\n.type gpu_swap_, @function\ngpu_swap_:\n"
        "pushq %rbp\npushq %rbx\npushq %r12\npushq %r13\npushq %r14\npushq %r15\n"
        "movq %rsp, (%rdi)\nmovq %rsi, %rsp\n"
        "popq %r15\npopq %r14\npopq %r13\npopq %r12\npopq %rbx\npopq %rbp\nret\n"
        ".size gpu_swap_, .-gpu_swap_\n");
static __thread void *gpu_fsp_[64], *gpu_ssp_;
static __thread int32_t gpu_newfiber_;

static void gpu_fiberentry_(void)
{
    int32_t f = gpu_newfiber_;
    for (;;) {
        gpu_swap_(&gpu_fsp_[f], gpu_ssp_);   // parked until there is an item
        gpu_local_ = f;
        gpu_fk_(gpu_fargs_, (int32_t)(gpu_fbase_ + f));
        gpu_waiting_[f] = 2;
    }
}

static void gpu_fiberinit_(char *stacks, size_t size)
{
    for (int32_t f = 0; f < 64; f++) {
        uintptr_t top = ((uintptr_t)(stacks + (size_t)(f + 1) * size)) & ~(uintptr_t)15;
        void **sp = (void **)(top - 64);
        for (int32_t k = 0; k < 6; k++) sp[k] = 0;
        sp[6] = (void *)(uintptr_t)gpu_fiberentry_;
        sp[7] = 0;
        gpu_fsp_[f] = sp;
        gpu_newfiber_ = f;
        gpu_swap_(&gpu_ssp_, gpu_fsp_[f]);   // it starts, and parks
    }
}
static void gpu_fiberrun_(int32_t f) { gpu_swap_(&gpu_ssp_, gpu_fsp_[f]); }
static void gpu_fiberpark_(int32_t f) { gpu_swap_(&gpu_fsp_[f], gpu_ssp_); }
#else
static __thread ucontext_t *gpu_fibers_, gpu_sched_;
static void gpu_fibermain_(int lo, int hi)
{
    (void)hi;
    int32_t f = (int32_t)lo;
    for (;;) {
        swapcontext(&gpu_fibers_[f], &gpu_sched_);
        gpu_local_ = f;
        gpu_fk_(gpu_fargs_, (int32_t)(gpu_fbase_ + f));
        gpu_waiting_[f] = 2;
    }
}
static void gpu_fiberinit_(char *stacks, size_t size)
{
    static __thread ucontext_t fibers[64];
    gpu_fibers_ = fibers;
    for (int32_t f = 0; f < 64; f++) {
        getcontext(&fibers[f]);
        fibers[f].uc_stack.ss_sp = stacks + (size_t)f * size;
        fibers[f].uc_stack.ss_size = size;
        fibers[f].uc_link = 0;
        makecontext(&fibers[f], (void (*)(void))gpu_fibermain_, 2, (int)f, 0);
        swapcontext(&gpu_sched_, &fibers[f]);
    }
}
static void gpu_fiberrun_(int32_t f) { swapcontext(&gpu_sched_, &gpu_fibers_[f]); }
static void gpu_fiberpark_(int32_t f) { swapcontext(&gpu_fibers_[f], &gpu_sched_); }
#endif

int32_t __gpu_local(void) { return gpu_local_; }
int32_t __gpu_group(void) { return gpu_group_; }
void __gpu_barrier(void)
{
    if (!gpu_fiber_) {
        fputs("gpu: __gpu_barrier in a kernel not launched for whole groups (GPU_BARRIER)\n", stderr);
        abort();
    }
    int32_t f = gpu_fiber_ - 1;
    gpu_waiting_[f] = 1;
    gpu_fiberpark_(f);
    gpu_local_ = f;
}

typedef struct {
    gpu_fn const *fn;
    void *args;
    int64_t n, groups;
    int64_t next;            // the next group to take
    pthread_mutex_t lock;
    // draws
    struct gpu_draw_ *draw;
} gpu_job_;

static int64_t gpu_take_(gpu_job_ *j)
{
    pthread_mutex_lock(&j->lock);
    int64_t k = j->next++;
    pthread_mutex_unlock(&j->lock);
    return k;
}


static void *gpu_worker_(void *p)
{
    gpu_job_ *j = (gpu_job_ *)p;
    gpu_kfn_ k = (gpu_kfn_)(uintptr_t)j->fn->cpu;
    if (!(j->fn->flags & GPU_BARRIER)) {
        for (int64_t gi; (gi = gpu_take_(j)) < j->groups; ) {
            gpu_group_ = (int32_t)gi;
            int64_t e = gi * 64 + 64 < j->n ? gi * 64 + 64 : j->n;
            for (int64_t i = gi * 64; i < e; i++) {
                gpu_local_ = (int32_t)(i - gi * 64);
                k(j->args, (int32_t)i);
            }
        }
        return 0;
    }
    enum { STACK = 1 << 18 };
    char *stacks = (char *)malloc((size_t)STACK * 64);
    if (!stacks) return (void *)1;
    gpu_fk_ = k;
    gpu_fargs_ = j->args;
    gpu_fiberinit_(stacks, STACK);
    for (int64_t gi; (gi = gpu_take_(j)) < j->groups; ) {
        gpu_group_ = (int32_t)gi;
        gpu_fbase_ = gi * 64;
        memset(gpu_waiting_, 0, sizeof gpu_waiting_);
        for (int32_t left = 64; left; ) {   // a round: every item to its next barrier
            left = 0;
            for (int32_t f = 0; f < 64; f++) {
                if (gpu_waiting_[f] == 2) continue;
                gpu_waiting_[f] = 0;
                gpu_fiber_ = f + 1;
                gpu_fiberrun_(f);
                gpu_fiber_ = 0;
                if (gpu_waiting_[f] != 2) left++;
            }
        }
    }
    free(stacks);   // (the fibers, all parked, are dropped)
    return 0;
}

static void gpu_runjob_(gpu *g, gpu_job_ *j, void *(*fn)(void *))
{
    pthread_t t[256];
    int32_t n = g->nthreads < 256 ? g->nthreads : 256;
    pthread_mutex_init(&j->lock, 0);
    for (int32_t k = 0; k < n; k++) pthread_create(&t[k], 0, fn, j);
    for (int32_t k = 0; k < n; k++) pthread_join(t[k], 0);
    pthread_mutex_destroy(&j->lock);
}

static char const *gpu_cpulaunch_(gpu *g, gpu_fn const *fn, int64_t n, void const *args)
{
    gpu_job_ j;
    memset(&j, 0, sizeof j);
    j.fn = fn;
    j.args = (void *)(uintptr_t)args;
    j.groups = (n + 63) / 64;
    j.n = fn->flags & GPU_BARRIER ? j.groups * 64 : n;
    gpu_runjob_(g, &j, gpu_worker_);
    return 0;
}

// Draws: every vertex shaded (in parallel), then the rows split among the
// threads, each rasterizing every triangle in order over its rows.
typedef void (*gpu_vfn_)(void *, int32_t, int32_t, float *);
typedef void (*gpu_pfn_)(void *, float const *, float *);

typedef struct gpu_draw_ {
    gpu_target *t;
    gpu_fn const *v, *p;
    void *args;
    int32_t count, instances, words;
    float *out;              // count * instances vertices, words each
    int32_t nbands;
} gpu_draw_;

static void *gpu_vworker_(void *p)
{
    gpu_job_ *j = (gpu_job_ *)p;
    gpu_draw_ *d = j->draw;
    gpu_vfn_ vf = (gpu_vfn_)(uintptr_t)d->v->cpu;
    for (int64_t k; (k = gpu_take_(j)) < (int64_t)d->count * d->instances; ) {
        int32_t inst = (int32_t)(k / d->count), v = (int32_t)(k % d->count);
        vf(d->args, v, inst, d->out + k * d->words);
    }
    return 0;
}

// a vertex after clipping: clip position and varyings
typedef struct { float w[64]; } gpu_cv_;

static void gpu_lerpv_(gpu_cv_ *r, gpu_cv_ const *a, gpu_cv_ const *b, float t, int32_t words, uint64_t flat)
{
    for (int32_t k = 0; k < words; k++) {
        if ((flat >> k) & 1) r->w[k] = a->w[k];
        else r->w[k] = a->w[k] + (b->w[k] - a->w[k]) * t;
    }
}

static float gpu_edge_(float ax, float ay, float bx, float by, float px, float py)
{
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static void gpu_tri_(gpu_draw_ *d, gpu_cv_ const *v0, gpu_cv_ const *v1, gpu_cv_ const *v2, int32_t y0, int32_t y1)
{
    gpu_target *t = d->t;
    gpu_pfn_ pf = (gpu_pfn_)(uintptr_t)d->p->cpu;
    int32_t words = d->words;
    uint64_t flat = d->v->flat;
    gpu_cv_ const *v[3] = {v0, v1, v2};
    float x[3], y[3], z[3], iw[3];
    for (int32_t k = 0; k < 3; k++) {
        iw[k] = 1.0f / v[k]->w[3];
        x[k] = (v[k]->w[0] * iw[k] + 1.0f) * 0.5f * (float)t->w;
        y[k] = (1.0f - v[k]->w[1] * iw[k]) * 0.5f * (float)t->h;
        z[k] = v[k]->w[2] * iw[k];
    }
    float area = gpu_edge_(x[0], y[0], x[1], y[1], x[2], y[2]);
    if (area == 0.0f) return;
    float minx = x[0], maxx = x[0], miny = y[0], maxy = y[0];
    for (int32_t k = 1; k < 3; k++) {
        if (x[k] < minx) minx = x[k];
        if (x[k] > maxx) maxx = x[k];
        if (y[k] < miny) miny = y[k];
        if (y[k] > maxy) maxy = y[k];
    }
    int32_t px0 = minx < 0 ? 0 : (int32_t)minx, px1 = maxx >= (float)t->w ? t->w - 1 : (int32_t)maxx;
    int32_t py0 = miny < (float)y0 ? y0 : (int32_t)miny, py1 = maxy >= (float)y1 ? y1 - 1 : (int32_t)maxy;
    // top-left rule: an edge is in when it is a top or a left edge
    int32_t bias[3];
    for (int32_t k = 0; k < 3; k++) {
        int32_t a = (k + 1) % 3, b = (k + 2) % 3;   // the edge opposite vertex k: a to b
        float dx = x[b] - x[a], dy = y[b] - y[a];
        if (area < 0) { dx = -dx; dy = -dy; }
        int topleft = (dy == 0 && dx > 0) || dy < 0;   // (y down)
        bias[k] = topleft ? 0 : 1;
    }
    float in[64], col[4];
    for (int32_t py = py0; py <= py1; py++) {
        for (int32_t px = px0; px <= px1; px++) {
            float cx = (float)px + 0.5f, cy = (float)py + 0.5f;
            float b[3];
            int ok = 1;
            for (int32_t k = 0; k < 3 && ok; k++) {
                int32_t a = (k + 1) % 3, c = (k + 2) % 3;
                b[k] = gpu_edge_(x[a], y[a], x[c], y[c], cx, cy) / area;
                if (b[k] < 0 || (b[k] == 0 && bias[k])) ok = 0;
            }
            if (!ok) continue;
            float zz = b[0] * z[0] + b[1] * z[1] + b[2] * z[2];
            if (zz < 0 || zz > 1) continue;
            size_t at = (size_t)py * (size_t)t->w + (size_t)px;
            if (!(zz < t->depth[at])) continue;
            float iwz = b[0] * iw[0] + b[1] * iw[1] + b[2] * iw[2];
            in[0] = cx;
            in[1] = cy;
            in[2] = zz;
            in[3] = iwz;
            for (int32_t k = 4; k < words; k++) {
                if ((flat >> k) & 1) { in[k] = v0->w[k]; continue; }
                in[k] = (b[0] * v0->w[k] * iw[0] + b[1] * v1->w[k] * iw[1] + b[2] * v2->w[k] * iw[2]) / iwz;
            }
            pf(d->args, in, col);
            t->depth[at] = zz;
            for (int32_t k = 0; k < 4; k++) {
                float c = col[k] < 0 ? 0 : col[k] > 1 ? 1 : col[k];
                t->color[at * 4 + (size_t)k] = (uint8_t)(c * 255.0f + 0.5f);
            }
        }
    }
}

// clip a triangle against the near plane (z >= 0) and w > 0, then fan it
static void gpu_cliptri_(gpu_draw_ *d, gpu_cv_ const *tri, int32_t y0, int32_t y1)
{
    gpu_cv_ poly[2][8];
    int32_t n = 3, words = d->words;
    for (int32_t k = 0; k < 3; k++) poly[0][k] = tri[k];
    int32_t cur = 0;
    for (int32_t plane = 0; plane < 2; plane++) {
        int32_t m = 0;
        for (int32_t k = 0; k < n; k++) {
            gpu_cv_ const *a = &poly[cur][k], *b = &poly[cur][(k + 1) % n];
            float da = plane ? a->w[2] : a->w[3] - 1e-6f, db = plane ? b->w[2] : b->w[3] - 1e-6f;
            if (da >= 0) poly[!cur][m++] = *a;
            if ((da >= 0) != (db >= 0)) gpu_lerpv_(&poly[!cur][m++], a, b, da / (da - db), words, d->v->flat);
        }
        cur = !cur;
        n = m;
        if (n < 3) return;
    }
    for (int32_t k = 1; k + 1 < n; k++) gpu_tri_(d, &poly[cur][0], &poly[cur][k], &poly[cur][k + 1], y0, y1);
}

static void *gpu_rworker_(void *p)
{
    gpu_job_ *j = (gpu_job_ *)p;
    gpu_draw_ *d = j->draw;
    for (int64_t band; (band = gpu_take_(j)) < d->nbands; ) {
        int32_t y0 = (int32_t)(band * d->t->h / d->nbands), y1 = (int32_t)((band + 1) * d->t->h / d->nbands);
        gpu_cv_ tri[3];
        for (int32_t inst = 0; inst < d->instances; inst++) {
            for (int32_t v = 0; v + 2 < d->count; v += 3) {
                for (int32_t k = 0; k < 3; k++) {
                    float const *src = d->out + ((int64_t)inst * d->count + v + k) * d->words;
                    memcpy(tri[k].w, src, sizeof(float) * (size_t)d->words);
                }
                gpu_cliptri_(d, tri, y0, y1);
            }
        }
    }
    return 0;
}

static char const *gpu_cpudraw_(gpu *g, gpu_target *t, gpu_fn const *v, gpu_fn const *p, int32_t count,
                                int32_t instances, void const *args)
{
    gpu_draw_ d;
    memset(&d, 0, sizeof d);
    d.t = t;
    d.v = v;
    d.p = p;
    d.args = (void *)(uintptr_t)args;
    d.count = count;
    d.instances = instances;
    d.words = v->vary;
    d.out = (float *)malloc(sizeof(float) * (size_t)count * (size_t)instances * (size_t)d.words + 16);
    if (!d.out) return "out of memory";
    gpu_job_ j;
    memset(&j, 0, sizeof j);
    j.draw = &d;
    gpu_runjob_(g, &j, gpu_vworker_);
    d.nbands = t->h < 64 ? 1 : t->h / 16;
    j.next = 0;
    gpu_runjob_(g, &j, gpu_rworker_);
    free(d.out);
    return 0;
}

// ---------------------------------------------------------------- Vulkan

// The subset of Vulkan 1.1 used here, declared from the specification
// (no headers needed); libvulkan is loaded at run time.
typedef union { float color[4]; struct { float depth; uint32_t stencil; } ds; } gvk_ClearValue;
typedef struct { uint32_t width; uint32_t height; uint32_t depth; } gvk_Extent3D;
typedef struct { uint32_t width; uint32_t height; } gvk_Extent2D;
typedef struct { int32_t x; int32_t y; } gvk_Offset2D;
typedef struct { int32_t x; int32_t y; int32_t z; } gvk_Offset3D;
typedef struct { gvk_Offset2D offset; gvk_Extent2D extent; } gvk_Rect2D;
typedef struct { uint32_t sType; const void *pNext; const char *pApplicationName; uint32_t applicationVersion; const char *pEngineName; uint32_t engineVersion; uint32_t apiVersion; } gvk_ApplicationInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; const gvk_ApplicationInfo *pApplicationInfo; uint32_t enabledLayerCount; const char *const*ppEnabledLayerNames; uint32_t enabledExtensionCount; const char *const*ppEnabledExtensionNames; } gvk_InstanceCreateInfo;
typedef struct { uint32_t maxImageDimension1D; uint32_t maxImageDimension2D; uint32_t maxImageDimension3D; uint32_t maxImageDimensionCube; uint32_t maxImageArrayLayers; uint32_t maxTexelBufferElements; uint32_t maxUniformBufferRange; uint32_t maxStorageBufferRange; uint32_t maxPushConstantsSize; uint32_t maxMemoryAllocationCount; uint32_t maxSamplerAllocationCount; uint64_t bufferImageGranularity; uint64_t sparseAddressSpaceSize; uint32_t maxBoundDescriptorSets; uint32_t maxPerStageDescriptorSamplers; uint32_t maxPerStageDescriptorUniformBuffers; uint32_t maxPerStageDescriptorStorageBuffers; uint32_t maxPerStageDescriptorSampledImages; uint32_t maxPerStageDescriptorStorageImages; uint32_t maxPerStageDescriptorInputAttachments; uint32_t maxPerStageResources; uint32_t maxDescriptorSetSamplers; uint32_t maxDescriptorSetUniformBuffers; uint32_t maxDescriptorSetUniformBuffersDynamic; uint32_t maxDescriptorSetStorageBuffers; uint32_t maxDescriptorSetStorageBuffersDynamic; uint32_t maxDescriptorSetSampledImages; uint32_t maxDescriptorSetStorageImages; uint32_t maxDescriptorSetInputAttachments; uint32_t maxVertexInputAttributes; uint32_t maxVertexInputBindings; uint32_t maxVertexInputAttributeOffset; uint32_t maxVertexInputBindingStride; uint32_t maxVertexOutputComponents; uint32_t maxTessellationGenerationLevel; uint32_t maxTessellationPatchSize; uint32_t maxTessellationControlPerVertexInputComponents; uint32_t maxTessellationControlPerVertexOutputComponents; uint32_t maxTessellationControlPerPatchOutputComponents; uint32_t maxTessellationControlTotalOutputComponents; uint32_t maxTessellationEvaluationInputComponents; uint32_t maxTessellationEvaluationOutputComponents; uint32_t maxGeometryShaderInvocations; uint32_t maxGeometryInputComponents; uint32_t maxGeometryOutputComponents; uint32_t maxGeometryOutputVertices; uint32_t maxGeometryTotalOutputComponents; uint32_t maxFragmentInputComponents; uint32_t maxFragmentOutputAttachments; uint32_t maxFragmentDualSrcAttachments; uint32_t maxFragmentCombinedOutputResources; uint32_t maxComputeSharedMemorySize; uint32_t maxComputeWorkGroupCount[3]; uint32_t maxComputeWorkGroupInvocations; uint32_t maxComputeWorkGroupSize[3]; uint32_t subPixelPrecisionBits; uint32_t subTexelPrecisionBits; uint32_t mipmapPrecisionBits; uint32_t maxDrawIndexedIndexValue; uint32_t maxDrawIndirectCount; float maxSamplerLodBias; float maxSamplerAnisotropy; uint32_t maxViewports; uint32_t maxViewportDimensions[2]; float viewportBoundsRange[2]; uint32_t viewportSubPixelBits; size_t minMemoryMapAlignment; uint64_t minTexelBufferOffsetAlignment; uint64_t minUniformBufferOffsetAlignment; uint64_t minStorageBufferOffsetAlignment; int32_t minTexelOffset; uint32_t maxTexelOffset; int32_t minTexelGatherOffset; uint32_t maxTexelGatherOffset; float minInterpolationOffset; float maxInterpolationOffset; uint32_t subPixelInterpolationOffsetBits; uint32_t maxFramebufferWidth; uint32_t maxFramebufferHeight; uint32_t maxFramebufferLayers; uint32_t framebufferColorSampleCounts; uint32_t framebufferDepthSampleCounts; uint32_t framebufferStencilSampleCounts; uint32_t framebufferNoAttachmentsSampleCounts; uint32_t maxColorAttachments; uint32_t sampledImageColorSampleCounts; uint32_t sampledImageIntegerSampleCounts; uint32_t sampledImageDepthSampleCounts; uint32_t sampledImageStencilSampleCounts; uint32_t storageImageSampleCounts; uint32_t maxSampleMaskWords; uint32_t timestampComputeAndGraphics; float timestampPeriod; uint32_t maxClipDistances; uint32_t maxCullDistances; uint32_t maxCombinedClipAndCullDistances; uint32_t discreteQueuePriorities; float pointSizeRange[2]; float lineWidthRange[2]; float pointSizeGranularity; float lineWidthGranularity; uint32_t strictLines; uint32_t standardSampleLocations; uint64_t optimalBufferCopyOffsetAlignment; uint64_t optimalBufferCopyRowPitchAlignment; uint64_t nonCoherentAtomSize; } gvk_PhysicalDeviceLimits;
typedef struct { uint32_t residencyStandard2DBlockShape; uint32_t residencyStandard2DMultisampleBlockShape; uint32_t residencyStandard3DBlockShape; uint32_t residencyAlignedMipSize; uint32_t residencyNonResidentStrict; } gvk_PhysicalDeviceSparseProperties;
typedef struct { uint32_t apiVersion; uint32_t driverVersion; uint32_t vendorID; uint32_t deviceID; uint32_t deviceType; char deviceName[256]; uint8_t pipelineCacheUUID[16]; gvk_PhysicalDeviceLimits limits; gvk_PhysicalDeviceSparseProperties sparseProperties; } gvk_PhysicalDeviceProperties;
typedef struct { uint32_t robustBufferAccess; uint32_t fullDrawIndexUint32; uint32_t imageCubeArray; uint32_t independentBlend; uint32_t geometryShader; uint32_t tessellationShader; uint32_t sampleRateShading; uint32_t dualSrcBlend; uint32_t logicOp; uint32_t multiDrawIndirect; uint32_t drawIndirectFirstInstance; uint32_t depthClamp; uint32_t depthBiasClamp; uint32_t fillModeNonSolid; uint32_t depthBounds; uint32_t wideLines; uint32_t largePoints; uint32_t alphaToOne; uint32_t multiViewport; uint32_t samplerAnisotropy; uint32_t textureCompressionETC2; uint32_t textureCompressionASTC_LDR; uint32_t textureCompressionBC; uint32_t occlusionQueryPrecise; uint32_t pipelineStatisticsQuery; uint32_t vertexPipelineStoresAndAtomics; uint32_t fragmentStoresAndAtomics; uint32_t shaderTessellationAndGeometryPointSize; uint32_t shaderImageGatherExtended; uint32_t shaderStorageImageExtendedFormats; uint32_t shaderStorageImageMultisample; uint32_t shaderStorageImageReadWithoutFormat; uint32_t shaderStorageImageWriteWithoutFormat; uint32_t shaderUniformBufferArrayDynamicIndexing; uint32_t shaderSampledImageArrayDynamicIndexing; uint32_t shaderStorageBufferArrayDynamicIndexing; uint32_t shaderStorageImageArrayDynamicIndexing; uint32_t shaderClipDistance; uint32_t shaderCullDistance; uint32_t shaderFloat64; uint32_t shaderInt64; uint32_t shaderInt16; uint32_t shaderResourceResidency; uint32_t shaderResourceMinLod; uint32_t sparseBinding; uint32_t sparseResidencyBuffer; uint32_t sparseResidencyImage2D; uint32_t sparseResidencyImage3D; uint32_t sparseResidency2Samples; uint32_t sparseResidency4Samples; uint32_t sparseResidency8Samples; uint32_t sparseResidency16Samples; uint32_t sparseResidencyAliased; uint32_t variableMultisampleRate; uint32_t inheritedQueries; } gvk_PhysicalDeviceFeatures;
typedef struct { uint32_t queueFlags; uint32_t queueCount; uint32_t timestampValidBits; gvk_Extent3D minImageTransferGranularity; } gvk_QueueFamilyProperties;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t queueFamilyIndex; uint32_t queueCount; const float *pQueuePriorities; } gvk_DeviceQueueCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t queueCreateInfoCount; const gvk_DeviceQueueCreateInfo *pQueueCreateInfos; uint32_t enabledLayerCount; const char *const*ppEnabledLayerNames; uint32_t enabledExtensionCount; const char *const*ppEnabledExtensionNames; const gvk_PhysicalDeviceFeatures *pEnabledFeatures; } gvk_DeviceCreateInfo;
typedef struct { uint32_t propertyFlags; uint32_t heapIndex; } gvk_MemoryType;
typedef struct { uint64_t size; uint32_t flags; } gvk_MemoryHeap;
typedef struct { uint32_t memoryTypeCount; gvk_MemoryType memoryTypes[32]; uint32_t memoryHeapCount; gvk_MemoryHeap memoryHeaps[16]; } gvk_PhysicalDeviceMemoryProperties;
typedef struct { uint32_t sType; const void *pNext; uint64_t allocationSize; uint32_t memoryTypeIndex; } gvk_MemoryAllocateInfo;
typedef struct { uint64_t size; uint64_t alignment; uint32_t memoryTypeBits; } gvk_MemoryRequirements;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint64_t size; uint32_t usage; uint32_t sharingMode; uint32_t queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices; } gvk_BufferCreateInfo;
typedef struct { uint32_t binding; uint32_t descriptorType; uint32_t descriptorCount; uint32_t stageFlags; const uint64_t *pImmutableSamplers; } gvk_DescriptorSetLayoutBinding;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t bindingCount; const gvk_DescriptorSetLayoutBinding *pBindings; } gvk_DescriptorSetLayoutCreateInfo;
typedef struct { uint32_t stageFlags; uint32_t offset; uint32_t size; } gvk_PushConstantRange;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t setLayoutCount; const uint64_t *pSetLayouts; uint32_t pushConstantRangeCount; const gvk_PushConstantRange *pPushConstantRanges; } gvk_PipelineLayoutCreateInfo;
typedef struct { uint32_t type; uint32_t descriptorCount; } gvk_DescriptorPoolSize;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t maxSets; uint32_t poolSizeCount; const gvk_DescriptorPoolSize *pPoolSizes; } gvk_DescriptorPoolCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint64_t descriptorPool; uint32_t descriptorSetCount; const uint64_t *pSetLayouts; } gvk_DescriptorSetAllocateInfo;
typedef struct { uint64_t buffer; uint64_t offset; uint64_t range; } gvk_DescriptorBufferInfo;
typedef struct { uint32_t sType; const void *pNext; uint64_t dstSet; uint32_t dstBinding; uint32_t dstArrayElement; uint32_t descriptorCount; uint32_t descriptorType; const void *pImageInfo; const gvk_DescriptorBufferInfo *pBufferInfo; const uint64_t *pTexelBufferView; } gvk_WriteDescriptorSet;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; size_t codeSize; const uint32_t *pCode; } gvk_ShaderModuleCreateInfo;
typedef struct { uint32_t mapEntryCount; const void *pMapEntries; size_t dataSize; const void *pData; } gvk_SpecializationInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t stage; uint64_t module; const char *pName; const gvk_SpecializationInfo *pSpecializationInfo; } gvk_PipelineShaderStageCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; gvk_PipelineShaderStageCreateInfo stage; uint64_t layout; uint64_t basePipelineHandle; int32_t basePipelineIndex; } gvk_ComputePipelineCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t queueFamilyIndex; } gvk_CommandPoolCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint64_t commandPool; uint32_t level; uint32_t commandBufferCount; } gvk_CommandBufferAllocateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; const void *pInheritanceInfo; } gvk_CommandBufferBeginInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t waitSemaphoreCount; const uint64_t *pWaitSemaphores; const uint32_t *pWaitDstStageMask; uint32_t commandBufferCount; const void **pCommandBuffers; uint32_t signalSemaphoreCount; const uint64_t *pSignalSemaphores; } gvk_SubmitInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; } gvk_FenceCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t srcAccessMask; uint32_t dstAccessMask; } gvk_MemoryBarrier;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t imageType; uint32_t format; gvk_Extent3D extent; uint32_t mipLevels; uint32_t arrayLayers; uint32_t samples; uint32_t tiling; uint32_t usage; uint32_t sharingMode; uint32_t queueFamilyIndexCount; const uint32_t *pQueueFamilyIndices; uint32_t initialLayout; } gvk_ImageCreateInfo;
typedef struct { uint32_t r; uint32_t g; uint32_t b; uint32_t a; } gvk_ComponentMapping;
typedef struct { uint32_t aspectMask; uint32_t baseMipLevel; uint32_t levelCount; uint32_t baseArrayLayer; uint32_t layerCount; } gvk_ImageSubresourceRange;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint64_t image; uint32_t viewType; uint32_t format; gvk_ComponentMapping components; gvk_ImageSubresourceRange subresourceRange; } gvk_ImageViewCreateInfo;
typedef struct { uint32_t flags; uint32_t format; uint32_t samples; uint32_t loadOp; uint32_t storeOp; uint32_t stencilLoadOp; uint32_t stencilStoreOp; uint32_t initialLayout; uint32_t finalLayout; } gvk_AttachmentDescription;
typedef struct { uint32_t attachment; uint32_t layout; } gvk_AttachmentReference;
typedef struct { uint32_t flags; uint32_t pipelineBindPoint; uint32_t inputAttachmentCount; const gvk_AttachmentReference *pInputAttachments; uint32_t colorAttachmentCount; const gvk_AttachmentReference *pColorAttachments; const gvk_AttachmentReference *pResolveAttachments; const gvk_AttachmentReference *pDepthStencilAttachment; uint32_t preserveAttachmentCount; const uint32_t *pPreserveAttachments; } gvk_SubpassDescription;
typedef struct { uint32_t srcSubpass; uint32_t dstSubpass; uint32_t srcStageMask; uint32_t dstStageMask; uint32_t srcAccessMask; uint32_t dstAccessMask; uint32_t dependencyFlags; } gvk_SubpassDependency;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t attachmentCount; const gvk_AttachmentDescription *pAttachments; uint32_t subpassCount; const gvk_SubpassDescription *pSubpasses; uint32_t dependencyCount; const gvk_SubpassDependency *pDependencies; } gvk_RenderPassCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint64_t renderPass; uint32_t attachmentCount; const uint64_t *pAttachments; uint32_t width; uint32_t height; uint32_t layers; } gvk_FramebufferCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t vertexBindingDescriptionCount; const void *pVertexBindingDescriptions; uint32_t vertexAttributeDescriptionCount; const void *pVertexAttributeDescriptions; } gvk_PipelineVertexInputStateCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t topology; uint32_t primitiveRestartEnable; } gvk_PipelineInputAssemblyStateCreateInfo;
typedef struct { float x; float y; float width; float height; float minDepth; float maxDepth; } gvk_Viewport;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t viewportCount; const gvk_Viewport *pViewports; uint32_t scissorCount; const gvk_Rect2D *pScissors; } gvk_PipelineViewportStateCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t depthClampEnable; uint32_t rasterizerDiscardEnable; uint32_t polygonMode; uint32_t cullMode; uint32_t frontFace; uint32_t depthBiasEnable; float depthBiasConstantFactor; float depthBiasClamp; float depthBiasSlopeFactor; float lineWidth; } gvk_PipelineRasterizationStateCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t rasterizationSamples; uint32_t sampleShadingEnable; float minSampleShading; const uint32_t *pSampleMask; uint32_t alphaToCoverageEnable; uint32_t alphaToOneEnable; } gvk_PipelineMultisampleStateCreateInfo;
typedef struct { uint32_t failOp; uint32_t passOp; uint32_t depthFailOp; uint32_t compareOp; uint32_t compareMask; uint32_t writeMask; uint32_t reference; } gvk_StencilOpState;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t depthTestEnable; uint32_t depthWriteEnable; uint32_t depthCompareOp; uint32_t depthBoundsTestEnable; uint32_t stencilTestEnable; gvk_StencilOpState front; gvk_StencilOpState back; float minDepthBounds; float maxDepthBounds; } gvk_PipelineDepthStencilStateCreateInfo;
typedef struct { uint32_t blendEnable; uint32_t srcColorBlendFactor; uint32_t dstColorBlendFactor; uint32_t colorBlendOp; uint32_t srcAlphaBlendFactor; uint32_t dstAlphaBlendFactor; uint32_t alphaBlendOp; uint32_t colorWriteMask; } gvk_PipelineColorBlendAttachmentState;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t logicOpEnable; uint32_t logicOp; uint32_t attachmentCount; const gvk_PipelineColorBlendAttachmentState *pAttachments; float blendConstants[4]; } gvk_PipelineColorBlendStateCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t dynamicStateCount; const uint32_t *pDynamicStates; } gvk_PipelineDynamicStateCreateInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t flags; uint32_t stageCount; const gvk_PipelineShaderStageCreateInfo *pStages; const gvk_PipelineVertexInputStateCreateInfo *pVertexInputState; const gvk_PipelineInputAssemblyStateCreateInfo *pInputAssemblyState; const void *pTessellationState; const gvk_PipelineViewportStateCreateInfo *pViewportState; const gvk_PipelineRasterizationStateCreateInfo *pRasterizationState; const gvk_PipelineMultisampleStateCreateInfo *pMultisampleState; const gvk_PipelineDepthStencilStateCreateInfo *pDepthStencilState; const gvk_PipelineColorBlendStateCreateInfo *pColorBlendState; const gvk_PipelineDynamicStateCreateInfo *pDynamicState; uint64_t layout; uint64_t renderPass; uint32_t subpass; uint64_t basePipelineHandle; int32_t basePipelineIndex; } gvk_GraphicsPipelineCreateInfo;
typedef struct { float depth; uint32_t stencil; } gvk_ClearDepthStencilValue;
typedef struct { uint32_t sType; const void *pNext; uint64_t renderPass; uint64_t framebuffer; gvk_Rect2D renderArea; uint32_t clearValueCount; const gvk_ClearValue *pClearValues; } gvk_RenderPassBeginInfo;
typedef struct { uint32_t sType; const void *pNext; uint32_t srcAccessMask; uint32_t dstAccessMask; uint32_t oldLayout; uint32_t newLayout; uint32_t srcQueueFamilyIndex; uint32_t dstQueueFamilyIndex; uint64_t image; gvk_ImageSubresourceRange subresourceRange; } gvk_ImageMemoryBarrier;
typedef struct { uint32_t aspectMask; uint32_t mipLevel; uint32_t baseArrayLayer; uint32_t layerCount; } gvk_ImageSubresourceLayers;
typedef struct { uint64_t bufferOffset; uint32_t bufferRowLength; uint32_t bufferImageHeight; gvk_ImageSubresourceLayers imageSubresource; gvk_Offset3D imageOffset; gvk_Extent3D imageExtent; } gvk_BufferImageCopy;
enum {
    GVK_STYPE_APPLICATION_INFO = 0, GVK_STYPE_INSTANCE_CREATE_INFO = 1, GVK_STYPE_DEVICE_QUEUE_CREATE_INFO = 2,
    GVK_STYPE_DEVICE_CREATE_INFO = 3, GVK_STYPE_SUBMIT_INFO = 4, GVK_STYPE_MEMORY_ALLOCATE_INFO = 5,
    GVK_STYPE_FENCE_CREATE_INFO = 8, GVK_STYPE_BUFFER_CREATE_INFO = 12, GVK_STYPE_IMAGE_CREATE_INFO = 14,
    GVK_STYPE_IMAGE_VIEW_CREATE_INFO = 15, GVK_STYPE_SHADER_MODULE_CREATE_INFO = 16,
    GVK_STYPE_PIPELINE_SHADER_STAGE_CREATE_INFO = 18, GVK_STYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO = 19,
    GVK_STYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO = 20, GVK_STYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO = 22,
    GVK_STYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO = 23, GVK_STYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO = 24,
    GVK_STYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO = 25, GVK_STYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO = 26,
    GVK_STYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO = 27, GVK_STYPE_GRAPHICS_PIPELINE_CREATE_INFO = 28,
    GVK_STYPE_COMPUTE_PIPELINE_CREATE_INFO = 29, GVK_STYPE_PIPELINE_LAYOUT_CREATE_INFO = 30,
    GVK_STYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32, GVK_STYPE_DESCRIPTOR_POOL_CREATE_INFO = 33,
    GVK_STYPE_DESCRIPTOR_SET_ALLOCATE_INFO = 34, GVK_STYPE_WRITE_DESCRIPTOR_SET = 35,
    GVK_STYPE_FRAMEBUFFER_CREATE_INFO = 37, GVK_STYPE_RENDER_PASS_CREATE_INFO = 38,
    GVK_STYPE_COMMAND_POOL_CREATE_INFO = 39, GVK_STYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40,
    GVK_STYPE_COMMAND_BUFFER_BEGIN_INFO = 42, GVK_STYPE_RENDER_PASS_BEGIN_INFO = 43,
    GVK_STYPE_IMAGE_MEMORY_BARRIER = 45, GVK_STYPE_MEMORY_BARRIER = 46,
};
enum {
    GVK_FORMAT_R8G8B8A8_UNORM = 37, GVK_FORMAT_D32_SFLOAT = 126,
    GVK_STAGE_VERTEX = 1, GVK_STAGE_FRAGMENT = 0x10, GVK_STAGE_COMPUTE = 0x20,
    GVK_PIPE_ALL_COMMANDS = 0x10000, GVK_ACCESS_MEMORY_READ = 0x8000, GVK_ACCESS_MEMORY_WRITE = 0x10000,
    GVK_LAYOUT_GENERAL = 1,
};

#define GVK_FUNCS(X) \
    X(int32_t, vkEnumeratePhysicalDevices, (void *, uint32_t *, void **)) \
    X(void, vkGetPhysicalDeviceProperties, (void *, gvk_PhysicalDeviceProperties *)) \
    X(void, vkGetPhysicalDeviceFeatures, (void *, gvk_PhysicalDeviceFeatures *)) \
    X(void, vkGetPhysicalDeviceQueueFamilyProperties, (void *, uint32_t *, gvk_QueueFamilyProperties *)) \
    X(void, vkGetPhysicalDeviceMemoryProperties, (void *, gvk_PhysicalDeviceMemoryProperties *)) \
    X(int32_t, vkCreateDevice, (void *, gvk_DeviceCreateInfo const *, void const *, void **)) \
    X(void, vkDestroyDevice, (void *, void const *)) \
    X(void, vkDestroyInstance, (void *, void const *)) \
    X(void, vkGetDeviceQueue, (void *, uint32_t, uint32_t, void **)) \
    X(int32_t, vkDeviceWaitIdle, (void *)) \
    X(int32_t, vkAllocateMemory, (void *, gvk_MemoryAllocateInfo const *, void const *, uint64_t *)) \
    X(void, vkFreeMemory, (void *, uint64_t, void const *)) \
    X(int32_t, vkMapMemory, (void *, uint64_t, uint64_t, uint64_t, uint32_t, void **)) \
    X(int32_t, vkCreateBuffer, (void *, gvk_BufferCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyBuffer, (void *, uint64_t, void const *)) \
    X(void, vkGetBufferMemoryRequirements, (void *, uint64_t, gvk_MemoryRequirements *)) \
    X(int32_t, vkBindBufferMemory, (void *, uint64_t, uint64_t, uint64_t)) \
    X(int32_t, vkCreateImage, (void *, gvk_ImageCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyImage, (void *, uint64_t, void const *)) \
    X(void, vkGetImageMemoryRequirements, (void *, uint64_t, gvk_MemoryRequirements *)) \
    X(int32_t, vkBindImageMemory, (void *, uint64_t, uint64_t, uint64_t)) \
    X(int32_t, vkCreateImageView, (void *, gvk_ImageViewCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyImageView, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateDescriptorSetLayout, (void *, gvk_DescriptorSetLayoutCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyDescriptorSetLayout, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreatePipelineLayout, (void *, gvk_PipelineLayoutCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyPipelineLayout, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateDescriptorPool, (void *, gvk_DescriptorPoolCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyDescriptorPool, (void *, uint64_t, void const *)) \
    X(int32_t, vkAllocateDescriptorSets, (void *, gvk_DescriptorSetAllocateInfo const *, uint64_t *)) \
    X(void, vkUpdateDescriptorSets, (void *, uint32_t, gvk_WriteDescriptorSet const *, uint32_t, void const *)) \
    X(int32_t, vkCreateShaderModule, (void *, gvk_ShaderModuleCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyShaderModule, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateComputePipelines, (void *, uint64_t, uint32_t, gvk_ComputePipelineCreateInfo const *, void const *, uint64_t *)) \
    X(int32_t, vkCreateGraphicsPipelines, (void *, uint64_t, uint32_t, gvk_GraphicsPipelineCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyPipeline, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateRenderPass, (void *, gvk_RenderPassCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyRenderPass, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateFramebuffer, (void *, gvk_FramebufferCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyFramebuffer, (void *, uint64_t, void const *)) \
    X(int32_t, vkCreateCommandPool, (void *, gvk_CommandPoolCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyCommandPool, (void *, uint64_t, void const *)) \
    X(int32_t, vkAllocateCommandBuffers, (void *, gvk_CommandBufferAllocateInfo const *, void **)) \
    X(int32_t, vkResetCommandBuffer, (void *, uint32_t)) \
    X(int32_t, vkBeginCommandBuffer, (void *, gvk_CommandBufferBeginInfo const *)) \
    X(int32_t, vkEndCommandBuffer, (void *)) \
    X(int32_t, vkCreateFence, (void *, gvk_FenceCreateInfo const *, void const *, uint64_t *)) \
    X(void, vkDestroyFence, (void *, uint64_t, void const *)) \
    X(int32_t, vkWaitForFences, (void *, uint32_t, uint64_t const *, uint32_t, uint64_t)) \
    X(int32_t, vkResetFences, (void *, uint32_t, uint64_t const *)) \
    X(int32_t, vkQueueSubmit, (void *, uint32_t, gvk_SubmitInfo const *, uint64_t))
#define GVK_CMDS(X) \
    X(void, vkCmdBindPipeline, (void *, uint32_t, uint64_t)) \
    X(void, vkCmdBindDescriptorSets, (void *, uint32_t, uint64_t, uint32_t, uint32_t, uint64_t const *, uint32_t, uint32_t const *)) \
    X(void, vkCmdPushConstants, (void *, uint64_t, uint32_t, uint32_t, uint32_t, void const *)) \
    X(void, vkCmdDispatch, (void *, uint32_t, uint32_t, uint32_t)) \
    X(void, vkCmdPipelineBarrier, (void *, uint32_t, uint32_t, uint32_t, uint32_t, gvk_MemoryBarrier const *, uint32_t, \
                             void const *, uint32_t, gvk_ImageMemoryBarrier const *)) \
    X(void, vkCmdBeginRenderPass, (void *, gvk_RenderPassBeginInfo const *, uint32_t)) \
    X(void, vkCmdEndRenderPass, (void *)) \
    X(void, vkCmdSetViewport, (void *, uint32_t, uint32_t, gvk_Viewport const *)) \
    X(void, vkCmdSetScissor, (void *, uint32_t, uint32_t, gvk_Rect2D const *)) \
    X(void, vkCmdDraw, (void *, uint32_t, uint32_t, uint32_t, uint32_t)) \
    X(void, vkCmdClearColorImage, (void *, uint64_t, uint32_t, gvk_ClearValue const *, uint32_t, gvk_ImageSubresourceRange const *)) \
    X(void, vkCmdClearDepthStencilImage, (void *, uint64_t, uint32_t, gvk_ClearValue const *, uint32_t, \
                                    gvk_ImageSubresourceRange const *)) \
    X(void, vkCmdCopyImageToBuffer, (void *, uint64_t, uint32_t, uint64_t, uint32_t, gvk_BufferImageCopy const *))

#define GVK_DECL(ret, name, args) static ret (*gvk_##name) args;
GVK_FUNCS(GVK_DECL)
GVK_CMDS(GVK_DECL)
#undef GVK_DECL
static int32_t (*gvk_vkCreateInstance)(gvk_InstanceCreateInfo const *, void const *, void **);
static void *(*gvk_vkGetInstanceProcAddr)(void *, char const *);

static char const *gpu_vkfail_(gpu *g, char const *what, int32_t r)
{
    snprintf(g->msg, sizeof g->msg, "Vulkan: %s failed (%d)", what, (int)r);
    gpu_seterr_(g, g->msg);
    return g->msg;
}


// a memory type among bits with all of flags, or -1
static int32_t gpu_vkmemtype_(gvk_PhysicalDeviceMemoryProperties const *mp, uint32_t bits, uint32_t flags)
{
    for (uint32_t k = 0; k < mp->memoryTypeCount; k++) {
        if ((bits >> k & 1) && (mp->memoryTypes[k].propertyFlags & flags) == flags) return (int32_t)k;
    }
    return -1;
}

static void gpu_vkrec_(gpu *g)   // recording, with everything before visible to what follows
{
    if (!g->recording) {
        gvk_CommandBufferBeginInfo bi;
        memset(&bi, 0, sizeof bi);
        bi.sType = GVK_STYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = 1;   // one time submit
        gvk_vkBeginCommandBuffer(g->cmd, &bi);
        g->recording = 1;
    }
    gvk_MemoryBarrier mb;
    memset(&mb, 0, sizeof mb);
    mb.sType = GVK_STYPE_MEMORY_BARRIER;
    mb.srcAccessMask = GVK_ACCESS_MEMORY_WRITE;
    mb.dstAccessMask = GVK_ACCESS_MEMORY_READ | GVK_ACCESS_MEMORY_WRITE;
    gvk_vkCmdPipelineBarrier(g->cmd, GVK_PIPE_ALL_COMMANDS, GVK_PIPE_ALL_COMMANDS, 0, 1, &mb, 0, 0, 0, 0);
}

static void gpu_vkclose_(gpu *g)
{
    if (g->dev) {
        gvk_vkDeviceWaitIdle(g->dev);
        for (int32_t k = 0; k < g->npipes; k++) gvk_vkDestroyPipeline(g->dev, g->pipes[k].pipe, 0);
        if (g->rpass) gvk_vkDestroyRenderPass(g->dev, g->rpass, 0);
        if (g->fence) gvk_vkDestroyFence(g->dev, g->fence, 0);
        if (g->cpool) gvk_vkDestroyCommandPool(g->dev, g->cpool, 0);
        if (g->pool) gvk_vkDestroyDescriptorPool(g->dev, g->pool, 0);
        if (g->layout) gvk_vkDestroyPipelineLayout(g->dev, g->layout, 0);
        if (g->dsl) gvk_vkDestroyDescriptorSetLayout(g->dev, g->dsl, 0);
        if (g->buf) gvk_vkDestroyBuffer(g->dev, g->buf, 0);
        if (g->vmem) gvk_vkFreeMemory(g->dev, g->vmem, 0);
        gvk_vkDestroyDevice(g->dev, 0);
    }
    if (g->inst) gvk_vkDestroyInstance(g->inst, 0);
    if (g->lib) dlclose(g->lib);
}

static int gpu_vkopen_(gpu *g, uint64_t memory)
{
    g->lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!g->lib) g->lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!g->lib) { gpu_seterr_(0, "Vulkan: no libvulkan.so.1"); return 0; }
    *(void **)&gvk_vkGetInstanceProcAddr = dlsym(g->lib, "vkGetInstanceProcAddr");
    if (!gvk_vkGetInstanceProcAddr) { gpu_seterr_(0, "Vulkan: no vkGetInstanceProcAddr"); return 0; }
    *(void **)&gvk_vkCreateInstance = gvk_vkGetInstanceProcAddr(0, "vkCreateInstance");
    gvk_ApplicationInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = GVK_STYPE_APPLICATION_INFO;
    ai.pApplicationName = "anvil gpu";
    ai.apiVersion = 1u << 22 | 1u << 12;   // 1.1
    gvk_InstanceCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = GVK_STYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    int32_t r = gvk_vkCreateInstance ? gvk_vkCreateInstance(&ici, 0, &g->inst) : -1;
    if (r) { snprintf(gpu_openerr_, sizeof gpu_openerr_, "Vulkan: vkCreateInstance failed (%d)", (int)r); return 0; }
    int ok = 1;
#define GVK_LOAD(ret, name, args) \
    if (!(*(void **)&gvk_##name = gvk_vkGetInstanceProcAddr(g->inst, #name))) ok = 0;
    GVK_FUNCS(GVK_LOAD)
    GVK_CMDS(GVK_LOAD)
#undef GVK_LOAD
    if (!ok) { gpu_seterr_(0, "Vulkan: a function is missing"); return 0; }
    void *phys[16];
    uint32_t np = 16;
    if (gvk_vkEnumeratePhysicalDevices(g->inst, &np, phys) < 0 || !np) { gpu_seterr_(0, "Vulkan: no device"); return 0; }
    // the first discrete GPU, else the first integrated, else the first
    gvk_PhysicalDeviceProperties *props = (gvk_PhysicalDeviceProperties *)calloc(1, sizeof *props);
    int32_t best = -1, bestrank = 9;
    for (uint32_t k = 0; k < np; k++) {
        gvk_vkGetPhysicalDeviceProperties(phys[k], props);
        int32_t rank = props->deviceType == 2 ? 0 : props->deviceType == 1 ? 1 : props->deviceType == 4 ? 3 : 2;
        if (rank < bestrank) { best = (int32_t)k; bestrank = rank; }
    }
    g->phys = phys[best];
    gvk_vkGetPhysicalDeviceProperties(g->phys, props);
    snprintf(g->name, sizeof g->name, "%.200s (Vulkan %u.%u)", props->deviceName,
             props->apiVersion >> 22, (props->apiVersion >> 12) & 1023);
    uint64_t maxrange = props->limits.maxStorageBufferRange;
    g->maxgx = (int32_t)(props->limits.maxComputeWorkGroupCount[0] > 65535 ? 65535 : props->limits.maxComputeWorkGroupCount[0]);
    uint32_t pc = props->limits.maxPushConstantsSize;
    free(props);
    if (pc < 24) { gpu_seterr_(0, "Vulkan: too few push constants"); return 0; }
    gvk_QueueFamilyProperties qf[32];
    uint32_t nq = 32, qi = 0;
    gvk_vkGetPhysicalDeviceQueueFamilyProperties(g->phys, &nq, qf);
    while (qi < nq && (qf[qi].queueFlags & 3) != 3) qi++;
    if (qi == nq) { gpu_seterr_(0, "Vulkan: no queue for both graphics and compute"); return 0; }
    gvk_PhysicalDeviceFeatures have, want;
    gvk_vkGetPhysicalDeviceFeatures(g->phys, &have);
    memset(&want, 0, sizeof want);
    want.shaderInt64 = have.shaderInt64;
    want.shaderFloat64 = have.shaderFloat64;
    want.vertexPipelineStoresAndAtomics = have.vertexPipelineStoresAndAtomics;
    want.fragmentStoresAndAtomics = have.fragmentStoresAndAtomics;
    float prio = 1;
    gvk_DeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof qci);
    qci.sType = GVK_STYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = qi;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    gvk_DeviceCreateInfo dci;
    memset(&dci, 0, sizeof dci);
    dci.sType = GVK_STYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.pEnabledFeatures = &want;
    if ((r = gvk_vkCreateDevice(g->phys, &dci, 0, &g->dev))) { gpu_vkfail_(g, "vkCreateDevice", r); snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", g->msg); return 0; }
    gvk_vkGetDeviceQueue(g->dev, qi, 0, &g->queue);
    // memory: one buffer over one host-visible, coherent allocation
    gvk_PhysicalDeviceMemoryProperties mp;
    gvk_vkGetPhysicalDeviceMemoryProperties(g->phys, &mp);
    if (memory > maxrange) memory = maxrange & ~(uint64_t)4095;
    gvk_BufferCreateInfo bci;
    memset(&bci, 0, sizeof bci);
    bci.sType = GVK_STYPE_BUFFER_CREATE_INFO;
    bci.size = memory;
    bci.usage = 0x20 | 1 | 2;   // storage, transfer source and destination
    if ((r = gvk_vkCreateBuffer(g->dev, &bci, 0, &g->buf))) { gpu_vkfail_(g, "vkCreateBuffer", r); snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", g->msg); return 0; }
    gvk_MemoryRequirements mr;
    gvk_vkGetBufferMemoryRequirements(g->dev, g->buf, &mr);
    int32_t mt = gpu_vkmemtype_(&mp, mr.memoryTypeBits, 1 | 2 | 4);
    if (mt < 0) mt = gpu_vkmemtype_(&mp, mr.memoryTypeBits, 2 | 4);
    if (mt < 0) { gpu_seterr_(0, "Vulkan: no host-visible, coherent memory"); return 0; }
    for (uint32_t k = 0; k < mp.memoryTypeCount; k++) if (mp.memoryTypes[k].propertyFlags & 1) g->memtypes |= 1u << k;
    gvk_MemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = GVK_STYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    if ((r = gvk_vkAllocateMemory(g->dev, &mai, 0, &g->vmem))) { gpu_vkfail_(g, "vkAllocateMemory", r); snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", g->msg); return 0; }
    gvk_vkBindBufferMemory(g->dev, g->buf, g->vmem, 0);
    void *map = 0;
    if ((r = gvk_vkMapMemory(g->dev, g->vmem, 0, memory, 0, &map))) { gpu_vkfail_(g, "vkMapMemory", r); snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", g->msg); return 0; }
    g->mem = (uint8_t *)map;
    g->size = memory;
    // one descriptor set (the memory), push constants, a command buffer
    gvk_DescriptorSetLayoutBinding lb;
    memset(&lb, 0, sizeof lb);
    lb.descriptorType = 7;   // storage buffer
    lb.descriptorCount = 1;
    lb.stageFlags = GVK_STAGE_VERTEX | GVK_STAGE_FRAGMENT | GVK_STAGE_COMPUTE;
    gvk_DescriptorSetLayoutCreateInfo lci;
    memset(&lci, 0, sizeof lci);
    lci.sType = GVK_STYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci.bindingCount = 1;
    lci.pBindings = &lb;
    gvk_vkCreateDescriptorSetLayout(g->dev, &lci, 0, &g->dsl);
    gvk_PushConstantRange pcr;
    pcr.stageFlags = lb.stageFlags;
    pcr.offset = 0;
    pcr.size = 24;
    gvk_PipelineLayoutCreateInfo plci;
    memset(&plci, 0, sizeof plci);
    plci.sType = GVK_STYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &g->dsl;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    gvk_vkCreatePipelineLayout(g->dev, &plci, 0, &g->layout);
    gvk_DescriptorPoolSize ps = {7, 1};
    gvk_DescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof dpci);
    dpci.sType = GVK_STYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &ps;
    gvk_vkCreateDescriptorPool(g->dev, &dpci, 0, &g->pool);
    gvk_DescriptorSetAllocateInfo dsai;
    memset(&dsai, 0, sizeof dsai);
    dsai.sType = GVK_STYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = g->pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &g->dsl;
    gvk_vkAllocateDescriptorSets(g->dev, &dsai, &g->set);
    gvk_DescriptorBufferInfo dbi = {g->buf, 0, ~(uint64_t)0};
    gvk_WriteDescriptorSet w;
    memset(&w, 0, sizeof w);
    w.sType = GVK_STYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = g->set;
    w.descriptorCount = 1;
    w.descriptorType = 7;
    w.pBufferInfo = &dbi;
    gvk_vkUpdateDescriptorSets(g->dev, 1, &w, 0, 0);
    gvk_CommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof cpci);
    cpci.sType = GVK_STYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = 2;   // reset command buffers
    cpci.queueFamilyIndex = qi;
    gvk_vkCreateCommandPool(g->dev, &cpci, 0, &g->cpool);
    gvk_CommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof cbai);
    cbai.sType = GVK_STYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = g->cpool;
    cbai.commandBufferCount = 1;
    gvk_vkAllocateCommandBuffers(g->dev, &cbai, &g->cmd);
    gvk_FenceCreateInfo fci;
    memset(&fci, 0, sizeof fci);
    fci.sType = GVK_STYPE_FENCE_CREATE_INFO;
    gvk_vkCreateFence(g->dev, &fci, 0, &g->fence);
    // the render pass of every target: color and depth, kept
    gvk_AttachmentDescription ad[2];
    memset(ad, 0, sizeof ad);
    for (int32_t k = 0; k < 2; k++) {
        ad[k].format = k ? GVK_FORMAT_D32_SFLOAT : GVK_FORMAT_R8G8B8A8_UNORM;
        ad[k].samples = 1;
        ad[k].loadOp = 0;    // load
        ad[k].storeOp = 0;   // store
        ad[k].stencilLoadOp = 2;
        ad[k].stencilStoreOp = 1;
        ad[k].initialLayout = ad[k].finalLayout = GVK_LAYOUT_GENERAL;
    }
    gvk_AttachmentReference cref = {0, GVK_LAYOUT_GENERAL}, dref = {1, GVK_LAYOUT_GENERAL};
    gvk_SubpassDescription sd;
    memset(&sd, 0, sizeof sd);
    sd.colorAttachmentCount = 1;
    sd.pColorAttachments = &cref;
    sd.pDepthStencilAttachment = &dref;
    gvk_RenderPassCreateInfo rpci;
    memset(&rpci, 0, sizeof rpci);
    rpci.sType = GVK_STYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 2;
    rpci.pAttachments = ad;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sd;
    if ((r = gvk_vkCreateRenderPass(g->dev, &rpci, 0, &g->rpass))) { gpu_vkfail_(g, "vkCreateRenderPass", r); snprintf(gpu_openerr_, sizeof gpu_openerr_, "%s", g->msg); return 0; }
    return 1;
}

static uint64_t gpu_vkmodule_(gpu *g, gpu_fn const *fn)
{
    gvk_ShaderModuleCreateInfo smci;
    memset(&smci, 0, sizeof smci);
    smci.sType = GVK_STYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = (size_t)fn->spirvsize;
    smci.pCode = (uint32_t const *)(void const *)fn->spirv;
    uint64_t m = 0;
    int32_t r = gvk_vkCreateShaderModule(g->dev, &smci, 0, &m);
    if (r) { gpu_vkfail_(g, "vkCreateShaderModule", r); return 0; }
    return m;
}

static uint64_t gpu_vkpipe_(gpu *g, gpu_fn const *v, gpu_fn const *p)
{
    for (int32_t k = 0; k < g->npipes; k++) if (g->pipes[k].v == v && g->pipes[k].p == p) return g->pipes[k].pipe;
    gvk_PipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof st);
    uint64_t mods[2] = {gpu_vkmodule_(g, v), p ? gpu_vkmodule_(g, p) : 0};
    if (!mods[0] || (p && !mods[1])) return 0;
    for (int32_t k = 0; k < 2; k++) {
        st[k].sType = GVK_STYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[k].stage = !p ? GVK_STAGE_COMPUTE : k ? GVK_STAGE_FRAGMENT : GVK_STAGE_VERTEX;
        st[k].module = mods[k];
        st[k].pName = "main";
    }
    uint64_t pipe = 0;
    int32_t r;
    if (!p) {
        gvk_ComputePipelineCreateInfo c;
        memset(&c, 0, sizeof c);
        c.sType = GVK_STYPE_COMPUTE_PIPELINE_CREATE_INFO;
        c.stage = st[0];
        c.layout = g->layout;
        r = gvk_vkCreateComputePipelines(g->dev, 0, 1, &c, 0, &pipe);
    } else {
        gvk_PipelineVertexInputStateCreateInfo vi;
        memset(&vi, 0, sizeof vi);
        vi.sType = GVK_STYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        gvk_PipelineInputAssemblyStateCreateInfo ia;
        memset(&ia, 0, sizeof ia);
        ia.sType = GVK_STYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = 3;   // triangle list
        gvk_PipelineViewportStateCreateInfo vp;
        memset(&vp, 0, sizeof vp);
        vp.sType = GVK_STYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = vp.scissorCount = 1;
        gvk_PipelineRasterizationStateCreateInfo rs;
        memset(&rs, 0, sizeof rs);
        rs.sType = GVK_STYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.lineWidth = 1;
        gvk_PipelineMultisampleStateCreateInfo ms;
        memset(&ms, 0, sizeof ms);
        ms.sType = GVK_STYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = 1;
        gvk_PipelineDepthStencilStateCreateInfo ds;
        memset(&ds, 0, sizeof ds);
        ds.sType = GVK_STYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds.depthTestEnable = ds.depthWriteEnable = 1;
        ds.depthCompareOp = 1;   // less
        ds.maxDepthBounds = 1;
        gvk_PipelineColorBlendAttachmentState ba;
        memset(&ba, 0, sizeof ba);
        ba.colorWriteMask = 15;
        gvk_PipelineColorBlendStateCreateInfo cb;
        memset(&cb, 0, sizeof cb);
        cb.sType = GVK_STYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        uint32_t dyn[2] = {0, 1};   // viewport, scissor
        gvk_PipelineDynamicStateCreateInfo dy;
        memset(&dy, 0, sizeof dy);
        dy.sType = GVK_STYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;
        gvk_GraphicsPipelineCreateInfo c;
        memset(&c, 0, sizeof c);
        c.sType = GVK_STYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        c.stageCount = 2;
        c.pStages = st;
        c.pVertexInputState = &vi;
        c.pInputAssemblyState = &ia;
        c.pViewportState = &vp;
        c.pRasterizationState = &rs;
        c.pMultisampleState = &ms;
        c.pDepthStencilState = &ds;
        c.pColorBlendState = &cb;
        c.pDynamicState = &dy;
        c.layout = g->layout;
        c.renderPass = g->rpass;
        r = gvk_vkCreateGraphicsPipelines(g->dev, 0, 1, &c, 0, &pipe);
    }
    for (int32_t k = 0; k < 2; k++) if (mods[k]) gvk_vkDestroyShaderModule(g->dev, mods[k], 0);
    if (r) { gpu_vkfail_(g, p ? "vkCreateGraphicsPipelines" : "vkCreateComputePipelines", r); return 0; }
    if (g->npipes == g->cpipes) {
        g->cpipes = g->cpipes * 2 + 16;
        g->pipes = (gpu_pipe_ *)realloc(g->pipes, sizeof(gpu_pipe_) * (size_t)g->cpipes);
    }
    g->pipes[g->npipes].v = v;
    g->pipes[g->npipes].p = p;
    g->pipes[g->npipes++].pipe = pipe;
    return pipe;
}

static void gpu_vkpush_(gpu *g, uint32_t args, uint32_t n, uint32_t gx)
{
    uintptr_t base = (uintptr_t)g->mem;
    uint32_t pc[6] = {args, n, (uint32_t)base, (uint32_t)((uint64_t)base >> 32), gx, 0};
    gvk_vkCmdBindDescriptorSets(g->cmd, 0, g->layout, 0, 1, &g->set, 0, 0);
    gvk_vkCmdBindDescriptorSets(g->cmd, 1, g->layout, 0, 1, &g->set, 0, 0);
    gvk_vkCmdPushConstants(g->cmd, g->layout, GVK_STAGE_VERTEX | GVK_STAGE_FRAGMENT | GVK_STAGE_COMPUTE, 0, 24, pc);
}

static char const *gpu_vklaunch_(gpu *g, gpu_fn const *fn, int64_t n, uint32_t args)
{
    uint64_t pipe = gpu_vkpipe_(g, fn, 0);
    if (!pipe) return g->msg;
    int64_t groups = (n + 63) / 64;
    int64_t gx = groups < g->maxgx ? groups : g->maxgx, gy = gx ? (groups + gx - 1) / gx : 0;
    if (gy > 65535) return "too many items";
    if (!groups) return 0;
    gpu_vkrec_(g);
    gvk_vkCmdBindPipeline(g->cmd, 1, pipe);
    gpu_vkpush_(g, args, (uint32_t)n, (uint32_t)gx);
    gvk_vkCmdDispatch(g->cmd, (uint32_t)gx, (uint32_t)gy, 1);
    return 0;
}

static char const *gpu_vkwait_(gpu *g)
{
    if (!g->recording) return 0;
    gvk_MemoryBarrier mb;
    memset(&mb, 0, sizeof mb);
    mb.sType = GVK_STYPE_MEMORY_BARRIER;
    mb.srcAccessMask = GVK_ACCESS_MEMORY_WRITE;
    mb.dstAccessMask = 0x2000;   // host read
    gvk_vkCmdPipelineBarrier(g->cmd, GVK_PIPE_ALL_COMMANDS, 0x4000, 0, 1, &mb, 0, 0, 0, 0);
    gvk_vkEndCommandBuffer(g->cmd);
    g->recording = 0;
    gvk_SubmitInfo si;
    memset(&si, 0, sizeof si);
    si.sType = GVK_STYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = (void const **)&g->cmd;
    int32_t r = gvk_vkQueueSubmit(g->queue, 1, &si, g->fence);
    if (r) return gpu_vkfail_(g, "vkQueueSubmit", r);
    r = gvk_vkWaitForFences(g->dev, 1, &g->fence, 1, ~(uint64_t)0);
    if (r) return gpu_vkfail_(g, "vkWaitForFences", r);
    gvk_vkResetFences(g->dev, 1, &g->fence);
    gvk_vkResetCommandBuffer(g->cmd, 0);
    return 0;
}

static char const *gpu_vktarget_(gpu *g, gpu_target *t)
{
    gvk_PhysicalDeviceMemoryProperties mp;
    gvk_vkGetPhysicalDeviceMemoryProperties(g->phys, &mp);
    gvk_ImageSubresourceRange rng[2] = {{1, 0, 1, 0, 1}, {2, 0, 1, 0, 1}};
    gvk_ImageMemoryBarrier ib[2];
    memset(ib, 0, sizeof ib);
    for (int32_t k = 0; k < 2; k++) {
        gvk_ImageCreateInfo ic;
        memset(&ic, 0, sizeof ic);
        ic.sType = GVK_STYPE_IMAGE_CREATE_INFO;
        ic.imageType = 1;
        ic.format = k ? GVK_FORMAT_D32_SFLOAT : GVK_FORMAT_R8G8B8A8_UNORM;
        ic.extent.width = (uint32_t)t->w;
        ic.extent.height = (uint32_t)t->h;
        ic.extent.depth = 1;
        ic.mipLevels = ic.arrayLayers = 1;
        ic.samples = 1;
        ic.usage = k ? 0x20 | 2 : 0x10 | 1 | 2;
        int32_t r = gvk_vkCreateImage(g->dev, &ic, 0, &t->img[k]);
        if (r) return gpu_vkfail_(g, "vkCreateImage", r);
        gvk_MemoryRequirements mr;
        gvk_vkGetImageMemoryRequirements(g->dev, t->img[k], &mr);
        gvk_MemoryAllocateInfo mai;
        memset(&mai, 0, sizeof mai);
        mai.sType = GVK_STYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        int32_t mt = gpu_vkmemtype_(&mp, mr.memoryTypeBits, 1);
        mai.memoryTypeIndex = (uint32_t)(mt < 0 ? gpu_vkmemtype_(&mp, mr.memoryTypeBits, 0) : mt);
        if ((r = gvk_vkAllocateMemory(g->dev, &mai, 0, &t->mem[k]))) return gpu_vkfail_(g, "vkAllocateMemory", r);
        gvk_vkBindImageMemory(g->dev, t->img[k], t->mem[k], 0);
        gvk_ImageViewCreateInfo vc;
        memset(&vc, 0, sizeof vc);
        vc.sType = GVK_STYPE_IMAGE_VIEW_CREATE_INFO;
        vc.image = t->img[k];
        vc.viewType = 1;
        vc.format = ic.format;
        vc.subresourceRange = rng[k];
        if ((r = gvk_vkCreateImageView(g->dev, &vc, 0, &t->view[k]))) return gpu_vkfail_(g, "vkCreateImageView", r);
        ib[k].sType = GVK_STYPE_IMAGE_MEMORY_BARRIER;
        ib[k].dstAccessMask = GVK_ACCESS_MEMORY_READ | GVK_ACCESS_MEMORY_WRITE;
        ib[k].oldLayout = 0;
        ib[k].newLayout = GVK_LAYOUT_GENERAL;
        ib[k].srcQueueFamilyIndex = ib[k].dstQueueFamilyIndex = ~0u;
        ib[k].image = t->img[k];
        ib[k].subresourceRange = rng[k];
    }
    gvk_FramebufferCreateInfo fc;
    memset(&fc, 0, sizeof fc);
    fc.sType = GVK_STYPE_FRAMEBUFFER_CREATE_INFO;
    fc.renderPass = g->rpass;
    fc.attachmentCount = 2;
    fc.pAttachments = t->view;
    fc.width = (uint32_t)t->w;
    fc.height = (uint32_t)t->h;
    fc.layers = 1;
    int32_t r = gvk_vkCreateFramebuffer(g->dev, &fc, 0, &t->fb);
    if (r) return gpu_vkfail_(g, "vkCreateFramebuffer", r);
    // readback: a host-visible buffer of the pixels
    gvk_BufferCreateInfo bci;
    memset(&bci, 0, sizeof bci);
    bci.sType = GVK_STYPE_BUFFER_CREATE_INFO;
    bci.size = (uint64_t)t->w * (uint64_t)t->h * 4;
    bci.usage = 2;
    if ((r = gvk_vkCreateBuffer(g->dev, &bci, 0, &t->rbuf))) return gpu_vkfail_(g, "vkCreateBuffer", r);
    gvk_MemoryRequirements mr;
    gvk_vkGetBufferMemoryRequirements(g->dev, t->rbuf, &mr);
    gvk_MemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = GVK_STYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    int32_t mt = gpu_vkmemtype_(&mp, mr.memoryTypeBits, 2 | 4);
    if (mt < 0) return "Vulkan: no host-visible memory for reading pixels";
    mai.memoryTypeIndex = (uint32_t)mt;
    if ((r = gvk_vkAllocateMemory(g->dev, &mai, 0, &t->mem[2]))) return gpu_vkfail_(g, "vkAllocateMemory", r);
    gvk_vkBindBufferMemory(g->dev, t->rbuf, t->mem[2], 0);
    if ((r = gvk_vkMapMemory(g->dev, t->mem[2], 0, bci.size, 0, &t->rmap))) return gpu_vkfail_(g, "vkMapMemory", r);
    gpu_vkrec_(g);
    gvk_vkCmdPipelineBarrier(g->cmd, GVK_PIPE_ALL_COMMANDS, GVK_PIPE_ALL_COMMANDS, 0, 0, 0, 0, 0, 2, ib);
    return 0;
}

static void gpu_vktargetfree_(gpu *g, gpu_target *t)
{
    gpu_vkwait_(g);
    if (t->fb) gvk_vkDestroyFramebuffer(g->dev, t->fb, 0);
    for (int32_t k = 0; k < 2; k++) {
        if (t->view[k]) gvk_vkDestroyImageView(g->dev, t->view[k], 0);
        if (t->img[k]) gvk_vkDestroyImage(g->dev, t->img[k], 0);
    }
    if (t->rbuf) gvk_vkDestroyBuffer(g->dev, t->rbuf, 0);
    for (int32_t k = 0; k < 3; k++) if (t->mem[k]) gvk_vkFreeMemory(g->dev, t->mem[k], 0);
}

static char const *gpu_vkdraw_(gpu *g, gpu_target *t, gpu_fn const *v, gpu_fn const *p, int32_t count,
                               int32_t instances, uint32_t args)
{
    uint64_t pipe = gpu_vkpipe_(g, v, p);
    if (!pipe) return g->msg;
    gpu_vkrec_(g);
    gvk_RenderPassBeginInfo rb;
    memset(&rb, 0, sizeof rb);
    rb.sType = GVK_STYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = g->rpass;
    rb.framebuffer = t->fb;
    rb.renderArea.extent.width = (uint32_t)t->w;
    rb.renderArea.extent.height = (uint32_t)t->h;
    gvk_vkCmdBeginRenderPass(g->cmd, &rb, 0);
    gvk_vkCmdBindPipeline(g->cmd, 0, pipe);
    gvk_Viewport vp = {0, 0, (float)t->w, (float)t->h, 0, 1};
    gvk_vkCmdSetViewport(g->cmd, 0, 1, &vp);
    gvk_vkCmdSetScissor(g->cmd, 0, 1, &rb.renderArea);
    gpu_vkpush_(g, args, 0, 0);
    gvk_vkCmdDraw(g->cmd, (uint32_t)count, (uint32_t)instances, 0, 0);
    gvk_vkCmdEndRenderPass(g->cmd);
    return 0;
}

static void gpu_vkclear_(gpu *g, gpu_target *t, float const *rgba)
{
    gpu_vkrec_(g);
    gvk_ClearValue c, d;
    memset(&c, 0, sizeof c);
    memset(&d, 0, sizeof d);
    memcpy(c.color, rgba, sizeof(float) * 4);
    d.ds.depth = 1;
    gvk_ImageSubresourceRange rc = {1, 0, 1, 0, 1}, rd = {2, 0, 1, 0, 1};
    gvk_vkCmdClearColorImage(g->cmd, t->img[0], GVK_LAYOUT_GENERAL, &c, 1, &rc);
    gvk_vkCmdClearDepthStencilImage(g->cmd, t->img[1], GVK_LAYOUT_GENERAL, &d, 1, &rd);
}

static char const *gpu_vkread_(gpu *g, gpu_target *t, uint8_t *rgba)
{
    gpu_vkrec_(g);
    gvk_BufferImageCopy bc;
    memset(&bc, 0, sizeof bc);
    bc.imageSubresource.aspectMask = 1;
    bc.imageSubresource.layerCount = 1;
    bc.imageExtent.width = (uint32_t)t->w;
    bc.imageExtent.height = (uint32_t)t->h;
    bc.imageExtent.depth = 1;
    gvk_vkCmdCopyImageToBuffer(g->cmd, t->img[0], GVK_LAYOUT_GENERAL, t->rbuf, 1, &bc);
    char const *e = gpu_vkwait_(g);
    if (e) return e;
    memcpy(rgba, t->rmap, (size_t)t->w * (size_t)t->h * 4);
    return 0;
}

// ---------------------------------------------------------------- the API

// the CPU device's threads: GPU_CPU_THREADS, else one per processor
static int32_t gpu_cputhreads_(void)
{
    char const *e = getenv("GPU_CPU_THREADS");
    long n = e ? strtol(e, 0, 10) : (long)sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > 256 ? 256 : (int32_t)n;
}

gpu *gpu_open(int32_t kind, int64_t memory)
{
    if (memory <= 0) memory = 256 << 20;
    memory = (memory + 4095) & ~(int64_t)4095;
    if (kind == GPU_WEBGPU || kind == GPU_WEBGL2) { gpu_seterr_(0, "WebGPU and WebGL2 are in a browser (gpu.js)"); return 0; }
    char const *dev = getenv("GPU_DEVICE");
    if (kind == GPU_ANY && dev && !strcmp(dev, "cpu")) kind = GPU_CPU;
    if (kind == GPU_ANY && dev && !strcmp(dev, "vulkan")) kind = GPU_VULKAN;
    gpu *g = (gpu *)calloc(1, sizeof *g);
    if (!g) return 0;
    g->nthreads = gpu_cputhreads_();
    if (kind == GPU_ANY || kind == GPU_VULKAN) {
        if (gpu_vkopen_(g, (uint64_t)memory)) {
            g->kind = GPU_VULKAN;
        } else {
            gpu_vkclose_(g);
            if (kind == GPU_VULKAN) { free(g); return 0; }
            memset(g, 0, sizeof *g);
            g->nthreads = gpu_cputhreads_();
        }
    }
    if (!g->kind) {
        g->kind = GPU_CPU;
        g->cpubase = malloc((size_t)memory + 4096);
        if (!g->cpubase) { free(g); gpu_seterr_(0, "out of memory"); return 0; }
        g->mem = (uint8_t *)(((uintptr_t)g->cpubase + 4095) & ~(uintptr_t)4095);
        g->size = (uint64_t)memory;
        snprintf(g->name, sizeof g->name, "CPU (%d threads)", (int)g->nthreads);
    }
    gpu_rput_(&g->free, 0, 0, g->size);
    return g;
}

void gpu_close(gpu *g)
{
    if (!g) return;
    if (g->kind == GPU_VULKAN) gpu_vkclose_(g);
    else free(g->cpubase);
    free(g->free.v);
    free(g->used);
    free(g->pending);
    free(g->pipes);
    free(g);
}

char const *gpu_launch(gpu *g, gpu_fn const *fn, int64_t n, void const *args)
{
    char const *e = gpu_cannot_(g, fn, GPU_KERNEL, g->kind == GPU_VULKAN ? 0 : -1);
    if (e) return e;
    if (n < 0 || n > 0x7fffffff) return "the number of items is not 0 to 2^31-1";
    if (g->kind == GPU_CPU) return gpu_cpulaunch_(g, fn, n, args);
    uint32_t off;
    if ((e = gpu_args_(g, fn, args, &off))) return e;
    return gpu_vklaunch_(g, fn, fn->flags & GPU_BARRIER ? (n + 63) / 64 * 64 : n, off);
}

gpu_target *gpu_target_new(gpu *g, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return 0;
    gpu_target *t = (gpu_target *)calloc(1, sizeof *t);
    if (!t) return 0;
    t->w = w;
    t->h = h;
    if (g->kind == GPU_CPU) {
        t->color = (uint8_t *)calloc((size_t)w * (size_t)h, 4);
        t->depth = (float *)malloc(sizeof(float) * (size_t)w * (size_t)h);
        if (!t->color || !t->depth) { free(t->color); free(t->depth); free(t); return 0; }
        for (size_t k = 0; k < (size_t)w * (size_t)h; k++) t->depth[k] = 1;
        return t;
    }
    char const *e = gpu_vktarget_(g, t);
    if (e) { gpu_seterr_(g, e); gpu_vktargetfree_(g, t); free(t); return 0; }
    return t;
}

void gpu_target_free(gpu *g, gpu_target *t)
{
    if (!t) return;
    if (g->kind == GPU_VULKAN) gpu_vktargetfree_(g, t);
    free(t->color);
    free(t->depth);
    free(t);
}

char const *gpu_clear(gpu *g, gpu_target *t, float r, float gr, float b, float a)
{
    float c[4] = {r, gr, b, a};
    if (g->kind == GPU_VULKAN) { gpu_vkclear_(g, t, c); return 0; }
    uint8_t px[4];
    for (int32_t k = 0; k < 4; k++) px[k] = (uint8_t)((c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k]) * 255.0f + 0.5f);
    for (size_t k = 0; k < (size_t)t->w * (size_t)t->h; k++) {
        memcpy(t->color + k * 4, px, 4);
        t->depth[k] = 1;
    }
    return 0;
}

char const *gpu_draw(gpu *g, gpu_target *t, gpu_fn const *v, gpu_fn const *p, int32_t count, int32_t instances,
                     void const *args)
{
    int32_t lang = g->kind == GPU_VULKAN ? 0 : -1;
    char const *e = gpu_cannot_(g, v, GPU_VERTEX, lang);
    if (!e) e = gpu_cannot_(g, p, GPU_PIXEL, lang);
    if (e) return e;
    if (v->vary != p->vary || v->flat != p->flat) {
        snprintf(g->msg, sizeof g->msg, "%s's V and %s's do not match", v->name, p->name);
        return g->msg;
    }
    if (count < 0 || instances < 0) return "negative count";
    if (!count || !instances) return 0;
    if (g->kind == GPU_CPU) return gpu_cpudraw_(g, t, v, p, count, instances, args);
    uint32_t off;
    if ((e = gpu_args_(g, v, args, &off))) return e;
    return gpu_vkdraw_(g, t, v, p, count, instances, off);
}

char const *gpu_wait(gpu *g)
{
    char const *e = g->kind == GPU_VULKAN ? gpu_vkwait_(g) : 0;
    for (int32_t k = 0; k < g->npending; k++) gpu_free(g, g->pending[k]);
    g->npending = 0;
    return e;
}

char const *gpu_read(gpu *g, gpu_target *t, uint8_t *rgba)
{
    if (g->kind == GPU_VULKAN) return gpu_vkread_(g, t, rgba);
    memcpy(rgba, t->color, (size_t)t->w * (size_t)t->h * 4);
    return 0;
}
#endif   // GPU_IMPLEMENTATION
