// parts.js: the JavaScript side of a part built by anvil (docs/parts.md).
//
// A wasm32 part calls the other parts through two imports, av_part_post
// and av_part_call, and is called through its export av_part_recv. This
// file supplies the imports over a transport you give it, delivers
// messages into the module, and encodes and decodes messages for the
// boundary functions the manifest (av_partmanifest, avcc -manifest)
// names, so JavaScript can call them too.
//
//   const P = new Part(manifest, { post(bytes) {...}, call(bytes) {...} });
//   const { instance } = await WebAssembly.instantiate(wasm, { env: { ...P.imports(), ...mine } });
//   P.attach(instance);
//   await P.call('clicked', 3);          // a boundary function of this part
//   socket.onmessage = e => P.deliver(new Uint8Array(e.data));
//
// Waiting: a wasm caller of a function with a result waits for the reply
// inside av_part_call. call(bytes) may return the reply (a synchronous
// transport: Node reading a pipe, or a Worker in Atomics.wait), or a
// promise of it: that needs JSPI (WebAssembly.Suspending, Chromium 137+),
// and then deliver and call return promises. Posts never wait and work
// in every browser. Values: integers up to 32 bits, f32 and f64 are
// numbers, 64-bit integers BigInts, bytes Uint8Arrays (a string is sent
// as its UTF-8), structs and arrays JavaScript arrays of their fields.

export const ENCODING = 1;

// The types of a signature "name(t,t)->r": {name, params, ret} with each
// type 'i8' ... 'f64', 'bytes', {struct: [types]} or {array: type, n}.
export function parseSig(sig) {
  let i = 0;
  const name = sig.slice(0, sig.indexOf('('));
  i = name.length + 1;
  const type = () => {
    if (sig[i] === '{') {
      i++; const f = [];
      while (sig[i] !== '}') { f.push(type()); if (sig[i] === ',') i++; }
      i++; return { struct: f };
    }
    if (sig[i] === '[') {
      i++; const e = type(); i++;   // '*'
      let n = ''; while (sig[i] !== ']') n += sig[i++];
      i++; return { array: e, n: Number(n) };
    }
    let t = ''; while (i < sig.length && /[a-z0-9]/.test(sig[i])) t += sig[i++];
    if (!t) throw new SyntaxError('bad signature ' + sig);
    return t;
  };
  const params = [];
  while (sig[i] !== ')') { params.push(type()); if (sig[i] === ',') i++; }
  i++;
  const ret = sig.startsWith('->', i) ? (i += 2, type()) : null;
  return { name, params, ret };
}

const SIZE = { i8: 1, u8: 1, i16: 2, u16: 2, i32: 4, i64: 8, f32: 4, f64: 8 };
export function wireSize(t) {
  if (typeof t === 'string') return SIZE[t];
  if (t.struct) return t.struct.reduce((a, f) => a + wireSize(f), 0);
  return wireSize(t.array) * t.n;
}

class Writer {
  constructor() { this.b = new Uint8Array(64); this.n = 0; }
  room(k) { if (this.n + k > this.b.length) { const c = new Uint8Array(Math.max(this.b.length * 2, this.n + k)); c.set(this.b); this.b = c; } }
  view(k) { this.room(k); const v = new DataView(this.b.buffer, this.n, k); this.n += k; return v; }
  bytes(x) { this.room(x.length); this.b.set(x, this.n); this.n += x.length; }
  value(t, x) {
    if (t === 'bytes') {
      const b = typeof x === 'string' ? new TextEncoder().encode(x) : x;
      this.view(4).setUint32(0, b.length, true); this.bytes(b); return;
    }
    if (typeof t !== 'string') {
      const f = t.struct || Array(t.n).fill(t.array);
      if (!Array.isArray(x) || x.length !== f.length) throw new TypeError(`expected ${f.length} fields`);
      f.forEach((ft, k) => this.value(ft, x[k])); return;
    }
    const v = this.view(SIZE[t]);
    switch (t) {
      case 'i8': case 'u8': v.setUint8(0, Number(x) & 255); break;
      case 'i16': case 'u16': v.setUint16(0, Number(x) & 65535, true); break;
      case 'i32': v.setInt32(0, Number(x) | 0, true); break;
      case 'i64': v.setBigInt64(0, BigInt.asIntN(64, BigInt(x)), true); break;
      case 'f32': v.setFloat32(0, Number(x), true); break;
      case 'f64': v.setFloat64(0, Number(x), true); break;
      default: throw new TypeError('bad type ' + t);
    }
  }
  done() { return this.b.slice(0, this.n); }
}

class Reader {
  constructor(b) { this.b = b; this.v = new DataView(b.buffer, b.byteOffset, b.length); this.at = 0; }
  need(k) { if (this.at + k > this.b.length) throw new RangeError('message too short'); const a = this.at; this.at += k; return a; }
  value(t) {
    if (t === 'bytes') { const n = this.v.getUint32(this.need(4), true); const a = this.need(n); return this.b.slice(a, a + n); }
    if (typeof t !== 'string') return (t.struct || Array(t.n).fill(t.array)).map(ft => this.value(ft));
    const a = this.need(SIZE[t]), v = this.v;
    switch (t) {
      case 'i8': return v.getInt8(a); case 'u8': return v.getUint8(a);
      case 'i16': return v.getInt16(a, true); case 'u16': return v.getUint16(a, true);
      case 'i32': return v.getInt32(a, true); case 'i64': return v.getBigInt64(a, true);
      case 'f32': return v.getFloat32(a, true); case 'f64': return v.getFloat64(a, true);
    }
    throw new TypeError('bad type ' + t);
  }
}

