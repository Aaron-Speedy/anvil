# The GPU

Kernels and shader stages are ordinary C functions. avcc compiles each
one for Vulkan (SPIR-V), WebGPU (WGSL), WebGL2 (GLSL ES 3.00) and the
CPU, all at once, and `gpu/gpu.h` runs them: on a GPU through Vulkan
(libvulkan, loaded at run time), or on the CPU device, which runs the
same functions natively on threads and is the reference every GPU result
is tested against. In a browser, `gpu/gpu.js` runs the WGSL or GLSL.
Nothing falls back silently: a function that cannot run on a device says
why, naming its file and line, and does not run.

Contents:

1. The API
2. A program: particles drawn as lit spheres
3. Writing kernels and stages
4. Per-target rules
5. Errors and debugging
6. Measured: correctness, speed, compile time
7. How it works
8. Core3: gpu(for), pixels(), instances()
9. Phase 2

## 1. The API

```c
#define GPU_IMPLEMENTATION      // in one file
#include "gpu/gpu.h"

__kernel__ void k(Args *a, int i);                        // item i
__vertex__ V v(Args *a, int vertex, int instance);        // V: x y z w ...
__pixel__ Color p(Args *a, V in);                         // Color: r g b a
__shared__ int tile[64];                                  // per group of 64
__gpu_barrier(); __gpu_local(); __gpu_group();            // in kernels

gpu *gpu_open(int32_t kind, int64_t memory);  // GPU_ANY, _VULKAN, _CPU
void gpu_close(gpu *);
int32_t gpu_kind(gpu *);                      // which one opened
char const *gpu_name(gpu *);                  // "Intel(R) UHD ... (Vulkan 1.4)"
void *gpu_alloc(gpu *, size_t);               // GPU memory, a plain pointer
void gpu_free(gpu *, void *);
char const *gpu_launch(gpu *, gpu_fn const *, int64_t n, void const *args);
gpu_target *gpu_target_new(gpu *, int32_t w, int32_t h);  // RGBA8 + depth
void gpu_target_free(gpu *, gpu_target *);
char const *gpu_clear(gpu *, gpu_target *, float r, float g, float b, float a);
char const *gpu_draw(gpu *, gpu_target *, gpu_fn const *v, gpu_fn const *p,
                     int32_t count, int32_t instances, void const *args);
char const *gpu_wait(gpu *);                  // results are in memory after
char const *gpu_read(gpu *, gpu_target *, uint8_t *rgba);   // top row first
char const *gpu_error(gpu *);                 // the first error, or null
GPU_FN(name), GPU_EXTERN(name)                // a function's descriptor
```

Every call that can fail returns null or the reason. GPU memory is one
flat space: `gpu_alloc` returns a pointer the host reads and writes
directly, and pointers into it may be stored in it (structs of pointers
work as on the host). `args` is the kernel's first parameter: a pointer
into GPU memory, or any other pointer, whose `argsize` bytes are then
copied at the launch. Launches and draws queue up; `gpu_wait` (or
`gpu_read`) runs them in order and waits.

## 2. A program: particles drawn as lit spheres

`examples/particles.c` simulates 512 particles bouncing in a box for 60
steps and draws each as a lit sphere of 864 vertices, instanced, writing
a PPM. The GPU part (with `bounce`, a plain function reflecting a
coordinate off a wall, and `SEG` 12):

```c
typedef struct { float x, y, z, vx, vy, vz; } particle;
typedef struct { particle *p; float dt; } sim_args;
typedef struct { particle *p; float aspect; } draw_args;
typedef struct { float x, y, z, w, nx, ny, nz; int id; } vary;
typedef struct { float r, g, b, a; } color;

__kernel__ void simulate(sim_args *a, int i)
{
    particle q = a->p[i];
    q.vy -= 9.8f * a->dt;
    q.x += q.vx * a->dt;
    q.y += q.vy * a->dt;
    q.z += q.vz * a->dt;
    q.vx = bounce(&q.x, q.vx);   // an ordinary function: inlined
    q.vy = bounce(&q.y, q.vy);
    q.vz = bounce(&q.z, q.vz);
    a->p[i] = q;
}

__vertex__ vary sphere(draw_args *a, int v, int inst)
{
    int quad = v / 6, k = v % 6;   // 12 by 12 quads, 2 triangles each
    int dr = k == 2 || k == 4 || k == 5, dc = k == 1 || k == 2 || k == 4;
    float th = 3.14159265f * (float)(quad / SEG + dr) / SEG;
    float ph = 6.2831853f * (float)(quad % SEG + dc) / SEG;
    vary o = {0, 0, 0, 0, sinf(th) * cosf(ph), cosf(th),
              sinf(th) * sinf(ph), inst};
    particle q = a->p[inst];
    float d = 3 - (q.z + 0.05f * o.nz);   // the camera at z = 3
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
```

