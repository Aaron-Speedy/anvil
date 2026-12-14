// wasi.js: WASI preview 1 (the module wasi_snapshot_preview1, as wasi-libc
// calls it) in JavaScript, for programs from anvil's JavaScript target
// (avcc -target js) or WebAssembly, in any JavaScript engine: node, deno,
// bun, browsers and workers. Public domain (UNLICENSE).
//
//   import { instantiate } from './prog.js';
//   import { WASI } from './wasi.js';
//   const wasi = new WASI({ args: ['prog', 'x'] });
//   const code = wasi.start(instantiate(wasi.imports));
//
// Options: args, env (an object), stdout and stderr (functions given each
// write's bytes, a Uint8Array; default: with fs, written to the process's
// own; else console.log and console.error by line), stdin (a function
// returning a Uint8Array or null at the end; default: with fs, the
// process's; else the end), fs (node's fs module, from node, deno or
// bun: needed for files) and preopens ({ name: host directory }: the
// directories a program may open files in, as fd 3 and up).
// Not supported (ENOSYS): reading directories, sockets, waiting on files
// in poll_oneoff. A clock wait in poll_oneoff (sleep) needs Atomics.wait,
// which a browser's main thread does not allow: an error there.

const E = { SUCCESS: 0, ACCES: 2, BADF: 8, EXIST: 20, INVAL: 28, IO: 29, ISDIR: 31, NOENT: 44, NOSYS: 52, NOTDIR: 54, NOTEMPTY: 55, SPIPE: 70 };
const CODES = { EACCES: E.ACCES, EPERM: E.ACCES, EBADF: E.BADF, EEXIST: E.EXIST, EINVAL: E.INVAL, EISDIR: E.ISDIR,
                ENOENT: E.NOENT, ENOTDIR: E.NOTDIR, ENOTEMPTY: E.NOTEMPTY, ESPIPE: E.SPIPE };
const FT = { UNKNOWN: 0, CHAR: 2, DIR: 3, FILE: 4, STREAM: 6 };

// proc_exit's exception: start returns its code
export class WASIExit extends Error {
    constructor(code) { super(`exit ${code}`); this.code = code; }
}

