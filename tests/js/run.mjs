// node tests/js/run.mjs prog.js args...: a WASI program from avcc -target js
// (its files in the current directory), its exit status ours
import * as fs from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { WASI } from '../../js/wasi.js';
const { instantiate } = await import(pathToFileURL(resolve(process.argv[2])).href);
const wasi = new WASI({ args: process.argv.slice(2), env: {}, fs, preopens: { '.': '.' } });
process.exitCode = wasi.start(instantiate(wasi.imports));