and the host:

```c
gpu *g = gpu_open(GPU_ANY, 0);
particle *p = gpu_alloc(g, N * sizeof *p);
/* ... fill p ... */
sim_args s = {p, 1.0f / 120};
for (int step = 0; step < 60; step++) gpu_launch(g, GPU_FN(simulate), N, &s);
gpu_target *t = gpu_target_new(g, W, H);
draw_args d = {p, (float)W / H};
gpu_clear(g, t, 0.1f, 0.1f, 0.15f, 1);
gpu_draw(g, t, GPU_FN(sphere), GPU_FN(lit), SEG * SEG * 6, N, &d);
gpu_read(g, t, pixels);   // waits
```

Build and run: `avcc -O2 examples/particles.c -o particles -ldl -lpthread
-lm && ./particles > particles.ppm`. It runs on Vulkan, or on the CPU
when there is none (`gpu_kind` says which).

## 3. Writing kernels and stages

A kernel is `void k(Args *a, int i)`, run once per item `i` from 0 to
`n - 1`. A vertex stage is `V v(Args *a, int vertex, int instance)`: `V`
is a struct of 4-byte float and integer fields whose first four floats
are the clip position (x right, y up, z from 0 near to 1 far, w). A pixel
stage is `C p(Args *a, V in)`: `C` is four floats (red, green, blue,
alpha, 0 to 1), and `in` has `V`'s layout, its first four the pixel's
window position (centers at .5, y down from the top), depth and 1/w, the
other floats interpolated perspective-correct and the integers flat. A
draw has no vertex buffers: the vertex stage reads what it needs from
memory by its vertex and instance numbers.

The body is C: integers of every size (64-bit ones as pairs of 32-bit
words), `float` (and `double` on Vulkan), structs and arrays, pointers
into GPU memory, loops, branches, `switch`, and calls to any function in
the same file, which are inlined. The math library's float functions
(`sinf`, `sqrtf`, `powf`, `fabsf`, `floorf` and the rest) are GPU
instructions. Atomics are the `__atomic` and `__sync` built-ins on
32-bit words (relaxed). Group memory is `__shared__` data; a kernel that
calls `__gpu_barrier` runs in whole groups of 64, and must check `i < n`
itself (groups wholly past `n` do not run).

