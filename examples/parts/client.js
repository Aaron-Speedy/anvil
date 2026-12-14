// client.js: client.wasm in a Part, with the page's import page_set (as
// show(id, text)). The page loads it on its own thread (index.html), or a
// Worker does (worker.js).
import { Part } from './parts.js';

export async function load(manifest, transport, jspi, show) {
  const P = new Part(manifest, transport, jspi);
  const text = (p, n) => new TextDecoder().decode(new Uint8Array(P.mem.buffer, p, n));
  const cstr = p => { const m = new Uint8Array(P.mem.buffer); let e = p; while (m[e]) e++; return text(p, e - p); };
  const env = { ...P.imports(), page_set(id, p, n) { show(cstr(id), text(p, n)); } };
  const { instance } = await WebAssembly.instantiateStreaming(fetch('client.wasm'), { env });
  P.attach(instance);
  return P;
}
