// The GPU tests' shared structs: the kernels' arguments, the host's too.
#define HIST_BINS 64
#define SEG 12
typedef struct { float a; float *x, *y; } saxpy_args;
typedef struct { int *in, *out; int n; } reduce_args;
typedef struct { unsigned *data, *hist; } hist_args;
typedef struct { unsigned *src, *dst; int w, h; } image_args;
typedef struct { float x, y, z, vx, vy, vz; } particle;
typedef struct { particle *p; float dt; } sim_args;
typedef struct { particle *p; float aspect, radius; } draw_args;
typedef struct { float x, y, z, w, nx, ny, nz; int id; } vary;
typedef struct { float r, g, b, a; } color;
