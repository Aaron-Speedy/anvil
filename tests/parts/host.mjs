// Runs a wasm32 part under node, its transport frames on stdin and stdout:
// u32 length (of what follows), u8 'M' (a message) or 'R' (a reply), the
// bytes. A call the module makes waits by reading stdin (node can block:
// no JSPI needed), running the messages that arrive before its reply.
//   node host.mjs part.wasm manifest.json
import { readFileSync, readSync, writeSync } from 'node:fs';
import { Part } from '../../parts/parts.js';

const [wasmPath, manPath] = process.argv.slice(2);
const manifest = JSON.parse(readFileSync(manPath, 'utf8'));

function readExact(n) {
  const b = Buffer.alloc(n);
  for (let o = 0; o < n;) {
    let k;
    try { k = readSync(0, b, o, n - o, null); } catch (e) { if (e.code === 'EAGAIN') continue; throw e; }
    if (k === 0) return null;
    o += k;
  }
  return b;
}
function readFrame() {
  const h = readExact(5);
  if (!h) return null;
  const body = readExact(h.readUInt32LE(0) - 1);
  return { type: String.fromCharCode(h[4]), body: new Uint8Array(body) };
}
function writeFrame(type, bytes) {
  const h = Buffer.alloc(5);
  h.writeUInt32LE(bytes.length + 1, 0);
  h[4] = type.charCodeAt(0);
  writeSync(1, Buffer.concat([h, Buffer.from(bytes)]));
}
function run(msg) {
  if (process.env.PARTS_DEBUG) process.stderr.write(`node: run ${Buffer.from(msg).toString("hex")}\n`);
  const r = P.deliver(msg);
  if (r) writeFrame('R', r);
}

const P = new Part(manifest, {
  post(bytes) { writeFrame('M', bytes); },
  call(bytes) {
    writeFrame('M', bytes);
    for (;;) {
      const f = readFrame();
      if (!f) throw new Error('the other part went away');
      if (f.type === 'R') return f.body;
      run(f.body);
    }
  },
}, false);
const { instance } = await WebAssembly.instantiate(readFileSync(wasmPath), { env: P.imports() });
P.attach(instance);
for (let f; (f = readFrame());) run(f.body);
