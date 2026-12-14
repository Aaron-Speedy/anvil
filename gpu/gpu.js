// gpu.js: anvil's GPU runtime in a browser, WebGPU and WebGL2. Public
// domain (see anvil.h). The same functions as gpu.h, over descriptors
// with the code anvil emitted (WGSL, GLSL ES 3.00):
//
//   const g = await gpu_open('webgpu', 64 << 20)  // or 'webgl2'
//   g.mem              // the host's copy of GPU memory (Uint8Array)
//   g.base_lo, base_hi // the host address of g.mem[0] (pointers in memory)
//   gpu_launch(g, fn, n, args)      // args: an offset in g.mem; null or why
//   await gpu_wait(g)               // results in g.mem
//
// Memory has an owner: the host's writes to g.mem before a launch go to
// the device at the launch; the device's writes come back at gpu_wait.
// fn: {name, stage, flags, vary, flat, records, wgsl, glsl, why[3]}.
// Nothing falls back: what a device cannot run is an error naming why.

const KERNEL = 0, VERTEX = 1, PIXEL = 2, BARRIER = 1;

export async function gpu_open(kind, memory) {
    memory = Math.ceil((memory || (64 << 20)) / 4096) * 4096;
    const g = { kind, mem: new Uint8Array(memory), base_lo: 0, base_hi: 0, dirty: true, pipes: new Map(),
                free: [[0, memory]], used: new Map(), err: null };
    if (kind === 'webgpu') {
        if (!navigator.gpu) throw new Error('WebGPU: no navigator.gpu');
        const a = await navigator.gpu.requestAdapter();
        if (!a) throw new Error('WebGPU: no adapter');
        const want = Math.min(memory, a.limits.maxStorageBufferBindingSize, a.limits.maxBufferSize);
        if (want < memory) throw new Error(`WebGPU: at most ${want} bytes of storage`);
        g.dev = await a.requestDevice({ requiredLimits: { maxStorageBufferBindingSize: memory, maxBufferSize: memory } });
        g.dev.lost.then(i => { g.err = g.err || 'WebGPU: device lost: ' + i.message; });
        g.dev.onuncapturederror = e => { g.err = g.err || 'WebGPU: ' + e.error.message; };
        g.name = 'WebGPU' + (a.info ? ` (${a.info.vendor} ${a.info.architecture} ${a.info.description})` : '');
        g.buf = g.dev.createBuffer({ size: memory, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC });
        const vis = GPUShaderStage.COMPUTE, dvis = GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT;
        g.klayout = g.dev.createBindGroupLayout({ entries: [
            { binding: 0, visibility: vis, buffer: { type: 'uniform' } },
            { binding: 1, visibility: vis, buffer: { type: 'storage' } }] });
        g.dlayout = g.dev.createBindGroupLayout({ entries: [
            { binding: 0, visibility: dvis, buffer: { type: 'uniform' } },
            { binding: 1, visibility: dvis, buffer: { type: 'read-only-storage' } }] });
        g.enc = null;
    } else if (kind === 'webgl2') {
        const c = document.createElement('canvas');
        const gl = c.getContext('webgl2', { antialias: false });
        if (!gl) throw new Error('WebGL2: no context');
        if (!gl.getExtension('EXT_color_buffer_float') || !gl.getExtension('EXT_float_blend'))
            throw new Error('WebGL2: no EXT_color_buffer_float and EXT_float_blend (atomic adds)');
        g.gl = gl;
        const d = gl.getExtension('WEBGL_debug_renderer_info');
        g.name = 'WebGL2 (' + (d ? gl.getParameter(d.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER)) + ')';
        const words = memory / 4, max = gl.getParameter(gl.MAX_TEXTURE_SIZE);
        g.memw = 12;
        while ((words >> g.memw) > max && g.memw < 13) g.memw++;
        g.tw = 1 << g.memw;
        g.th = Math.ceil(words / g.tw);
        if (g.th > max || g.tw > max) throw new Error('WebGL2: memory too big for a texture');
        g.memtex = gltex(gl, gl.R32UI, g.tw, g.th);
        g.tmptex = gltex(gl, gl.R32UI, g.tw, g.th);
        g.acctex = gltex(gl, gl.R32F, g.tw, g.th);
        g.fb = gl.createFramebuffer();
        g.scatter = glprog(gl, SCATTER_VS, SCATTER_FS);
        g.adder = glprog(gl, SCATTER_VS, ADD_FS);
        g.fold = glprog(gl, FOLD_VS, FOLD_FS);
        for (const p of [g.scatter, g.adder, g.fold]) if (typeof p === 'string') throw new Error('WebGL2: ' + p);
    } else {
        throw new Error('gpu_open: kind is webgpu or webgl2');
    }
    return g;
}

