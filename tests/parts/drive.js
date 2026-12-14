// drive.js: browser.mjs's relay adds this to the page, so the page tests
// itself the same way in every browser (no WebDriver needed): it clicks,
// reads what the page shows, POSTs it to /report, and goes to the next
// page: as the browser is (JSPI if it has it), without JSPI (a Worker:
// the page is cross-origin isolated), and without JSPI or isolation
// (posts only).
const sleep = ms => new Promise(r => setTimeout(r, ms));
const until = async f => { for (let t = 0; t < 10000; t += 25) { try { const v = f(); if (v) return v; } catch {} await sleep(25); } return null; };
const $ = id => document.getElementById(id);
const errors = [];
addEventListener('error', e => errors.push(String(e.message)));
addEventListener('unhandledrejection', e => errors.push(String(e.reason?.message ?? e.reason)));
const pages = ['', '?nojspi', '?nojspi&plain'];
const at = pages.indexOf(location.search);
const r = { page: at, jspi: typeof WebAssembly.Suspending === 'function', isolated: crossOriginIsolated, sab: typeof SharedArrayBuffer === 'function' };
r.mode = await until(() => window.ready);
if (r.mode === 'posts') {
  $('name').value = 'lin'; $('sign').click();
  r.who = await until(() => /^lin @/.test($('who').textContent) && $('who').textContent);
  $('add').click();
  r.note = await until(() => $('note').textContent);
} else if (r.mode) {
  $('add').click();
  r.total = await until(() => $('total').textContent !== '0' && $('total').textContent);
  $('name').value = 'grace'; $('sign').click();
  r.who = await until(() => /^grace @/.test($('who').textContent) && $('who').textContent);
  r.note = $('note').textContent;
}
r.errors = errors;
await fetch('/report', { method: 'POST', body: JSON.stringify(r) });
if (at + 1 < pages.length) location.href = '/' + pages[at + 1];