// A message calling fn (a manifest entry) with args.
export function encodeCall(fn, args) {
  const s = parseSig(fn.sig), w = new Writer();
  if (args.length !== s.params.length) throw new TypeError(`${fn.name}: ${s.params.length} arguments, not ${args.length}`);
  const h = w.view(8);
  h.setUint8(0, ENCODING); h.setUint8(1, s.ret ? 2 : 1); h.setUint16(2, 0, true); h.setUint32(4, fn.id >>> 0, true);
  s.params.forEach((t, k) => w.value(t, args[k]));
  return w.done();
}
// The arguments of a message (a host that is a part itself: a test).
export function decodeCall(manifest, msg) {
  const r = new Reader(msg);
  r.need(8);
  const id = r.v.getUint32(4, true), fn = manifest.functions.find(f => f.id === id);
  if (!fn) throw new Error(`no boundary function has id ${id}`);
  const s = parseSig(fn.sig);
  return { fn, args: s.params.map(t => r.value(t)) };
}
export function encodeValue(t, x) { const w = new Writer(); w.value(t, x); return w.done(); }
export function decodeValue(t, b) { const r = new Reader(b); const x = r.value(t); if (r.at !== b.length) throw new RangeError('reply of the wrong length'); return x; }

export const hasJSPI = typeof WebAssembly.Suspending === 'function' && typeof WebAssembly.promising === 'function';

export class Part {
  // manifest: av_partmanifest's JSON (parsed); transport: { post(bytes),
  // call(bytes) -> bytes or a promise of them }; jspi: wrap for JSPI
  // (default: when the browser has it)
  constructor(manifest, transport, jspi = hasJSPI) {
    this.manifest = manifest; this.t = transport; this.jspi = jspi;
    this.byName = new Map(manifest.functions.map(f => [f.name, f]));
    this.top = 0;   // bytes of the inbox in use
    this.cap = 0;   // the longest reply of a function placed on this part
    for (const f of manifest.functions) {
      const r = f.part === manifest.part && parseSig(f.sig).ret;
      if (r) this.cap = Math.max(this.cap, wireSize(r));
    }
  }
  gather(pieces, n) {
    const v = new DataView(this.mem.buffer), parts = [];
    let len = 0;
    for (let k = 0; k < n; k++) {
      const p = v.getUint32(pieces + 8 * k, true), l = v.getUint32(pieces + 8 * k + 4, true);
      parts.push(new Uint8Array(this.mem.buffer, p, l).slice()); len += l;
    }
    const m = new Uint8Array(len);
    let o = 0; for (const p of parts) { m.set(p, o); o += p.length; }
    return m;
  }
  imports() {
    const post = (pieces, n) => { this.t.post(this.gather(pieces, n)); };
    const put = (r, reply, cap) => {
      if (r.length > cap) throw new Error('reply longer than the caller expects');
      new Uint8Array(this.mem.buffer, reply, r.length).set(r);
      return r.length;
    };
    const call = (pieces, n, reply, cap) => {
      const r = this.t.call(this.gather(pieces, n));
      if (r instanceof Promise) {
        if (!this.jspi) throw new Error('a wasm call that waits for a reply needs JSPI (or a synchronous transport, as in a Worker); use a post');
        return r.then(b => put(b, reply, cap));
      }
      return put(r, reply, cap);
    };
    return { av_part_post: post, av_part_call: this.jspi ? new WebAssembly.Suspending(call) : call };
  }
  attach(instance) {
    const x = instance.exports;
    this.mem = x.memory;
    if (x._initialize) x._initialize();
    this.inbox = x.av_part_inbox ? x.av_part_inbox() : 0;
    this.recv = x.av_part_recv && (this.jspi ? WebAssembly.promising(x.av_part_recv) : x.av_part_recv);
  }
  // Run a message in the module: its reply (a call), or null (a post).
  // The message and its reply's room take the inbox from top up, so a
  // message delivered while the module waits in a call goes above them.
  deliver(msg) {
    if (!this.recv) throw new Error('this part has no boundary functions');
    const use = msg.length + this.cap;
    if (this.top + use > this.manifest.inbox) throw new Error('message larger than the inbox has room for');
    const at = this.inbox + this.top, rp = at + msg.length;
    new Uint8Array(this.mem.buffer, at, msg.length).set(msg);
    this.top += use;
    const fin = n => {
      this.top -= use;
      if (n < 0) throw new Error('the part refused the message (unknown function, bad length or version)');
      return msg[1] === 2 ? new Uint8Array(this.mem.buffer, rp, n).slice() : null;
    };
    let r;
    try { r = this.recv(at, msg.length, rp, this.cap); } catch (e) { this.top -= use; throw e; }
    return r instanceof Promise ? r.then(fin, e => { this.top -= use; throw e; }) : fin(r);
  }
  // Call boundary function name of this part from JavaScript.
  call(name, ...args) {
    const fn = this.byName.get(name);
    if (!fn) throw new Error(`no boundary function ${name}`);
    const s = parseSig(fn.sig), r = this.deliver(encodeCall(fn, args));
    const out = b => s.ret ? decodeValue(s.ret, b) : undefined;
    return r instanceof Promise ? r.then(out) : out(r);
  }
}
