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
//   socket.onmessage = e => P.receive(new Uint8Array(e.data));
//
// Waiting: a wasm caller of a function with a result waits for the reply
// inside av_part_call, in one of two ways:
//   - JSPI (WebAssembly.Suspending, Chromium 137+): call(bytes) returns a
//     promise of the reply; the module stays on the page's thread.
//   - A Worker (every browser, but the page must be cross-origin
//     isolated: COOP and COEP headers): the module runs in a Worker with
//     a WorkerChannel as its transport, whose call blocks in Atomics.wait
//     until the page, through a PartWorker, writes the reply.
// Posts never wait and work everywhere, from anywhere. Values: integers up
// to 32 bits, f32 and f64 are numbers, 64-bit integers BigInts, bytes
// Uint8Arrays (a string is sent as its UTF-8), structs and arrays
// JavaScript arrays of their fields.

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
// A Worker's calls can wait (Atomics.wait): the page is cross-origin isolated.
export const hasWorkerWait = globalThis.crossOriginIsolated === true && typeof SharedArrayBuffer === 'function';

export class Part {
  // manifest: av_partmanifest's JSON (parsed); transport: { post(bytes),
  // call(bytes) -> bytes or a promise of them }; jspi: wrap for JSPI
  // (default: when the browser has it)
  constructor(manifest, transport, jspi = hasJSPI) {
    this.manifest = manifest; this.t = transport; this.jspi = jspi;
    this.byName = new Map(manifest.functions.map(f => [f.name, f]));
    this.top = 0;   // bytes of the inbox in use
    this.cap = 0;   // the longest reply of a function placed on this part
    this.waits = 0;   // calls waiting for their reply (JSPI)
    this.queue = Promise.resolve();   // JSPI: what runs after what runs now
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
        if (!this.jspi) throw new Error('a wasm call that waits for a reply needs JSPI, or a Worker (cross-origin isolation); use a post');
        this.waits++;
        return r.finally(() => this.waits--).then(b => put(b, reply, cap));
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
  // With JSPI: f after what runs now (a message runs to its end before
  // the next starts, but for those it waits for); without, f now.
  later(f) {
    if (!this.jspi) return f();
    const r = this.queue.then(f);
    this.queue = r.catch(() => {});
    return r;
  }
  // A message from another part: its reply (a call), or null (a post), or
  // a promise of it. It runs at once if the module waits in a call (the
  // other part calls back while it answers: calls nest), else after what
  // runs now.
  receive(msg) { return this.waits ? this.deliver(msg) : this.later(() => this.deliver(msg)); }
  // Run a message in the module now: its reply, or null (a post). The
  // message and its reply's room take the inbox from top up, so a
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
  // Call boundary function name of this part from JavaScript (with JSPI,
  // after what runs now; a promise of its result).
  call(name, ...args) {
    const [msg, out] = callOf(this.byName, name, args);
    const r = this.later(() => this.deliver(msg));
    return r instanceof Promise ? r.then(out) : out(r);
  }
}

// The message calling boundary function name, and the decoder of its reply.
function callOf(byName, name, args) {
  const fn = byName.get(name);
  if (!fn) throw new Error(`no boundary function ${name}`);
  const s = parseSig(fn.sig);
  return [encodeCall(fn, args), b => s.ret ? decodeValue(s.ret, b) : undefined];
}

// ---- A part in a Worker: calls wait in Atomics.wait
//
// In the Worker, the module's transport is a WorkerChannel; the page's
// side of it is a PartWorker, which has the real transport (the network).
//
//   worker:  const ch = new WorkerChannel();
//            const P = new Part(manifest, ch, false);  ... P.attach(instance);
//            ch.serve(P);                               // ready
//   page:    const W = new PartWorker(new Worker('w.js', { type: 'module' }), manifest, transport);
//            await W.ready;
//            await W.call('clicked', 3);
//            socket.onmessage = e => W.receive(new Uint8Array(e.data));
//
// A call from the module posts {part: 'call'} to the page and blocks in
// Atomics.wait on a slot in a SharedArrayBuffer: [i32 state, i32 length,
// bytes]. The page writes the reply there (state REPLY), or the reason
// the transport failed (FAILED), or a message that arrived from another
// part meanwhile (RUN): the Worker runs it, posts {part: 'ran'} with its
// reply, and waits again. Otherwise messages go to the Worker by
// postMessage and run in turn. A SharedArrayBuffer needs the page to be
// cross-origin isolated (Cross-Origin-Opener-Policy: same-origin and
// Cross-Origin-Embedder-Policy: require-corp). Messages of the Worker
// that are not the channel's (no 'part' field) are the program's: they
// go to WorkerChannel.onmessage and PartWorker.onmessage.
const REPLY = 1, RUN = 2, FAILED = 3;

export class WorkerChannel {
  constructor(room = 65536) {
    this.sab = new SharedArrayBuffer(8 + room);
    this.state = new Int32Array(this.sab, 0, 2);
    this.slot = new Uint8Array(this.sab, 8);
    this.onmessage = null;
  }
  post(bytes) { postMessage({ part: 'post', bytes }); }
  call(bytes) {
    postMessage({ part: 'call', bytes });
    for (;;) {
      Atomics.wait(this.state, 0, 0);
      const st = this.state[0], b = this.slot.slice(0, this.state[1]);
      Atomics.store(this.state, 0, 0);
      if (st === REPLY) return b;
      if (st === FAILED) throw new Error(new TextDecoder().decode(b));
      postMessage({ part: 'ran', ...run(this.P, b) });
    }
  }
  // After P.attach: run what the page sends, and tell it so.
  serve(P) {
    this.P = P;
    self.onmessage = e => {
      const d = e.data;
      if (d?.part !== 'run') return this.onmessage?.(d);
      postMessage({ part: 'done', k: d.k, ...run(P, d.bytes) });
    };
    postMessage({ part: 'ready', sab: this.sab });
  }
}

function run(P, msg) {
  try { return { reply: P.deliver(msg) }; } catch (e) { return { error: e.message }; }
}

export class PartWorker {
  // worker: a Worker whose module serves a WorkerChannel; transport: {
  // post(bytes), call(bytes) -> a promise of the reply }
  constructor(worker, manifest, transport) {
    this.w = worker; this.t = transport;
    this.byName = new Map(manifest.functions.map(f => [f.name, f]));
    this.waits = 0;       // the Worker's calls waiting for their reply
    this.free = false;    // the Worker waits on an empty slot
    this.pending = [];    // for the slot: {st, bytes, ok, no}
    this.running = [];    // messages run from the slot, innermost last
    this.done = new Map(); this.k = 0;
    this.onmessage = null;
    this.ready = new Promise((ok, no) => { this.up = ok; worker.onerror = e => no(new Error(e.message || 'the worker failed')); });
    worker.onmessage = e => {
      const d = e.data;
      if (!d?.part) return this.onmessage?.(d);
      switch (d.part) {
      case 'ready':
        this.state = new Int32Array(d.sab, 0, 2); this.slot = new Uint8Array(d.sab, 8);
        this.up(); break;
      case 'post': this.t.post(d.bytes); break;
      case 'call':
        this.waits++; this.free = true;
        Promise.resolve().then(() => this.t.call(d.bytes)).then(
          r => this.give(REPLY, r), x => this.give(FAILED, new TextEncoder().encode(String(x?.message ?? x))));
        this.pump(); break;
      case 'ran': {
        const m = this.running.pop();
        this.free = true;
        d.error ? m.no(new Error(d.error)) : m.ok(d.reply);
        this.pump(); break;
      }
      case 'done': {
        const m = this.done.get(d.k);
        this.done.delete(d.k);
        d.error ? m.no(new Error(d.error)) : m.ok(d.reply);
      }
      }
    };
  }
  give(st, bytes) { return new Promise((ok, no) => { this.pending.push({ st, bytes, ok, no }); this.pump(); }); }
  pump() {
    if (!this.free || !this.pending.length) return;
    let m = this.pending.shift();
    if (m.bytes.length > this.slot.length) {
      if (m.st === RUN) { m.no(new Error('message larger than the slot')); return this.pump(); }
      m = { ...m, st: FAILED, bytes: new TextEncoder().encode('reply larger than the slot') };
    }
    this.slot.set(m.bytes); this.state[1] = m.bytes.length;
    this.free = false;
    if (m.st === RUN) this.running.push(m);
    else { this.waits--; m.ok(); }
    Atomics.store(this.state, 0, m.st);
    Atomics.notify(this.state, 0);
  }
  // A message from another part: a promise of its reply (a call) or null.
  // While the module waits in a call it runs at once, else after what
  // runs now.
  receive(msg) {
    if (this.waits) return this.give(RUN, msg);
    const k = ++this.k;
    return new Promise((ok, no) => { this.done.set(k, { ok, no }); this.w.postMessage({ part: 'run', k, bytes: msg }); });
  }
  // Call boundary function name of the module from JavaScript, after what
  // runs now: a promise of its result.
  call(name, ...args) {
    const [msg, out] = callOf(this.byName, name, args), k = ++this.k;
    return new Promise((ok, no) => { this.done.set(k, { ok, no }); this.w.postMessage({ part: 'run', k, bytes: msg }); }).then(out);
  }
}