export class WASI {
    constructor({ args = [], env = {}, stdin, stdout, stderr, fs, preopens = {} } = {}) {
        this.args = args.map(a => new TextEncoder().encode(a + '\0'));
        this.env = Object.entries(env).map(([k, v]) => new TextEncoder().encode(`${k}=${v}\0`));
        this.fs = fs;
        this.memory = null;
        const lines = log => {   // to the console, by line
            let pend = '';
            const dec = new TextDecoder();
            return b => {
                pend += dec.decode(b, { stream: true });
                for (let i; (i = pend.indexOf('\n')) >= 0; pend = pend.slice(i + 1)) log(pend.slice(0, i));
            };
        };
        this.out = [stdin || (fs ? () => this.#readfd(0) : () => null),
                    stdout || (fs ? b => fs.writeSync(1, b) : lines(console.log)),
                    stderr || (fs ? b => fs.writeSync(2, b) : lines(console.error))];
        // descriptors: 0 to 2 the streams, then the preopened directories,
        // then what path_open opens: { host, dir, fd (the host's), pos }
        this.fds = [{ stream: 0 }, { stream: 1 }, { stream: 2 }];
        for (const [name, host] of Object.entries(preopens)) this.fds.push({ pre: name, host, dir: true });
        this.imports = { wasi_snapshot_preview1: this.#calls() };
    }

    // Run a program (its _start): its exit status.
    start(exports) {
        this.memory = exports.memory;
        try { exports._start(); return 0; } catch (e) { if (e instanceof WASIExit) return e.code; throw e; }
    }
    // A library (a reactor): its constructors.
    initialize(exports) {
        this.memory = exports.memory;
        if (exports._initialize) exports._initialize();
    }

    #readfd(fd) {
        const b = new Uint8Array(65536);
        let n;
        try { n = this.fs.readSync(fd, b, 0, b.length, null); } catch (e) { if (e.code === 'EAGAIN') return new Uint8Array(0); if (e.code === 'EOF') return null; throw e; }
        return n ? b.subarray(0, n) : null;
    }

    #calls() {
        const dv = () => new DataView(this.memory.buffer);
        const u8 = () => new Uint8Array(this.memory.buffer);
        const str = (p, n) => new TextDecoder().decode(u8().subarray(p, p + n));
        const fs = this.fs;
        const err = e => { if (CODES[e.code] !== undefined) return CODES[e.code]; throw e; };
        const file = fd => { const f = this.fds[fd]; return f && !f.closed ? f : null; };
        const path = (fd, p, n) => {   // a path in a preopened directory, on the host
            const d = file(fd);
            if (!d || !d.dir || !fs) return null;
            const rel = str(p, n);
            if (rel.split('/').includes('..')) return null;   // within the directory only
            return d.host + '/' + rel;
        };
        const ftype = st => st.isDirectory() ? FT.DIR : st.isFile() ? FT.FILE : st.isCharacterDevice() ? FT.CHAR
                           : st.isFIFO() || st.isSocket() ? FT.STREAM : FT.UNKNOWN;
        const filestat = (st, p) => {
            const d = dv();
            d.setBigUint64(p, BigInt(st.dev), true);
            d.setBigUint64(p + 8, BigInt(st.ino), true);
            d.setUint8(p + 16, ftype(st));
            d.setBigUint64(p + 24, BigInt(st.nlink), true);
            d.setBigUint64(p + 32, BigInt(st.size), true);
            for (const [k, t] of [[40, st.atimeMs], [48, st.mtimeMs], [56, st.ctimeMs]]) d.setBigUint64(p + k, BigInt(Math.round(t * 1e6)), true);
        };
        const iovs = (p, n) => {
            const d = dv(), v = [];
            for (let i = 0; i < n; i++) v.push(u8().subarray(d.getUint32(p + 8 * i, true), d.getUint32(p + 8 * i, true) + d.getUint32(p + 8 * i + 4, true)));
            return v;
        };
        const block = (list, n, write) => {   // strings into argv-like arrays
            const d = dv();
            let at = write;
            for (let i = 0; i < list.length; i++) { d.setUint32(n + 4 * i, at, true); u8().set(list[i], at); at += list[i].length; }
            return E.SUCCESS;
        };
        const sizes = (list, pn, ps) => {
            dv().setUint32(pn, list.length, true);
            dv().setUint32(ps, list.reduce((a, b) => a + b.length, 0), true);
            return E.SUCCESS;
        };
        const now = id => id === 0 ? BigInt(Date.now()) * 1000000n
                         : typeof process !== 'undefined' && process.hrtime ? process.hrtime.bigint()
                         : BigInt(Math.round(performance.now() * 1e6));
        return {
            args_get: (argv, buf) => block(this.args, argv, buf),
            args_sizes_get: (pn, ps) => sizes(this.args, pn, ps),
            environ_get: (env, buf) => block(this.env, env, buf),
            environ_sizes_get: (pn, ps) => sizes(this.env, pn, ps),
            clock_res_get: (id, p) => { dv().setBigUint64(p, id === 0 ? 1000000n : 1000n, true); return E.SUCCESS; },
            clock_time_get: (id, prec, p) => { dv().setBigUint64(p, now(id), true); return E.SUCCESS; },
            random_get: (p, n) => { for (let i = 0; i < n; i += 65536) crypto.getRandomValues(u8().subarray(p + i, p + Math.min(n, i + 65536))); return E.SUCCESS; },
            proc_exit: code => { throw new WASIExit(code); },
            sched_yield: () => E.SUCCESS,
            poll_oneoff: (inp, out, n, pn) => {   // clock subscriptions: sleep until the earliest
                const d = dv();
                let wait = Infinity, ev = 0;
                for (let i = 0; i < n; i++) {
                    const s = inp + 48 * i;
                    if (d.getUint8(s + 8) !== 0) return E.NOSYS;
                    let t = Number(d.getBigUint64(s + 24, true)) / 1e6;
                    if (d.getUint16(s + 40, true) & 1) t -= Number(now(d.getUint32(s + 16, true))) / 1e6;
                    wait = Math.min(wait, Math.max(0, t));
                }
                if (n && wait > 0) Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, wait);
                for (let i = 0; i < n; i++) {
                    const s = inp + 48 * i, o = out + 32 * ev++;
                    d.setBigUint64(o, d.getBigUint64(s, true), true);
                    d.setUint16(o + 8, 0, true);
                    d.setUint8(o + 10, 0);
                }
                d.setUint32(pn, ev, true);
                return E.SUCCESS;
            },
            fd_write: (fd, p, n, pw) => {
                const f = file(fd);
                if (!f || f.dir) return E.BADF;
                let total = 0;
                for (const b of iovs(p, n)) {
                    if (f.stream !== undefined) this.out[f.stream](b.slice());
                    else {
                        try { f.pos += fs.writeSync(f.fd, b, 0, b.length, f.append ? null : f.pos); } catch (e) { return err(e); }
                    }
                    total += b.length;
                }
                dv().setUint32(pw, total, true);
                return E.SUCCESS;
            },
            fd_read: (fd, p, n, pr) => {
                const f = file(fd);
                if (!f || f.dir) return E.BADF;
                let total = 0;
                for (const b of iovs(p, n)) {
                    let k;
                    if (f.stream === 0) {   // what the stream had left first
                        if (!f.buf || !f.buf.length) f.buf = this.out[0]();
                        if (!f.buf) break;
                        k = Math.min(b.length, f.buf.length);
                        b.set(f.buf.subarray(0, k));
                        f.buf = f.buf.subarray(k);
                    } else if (f.stream !== undefined) {
                        return E.BADF;
                    } else {
                        try { k = fs.readSync(f.fd, b, 0, b.length, f.pos); } catch (e) { return err(e); }
                        f.pos += k;
                    }
                    total += k;
                    if (k < b.length) break;
                }
                dv().setUint32(pr, total, true);
                return E.SUCCESS;
            },
            fd_seek: (fd, off, whence, pn) => {
                const f = file(fd);
                if (!f) return E.BADF;
                if (f.stream !== undefined || f.dir) return E.SPIPE;
                const base = whence === 0 ? 0 : whence === 1 ? f.pos : whence === 2 ? fs.fstatSync(f.fd).size : NaN;
                const pos = base + Number(off);
                if (!(pos >= 0)) return E.INVAL;
                f.pos = pos;
                dv().setBigUint64(pn, BigInt(pos), true);
                return E.SUCCESS;
            },
            fd_tell: (fd, pn) => { const f = file(fd); if (!f || f.stream !== undefined) return E.SPIPE; dv().setBigUint64(pn, BigInt(f.pos), true); return E.SUCCESS; },
            fd_close: fd => {
                const f = file(fd);
                if (!f) return E.BADF;
                if (f.fd !== undefined) { try { fs.closeSync(f.fd); } catch (e) { return err(e); } }
                f.closed = true;
                return E.SUCCESS;
            },
            fd_sync: fd => file(fd) ? E.SUCCESS : E.BADF,
            fd_datasync: fd => file(fd) ? E.SUCCESS : E.BADF,
            fd_advise: () => E.SUCCESS,
            fd_fdstat_get: (fd, p) => {
                const f = file(fd);
                if (!f) return E.BADF;
                let t = f.dir ? FT.DIR : FT.FILE;
                if (f.stream !== undefined) t = fs ? (() => { try { return ftype(fs.fstatSync(fd)); } catch { return FT.CHAR; } })() : FT.CHAR;
                const d = dv();
                d.setUint8(p, t);
                d.setUint16(p + 2, f.append ? 1 : 0, true);
                // a terminal has neither seek nor tell (wasi-libc's isatty: line-buffered)
                d.setBigUint64(p + 8, t === FT.CHAR ? ~(4n | 32n) & 0x1fffffffn : 0x1fffffffn, true);
                d.setBigUint64(p + 16, 0x1fffffffn, true);
                return E.SUCCESS;
            },
            fd_fdstat_set_flags: (fd, fl) => { const f = file(fd); if (!f) return E.BADF; f.append = (fl & 1) !== 0; return E.SUCCESS; },
            fd_filestat_get: (fd, p) => {
                const f = file(fd);
                if (!f) return E.BADF;
                if (!fs) { new Uint8Array(this.memory.buffer, p, 64).fill(0); dv().setUint8(p + 16, f.dir ? FT.DIR : FT.CHAR); return E.SUCCESS; }
                try { filestat(f.fd !== undefined ? fs.fstatSync(f.fd) : f.dir ? fs.statSync(f.host) : fs.fstatSync(fd), p); } catch (e) { return err(e); }
                return E.SUCCESS;
            },
            fd_prestat_get: (fd, p) => {
                const f = file(fd);
                if (!f || !f.pre) return E.BADF;
                dv().setUint8(p, 0);
                dv().setUint32(p + 4, new TextEncoder().encode(f.pre).length, true);
                return E.SUCCESS;
            },
            fd_prestat_dir_name: (fd, p, n) => {
                const f = file(fd);
                if (!f || !f.pre) return E.BADF;
                u8().set(new TextEncoder().encode(f.pre).subarray(0, n), p);
                return E.SUCCESS;
            },
            fd_readdir: () => E.NOSYS,
            path_open: (fd, dirfl, p, n, ofl, rights, inh, fdfl, pfd) => {
                const h = path(fd, p, n);
                if (!h) return E.NOENT;
                const C = fs.constants;
                const w = (rights & 64n) !== 0n || (ofl & (1 | 8)) !== 0, r = (rights & 2n) !== 0n;
                let fl = w && r ? C.O_RDWR : w ? C.O_WRONLY : C.O_RDONLY;
                if (ofl & 1) fl |= C.O_CREAT;
                if (ofl & 4) fl |= C.O_EXCL;
                if (ofl & 8) fl |= C.O_TRUNC;
                if (fdfl & 1) fl |= C.O_APPEND;
                try {
                    if (ofl & 2 || (fs.existsSync(h) && fs.statSync(h).isDirectory())) {
                        if (!fs.statSync(h).isDirectory()) return E.NOTDIR;
                        this.fds.push({ host: h, dir: true });
                    } else {
                        this.fds.push({ host: h, fd: fs.openSync(h, fl), pos: 0, append: (fdfl & 1) !== 0 });
                    }
                } catch (e) { return err(e); }
                dv().setUint32(pfd, this.fds.length - 1, true);
                return E.SUCCESS;
            },
            path_filestat_get: (fd, fl, p, n, ps) => {
                const h = path(fd, p, n);
                if (!h) return E.NOENT;
                try { filestat(fl & 1 ? fs.statSync(h) : fs.lstatSync(h), ps); } catch (e) { return err(e); }
                return E.SUCCESS;
            },
            path_unlink_file: (fd, p, n) => { const h = path(fd, p, n); if (!h) return E.NOENT; try { fs.unlinkSync(h); } catch (e) { return err(e); } return E.SUCCESS; },
            path_create_directory: (fd, p, n) => { const h = path(fd, p, n); if (!h) return E.NOENT; try { fs.mkdirSync(h); } catch (e) { return err(e); } return E.SUCCESS; },
            path_remove_directory: (fd, p, n) => { const h = path(fd, p, n); if (!h) return E.NOENT; try { fs.rmdirSync(h); } catch (e) { return err(e); } return E.SUCCESS; },
            path_rename: (fd, p, n, fd2, q, k) => {
                const a = path(fd, p, n), b = path(fd2, q, k);
                if (!a || !b) return E.NOENT;
                try { fs.renameSync(a, b); } catch (e) { return err(e); }
                return E.SUCCESS;
            },
        };
    }
}