export function gpu_name(g) { return g.name; }
export function gpu_error(g) { return g.err; }

// first fit, 16-byte blocks, as gpu.h
export function gpu_alloc(g, n) {
    const size = Math.max(16, Math.ceil(n / 16) * 16);
    for (let k = 0; k < g.free.length; k++) {
        const [off, sz] = g.free[k];
        if (sz < size) continue;
        if (sz === size) g.free.splice(k, 1); else g.free[k] = [off + size, sz - size];
        g.used.set(off, size);
        return off;
    }
    return -1;
}
export function gpu_free(g, off) {
    const size = g.used.get(off);
    if (size === undefined) return;
    g.used.delete(off);
    g.free.push([off, size]);
    g.free.sort((a, b) => a[0] - b[0]);
    for (let k = 0; k + 1 < g.free.length; )
        if (g.free[k][0] + g.free[k][1] === g.free[k + 1][0]) { g.free[k][1] += g.free[k + 1][1]; g.free.splice(k + 1, 1); } else k++;
}

function cannot(g, fn, stage) {
    const lang = g.kind === 'webgpu' ? 1 : 2, names = ['a kernel', 'a vertex stage', 'a pixel stage'];
    if (!fn) return 'no function';
    if (fn.stage !== stage) return `${fn.name} is not ${names[stage]}`;
    if (fn.why[lang]) return `${fn.name} cannot run on ${lang === 1 ? 'WebGPU' : 'WebGL2'}: ${fn.why[lang]}`;
    return null;
}

function uniforms(g, args, n, gx) {
    return new Uint32Array([args >>> 0, n >>> 0, g.base_lo >>> 0, g.base_hi >>> 0, gx >>> 0, g.memw || 0, 0, 0]);
}

// ---------------------------------------------------------------- WebGPU

function wgenc(g) {
    if (g.dirty) { g.dev.queue.writeBuffer(g.buf, 0, g.mem); g.dirty = false; }
    if (!g.enc) g.enc = g.dev.createCommandEncoder();
    return g.enc;
}

async function wgmodule(g, code, name) {
    const m = g.dev.createShaderModule({ code });
    const info = await m.getCompilationInfo();
    const errs = info.messages.filter(x => x.type === 'error');
    if (errs.length) return `${name}: WGSL: ${errs.map(e => `${e.lineNum}:${e.linePos} ${e.message}`).join('; ')}`;
    return m;
}

async function wgpipe(g, v, p) {
    const key = p ? v.name + '|' + p.name : v.name;
    if (g.pipes.has(key)) return g.pipes.get(key);
    let pipe;
    const mv = await wgmodule(g, v.wgsl, v.name);
    if (typeof mv === 'string') return mv;
    if (!p) {
        pipe = g.dev.createComputePipeline({ layout: g.dev.createPipelineLayout({ bindGroupLayouts: [g.klayout] }),
                                             compute: { module: mv, entryPoint: 'main' } });
    } else {
        const mp = await wgmodule(g, p.wgsl, p.name);
        if (typeof mp === 'string') return mp;
        pipe = g.dev.createRenderPipeline({ layout: g.dev.createPipelineLayout({ bindGroupLayouts: [g.dlayout] }),
            vertex: { module: mv, entryPoint: 'main' },
            fragment: { module: mp, entryPoint: 'main', targets: [{ format: 'rgba8unorm' }] },
            primitive: { topology: 'triangle-list', cullMode: 'none' },
            depthStencil: { format: 'depth32float', depthWriteEnabled: true, depthCompare: 'less' } });
    }
    g.pipes.set(key, pipe);
    return pipe;
}

function wgbind(g, layout, u) {
    const ub = g.dev.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    g.dev.queue.writeBuffer(ub, 0, u);
    return g.dev.createBindGroup({ layout, entries: [{ binding: 0, resource: { buffer: ub } }, { binding: 1, resource: { buffer: g.buf } }] });
}

// ---------------------------------------------------------------- WebGL2

function gltex(gl, fmt, w, h) {
    const t = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texStorage2D(gl.TEXTURE_2D, 1, fmt, w, h);
    for (const p of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, p, gl.NEAREST);
    return t;
}

