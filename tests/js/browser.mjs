// node browser.mjs DIR: DIR's index.html in headless chromium ($CHROMIUM),
// served over HTTP (modules need it), with the JIT and with --jitless (no
// WebAssembly at all); prints each run's <pre id="out">
import { createServer } from 'node:http';
import { readFileSync } from 'node:fs';
import { execFile } from 'node:child_process';
const dir = process.argv[2];
const http = createServer((q, r) => {
    const p = q.url === '/' ? '/index.html' : q.url.split('?')[0];
    try {
        const b = readFileSync(dir + p);
        r.writeHead(200, { 'content-type': p.endsWith('.html') ? 'text/html' : 'text/javascript' });
        r.end(b);
    } catch { r.writeHead(404); r.end(); }
});
await new Promise(r => http.listen(0, '127.0.0.1', r));
for (const [name, flags] of [['jit', []], ['jitless', ['--js-flags=--jitless']]]) {
    const out = await new Promise(res => execFile(process.env.CHROMIUM || 'chromium',
        ['--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check', `--user-data-dir=${dir}/profile`, ...flags,
         '--virtual-time-budget=10000', '--dump-dom', `http://127.0.0.1:${http.address().port}/`],
        { encoding: 'utf8', timeout: 90000, killSignal: 'SIGKILL' }, (err, stdout) => res(stdout || '')));
    const m = /<pre id="out">([^<]*)<\/pre>/.exec(out);
    console.log(name, '|', m ? m[1].trim() : 'no output');
}
http.close();
