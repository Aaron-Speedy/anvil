// examples/parts built by avcc: the server part (a native program on two
// FIFOs) and the client part (wasm32 here, under node, as the browser
// would run it, with a synchronous transport), through parts.js.
//   node app.mjs DIR   (DIR: server, client.wasm, parts.json)
import { readFileSync, readSync, writeSync, openSync } from 'node:fs';
import { execFileSync, spawn } from 'node:child_process';
import { Part } from '../../parts/parts.js';

const dir = process.argv[2];
execFileSync('mkfifo', [`${dir}/to`, `${dir}/from`]);
const to = openSync(`${dir}/to`, 'r+'), from = openSync(`${dir}/from`, 'r+');   // r+: opening blocks no one
const server = spawn(`${dir}/server`, [], { stdio: [to, from, 'inherit'] });
let fails = 0;
const ok = (c, what) => { if (!c) { fails++; console.log('FAIL', what); } };

function readExact(n) {
  const b = Buffer.alloc(n);
  for (let o = 0; o < n;) o += readSync(from, b, o, n - o, null);
  return b;
}
function readFrame() {
  const h = readExact(5);
  return { type: String.fromCharCode(h[4]), body: new Uint8Array(readExact(h.readUInt32LE(0) - 1)) };
}
function writeFrame(type, bytes) {
  const h = Buffer.alloc(5);
  h.writeUInt32LE(bytes.length + 1, 0);
  h[4] = type.charCodeAt(0);
  writeSync(to, Buffer.concat([h, Buffer.from(bytes)]));
}

const manifest = JSON.parse(readFileSync(`${dir}/parts.json`, 'utf8'));
const P = new Part(manifest, {
  post(bytes) { writeFrame('M', bytes); },
  call(bytes) {
    writeFrame('M', bytes);
    for (;;) {
      const f = readFrame();
      if (f.type === 'R') return f.body;
      const r = P.deliver(f.body);
      if (r) writeFrame('R', r);
    }
  },
}, false);
const page = {};
const cstr = p => { const m = new Uint8Array(P.mem.buffer); let e = p; while (m[e]) e++; return new TextDecoder().decode(m.subarray(p, e)); };
const env = { ...P.imports(), page_set(id, text, len) { page[cstr(id)] = new TextDecoder().decode(new Uint8Array(P.mem.buffer, text, len)); } };
const { instance } = await WebAssembly.instantiate(readFileSync(`${dir}/client.wasm`), { env });
P.attach(instance);

P.call('clicked', 5);
ok(page.total === '5', `total after +5: ${page.total}`);
P.call('clicked', 50);                       // the client clamps to 10
ok(page.total === '15', `total after +10: ${page.total}`);
P.call('signin', 'ada');                     // posts sign; the server posts signed_by back
P.call('clicked', -3);                       // a call: what arrived first runs first
ok(page.who === 'ada @15 (2 clicks)', `who: ${page.who}`);   // add called clicks back
ok(page.total === '12', `total after -3: ${page.total}`);
server.kill();
console.log(fails ? 'app: FAILED' : 'app ok');
process.exit(fails ? 1 : 0);