What a GPU cannot do is an error at the function's line: other calls
(printf, malloc), recursion, function pointers, global data that is not
`__shared__` (constant tables included, for now: pass them in memory),
inline assembly, `long double`, vectors, varargs, alloca. `args` is
read-only (as CUDA's parameters): a kernel writes through the pointers
it holds, not into it.

## 4. Per-target rules

|                        | Vulkan    | WebGPU    | WebGL2        | CPU      |
|------------------------|-----------|-----------|---------------|----------|
| kernels                | yes       | yes       | via transform | threads  |
|                        |           |           | feedback      |          |
| draws                  | yes       | yes       | yes           | software |
| shared memory, barrier | yes       | yes       | error         | fibers   |
| atomics                | yes       | yes       | unused adds   | yes      |
| 64-bit integers        | pairs     | pairs     | pairs         | native   |
| 64-bit / and %         | Int64     | error     | error         | native   |
| double                 | yes       | error     | error         | yes      |
| draw stages storing    | yes       | error     | error         | yes      |

WebGL2 has no compute: a kernel there is a vertex shader whose stores are
captured with transform feedback, then scattered into the memory texture
by a second pass. So a WebGL2 kernel stores at most 32 words per item,
none inside a loop, and loads nothing after it stores (the stores land
after the kernel). Atomic adds go through additive blending into a float
target and are exact while each word's total stays below 2^24 per launch.
Each rule is checked when the function compiles; the descriptor carries
the reason, and `gpu_launch` returns it on that target.

The memory model is the same everywhere: one flat space of 32-bit words,
pointers stored in memory are the host's addresses (converted on the GPU
by subtracting the memory's base), and a launch sees every earlier
launch's writes. Within a launch, items run in any order; a word written
by one item and read by another needs an atomic or a barrier.

## 5. Errors and debugging

avcc compiles each GPU function for every target and keeps the reason it
cannot run on one, as `name (file:line): reason`:

```
reduce (tests/gpu/kernels.c:17): shared memory is not available on WebGL2
rk11 (rk.c:310): WebGPU has no 64-bit division
fill (fill.c:7): a store inside a loop cannot run on WebGL2 (it captures
a fixed number of stores per item)
```

The program still builds: the function runs where it can, and
`gpu_launch` returns the reason where it cannot. A Vulkan error (a lost
device, memory) is returned by the call that met it and kept for
`gpu_error`.

To debug a kernel, open `GPU_CPU`: the functions are native code, the
items run on threads, and `avcc -g` gives gdb source lines, breakpoints
and variables as for any C. `GPU_CPU_THREADS=1` runs the items in order
on one thread. Barrier kernels run each group's items as fibers, so a
breakpoint after `__gpu_barrier` sees the whole group arrive.

## 6. Measured: correctness, speed, compile time

`tests/gpu.sh` (one entry of `tests/run.sh`) checks:

- every kernel and draw on Vulkan against the CPU device: integers
  exactly, floats within a relative 1e-5 (1e-4 after 10 simulation
  steps), images within 0.5% of pixels;
- random kernels (`tests/gpu/kgen.c`, 12 per seed): 32- and 64-bit
  integer arithmetic, signed and not, shifts, division, comparisons,
  branches, loops and exact float arithmetic, compared word for word;
- every SPIR-V module, anvil's and the references', through spirv-val;
- the hand-written GLSL references (`tests/gpu/ref`, glslangValidator)
  against the CPU device too, then timed against anvil's code;
- the WGSL and GLSL, replayed in headless Chromium (WebGPU and WebGL2)
  through `gpu.js` on the CPU device's recorded inputs, compared with
  its outputs.

Thirty seeds of random kernels pass except seeds 9 and 17. Those two
also fail when the kernel is written by hand in GLSL and compiled by
glslangValidator, and pass in SwiftShader, so they are bugs in Mesa
26.3's Intel compiler (a loop whose result is the complement of an
OR, or a sum, of the counter); `tests/run.sh` runs seeds 1 to 8.

Speed on an Intel UHD Graphics 620 (Mesa anv, Vulkan 1.4), ms, best of
5, each including submitting and waiting. "GLSL" is the same kernel or
shader written by hand in GLSL, compiled by glslangValidator and run
through the same host; a/G is anvil's time over the GLSL's (below 1:
anvil faster):

| work                                | anvil |  GLSL |  a/G |   CPU |
|-------------------------------------|------:|------:|-----:|------:|
| saxpy, 16M floats                   |  16.0 |  16.4 | 0.97 |   100 |
| reduce, 16M ints                    |  24.6 |  25.1 | 0.98 |  4396 |
| histogram, 16M                      | 122.1 | 122.6 | 1.00 |   474 |
| blur, 2048x2048 RGBA                |   7.6 |  10.1 | 0.75 |   293 |
| particles, 1M x 20 steps            |  79.3 |  78.7 | 1.01 |   370 |
| spheres, 4096 x 864 verts, 1024x768 |  24.2 |  22.8 | 1.06 |  7242 |

The machine was shared with other heavy work: a second run gave a/G of
0.80, 1.02, 1.03, 0.95, 0.97 and 0.77, so differences under about 10%
are noise. The CPU device is 8 threads of plain C (no SIMD on purpose:
it is the reference). The Intel compiler's instruction counts
(`INTEL_DEBUG=cs,vs,fs`) say the same, anvil against GLSL: saxpy 38/38,
reduce 134/138, histogram 91/80, blur 230/248, particles 69/68, sphere
vertex 64/69, sphere pixel 31/32.

Compile time: avcc translates each function into all three languages
in 0.1 to 1.4 ms per language (`AVCC_TIME=1` prints each), against
about half a second for glslangValidator to compile one GLSL file.

## 7. How it works

