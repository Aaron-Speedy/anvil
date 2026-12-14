// The reference kernels' view of gpu.h's Vulkan conventions: the memory
// as words at binding 0 (also as floats), the push constants, groups of
// 64 with the groups in rows of gx.
layout(local_size_x = 64) in;
layout(std430, set = 0, binding = 0) buffer Mem { uint w[]; };
layout(std430, set = 0, binding = 0) buffer MemF { float f[]; };
layout(push_constant) uniform Push { uint args, n, base_lo, base_hi, gx, memw; };
uint item() { return gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gx * 64u; }
uint at(uint byte) { return w[byte >> 2]; }               // a word of the arguments
uint ptr(uint byte) { return (w[byte >> 2] - base_lo) >> 2; }   // a pointer there, as a word index
