// worker.js: the client part in a Worker, where its calls wait for their
// reply in Atomics.wait (index.html starts it in a browser without JSPI).
// What it shows goes to the page as [id, text].
import { WorkerChannel } from './parts.js';
import { load } from './client.js';

const manifest = await (await fetch('parts.json')).json();
const ch = new WorkerChannel(manifest.inbox);
ch.serve(await load(manifest, ch, false, (id, text) => postMessage([id, text])));
