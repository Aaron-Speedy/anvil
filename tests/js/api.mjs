// node api.mjs (in tests/wasmapi.c's directory, ANVIL_TARGET=js): its
// modules run by the host code tests/wasm.sh runs their WebAssembly with
import * as fs from 'node:fs';
import { WASI } from '../../js/wasi.js';
const cwd = 'file://' + process.cwd() + '/';
for (const o of [0, 2]) {
    const e = (await import(cwd + `lib${o}.js`)).instantiate({});
    e._initialize();
    console.log(e.fact(20n), [1, 2, 3, 100, 7, -5].map(e.classify).join(' '), e.sumarr(10), e.narrow(100), e.narrow(-200),
        e.fmix(1.5, 2.5), e.indirect(3), e.bump(), e.bump(), e.irr(3), e.irr(8), e.ucast8(-3).toString(16), e.chained(5), e.heap(), e.initd(),
        e.__indirect_function_table.get(e.fnaddr())(3), (() => { try { e.memory.grow(100); return 'grew'; } catch { return 'capped'; } })());
    const w = new WASI({ fs });
    console.log(Object.keys((await import(cwd + `prog${o}.js`)).instantiate(w.imports)).sort().join(' '));
}
