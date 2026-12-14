// examples/parts in a browser: the server part (native, on pipes), a
// relay (this file: HTTP and an EventSource, as a real server would carry
// the messages), and the page with the client part. drive.js, which the
// relay adds to the page, clicks and reports what it saw, on three pages:
// the browser as it is, without JSPI (the module in a Worker, the page
// cross-origin isolated), and without either (posts only).
//   node browser.mjs DIR ANVIL BROWSER   (DIR: server, client.wasm,
//   parts.json; BROWSER: chromium, firefox or webkit; CHROMIUM, FIREFOX,
//   MINIBROWSER: their programs)
// WebKit is WebKitGTK's MiniBrowser on a Broadway display of its own (no
// window on the desktop). WebKitGTK leaves SharedArrayBuffer out unless
// its JavaScriptCore option says otherwise; Safari has it on a
// cross-origin isolated page, so the option is set, as Safari is.
import { readFileSync, mkdirSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { createServer } from 'node:http';
import { connect } from 'node:net';

const [dir, root, browser] = process.argv.slice(2);
let fails = 0;
const ok = (c, what) => { console.log(`${c ? 'ok  ' : 'FAIL'} ${browser}: ${what}`); if (!c) fails++; };
const procs = [];
process.on('exit', () => { for (const p of procs) if (p.exitCode === null) p.kill('SIGKILL'); });   // ours, stopped

// ---- the server part, and its frames
const server = spawn(`${dir}/server`, [], { stdio: ['pipe', 'pipe', 'inherit'] });
procs.push(server);
const replies = [], events = [];   // replies: the browser's calls waiting, innermost last
let sse = null, buf = Buffer.alloc(0);
server.stdout.on('data', d => {
  buf = Buffer.concat([buf, d]);
  while (buf.length >= 5 && buf.length >= 4 + buf.readUInt32LE(0)) {
    const n = buf.readUInt32LE(0), type = String.fromCharCode(buf[4]), body = buf.subarray(5, 4 + n);
    buf = buf.subarray(4 + n);
    if (type === 'R') replies.pop()(Buffer.from(body));
    else { events.push(body.toString('base64')); flush(); }   // a post or a call to the browser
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
const ex = `${root}/examples/parts`;
const files = { '/': [`${ex}/index.html`, 'text/html'], '/parts.js': [`${root}/parts/parts.js`, 'text/javascript'],
                '/client.js': [`${ex}/client.js`, 'text/javascript'], '/worker.js': [`${ex}/worker.js`, 'text/javascript'],
                '/drive.js': [`${root}/tests/parts/drive.js`, 'text/javascript'],
                '/parts.json': [`${dir}/parts.json`, 'application/json'], '/client.wasm': [`${dir}/client.wasm`, 'application/wasm'] };
const isolated = { 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp',
                   'cross-origin-resource-policy': 'same-origin' };
const pages = new Map();   // a page's messages, in the order it numbered them
function inOrder(req, f) {
  const id = req.headers['x-page'], n = Number(req.headers['x-seq']);
  if (!pages.has(id)) pages.set(id, { next: 0, held: new Map() });
  const p = pages.get(id);
  p.held.set(n, f);
  while (p.held.has(p.next)) { const g = p.held.get(p.next); p.held.delete(p.next++); g(); }
}
const reports = [];
let finished;
const done = new Promise(r => finished = r);
const http = createServer((req, res) => {
  if (process.env.DEBUG) console.log(req.method, req.url);
  const [path, query = ''] = req.url.split('?');
  const body = () => new Promise(r => { const c = []; req.on('data', d => c.push(d)); req.on('end', () => r(Buffer.concat(c))); });
  if (req.method === 'POST') {
    body().then(b => {
      if (path === '/report') {
        const r = JSON.parse(b);
        reports.push(r);
        if (r.page === 2 || !r.mode) finished();
        res.end();
      } else if (path === '/m') inOrder(req, () => {   // a message to the server
        if (b[1] === 2) replies.push(r => { res.writeHead(200, { 'content-type': 'application/octet-stream' }); res.end(r); });
        frame('M', b);
        if (b[1] !== 2) { res.writeHead(204); res.end(); }
      });
      else if (path === '/r') inOrder(req, () => { frame('R', b); res.writeHead(204); res.end(); });   // the reply to its call
      else { res.writeHead(404); res.end(); }
    });
    return;
  }
  if (path === '/events') {
    res.writeHead(200, { 'content-type': 'text/event-stream', 'cache-control': 'no-store' });
    res.write(': open\n\n');
    sse = res;
    res.on('close', () => { if (sse === res) sse = null; });
    flush();
    return;
  }
  const f = files[path];
  if (!f) { res.writeHead(404); res.end(); return; }
  let data = readFileSync(f[0]);
  if (path === '/') data = data.toString() + '<script type=module src=drive.js></script>\n';
  res.writeHead(200, { 'content-type': f[1], 'cache-control': 'no-store', ...(path === '/' && query.includes('plain') ? {} : isolated) });
  res.end(data);
});
await new Promise(r => http.listen(0, '127.0.0.1', r));
const port = http.address().port, url = `http://127.0.0.1:${port}/`;

// ---- the browser, headless
const profile = `${dir}/profile-${browser}`;
mkdirSync(profile, { recursive: true });
if (browser === 'chromium')
  procs.push(spawn(process.env.CHROMIUM || 'chromium', ['--headless=new', `--user-data-dir=${profile}`, '--no-first-run',
    '--no-default-browser-check', '--disable-gpu', url], { stdio: 'ignore' }));
else if (browser === 'firefox')
  procs.push(spawn(process.env.FIREFOX || 'firefox', ['--headless', '--no-remote', '--profile', profile, url],
    { stdio: 'ignore', env: { ...process.env, MOZ_HEADLESS: '1' } }));
else if (browser === 'webkit') {
  const disp = 40 + port % 50;
  const free = await new Promise(r => { const s = createServer().listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => r(p)); }); });
  const bw = spawn('broadwayd', [`:${disp}`, '-p', String(free), '-a', '127.0.0.1'], { stdio: ['ignore', 'ignore', 'inherit'] });
  procs.push(bw);
  let up = false;   // broadwayd is up when its HTTP port answers
  for (let t = 0; t < 10000 && !up && bw.exitCode === null; t += 100) {
    up = await new Promise(r => { const c = connect(free, '127.0.0.1', () => { c.end(); r(true); }); c.on('error', () => setTimeout(() => r(false), 100)); });
  }
  if (!up) { console.log(`browser.mjs: broadwayd :${disp} did not start`); process.exit(1); }
  procs.push(spawn(process.env.MINIBROWSER || '/usr/lib/webkit2gtk-4.1/MiniBrowser', [`--profile-dir=${profile}`, url],
    { stdio: process.env.DEBUG ? 'inherit' : 'ignore', env: { ...process.env, GDK_BACKEND: 'broadway', BROADWAY_DISPLAY: `:${disp}`, JSC_useSharedArrayBuffer: '1' } }));
} else { console.log(`browser.mjs: no browser ${browser}`); process.exit(1); }
const timer = setTimeout(finished, +(process.env.WAIT || 90000));
await done;
clearTimeout(timer);
for (const p of procs) if (p.exitCode === null) p.kill('SIGKILL');
http.close();
if (sse) sse.end();
if (process.env.DEBUG) console.log(JSON.stringify(reports, null, 1));

// ---- what the pages saw
const [as, nojspi, plain] = [0, 1, 2].map(k => reports.find(r => r.page === k) || {});
ok(as.mode === (as.jspi ? 'jspi' : 'worker'), `the page as the browser is: ${as.mode} (JSPI: ${as.jspi})`);
ok(as.total === '5' && as.who === 'grace @5 (1 click)' && !as.note,
   `a call, which the server answers after calling the page back: ${as.total}, ${as.who}${as.note ? ', ' + as.note : ''}`);
ok(nojspi.mode === 'worker' && nojspi.isolated && !nojspi.jspi, `without JSPI, cross-origin isolated: ${nojspi.mode}`);
ok(nojspi.total === '10' && nojspi.who === 'grace @10 (1 click)' && !nojspi.note,
   `the same in a Worker (Atomics.wait): ${nojspi.total}, ${nojspi.who}${nojspi.note ? ', ' + nojspi.note : ''}`);
ok(plain.mode === 'posts' && !plain.isolated, `without JSPI or isolation: ${plain.mode}`);
ok(plain.who === 'lin @10 (1 click)' && /needs JSPI, or a Worker/.test(plain.note || ''), `posts both ways; the call says what it needs: ${plain.who}; ${plain.note}`);
for (const r of reports) ok(!r.errors?.length, `page ${r.page}: no errors${r.errors?.length ? ': ' + r.errors.join('; ') : ''}`);
console.log(fails ? `browser ${browser}: FAILED` : `browser ${browser} ok`);
process.exit(fails ? 1 : 0);