function glprog(gl, vs, fs, tf) {
    const sh = (type, src) => {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        return gl.getShaderParameter(s, gl.COMPILE_STATUS) ? s : 'GLSL: ' + gl.getShaderInfoLog(s);
    };
    const v = sh(gl.VERTEX_SHADER, vs), f = sh(gl.FRAGMENT_SHADER, fs);
    if (typeof v === 'string') return v;
    if (typeof f === 'string') return f;
    const p = gl.createProgram();
    gl.attachShader(p, v);
    gl.attachShader(p, f);
    if (tf) gl.transformFeedbackVaryings(p, tf, gl.INTERLEAVED_ATTRIBS);
    gl.linkProgram(p);
    return gl.getProgramParameter(p, gl.LINK_STATUS) ? p : 'GLSL link: ' + gl.getProgramInfoLog(p);
}

const NOFRAG = '#version 300 es\nprecision highp float;\nout vec4 o;\nvoid main() { o = vec4(0.0); }\n';
// a store record (word, value) to its texel; adds (bit 31) or stores, by u_add
const SCATTER_VS = `#version 300 es
precision highp float; precision highp int;
layout(location = 0) in uvec2 rec;
uniform uint u_add, u_memw; uniform vec2 u_size;
flat out uint v_val;
void main() {
    uint a = rec.x;
    bool ok = a != 0xffffffffu && ((a >> 31) == u_add);
    a &= 0x7fffffffu;
    vec2 p = vec2(float(a & ((1u << u_memw) - 1u)) + 0.5, float(a >> u_memw) + 0.5) / u_size * 2.0 - 1.0;
    gl_Position = ok ? vec4(p, 0.0, 1.0) : vec4(4.0, 4.0, 4.0, 1.0);
    gl_PointSize = 1.0;
    v_val = rec.y;
}`;
const SCATTER_FS = `#version 300 es
precision highp float; precision highp int;
flat in uint v_val; out uvec4 o;
void main() { o = uvec4(v_val, 0u, 0u, 0u); }`;
const ADD_FS = `#version 300 es
precision highp float; precision highp int;
flat in uint v_val; out vec4 o;
void main() { o = vec4(float(int(v_val)), 0.0, 0.0, 0.0); }`;
const FOLD_VS = `#version 300 es
void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }`;
const FOLD_FS = `#version 300 es
precision highp float; precision highp int; precision highp usampler2D;
uniform usampler2D u_mem; uniform sampler2D u_acc; out uvec4 o;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    o = uvec4(texelFetch(u_mem, p, 0).r + uint(int(texelFetch(u_acc, p, 0).r)), 0u, 0u, 0u);
}`;

function glupload(g) {
    if (!g.dirty) return;
    const gl = g.gl;
    const words = new Uint32Array(g.tw * g.th);
    words.set(new Uint32Array(g.mem.buffer, g.mem.byteOffset, g.mem.length >> 2));
    gl.bindTexture(gl.TEXTURE_2D, g.memtex);
    gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, g.tw, g.th, gl.RED_INTEGER, gl.UNSIGNED_INT, words);
    g.dirty = false;
}

function gluniforms(g, prog, args, n) {
    const gl = g.gl, u = (name) => gl.getUniformLocation(prog, name);
    gl.useProgram(prog);
    gl.uniform1ui(u('u_args'), args >>> 0);
    gl.uniform1ui(u('u_n'), n >>> 0);
    gl.uniform1ui(u('u_baselo'), g.base_lo >>> 0);
    gl.uniform1ui(u('u_basehi'), g.base_hi >>> 0);
    gl.uniform1ui(u('u_memw'), g.memw);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, g.memtex);
    gl.uniform1i(u('u_mem'), 0);
}

function glfbo(g, tex) {
    const gl = g.gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, g.fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
    gl.viewport(0, 0, g.tw, g.th);
}

