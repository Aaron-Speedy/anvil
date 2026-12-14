// av_link as wasm-ld (tests/wasm.sh): wasmld [-api] [wasm-ld options] files
// links relocatable WebAssembly objects and archives into a module, the
// way avcc's wasm-ld command line asks (AVCC_WASMLD=wasmld): -o, -L, -l,
// --no-entry (with --export-dynamic: a library), -e/--entry,
// --no-gc-sections (wasmkeepall), and -m, ignored. -api adds functions built with the API to the module: twice(x)
// = add(x, x), from an object; fnaddr() = bump's address, taken without
// a call or a declaration; viaptr(x) = the call through it.
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "anvil.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_target(m, AV_WASM32);
    av_linkopts o = {0};
    static av_str objs[4096];
    static char const *dirs[64];
    int nd = 0, noentry = 0, dyn = 0;
    char const *out = "a.out";
    for (int i = 1; i < argc; i++) {
        char const *s = argv[i];
        if (!strcmp(s, "-api")) {
            av_fn *f = av_func(m, AV_S("twice"), AV_I32);
            av_val x = av_param(f, AV_I32);
            av_ret(f, av_call(f, av_sym(f, AV_S("add")), AV_I32, AV_ARGS(x, x)));
            f = av_func(m, AV_S("fnaddr"), AV_PTR);
            av_ret(f, av_sym(f, AV_S("bump")));
            f = av_func(m, AV_S("viaptr"), AV_I32);
            x = av_param(f, AV_I32);
            av_val p = av_call(f, av_sym(f, AV_S("fnaddr")), AV_PTR, 0, 0);
            av_ret(f, av_add(f, x, av_call(f, p, AV_I32, 0, 0)));
        } else if (!strcmp(s, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(s, "-m") && i + 1 < argc) i++;
        else if (!strncmp(s, "-L", 2) && nd < 64) dirs[nd++] = s[2] ? s + 2 : argv[++i];
        else if (!strcmp(s, "--no-entry")) noentry = 1;
        else if (!strcmp(s, "--export-dynamic")) dyn = 1;
        else if (!strcmp(s, "--no-gc-sections")) o.wasmkeepall = 1;
        else if ((!strcmp(s, "-e") || !strcmp(s, "--entry")) && i + 1 < argc) { i++; o.entry = (av_str){argv[i], (ptrdiff_t)strlen(argv[i])}; }
        else if (!strncmp(s, "-l", 2)) {
            int k = 0;
            for (; k < nd; k++) {
                char path[4096];
                snprintf(path, sizeof path, "%s/lib%s.a", dirs[k], s + 2);
                FILE *f = fopen(path, "rb");
                if (!f) continue;
                fclose(f);
                objs[o.nobjs++] = av_readfile(&a, path);
                break;
            }
            if (k == nd) { fprintf(stderr, "wasmld: no lib%s.a\n", s + 2); return 1; }
        } else if (s[0] == '-') { fprintf(stderr, "wasmld: %s?\n", s); return 1; }
        else {
            objs[o.nobjs] = av_readfile(&a, s);
            if (!objs[o.nobjs++].data) { fprintf(stderr, "wasmld: cannot read %s\n", s); return 1; }
        }
    }
    o.objs = objs;
    o.shared = noentry && dyn;
    if (noentry && !dyn && !o.entry.len) { fprintf(stderr, "wasmld: --no-entry needs --export-dynamic\n"); return 1; }
    av_str w = av_link(&a, m, &o);
    if (!w.data) { av_printerrors(m); return 1; }
    return !av_writefile(out, w, 0);
}
