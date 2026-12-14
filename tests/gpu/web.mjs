// Replays tests/gpu/main's recorded runs (main -web dir) in headless
// Chromium, on WebGPU and WebGL2, through gpu/gpu.js; compares them with
// the CPU's results.  node tests/gpu/web.mjs dir [chromium flags...]
// Prints a line per run and "web tests: P passed, R refused, F failed".
import { spawn } from 'node:child_process';
import { readFileSync, existsSync, mkdtempSync, rmSync } from 'node:fs';
import http from 'node:http';
import path from 'node:path';

const dir = path.resolve(process.argv[2]), root = path.resolve(path.dirname(new URL(import.meta.url).pathname), '../..');
const flags = process.argv.slice(3);
const sleep = ms => new Promise(r => setTimeout(r, ms));
const types = { '.js': 'text/javascript', '.html': 'text/html', '.json': 'application/json' };
const srv = http.createServer((q, r) => {
    const u = decodeURIComponent(q.url.split('?')[0]);
    const f = u === '/' ? null : u.startsWith('/web/') ? path.join(dir, u.slice(5)) : path.join(root, u);
    if (!f) { r.setHeader('content-type', 'text/html'); r.end('<!doctype html><title>gpu</title>'); return; }
    if (!f.startsWith(dir) && !f.startsWith(path.join(root, 'gpu'))) { r.statusCode = 403; r.end(); return; }
    if (!existsSync(f)) { r.statusCode = 404; r.end(); return; }
    r.setHeader('content-type', types[path.extname(f)] || 'application/octet-stream');
    r.end(readFileSync(f));
}).listen(0, '127.0.0.1');
await new Promise(a => srv.on('listening', a));
const profile = mkdtempSync(path.join(dir, 'profile'));
const browser = process.env.CHROMIUM || 'chromium';
const proc = spawn(browser, ['--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`, '--no-first-run',
                             '--enable-unsafe-webgpu', ...flags, 'about:blank'], { stdio: 'ignore' });
const done = code => { try { proc.kill('SIGKILL'); } catch {} srv.close(); try { rmSync(profile, { recursive: true, force: true }); } catch {} process.exit(code); };
let port = '';
for (let i = 0; i < 400 && !port; i++) {
    await sleep(50);
    if (existsSync(`${profile}/DevToolsActivePort`)) port = readFileSync(`${profile}/DevToolsActivePort`, 'utf8');
}
if (!port) { console.log('web tests: skipped (no headless chromium)'); done(0); }
const [cport, cpath] = port.trim().split('\n');
const ws = new WebSocket(`ws://127.0.0.1:${cport}${cpath}`);
await new Promise(a => ws.onopen = a);
let mid = 0, sid;
const pend = new Map();
ws.onmessage = m => { const d = JSON.parse(m.data); if (d.id && pend.has(d.id)) { pend.get(d.id)(d); pend.delete(d.id); } };
const call = (method, params = {}) => { const id = ++mid; ws.send(JSON.stringify({ id, method, params, sessionId: sid })); return new Promise(a => pend.set(id, a)); };
const { result: { targetId } } = await call('Target.createTarget', { url: `http://127.0.0.1:${srv.address().port}/` });
sid = (await call('Target.attachToTarget', { targetId, flatten: true })).result.sessionId;
for (let i = 0; i < 100; i++) {
    const r = await call('Runtime.evaluate', { expression: "location.protocol + document.readyState", returnByValue: true });
    if (r.result && r.result.result && r.result.result.value === 'http:complete') break;
    await sleep(50);
}
const runner = `(async () => {
    const G = await import(location.origin + '/gpu/gpu.js');
    const J = await (await fetch('/web/jobs.json')).json();
    const lines = [];
    let pass = 0, refused = 0, fail = 0;
    for (const kind of ['webgpu', 'webgl2']) {
        for (const job of J.jobs) {
            const tag = kind + ' ' + job.name + ': ';
            let g;
            try { g = await G.gpu_open(kind, job.size + 65536); } catch (e) { lines.push(tag + 'FAIL ' + e.message); fail++; continue; }
            if (job === J.jobs[0]) lines.push(kind + ': ' + G.gpu_name(g));
            const before = new Uint8Array(await (await fetch('/web/' + job.name + '.before')).arrayBuffer());
            const want = new Uint8Array(await (await fetch('/web/' + job.name + '.after')).arrayBuffer());
            g.mem.set(before);
            g.base_lo = job.base_lo;
            g.base_hi = job.base_hi;
            const fn = J.fns[job.fn];
            let why, got;
            try {
                if (job.kind === 2) {
                    const t = G.gpu_target_new(g, job.w, job.h);
                    G.gpu_clear(g, t, 0.1, 0.1, 0.15, 1);
                    why = await G.gpu_draw(g, t, fn, J.fns[job.fn2], job.count, job.instances, job.args);
                    if (!why) got = await G.gpu_read(g, t);
                } else {
                    for (let k = 0; k < job.steps && !why; k++) why = await G.gpu_launch(g, fn, job.n, job.args);
                    if (!why) { why = await G.gpu_wait(g); got = g.mem.slice(job.at, job.at + job.len); }
                }
            } catch (e) { why = 'exception: ' + e.message; }
            if (why) {
                // refused by a rule of the target (av_gpu's reason), or a failure
                if (fn.why[kind === 'webgpu' ? 1 : 2] && why.includes(fn.why[kind === 'webgpu' ? 1 : 2])) { lines.push(tag + 'refused: ' + why); refused++; }
                else { lines.push(tag + 'FAIL ' + why); fail++; }
                continue;
            }
            let bad = '';
            if (job.kind === 0) {
                const a = new Uint32Array(got.buffer, got.byteOffset, got.length >> 2), b = new Uint32Array(want.buffer);
                for (let k = 0; k < b.length && !bad; k++) if (a[k] !== b[k]) bad = 'word ' + k + ' is ' + a[k] + ', not ' + b[k];
            } else if (job.kind === 1) {
                const a = new Float32Array(got.buffer, got.byteOffset, got.length >> 2), b = new Float32Array(want.buffer);
                let worst = 0;
                for (let k = 0; k < b.length; k++) worst = Math.max(worst, Math.abs(a[k] - b[k]) / Math.max(1, Math.abs(b[k])));
                if (!(worst <= 1e-4)) bad = 'relative difference ' + worst;
            } else {
                let n = 0;
                for (let k = 0; k < job.w * job.h; k++) {
                    for (let c = 0; c < 4; c++) if (Math.abs(got[k * 4 + c] - want[k * 4 + c]) > 24) { n++; break; }
                }
                if (n / (job.w * job.h) > 0.005) bad = (100 * n / (job.w * job.h)).toFixed(2) + '% of pixels differ';
            }
            if (bad) { lines.push(tag + 'FAIL ' + bad); fail++; } else { lines.push(tag + 'ok'); pass++; }
        }
    }
    lines.push('web tests: ' + pass + ' passed, ' + refused + ' refused, ' + fail + ' failed');
    return lines.join('\\n');
})()`;
const r = await call('Runtime.evaluate', { expression: runner, awaitPromise: true, returnByValue: true });
const v = r.result && r.result.result;
if (!v || v.type !== 'string') { console.log('web tests: FAIL ' + JSON.stringify(r.result && (r.result.exceptionDetails || r.result)).slice(0, 2000)); done(1); }
console.log(v.value);
done(/ 0 failed$/.test(v.value) ? 0 : 1);