function gllaunch(g, fn, n, args) {
    const gl = g.gl;
    let prog = g.pipes.get(fn.name);
    if (!prog) {
        const tf = [];
        for (let k = 0; k < fn.records; k++) tf.push('r' + k);
        prog = glprog(gl, fn.glsl, NOFRAG, tf);
        if (typeof prog === 'string') return `${fn.name}: ${prog}`;
        g.pipes.set(fn.name, prog);
    }
    glupload(g);
    const K = fn.records;
    if (!K || !n) return null;
    // the kernel: every item's records
    const rb = gl.createBuffer();
    gl.bindBuffer(gl.TRANSFORM_FEEDBACK_BUFFER, rb);
    gl.bufferData(gl.TRANSFORM_FEEDBACK_BUFFER, n * K * 8, gl.STREAM_COPY);
    gl.bindBuffer(gl.TRANSFORM_FEEDBACK_BUFFER, null);
    gluniforms(g, prog, args, n);
    gl.enable(gl.RASTERIZER_DISCARD);
    gl.bindBufferBase(gl.TRANSFORM_FEEDBACK_BUFFER, 0, rb);
    gl.beginTransformFeedback(gl.POINTS);
    gl.drawArrays(gl.POINTS, 0, n);
    gl.endTransformFeedback();
    gl.bindBufferBase(gl.TRANSFORM_FEEDBACK_BUFFER, 0, null);
    gl.disable(gl.RASTERIZER_DISCARD);
    // the records into memory: stores, then adds through the float total
    const vao = gl.createVertexArray();
    gl.bindVertexArray(vao);
    gl.bindBuffer(gl.ARRAY_BUFFER, rb);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribIPointer(0, 2, gl.UNSIGNED_INT, 8, 0);
    const draw = (prog, add) => {
        gl.useProgram(prog);
        gl.uniform1ui(gl.getUniformLocation(prog, 'u_add'), add);
        gl.uniform1ui(gl.getUniformLocation(prog, 'u_memw'), g.memw);
        gl.uniform2f(gl.getUniformLocation(prog, 'u_size'), g.tw, g.th);
        gl.drawArrays(gl.POINTS, 0, n * K);
    };
    glfbo(g, g.memtex);
    draw(g.scatter, 0);
    if (fn.flags & 2) {   // atomic adds
        glfbo(g, g.acctex);
        gl.clearBufferfv(gl.COLOR, 0, [0, 0, 0, 0]);
        gl.enable(gl.BLEND);
        gl.blendFunc(gl.ONE, gl.ONE);
        draw(g.adder, 1);
        gl.disable(gl.BLEND);
        glfbo(g, g.tmptex);
        gl.useProgram(g.fold);
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, g.memtex);
        gl.uniform1i(gl.getUniformLocation(g.fold, 'u_mem'), 0);
        gl.activeTexture(gl.TEXTURE1);
        gl.bindTexture(gl.TEXTURE_2D, g.acctex);
        gl.uniform1i(gl.getUniformLocation(g.fold, 'u_acc'), 1);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        gl.activeTexture(gl.TEXTURE0);
        [g.memtex, g.tmptex] = [g.tmptex, g.memtex];
    }
    gl.bindVertexArray(null);
    gl.deleteVertexArray(vao);
    gl.deleteBuffer(rb);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return null;
}

// ---------------------------------------------------------------- the API

export async function gpu_launch(g, fn, n, args) {
    const e = cannot(g, fn, KERNEL);
    if (e) return e;
    if (g.kind === 'webgl2') return gllaunch(g, fn, n, args);
    const pipe = await wgpipe(g, fn, null);
    if (typeof pipe === 'string') return pipe;
    if (fn.flags & BARRIER) n = Math.ceil(n / 64) * 64;
    const groups = Math.ceil(n / 64), gx = Math.min(groups, 65535), gy = Math.ceil(groups / gx);
    if (!groups) return null;
    const pass = wgenc(g).beginComputePass();
    pass.setPipeline(pipe);
    pass.setBindGroup(0, wgbind(g, g.klayout, uniforms(g, args, n, gx)));
    pass.dispatchWorkgroups(gx, gy);
    pass.end();
    return null;
}

export async function gpu_wait(g) {
    if (g.kind === 'webgl2') {
        const gl = g.gl;
        if (!g.dirty) {
            glfbo(g, g.memtex);
            const px = new Uint32Array(g.tw * g.th * 4);
            gl.readPixels(0, 0, g.tw, g.th, gl.RGBA_INTEGER, gl.UNSIGNED_INT, px);
            gl.bindFramebuffer(gl.FRAMEBUFFER, null);
            const w = new Uint32Array(g.mem.buffer, g.mem.byteOffset, g.mem.length >> 2);
            for (let k = 0; k < w.length; k++) w[k] = px[k * 4];
        }
        g.dirty = true;
        const err = gl.getError();
        return err ? 'WebGL2: error ' + err : null;
    }
    if (g.enc || !g.dirty) {
        const enc = wgenc(g);
        const st = g.dev.createBuffer({ size: g.mem.length, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
        enc.copyBufferToBuffer(g.buf, 0, st, 0, g.mem.length);
        g.dev.queue.submit([enc.finish()]);
        g.enc = null;
        await st.mapAsync(GPUMapMode.READ);
        g.mem.set(new Uint8Array(st.getMappedRange()));
        st.unmap();
        st.destroy();
    }
    g.dirty = true;
    return g.err;
}

export function gpu_target_new(g, w, h) {
    const t = { w, h };
    if (g.kind === 'webgpu') {
        t.color = g.dev.createTexture({ size: [w, h], format: 'rgba8unorm', usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC });
        t.depth = g.dev.createTexture({ size: [w, h], format: 'depth32float', usage: GPUTextureUsage.RENDER_ATTACHMENT });
    } else {
        const gl = g.gl;
        t.color = gltex(gl, gl.RGBA8, w, h);
        t.depth = gl.createRenderbuffer();
        gl.bindRenderbuffer(gl.RENDERBUFFER, t.depth);
        gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT32F, w, h);
        t.fb = gl.createFramebuffer();
        gl.bindFramebuffer(gl.FRAMEBUFFER, t.fb);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t.color, 0);
        gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, t.depth);
        gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    }
    return t;
}

