// Write an object file with a function that takes and returns structs,
// for linking with C code:
//   cc -o point point.c && ./point && cc main.c point.o
// where main.c has
//   struct point { double x, y; };
//   struct point scale(struct point, double);
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"

int main(void)
{
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);

    av_type point = av_struct(m, 2, (av_type[]){AV_F64, AV_F64});

    av_fn *f = av_func(m, AV_S("scale"), point);
    av_val p = av_param(f, point);
    av_val k = av_param(f, AV_F64);
    av_val q = av_addrof(f, p);
    for (int32_t i = 0; i < 2; i++) {
        av_val x = av_field(f, q, point, i);
        av_store(f, x, av_mul(f, av_load(f, AV_F64, x), k));
    }
    av_ret(f, av_load(f, point, q));

    av_str obj = av_object(&a, m);
    if (!obj.data) {
        return av_printerrors(m);
    }
    return !av_writefile("point.o", obj, 0);
}
