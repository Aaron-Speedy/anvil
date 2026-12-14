// examples/parts in headless Chromium: the server part (native, on
// pipes), a relay (this file: HTTP and an EventSource, as a real server
// would carry the messages), and the page with the client part. First with
// JSPI (the client waits for add's reply), then without it (posts only:
// what every browser runs; the call says it needs JSPI).
//   node browser.mjs DIR ANVIL   (DIR: server, client.wasm, parts.json)
import { readFileSync, existsSync, mkdirSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';

const [dir, root] = process.argv.slice(2);
const sleep = ms => new Promise(r => setTimeout(r, ms));
let fails = 0;
const ok = (c, what) => { if (!c) { fails++; console.log('FAIL', what); } };

// ---- the server part, and its frames
const server = spawn(`${dir}/server`, [], { stdio: ['pipe', 'pipe', 'inherit'] });
const replies = [], events = [];
let sse = null, buf = Buffer.alloc(0);
server.stdout.on('data', d => {
  buf = Buffer.concat([buf, d]);
  while (buf.length >= 5 && buf.length >= 4 + buf.readUInt32LE(0)) {
    const n = buf.readUInt32LE(0), type = String.fromCharCode(buf[4]), body = buf.subarray(5, 4 + n);
    buf = buf.subarray(4 + n);
    if (type === 'R') replies.shift()(Buffer.from(body));
    else { events.push(body.toString('base64')); flush(); }
  }
});
function flush() { while (sse && events.length) sse.write(`data: ${events.shift()}\n\n`); }
function frame(type, body) {
  const h = Buffer.alloc(5);
  h.writeUInt32LE(body.length + 1, 0);
  h[4] = type.charCodeAt(0);
  server.stdin.write(Buffer.concat([h, body]));
}

// ---- the relay
const files = { '/': [`${root}/examples/parts/index.html`, 'text/html'], '/parts.js': [`${root}/parts/parts.js`, 'text/javascript'],
                '/parts.json': [`${dir}/parts.json`, 'application/json'], '/client.wasm': [`${dir}/client.wasm`, 'application/wasm'] };
const http = createServer((req, res) => {
  const path = req.url.split('?')[0];
  if (req.method === 'POST' && path === '/m') {
    const chunks = [];
    req.on('data', c => chunks.push(c));
    req.on('end', () => {
      const msg = Buffer.concat(chunks);
      if (msg[1] === 2) replies.push(r => { res.writeHead(200, { 'content-type': 'application/octet-stream' }); res.end(r); });
      frame('M', msg);
      if (msg[1] !== 2) { res.writeHead(204); res.end(); }
    });
    return;
  }
  if (path === '/events') {
    res.writeHead(200, { 'content-type': 'text/event-stream', 'cache-control': 'no-store' });
    res.write(': open\n\n');
    sse = res;
    flush();
    return;
  }
  const f = files[path];
  if (!f) { res.writeHead(404); res.end(); return; }
  res.writeHead(200, { 'content-type': f[1] });
  res.end(readFileSync(f[0]));
});
await new Promise(r => http.listen(0, '127.0.0.1', r));
const base = `http://127.0.0.1:${http.address().port}`;

// ---- headless Chromium over the DevTools protocol
const profile = `${dir}/profile`;
mkdirSync(profile, { recursive: true });
const chrome = spawn(process.env.CHROMIUM || 'chromium', ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', '--disable-gpu', 'about:blank'], { stdio: 'ignore' });
process.on('exit', () => { chrome.kill('SIGKILL'); server.kill(); });   // whatever happens: ours, stopped
let port = '';
for (let i = 0; i < 200 && !port; i++) { await sleep(50); if (existsSync(`${profile}/DevToolsActivePort`)) port = readFileSync(`${profile}/DevToolsActivePort`, 'utf8'); }
const [cport, cpath] = port.trim().split('\n');
const ws = new WebSocket(`ws://127.0.0.1:${cport}${cpath}`);
await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
let id = 0, sid = null;
const waiting = new Map();
ws.onmessage = e => {
  const d = JSON.parse(e.data);
  if (d.id && waiting.has(d.id)) { waiting.get(d.id)(d); waiting.delete(d.id); }
  if (d.method === 'Runtime.exceptionThrown') { fails++; console.log('  page exception:', JSON.stringify(d.params.exceptionDetails).slice(0, 300)); }
};
const call = (method, params = {}) => new Promise(r => { const k = ++id; waiting.set(k, r); ws.send(JSON.stringify(sid ? { id: k, method, params, sessionId: sid } : { id: k, method, params })); });
const { result: { targetId } } = await call('Target.createTarget', { url: 'about:blank' });
sid = (await call('Target.attachToTarget', { targetId, flatten: true })).result.sessionId;
await call('Runtime.enable');
const val = async e => (await call('Runtime.evaluate', { expression: e, returnByValue: true })).result?.result?.value;
async function until(e, what) {
  for (let t = Date.now(); Date.now() - t < 8000; await sleep(20)) if (await val(e)) return true;
  ok(false, `timed out: ${what} (${await val("document.body.innerText")})`);
  return false;
}
const text = id => `document.getElementById('${id}').textContent`;

try {
  await call('Page.navigate', { url: base + '/' });
  await until(`window.ready`, 'the page');
  ok(await val('window.ready') === 'jspi', 'Chromium has JSPI');
  await val(`document.getElementById('add').click()`);           // clicked: a call to add, waited for
  await until(`${text('total')} === '5'`, 'total 5 (a call, with JSPI)');
  await val(`document.getElementById('name').value = 'grace'; document.getElementById('sign').click()`);
  await until(`${text('who')} === 'grace @5'`, 'signed: posts both ways');

  await call('Page.navigate', { url: base + '/?nojspi' });       // what every browser runs
  await until(`window.ready === 'posts'`, 'the page without JSPI');
  await val(`document.getElementById('name').value = 'lin'; document.getElementById('sign').click()`);
  await until(`${text('who')} === 'lin @5'`, 'signed without JSPI');
  await val(`document.getElementById('add').click()`);
  await until(`${text('note')}.includes('needs JSPI')`, 'a call without JSPI says so');
} finally {
  await Promise.race([call('Browser.close'), sleep(2000)]);
  chrome.kill('SIGKILL');
  server.kill();
  http.close();
  if (sse) sse.end();
}
console.log(fails ? 'browser: FAILED' : 'browser ok');
process.exit(fails ? 1 : 0);