function wgpass(g, t, clear) {
    return wgenc(g).beginRenderPass({
        colorAttachments: [{ view: t.color.createView(), loadOp: clear ? 'clear' : 'load', storeOp: 'store', clearValue: clear || [0, 0, 0, 0] }],
        depthStencilAttachment: { view: t.depth.createView(), depthLoadOp: clear ? 'clear' : 'load', depthStoreOp: 'store', depthClearValue: 1 } });
}

export function gpu_clear(g, t, r, gr, b, a) {
    if (g.kind === 'webgpu') { wgpass(g, t, [r, gr, b, a]).end(); return null; }
    const gl = g.gl;
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.fb);
    gl.clearBufferfv(gl.COLOR, 0, [r, gr, b, a]);
    gl.clearBufferfv(gl.DEPTH, 0, [1]);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return null;
}

export async function gpu_draw(g, t, v, p, count, instances, args) {
    const e = cannot(g, v, VERTEX) || cannot(g, p, PIXEL);
    if (e) return e;
    if (v.vary !== p.vary || v.flat !== p.flat) return `${v.name}'s V and ${p.name}'s do not match`;
    if (!count || !instances) return null;
    if (g.kind === 'webgpu') {
        const pipe = await wgpipe(g, v, p);
        if (typeof pipe === 'string') return pipe;
        const pass = wgpass(g, t, null);
        pass.setPipeline(pipe);
        pass.setBindGroup(0, wgbind(g, g.dlayout, uniforms(g, args, 0, 0)));
        pass.draw(count, instances);
        pass.end();
        return null;
    }
    const gl = g.gl, key = v.name + '|' + p.name;
    let prog = g.pipes.get(key);
    if (!prog) {
        prog = glprog(gl, v.glsl, p.glsl);
        if (typeof prog === 'string') return `${v.name}, ${p.name}: ${prog}`;
        g.pipes.set(key, prog);
    }
    glupload(g);
    gluniforms(g, prog, args, 0);
    gl.uniform1f(gl.getUniformLocation(prog, 'u_h'), t.h);
    gl.bindFramebuffer(gl.FRAMEBUFFER, t.fb);
    gl.viewport(0, 0, t.w, t.h);
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LESS);
    gl.drawArraysInstanced(gl.TRIANGLES, 0, count, instances);
    gl.disable(gl.DEPTH_TEST);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return null;
}

// the target's pixels, top row first, RGBA bytes (waits)
export async function gpu_read(g, t) {
    const out = new Uint8Array(t.w * t.h * 4);
    if (g.kind === 'webgl2') {
        const gl = g.gl, px = new Uint8Array(t.w * t.h * 4);
        gl.bindFramebuffer(gl.FRAMEBUFFER, t.fb);
        gl.readPixels(0, 0, t.w, t.h, gl.RGBA, gl.UNSIGNED_BYTE, px);
        gl.bindFramebuffer(gl.FRAMEBUFFER, null);
        for (let y = 0; y < t.h; y++) out.set(px.subarray((t.h - 1 - y) * t.w * 4, (t.h - y) * t.w * 4), y * t.w * 4);
        return out;
    }
    const row = Math.ceil(t.w * 4 / 256) * 256;
    const st = g.dev.createBuffer({ size: row * t.h, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
    const enc = wgenc(g);
    enc.copyTextureToBuffer({ texture: t.color }, { buffer: st, bytesPerRow: row }, [t.w, t.h]);
    g.dev.queue.submit([enc.finish()]);
    g.enc = null;
    await st.mapAsync(GPUMapMode.READ);
    const m = new Uint8Array(st.getMappedRange());
    for (let y = 0; y < t.h; y++) out.set(m.subarray(y * row, y * row + t.w * 4), y * t.w * 4);
    st.unmap();
    st.destroy();
    return out;
}