avcc marks GPU functions with attributes (`__kernel__`, `__vertex__`,
`__pixel__`; `__shared__` data). For each, it calls anvil's `av_gpu`
three times, once per language, and `av_gpucpu` for the CPU entry of a
draw stage, and emits the descriptor `name__gpu` (`gpu_fn`: the name, the
CPU entry, the SPIR-V, WGSL and GLSL, the three reasons, the stage and
flags, the varyings' layout). Under other compilers the markers are
empty and the functions plain C.

`av_gpu` clones the function and everything it calls into a private
module, inlines it all, and runs the optimizer. It then finds which
64-bit values need their high halves, which memory each pointer points
into (global, shared, a local slot), and the known low zero bits of
integers (so word indices of aligned loads are `base + k`, which the
driver loads together). The control flow graph is structured into ifs
and loops (irreducible flow is an error), into a small tree IR, from
which each language is written; 64-bit integers become pairs of words
in that IR. Locals that have their address taken live in private
arrays of words.

The Vulkan device is one host-visible, coherent buffer that holds the
whole memory, one descriptor set, push constants (args, n, the memory's
base address, the grid width), one command buffer recorded until
`gpu_wait`, with a memory barrier between commands. The CPU device runs
groups of 64 items per task on a thread pool; a barrier kernel's items
are fibers; draws are rasterized in bands of rows with the top-left
rule, perspective-correct interpolation and near-plane clipping.

**Devices and parts** (`docs/parts.md`). A GPU device is a place a
function runs, as a part is, but it shares memory and layout with its
host: its functions are compiled from the host's own module (`av_gpu`
clones them), with the host's layout, and a launch passes a pointer
rather than encoded arguments. The two attribute families combine: a
kernel or stage may also be `__client__` or `__server__`, and then its
descriptor is made only in that part's build (a client's kernels run on
WebGPU or WebGL2 through `gpu.js`, a server's on Vulkan or the CPU). A
GPU function cannot be `__boundary__`: it is launched by a function of
its own part, never called from another. Naming a device by `av_partfn`
placement (a part whose functions `av_gpu` compiles and a launch calls)
is the natural next step, not done yet; for now `av_gpu` needs no
`av_module` field and the GPU and parts features share none.

## 8. Core3: gpu(for), pixels(), instances()

Core (`LANGUAGE.md`, "The GPU") writes GPU work as loops:

```
gpu(for p in particles {
    p.vel = p.vel + gravity * dt
    p.pos = p.pos + p.vel * dt
})
gpu(for x, y in image do image[x, y] = shade(x, y))
for px in pixels(mesh, transform) { px.color = ... }
for m in instances(mesh, count) { m.place(...) }
```

c3c lowers them onto this layer; nothing here needs Core3 changes beyond
its own front end:

- **gpu(for).** The body becomes a kernel `void k(Args *a, int32 i)`.
  `Args` holds the loop's lists as pointers to their elements and every
  captured value by copy; `p` is `a->particles[i]`, written back where
  the body assigns it. A grid loop has `n = w * h`, `x = i % w`, `y = i
  / w`. The lists' element buffers are allocated in GPU memory (the
  runtime's list allocator takes a `gpu` arena for lists a gpu loop
  touches), so a launch copies nothing. The statement is
  `gpu_launch(g, k__gpu, n, &args)`; the host waits before its next read
  of those lists. `Int` and `Float` are 32 bits in the body (Core's
  rule), so c3c converts captured values at the launch. A body using
  strings, maps or printing is refused by c3c's checker before
  lowering, in Core's words; anything else a target refuses comes back
  as `av_gpu`'s reason with the Core line.
- **pixels(mesh, transform).** The mesh's vertices and indices live in
  GPU memory. c3c writes the vertex stage (the vertex at `index[v]`,
  times `transform`, with its normal and uv as varyings) and makes the
  body the pixel stage: `px` is the varyings, `px.color` the result.
  The statement is a `gpu_draw` of `count` indices into the scene's
  target. (`continue`, leaving a pixel out, needs discard: phase 2.)
- **instances(mesh, count).** The body runs as a kernel over instances,
  writing each one's transform to a GPU array (`continue` writes a zero
  scale, which the vertex stage turns into a degenerate triangle); the
  draw's vertex stage reads `transform[instance]`. Two steps, one wait.

The device is `GPU_ANY` (Vulkan, else the CPU); a `client fn` compiled to
wasm32 runs in the browser through `gpu.js`, WebGPU else WebGL2.

## 9. Phase 2

- c3c: the lowering above, in Core3's front end.
- Brayer (the scene plugin) drawing through `gpu_draw`.
- Metal (MSL) and Direct3D 12 (DXIL or HLSL): the tree IR is written
  for them as for WGSL.
- Vectors (`ext_vector_type`, which cparse does not parse yet), textures
  and samplers, discard, more than one target per draw, indexed draws.
