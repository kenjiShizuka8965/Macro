// MacroEngine Web runtime - loads a MacroEngine WebAssembly build without Emscripten.
//
// Provides: a minimal WASI (wasi_snapshot_preview1) shim, the WebGL2 functions the engine's GL device
// imports ("webgl" module), DOM input forwarding, Web Gamepad polling, Web Audio output pulling mixed
// samples from miniaudio, and asset preloading into the engine's virtual file system.
//
//   MacroWeb.start({ canvas, wasm: "turbo_racers.wasm", assets: "assets/" })
//   MacroWeb.start({ ..., scale: 0.5 })  // render at half the device's pixels per axis (0.25 .. 1)
//   MacroWeb.start({ ..., wasmThreads: "turbo_racers_mt.wasm", threads: -1 })  // Web Worker threads
//
// Threads: the "_mt" build imports a *shared* memory. Every worker instantiates the same module against it
// (one wasm instance per thread) and enters the engine's job system through macro_web_worker_entry. Shared
// memory needs a cross-origin isolated page (COOP/COEP headers, see tools/serve_web.py); without that, the
// single-threaded build is loaded instead.

const MacroWeb = (() => {
  "use strict";

  // engine Key enum order (macro/core/PlatformEvents.hpp)
  const KEY_NAMES = ["Unknown",
    ..."ABCDEFGHIJKLMNOPQRSTUVWXYZ".split("").map(c => "Key" + c),
    ..."0123456789".split("").map(c => "Digit" + c),
    "Space", "Enter", "Escape", "Tab", "Backspace", "Delete", "Insert", "Home", "End", "PageUp", "PageDown",
    "ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown",
    "ShiftLeft", "ShiftRight", "ControlLeft", "ControlRight", "AltLeft", "AltRight", "MetaLeft", "MetaRight",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "Minus", "Equal", "BracketLeft", "BracketRight", "Backslash", "Semicolon", "Quote", "Comma", "Period", "Slash", "Backquote",
    "CapsLock",
    ..."0123456789".split("").map(c => "Numpad" + c),
    "NumpadDecimal", "NumpadDivide", "NumpadMultiply", "NumpadSubtract", "NumpadAdd", "NumpadEnter", "NumpadEqual", "NumLock",
    "PrintScreen", "ScrollLock", "Pause", "ContextMenu",
    ..."13 14 15 16 17 18 19 20 21 22 23 24".split(" ").map(n => "F" + n),
    "IntlBackslash", "IntlRo"];
  const KEY_CODES = new Map(KEY_NAMES.map((n, i) => [n, i]));
  KEY_CODES.set("IntlYen", KEY_CODES.get("IntlRo")); // (JIS: either is the engine's IntlExtra)

  let instance = null, memory = null, gl = null, canvas = null, exports = null;
  const sockets = []; // net::WebSocketTransport (ws_open)
  let environment = []; // start({ env }) as UTF-8 "NAME=value"
  let resolutionScale = 1; // start({ scale }): render resolution relative to the device's pixels
  const u8 = () => new Uint8Array(memory.buffer);
  const i32 = () => new Int32Array(memory.buffer);
  const f32 = () => new Float32Array(memory.buffer);
  const dv = () => new DataView(memory.buffer);
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();
  // TextDecoder / crypto refuse views of a SharedArrayBuffer: copy those first (threaded build only).
  const unshared = (view) => (typeof SharedArrayBuffer !== "undefined" && view.buffer instanceof SharedArrayBuffer ? view.slice() : view);
  const text = (ptr, len) => decoder.decode(unshared(u8().subarray(ptr, ptr + len)));
  const cstr = (ptr) => { const m = u8(); let e = ptr; while (m[e]) e++; return text(ptr, e - ptr); };

  // ---------------------------------------------------------------- WASI shim (just what libc needs)
  const ERRNO_SUCCESS = 0, ERRNO_BADF = 8, ERRNO_NOSYS = 52;
  const consoleBuffers = { 1: "", 2: "" };
  const wasiImpl = {
    fd_write(fd, iovs, iovsLen, nwrittenPtr) {
      let written = 0, out = "";
      const view = dv();
      for (let i = 0; i < iovsLen; i++) {
        const ptr = view.getUint32(iovs + i * 8, true), len = view.getUint32(iovs + i * 8 + 4, true);
        out += text(ptr, len);
        written += len;
      }
      if (fd === 1 || fd === 2) {
        consoleBuffers[fd] += out;
        let nl;
        while ((nl = consoleBuffers[fd].indexOf("\n")) >= 0) {
          const line = consoleBuffers[fd].slice(0, nl).replace(/\x1b\[[0-9;]*m/g, "");
          consoleBuffers[fd] = consoleBuffers[fd].slice(nl + 1);
          (fd === 2 ? console.warn : console.log)(line);
          if (MacroWeb.onLog) MacroWeb.onLog(line);
        }
      }
      view.setUint32(nwrittenPtr, written, true);
      return ERRNO_SUCCESS;
    },
    clock_time_get(id, precision, outPtr) {
      const ns = id === 0 ? BigInt(Date.now()) * 1000000n : BigInt(Math.round(performance.now() * 1e6));
      dv().setBigUint64(outPtr, ns, true);
      return ERRNO_SUCCESS;
    },
    clock_res_get(id, outPtr) { dv().setBigUint64(outPtr, 1000n, true); return ERRNO_SUCCESS; },
    random_get(ptr, len) { const r = new Uint8Array(len); crypto.getRandomValues(r); u8().set(r, ptr); return ERRNO_SUCCESS; },
    // start({ env }): "NAME=value" strings the program reads with getenv (a page passes its query string this way)
    environ_sizes_get(countPtr, sizePtr) {
      dv().setUint32(countPtr, environment.length, true);
      dv().setUint32(sizePtr, environment.reduce((n, e) => n + e.length + 1, 0), true);
      return ERRNO_SUCCESS;
    },
    environ_get(listPtr, bufPtr) {
      for (let i = 0; i < environment.length; i++) {
        dv().setUint32(listPtr + i * 4, bufPtr, true);
        u8().set(environment[i], bufPtr), u8()[bufPtr + environment[i].length] = 0;
        bufPtr += environment[i].length + 1;
      }
      return ERRNO_SUCCESS;
    },
    args_sizes_get(countPtr, sizePtr) { dv().setUint32(countPtr, 0, true); dv().setUint32(sizePtr, 0, true); return ERRNO_SUCCESS; },
    args_get() { return ERRNO_SUCCESS; },
    fd_prestat_get() { return ERRNO_BADF; },       // no pre-opened directories: all files come from the VFS
    fd_prestat_dir_name() { return ERRNO_BADF; },
    fd_fdstat_get(fd, ptr) { dv().setUint8(ptr, fd <= 2 ? 2 : 0); return fd <= 2 ? ERRNO_SUCCESS : ERRNO_BADF; },
    fd_close() { return ERRNO_SUCCESS; },
    fd_seek() { return ERRNO_NOSYS; },
    fd_read() { return ERRNO_NOSYS; },
    proc_exit(code) { throw new Error("wasm proc_exit(" + code + ")"); },
    sched_yield() { return ERRNO_SUCCESS; },
  };
  const wasi = new Proxy(wasiImpl, {
    get: (t, name) => t[name] || ((...args) => { console.warn("WASI stub:", name); return ERRNO_NOSYS; }),
  });

  // ---------------------------------------------------------------- WebGL2 shim
  const objects = [null]; // engine-visible integer ids -> WebGL objects (id 0 stays the null sentinel)
  const freeIds = []; // freed slots, reused so shader / program churn does not grow the table forever
  const store = (o) => {
    if (freeIds.length) { const id = freeIds.pop(); objects[id] = o; return id; }
    objects.push(o);
    return objects.length - 1;
  };
  const genObjects = (n, ptr, make) => { const m = i32(); for (let i = 0; i < n; i++) m[(ptr >> 2) + i] = store(make()); };
  const delObjects = (n, ptr, del) => {
    const m = i32();
    for (let i = 0; i < n; i++) {
      const id = m[(ptr >> 2) + i];
      if (!objects[id]) { continue; } // (already deleted: not freed twice)
      del(objects[id]);
      objects[id] = null;
      freeIds.push(id);
    }
  };
  const writeLog = (log, maxLen, lenPtr, outPtr) => {
    const bytes = encoder.encode(log || "").subarray(0, Math.max(0, maxLen - 1));
    u8().set(bytes, outPtr); u8()[outPtr + bytes.length] = 0;
    if (lenPtr) i32()[lenPtr >> 2] = bytes.length;
  };
  const webgl = {
    // Fullscreen API (the engine calls this right after a key press, within the browser's activation window).
    // Microphone (IAudioInput): getUserMedia, then blocks of captured samples pushed into the wasm buffer.
    macro_web_mic_open: (sampleRate, channels) => openMic(sampleRate, channels),
    macro_web_mic_close: () => closeMic(),
    macro_web_clipboard_write: (ptr, len) => { // copy / cut: the async clipboard API (needs a user gesture: a key press is one)
      const text = new TextDecoder().decode(u8().slice(ptr, ptr + len));
      if (navigator.clipboard) navigator.clipboard.writeText(text).catch(() => {});
    },
    macro_web_rumble: (index, low, high) => { // a pad's motors (Gamepad.vibrationActuator, "dual-rumble"); 1 = reached
      const p = navigator.getGamepads ? navigator.getGamepads()[index] : null, act = p && p.vibrationActuator;
      if (!act) return 0;
      if (low <= 0 && high <= 0) { (act.reset ? act.reset() : act.playEffect("dual-rumble", { duration: 0 })).catch(() => {}); return 1; }
      act.playEffect("dual-rumble", { startDelay: 0, duration: 5000, strongMagnitude: low, weakMagnitude: high }).catch(() => {});
      return 1;
    },
    macro_web_set_fullscreen: (on) => {
      const el = canvas;
      if (on && !document.fullscreenElement && el && el.requestFullscreen) el.requestFullscreen().catch(() => {});
      if (!on && document.fullscreenElement) document.exitFullscreen().catch(() => {});
    },
    macro_web_is_fullscreen: () => (document.fullscreenElement ? 1 : 0),
    glViewport: (x, y, w, h) => gl.viewport(x, y, w, h),
    glScissor: (x, y, w, h) => gl.scissor(x, y, w, h),
    glReadPixels: (x, y, w, h, format, type, ptr) => { // screenshots (RGBA8): read into a copy, then into wasm memory
      const out = new Uint8Array(w * h * 4);
      gl.readPixels(x, y, w, h, format, type, out);
      u8().set(out, ptr);
    },
    glClearColor: (r, g, b, a) => gl.clearColor(r, g, b, a),
    glClear: (m) => gl.clear(m),
    glEnable: (c) => gl.enable(c),
    glDisable: (c) => gl.disable(c),
    glBlendFunc: (s, d) => gl.blendFunc(s, d),
    glGetError: () => gl.getError(),
    glGenTextures: (n, p) => genObjects(n, p, () => gl.createTexture()),
    glDeleteTextures: (n, p) => delObjects(n, p, (o) => gl.deleteTexture(o)),
    glBindTexture: (t, id) => gl.bindTexture(t, objects[id] || null),
    glTexImage2D: (target, level, internal, w, h, border, format, type, ptr) => {
      const channels = format === 0x1903 /* RED */ ? 1 : 4;
      let data = null;
      if (ptr && type === 0x1406 /* FLOAT: data textures (RGBA16F) need a Float32Array */) {
        data = new Float32Array(memory.buffer, ptr, w * h * channels);
      } else if (ptr) {
        data = u8().subarray(ptr, ptr + w * h * channels);
      }
      gl.texImage2D(target, level, internal, w, h, border, format, type, data);
    },
    glTexSubImage2D: (target, level, x, y, w, h, format, type, ptr) => {
      const channels = format === 0x1903 /* RED */ ? 1 : 4;
      const data = type === 0x1406 ? new Float32Array(memory.buffer, ptr, w * h * channels) : u8().subarray(ptr, ptr + w * h * channels);
      gl.texSubImage2D(target, level, x, y, w, h, format, type, data);
    },
    glTexParameteri: (t, p, v) => gl.texParameteri(t, p, v),
    glPixelStorei: (p, v) => gl.pixelStorei(p, v),
    glActiveTexture: (t) => gl.activeTexture(t),
    glCreateShader: (type) => store(gl.createShader(type)),
    glShaderSource: (id, count, stringsPtr, lengthsPtr) => {
      let src = "";
      for (let i = 0; i < count; i++) src += cstr(i32()[(stringsPtr >> 2) + i]);
      gl.shaderSource(objects[id], src);
    },
    glCompileShader: (id) => gl.compileShader(objects[id]),
    glGetShaderiv: (id, pname, out) => { i32()[out >> 2] = gl.getShaderParameter(objects[id], pname) ? 1 : 0; },
    glGetShaderInfoLog: (id, max, lenPtr, out) => writeLog(gl.getShaderInfoLog(objects[id]), max, lenPtr, out),
    glDeleteShader: (id) => { gl.deleteShader(objects[id]); objects[id] = null; },
    glCreateProgram: () => store(gl.createProgram()),
    glAttachShader: (p, s) => gl.attachShader(objects[p], objects[s]),
    glBindAttribLocation: (p, idx, name) => gl.bindAttribLocation(objects[p], idx, cstr(name)),
    glLinkProgram: (p) => gl.linkProgram(objects[p]),
    glGetProgramiv: (p, pname, out) => { i32()[out >> 2] = gl.getProgramParameter(objects[p], pname) ? 1 : 0; },
    glGetProgramInfoLog: (p, max, lenPtr, out) => writeLog(gl.getProgramInfoLog(objects[p]), max, lenPtr, out),
    glDeleteProgram: (p) => { gl.deleteProgram(objects[p]); objects[p] = null; },
    glUseProgram: (p) => gl.useProgram(objects[p] || null),
    glGetUniformLocation: (p, name) => { const loc = gl.getUniformLocation(objects[p], cstr(name)); return loc ? store(loc) : -1; },
    glUniform1i: (loc, v) => { if (loc > 0) gl.uniform1i(objects[loc], v); },
    glUniformMatrix3fv: (loc, count, transpose, ptr) => { if (loc > 0) gl.uniformMatrix3fv(objects[loc], !!transpose, f32().subarray(ptr >> 2, (ptr >> 2) + 9 * count)); },
    glGenVertexArrays: (n, p) => genObjects(n, p, () => gl.createVertexArray()),
    glBindVertexArray: (id) => gl.bindVertexArray(objects[id] || null),
    glDeleteVertexArrays: (n, p) => delObjects(n, p, (o) => gl.deleteVertexArray(o)),
    glGenBuffers: (n, p) => genObjects(n, p, () => gl.createBuffer()),
    glBindBuffer: (t, id) => gl.bindBuffer(t, objects[id] || null),
    glBufferSubData: (t, offset, size, ptr) => gl.bufferSubData(t, offset, u8().subarray(ptr, ptr + size)),
    glBufferData: (t, size, ptr, usage) => ptr ? gl.bufferData(t, u8().subarray(ptr, ptr + size), usage) : gl.bufferData(t, size, usage),
    glDeleteBuffers: (n, p) => delObjects(n, p, (o) => gl.deleteBuffer(o)),
    glDrawArraysInstanced: (mode, first, count, instances) => gl.drawArraysInstanced(mode, first, count, instances),
    glCopyTexSubImage2D: (t, level, x, y, sx, sy, w, h) => gl.copyTexSubImage2D(t, level, x, y, sx, sy, w, h),
    glVertexAttribDivisor: (index, divisor) => gl.vertexAttribDivisor(index, divisor),
    glUniform1f: (loc, v) => { if (loc > 0) gl.uniform1f(objects[loc], v); },
    glUniform2f: (loc, x, y) => { if (loc > 0) gl.uniform2f(objects[loc], x, y); },
    glVertexAttribPointer: (i, size, type, norm, stride, offset) => gl.vertexAttribPointer(i, size, type, !!norm, stride, offset),
    glEnableVertexAttribArray: (i) => gl.enableVertexAttribArray(i),
    glDrawElements: (mode, count, type, offset) => gl.drawElements(mode, count, type, offset),
    // 3D
    glUniform3f: (loc, x, y, z) => { if (loc > 0) gl.uniform3f(objects[loc], x, y, z); },
    glUniform4f: (loc, x, y, z, w) => { if (loc > 0) gl.uniform4f(objects[loc], x, y, z, w); },
    glUniform4fv: (loc, count, ptr) => { if (loc > 0) gl.uniform4fv(objects[loc], f32().subarray(ptr >> 2, (ptr >> 2) + 4 * count)); },
    glUniformMatrix4fv: (loc, count, transpose, ptr) => { if (loc > 0) gl.uniformMatrix4fv(objects[loc], !!transpose, f32().subarray(ptr >> 2, (ptr >> 2) + 16 * count)); },
    glGenFramebuffers: (n, p) => genObjects(n, p, () => gl.createFramebuffer()),
    glDeleteFramebuffers: (n, p) => delObjects(n, p, (o) => gl.deleteFramebuffer(o)),
    glBindFramebuffer: (t, id) => gl.bindFramebuffer(t, objects[id] || null),
    glFramebufferTexture2D: (t, att, texTarget, tex, level) => gl.framebufferTexture2D(t, att, texTarget, objects[tex] || null, level),
    glFramebufferRenderbuffer: (t, att, rbTarget, rb) => gl.framebufferRenderbuffer(t, att, rbTarget, objects[rb] || null),
    glCheckFramebufferStatus: (t) => gl.checkFramebufferStatus(t),
    glGenRenderbuffers: (n, p) => genObjects(n, p, () => gl.createRenderbuffer()),
    glDeleteRenderbuffers: (n, p) => delObjects(n, p, (o) => gl.deleteRenderbuffer(o)),
    glBindRenderbuffer: (t, id) => gl.bindRenderbuffer(t, objects[id] || null),
    glRenderbufferStorage: (t, format, w, h) => gl.renderbufferStorage(t, format, w, h),
    glDrawBuffers: (n, ptr) => gl.drawBuffers(Array.from(new Uint32Array(memory.buffer, ptr, n))),
    glDepthFunc: (f) => gl.depthFunc(f),
    glDepthMask: (m) => gl.depthMask(!!m),
    glCullFace: (m) => gl.cullFace(m),
    glFrontFace: (m) => gl.frontFace(m),
    glPolygonOffset: (factor, units) => gl.polygonOffset(factor, units),
    glGenerateMipmap: (t) => gl.generateMipmap(t),
  };

  // ---------------------------------------------------------------- input
  function installInput() {
    const pos = (e) => {
      const r = canvas.getBoundingClientRect(), dpr = window.devicePixelRatio || 1;
      return [(e.clientX - r.left), (r.height - (e.clientY - r.top))]; // window units, origin bottom-left
    };
    window.addEventListener("keydown", (e) => {
      const k = KEY_CODES.get(e.code);
      // Ctrl/Cmd+V must reach the browser so it fires "paste" (reading the clipboard needs that event).
      const paste = (e.ctrlKey || e.metaKey) && e.code === "KeyV";
      if (k) { exports.macro_web_key(k, 1, e.repeat ? 1 : 0); if (!paste) e.preventDefault(); }
      if (e.key.length === 1 && !e.ctrlKey && !e.metaKey) exports.macro_web_text(e.key.codePointAt(0));
      resumeAudio();
    });
    window.addEventListener("keyup", (e) => { const k = KEY_CODES.get(e.code); if (k) { exports.macro_web_key(k, 0, 0); e.preventDefault(); } });
    canvas.addEventListener("mousemove", (e) => { const [x, y] = pos(e); exports.macro_web_mouse_move(x, y); });
    const BUTTONS = [0, 2, 1, 3, 4]; // DOM: 0 left, 1 middle, 2 right -> engine Left, Right, Middle
    canvas.addEventListener("mousedown", (e) => { exports.macro_web_mouse_button(BUTTONS[e.button] ?? 0, 1); e.preventDefault(); resumeAudio(); });
    window.addEventListener("mouseup", (e) => exports.macro_web_mouse_button(BUTTONS[e.button] ?? 0, 0));
    // Touch: pointer events with pointerType "touch" (mouse and pen keep the mouse path). The first finger also
    // drives the mouse inside the engine, so menus work by tapping.
    const TOUCH_PHASE = { pointerdown: 0, pointermove: 1, pointerup: 2, pointercancel: 3 };
    for (const type of Object.keys(TOUCH_PHASE)) {
      canvas.addEventListener(type, (e) => {
        if (e.pointerType !== "touch") return;
        const [x, y] = pos(e);
        exports.macro_web_touch(e.pointerId, TOUCH_PHASE[type], x, y);
        if (type === "pointerdown") { requestMotion(); resumeAudio(); }
        e.preventDefault();
      }, { passive: false });
    }
    canvas.style.touchAction = "none"; // no browser panning / zooming on the game
    // Tilt: devicemotion (accelerationIncludingGravity), rotated into the screen's frame. iOS asks for permission,
    // which needs a tap - requested on the first touch.
    let motionAsked = false;
    const onMotion = (e) => {
      const a = e.accelerationIncludingGravity;
      if (!a || a.x === null) return;
      const angle = (screen.orientation && screen.orientation.angle) || window.orientation || 0;
      const r = angle * Math.PI / 180, c = Math.cos(r), s = Math.sin(r);
      // rotationRate: degrees per second about the device's z (alpha), x (beta) and y (gamma) axes -> rad/s, rotated too
      const rr = e.rotationRate, d = Math.PI / 180, has = rr && rr.alpha !== null ? 1 : 0;
      const gx = has ? rr.beta * d : 0, gy = has ? rr.gamma * d : 0, gz = has ? rr.alpha * d : 0;
      exports.macro_web_motion(a.x * c + a.y * s, -a.x * s + a.y * c, a.z || 0, gx * c + gy * s, -gx * s + gy * c, gz, has);
    };
    const requestMotion = () => {
      if (motionAsked) return;
      motionAsked = true;
      if (typeof DeviceMotionEvent !== "undefined" && typeof DeviceMotionEvent.requestPermission === "function") {
        DeviceMotionEvent.requestPermission().then((s) => { if (s === "granted") window.addEventListener("devicemotion", onMotion); }).catch(() => {});
      } else {
        window.addEventListener("devicemotion", onMotion);
      }
    };
    if (typeof DeviceMotionEvent !== "undefined" && typeof DeviceMotionEvent.requestPermission !== "function") requestMotion();
    canvas.addEventListener("wheel", (e) => { exports.macro_web_wheel(-e.deltaX / 100, -e.deltaY / 100); e.preventDefault(); }, { passive: false });
    canvas.addEventListener("contextmenu", (e) => e.preventDefault());
    window.addEventListener("paste", (e) => { // pasted text, one code point at a time (no allocation across the boundary)
      const text = e.clipboardData ? e.clipboardData.getData("text") : "";
      if (!text) return;
      exports.macro_web_paste(-1);
      for (const ch of text) exports.macro_web_paste(ch.codePointAt(0));
      exports.macro_web_paste(-2);
      e.preventDefault();
    });
    window.addEventListener("blur", () => exports.macro_web_focus(0));
    window.addEventListener("focus", () => exports.macro_web_focus(1));
    const resize = () => {
      // resolutionScale < 1 renders fewer pixels than the screen has (the browser scales the canvas up): on a
      // 2x Retina display 0.5 draws one pixel per CSS pixel - a quarter of the GPU work.
      const dpr = (window.devicePixelRatio || 1) * resolutionScale, r = canvas.getBoundingClientRect();
      canvas.width = Math.max(1, Math.round(r.width * dpr));
      canvas.height = Math.max(1, Math.round(r.height * dpr));
      exports.macro_web_resize(r.width, r.height, canvas.width, canvas.height);
    };
    window.addEventListener("resize", resize);
    document.addEventListener("fullscreenchange", resize);
    resize();
  }

  function pollGamepads() {
    if (!navigator.getGamepads) return;
    const stride = 22, buf = new Float32Array(memory.buffer, exports.macro_web_gamepad_buffer(), 4 * stride);
    const pads = navigator.getGamepads();
    for (let i = 0; i < 4; i++) {
      const p = pads[i], o = i * stride;
      if (!p || !p.connected) { buf[o] = 0; continue; }
      if (!buf[o]) {
        // The engine's name buffer is 64 bytes: truncate the *encoded* bytes (non-ASCII ids are longer).
        const name = encoder.encode(p.id).subarray(0, 63), at = exports.macro_web_gamepad_name(i);
        if (at) { u8().set(name, at); u8()[at + name.length] = 0; }
      }
      buf[o] = 1;
      for (let b = 0; b < 17; b++) buf[o + 1 + b] = p.buttons[b] ? p.buttons[b].value : 0;
      for (let a = 0; a < 4; a++) buf[o + 18 + a] = p.axes[a] || 0;
    }
  }

  // ---------------------------------------------------------------- threads (Web Workers on shared memory)
  let wasmModule = null, threadOption = -1;
  const workers = [];
  // A worker runs no browser API: it only needs enough WASI to log and read the clock.
  const WORKER_SOURCE = `"use strict";
onmessage = (e) => {
  const { module, memory, stackTop, tls, shared, index } = e.data;
  const dec = new TextDecoder(), u8 = () => new Uint8Array(memory.buffer), dv = () => new DataView(memory.buffer);
  let line = "";
  const wasi = {
    fd_write(fd, iovs, n, outPtr) {
      let written = 0;
      for (let i = 0; i < n; i++) {
        const p = dv().getUint32(iovs + i * 8, true), len = dv().getUint32(iovs + i * 8 + 4, true);
        line += dec.decode(u8().slice(p, p + len)); written += len;
      }
      let nl; while ((nl = line.indexOf("\\n")) >= 0) { console.log("[worker " + index + "] " + line.slice(0, nl)); line = line.slice(nl + 1); }
      dv().setUint32(outPtr, written, true); return 0;
    },
    clock_time_get(id, precision, outPtr) {
      dv().setBigUint64(outPtr, id === 0 ? BigInt(Date.now()) * 1000000n : BigInt(Math.round(performance.now() * 1e6)), true); return 0;
    },
    proc_exit(code) { throw new Error("proc_exit(" + code + ") on worker " + index); },
  };
  const imports = {};
  for (const imp of WebAssembly.Module.imports(module)) {
    const ns = (imports[imp.module] ??= {});
    if (imp.kind === "memory") ns[imp.name] = memory;
    else if (imp.module === "wasi_snapshot_preview1") ns[imp.name] = wasi[imp.name] || (() => 52);
    else ns[imp.name] = () => { throw new Error(imp.module + "." + imp.name + " called on worker " + index); };
  }
  const instance = new WebAssembly.Instance(module, imports); // no _initialize: constructors already ran
  instance.exports.macro_web_worker_entry(stackTop, tls, shared, index); // returns when the job system stops
  close();
};`;
  let workerUrl = null;

  // ---------------------------------------------------------------- browser WebAssembly engine for mods
  // wasm::CompileOptions::browser: a mod module runs in the page's engine (its JIT). Slots are 64-bit values in the
  // engine's memory; signatures are text ("iI:f": params, colon, results; i i32, I i64, f f32, d f64). Host functions
  // call back into the engine's macro_wasm_host. A trap comes back as the engine's Trap code.
  function wasmBridge(getMemory, getExports) {
    const handles = [null];
    const view = () => new DataView(getMemory().buffer);
    const bytesOf = (p, n) => new Uint8Array(getMemory().buffer, p, n);
    const str = (p, n) => new TextDecoder().decode(bytesOf(p, n).slice());
    const HOST = {}; // thrown through the mod when a host function fails
    const load = (dv, slots, i, t) => t === "i" ? dv.getInt32(slots + 8 * i, true) : t === "I" ? dv.getBigInt64(slots + 8 * i, true)
                                    : t === "f" ? dv.getFloat32(slots + 8 * i, true) : dv.getFloat64(slots + 8 * i, true);
    const store = (dv, slots, i, t, v) => {
      if (t === "i") { dv.setInt32(slots + 8 * i, v | 0, true); dv.setInt32(slots + 8 * i + 4, 0, true); }
      else if (t === "I") dv.setBigInt64(slots + 8 * i, BigInt.asIntN(64, BigInt(v)), true);
      else if (t === "f") { dv.setFloat32(slots + 8 * i, v, true); dv.setInt32(slots + 8 * i + 4, 0, true); }
      else dv.setFloat64(slots + 8 * i, v, true);
    };
    const trapOf = (e, h) => { // the engine's Trap codes (Wasm.hpp: None 0, Unreachable 1, ... HostError 13)
      if (e === HOST) return h.hostTrap || 13;
      if (h.fuel && h.fuel.value < 0n) return 11; // OutOfFuel
      const m = String(e && e.message || e).toLowerCase();
      if (e instanceof RangeError || m.includes("call stack")) return 10;
      if (m.includes("unreachable")) return 1;
      if (m.includes("out of bounds") && m.includes("memory")) return 2;
      if (m.includes("by zero")) return 3;
      if (m.includes("unrepresentable") || m.includes("invalid conversion")) return 5;
      if (m.includes("overflow")) return 4;
      if (m.includes("signature") || m.includes("type mismatch")) return 8;
      if (m.includes("table index") || m.includes("table")) return 9;
      if (m.includes("element")) return 6;
      if (m.includes("null")) return 14;
      if (m.includes("out of bounds")) return 2;
      return 13; // HostError: something else went wrong
    };
    return {
      wasm_available: () => 1,
      wasm_create(bytesPtr, size, instance, sigsPtr, sigsLen, errorPtr, errorCap) {
        try {
          const module = new WebAssembly.Module(bytesOf(bytesPtr, size).slice());
          const sigs = sigsLen ? str(sigsPtr, sigsLen).split(";") : [];
          const h = { instance: null, memory: null, fuel: null, hostTrap: 0, slots: 0 };
          const imports = {};
          let k = 0;
          for (const imp of WebAssembly.Module.imports(module)) {
            if (imp.kind !== "function") throw new Error("function imports only");
            const index = k, [params, results] = sigs[k++].split(":");
            (imports[imp.module] ||= {})[imp.name] = (...args) => {
              const ex = getExports(), slots = ex.macro_web_alloc(8 * Math.max(params.length, results.length, 1));
              let dv = view();
              for (let i = 0; i < params.length; i++) store(dv, slots, i, params[i], args[i]);
              const t = ex.macro_wasm_host(instance, index, slots);
              dv = view(); // (the engine's memory may have grown)
              const out = [];
              for (let i = 0; i < results.length; i++) out.push(load(dv, slots, i, results[i]));
              ex.macro_web_free(slots);
              if (t !== 0) { h.hostTrap = t; throw HOST; }
              return results.length === 0 ? undefined : results.length === 1 ? out[0] : out;
            };
          }
          h.instance = new WebAssembly.Instance(module, imports);
          for (const v of Object.values(h.instance.exports)) {
            if (v instanceof WebAssembly.Memory && !h.memory) h.memory = v;
          }
          h.fuel = h.instance.exports.__macro_fuel || null;
          handles.push(h);
          return handles.length - 1;
        } catch (e) {
          const msg = new TextEncoder().encode(String(e && e.message || e)).subarray(0, errorCap);
          bytesOf(errorPtr, msg.length).set(msg);
          return 0;
        }
      },
      wasm_call(handle, namePtr, nameLen, slots, sigPtr, sigLen, fuelPtr) {
        const h = handles[handle], [params, results] = str(sigPtr, sigLen).split(":");
        const f = h.instance.exports[str(namePtr, nameLen)];
        let dv = view();
        const args = [];
        for (let i = 0; i < params.length; i++) args.push(load(dv, slots, i, params[i]));
        if (h.fuel && fuelPtr) h.fuel.value = dv.getBigInt64(fuelPtr, true);
        h.hostTrap = 0;
        let trap = 0, r;
        try { r = f(...args); } catch (e) { trap = trapOf(e, h); }
        dv = view();
        if (h.fuel && fuelPtr) dv.setBigInt64(fuelPtr, h.fuel.value, true);
        if (trap === 0) {
          const out = results.length === 1 ? [r] : (r || []);
          for (let i = 0; i < results.length; i++) store(dv, slots, i, results[i], out[i]);
        }
        return trap;
      },
      wasm_mem_size: (handle) => (handles[handle].memory ? handles[handle].memory.buffer.byteLength : 0),
      wasm_mem_read(handle, address, size, dst) { bytesOf(dst, size).set(new Uint8Array(handles[handle].memory.buffer, address, size)); },
      wasm_mem_write(handle, address, size, src) { new Uint8Array(handles[handle].memory.buffer, address, size).set(bytesOf(src, size)); },
      wasm_destroy(handle) { handles[handle] = null; },
    };
  }

  // net::HttpClient in the browser: fetch(). meta = final URL "\n" lower-case "name: value" lines (or the error).
  // A factory over a memory getter, so test pages (tools/web/net_web_tests.html) use the same code.
  function httpImports(getMemory) {
    const fetches = [], bytes = () => new Uint8Array(getMemory().buffer);
    const str = (ptr, len) => decoder.decode(unshared(bytes().subarray(ptr, ptr + len)));
    return {
      http_start(mPtr, mLen, uPtr, uLen, hPtr, hLen, bPtr, bLen, timeoutMs) {
        const method = str(mPtr, mLen), url = str(uPtr, uLen), headers = new Headers();
        for (const line of str(hPtr, hLen).split("\n")) {
          const c = line.indexOf(":");
          if (c > 0) { try { headers.append(line.slice(0, c).trim(), line.slice(c + 1).trim()); } catch (e) {} } // (forbidden names are dropped)
        }
        const f = { state: 0, status: 0, meta: new Uint8Array(0), body: new Uint8Array(0), abort: new AbortController() };
        const timer = timeoutMs > 0 ? setTimeout(() => f.abort.abort(), timeoutMs) : 0;
        const body = bLen > 0 && method !== "GET" && method !== "HEAD" ? bytes().slice(bPtr, bPtr + bLen) : undefined;
        fetch(url, { method, headers, body, signal: f.abort.signal, redirect: "follow" }).then(async (r) => {
          f.body = new Uint8Array(await r.arrayBuffer());
          let meta = r.url + "\n";
          r.headers.forEach((v, k) => { meta += k + ": " + v + "\n"; });
          f.meta = encoder.encode(meta), f.status = r.status, f.state = 1;
        }).catch((e) => {
          f.meta = encoder.encode(f.abort.signal.aborted ? "timed out" : "fetch failed: " + (e && e.message ? e.message : e)), f.state = 2;
        }).finally(() => clearTimeout(timer));
        let h = fetches.indexOf(null);
        if (h < 0) { fetches.push(f); h = fetches.length - 1; } else fetches[h] = f;
        return h + 1;
      },
      http_state(h) { const f = fetches[h - 1]; return f ? f.state : 2; },
      http_status(h) { const f = fetches[h - 1]; return f ? f.status : 0; },
      http_meta(h, ptr, cap) { const f = fetches[h - 1]; if (!f) return 0; if (ptr && cap >= f.meta.length) bytes().set(f.meta, ptr); return f.meta.length; },
      http_body(h, ptr, cap) { const f = fetches[h - 1]; if (!f) return 0; if (ptr && cap >= f.body.length) bytes().set(f.body, ptr); return f.body.length; },
      http_free(h) { const f = fetches[h - 1]; if (f) { if (f.state === 0) f.abort.abort(); fetches[h - 1] = null; } },
    };
  }
  // IMediaCodecs::StartDecodeAnimation in the browser: WebP / AVIF (stills and animations) through ImageDecoder
  // (WebCodecs), every frame composited to RGBA on a canvas; without ImageDecoder, createImageBitmap (one frame).
  function imageImports(getMemory) {
    const decodes = [], bytes = () => new Uint8Array(getMemory().buffer);
    const str = (ptr, len) => decoder.decode(unshared(bytes().subarray(ptr, ptr + len)));
    const toRgba = (source, w, h) => {
      const canvas = new OffscreenCanvas(w, h), g = canvas.getContext("2d", { willReadFrequently: true });
      g.clearRect(0, 0, w, h);
      g.drawImage(source, 0, 0, w, h);
      return new Uint8Array(g.getImageData(0, 0, w, h).data.buffer);
    };
    async function run(d, data, type) {
      if (typeof ImageDecoder !== "undefined" && await ImageDecoder.isTypeSupported(type)) {
        const dec = new ImageDecoder({ data, type });
        await dec.tracks.ready;
        const track = dec.tracks.selectedTrack;
        await dec.completed;
        const count = Math.max(1, track ? track.frameCount : 1);
        d.loops = track && Number.isFinite(track.repetitionCount) ? track.repetitionCount : 0;
        for (let i = 0; i < count; i++) {
          const { image } = await dec.decode({ frameIndex: i });
          if (i === 0) { d.width = image.displayWidth; d.height = image.displayHeight; }
          d.frames.push({ rgba: toRgba(image, d.width, d.height), ms: Math.round((image.duration || 100000) / 1000) });
          image.close();
        }
        dec.close();
      } else {
        const bitmap = await createImageBitmap(new Blob([data], { type }));
        d.width = bitmap.width, d.height = bitmap.height;
        d.frames.push({ rgba: toRgba(bitmap, d.width, d.height), ms: 100 });
        bitmap.close();
      }
    }
    return {
      image_decode_start(ptr, size, typePtr, typeLen) {
        const d = { state: 0, width: 0, height: 0, loops: 0, frames: [] };
        run(d, bytes().slice(ptr, ptr + size), str(typePtr, typeLen)).then(() => { d.state = d.frames.length ? 1 : 2; },
          (e) => { console.warn("MacroEngine web: image decode", e && e.message ? e.message : e); d.state = 2; });
        let h = decodes.indexOf(null);
        if (h < 0) { decodes.push(d); h = decodes.length - 1; } else decodes[h] = d;
        return h + 1;
      },
      image_decode_state(h) { const d = decodes[h - 1]; return d ? d.state : 2; },
      image_decode_info(h, out) {
        const d = decodes[h - 1], v = new Int32Array(getMemory().buffer, out, 4);
        v[0] = d ? d.width : 0, v[1] = d ? d.height : 0, v[2] = d ? d.frames.length : 0, v[3] = d ? d.loops : 0;
      },
      image_decode_frame(h, i, ptr, cap) {
        const d = decodes[h - 1], f = d && d.frames[i];
        if (!f) return 0;
        if (cap >= f.rgba.length) bytes().set(f.rgba, ptr);
        return f.ms;
      },
      image_decode_free(h) { if (decodes[h - 1]) decodes[h - 1] = null; },
    };
  }
  const macroImports = {
    spawn_worker(index, stackTop, tls, shared) {
      workerUrl ??= URL.createObjectURL(new Blob([WORKER_SOURCE], { type: "text/javascript" }));
      const w = new Worker(workerUrl, { name: "macro-worker-" + index });
      w.onerror = (e) => console.error("MacroEngine worker", index, e.message);
      w.postMessage({ module: wasmModule, memory, stackTop, tls, shared, index });
      workers.push(w);
    },
    // Threads the engine may use: the option, else one per core (the engine keeps the main thread's own).
    hardware_concurrency: () => (threadOption >= 0 ? threadOption + 1 : (navigator.hardwareConcurrency || 1)),
    // Per-user files (save://, config://, ...): the engine keeps them in memory and mirrors every change here.
    storage_put(keyPtr, keyLen, dataPtr, size, removed) {
      const key = text(keyPtr, keyLen);
      storage.put(key, removed ? null : u8().slice(dataPtr, dataPtr + size));
    },
    // Public files (screenshots://, exports://): hand them to the person as a download.
    download(namePtr, nameLen, dataPtr, size) {
      const name = text(namePtr, nameLen);
      const url = URL.createObjectURL(new Blob([u8().slice(dataPtr, dataPtr + size)], { type: mimeOf(name) }));
      const a = Object.assign(document.createElement("a"), { href: url, download: name });
      document.body.appendChild(a); a.click(); a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 10000);
    },
    // net::WebSocketTransport: the page's WebSockets by handle; messages wait in a queue until the engine polls.
    // A relative url ("/ws") is taken against the page (wss on an https page).
    ws_open(urlPtr, urlLen) {
      let url = text(urlPtr, urlLen);
      if (!/^wss?:\/\//.test(url)) url = (location.protocol === "https:" ? "wss://" : "ws://") + location.host + (url.startsWith("/") ? url : "/" + url);
      const s = { ws: null, queue: [], state: 0 };
      try {
        s.ws = new WebSocket(url);
        s.ws.binaryType = "arraybuffer";
        s.ws.onopen = () => { s.state = 1; };
        s.ws.onclose = () => { s.state = 2; };
        s.ws.onerror = () => { s.state = 2; };
        s.ws.onmessage = (e) => { if (e.data instanceof ArrayBuffer) s.queue.push(new Uint8Array(e.data)); };
      } catch (e) { console.warn("MacroEngine web: WebSocket", url, e.message); s.state = 2; }
      sockets.push(s);
      return sockets.length; // handle = index + 1
    },
    ws_state(h) { const s = sockets[h - 1]; return s ? s.state : 2; },
    ws_send(h, ptr, len) {
      const s = sockets[h - 1];
      if (!s || s.state !== 1) return 0;
      s.ws.send(u8().slice(ptr, ptr + len));
      return 1;
    },
    ws_buffered(h) { const s = sockets[h - 1]; return s && s.ws ? s.ws.bufferedAmount : 0; },
    ws_peek(h) { const s = sockets[h - 1]; return s && s.queue.length ? s.queue[0].length : -1; },
    ws_recv(h, ptr, cap) {
      const s = sockets[h - 1];
      if (!s || !s.queue.length) return -1;
      const m = s.queue.shift();
      if (m.length > cap) return -2;
      u8().set(m, ptr);
      return m.length;
    },
    ws_close(h) { const s = sockets[h - 1]; if (s) { s.state = 2; s.queue = []; try { s.ws && s.ws.close(); } catch (e) {} } },
    ...httpImports(() => memory),
    ...imageImports(() => memory),
    // IFileDialogs::Open: a hidden <input type=file>; answers with macro_web_picked_file/_done.
    file_open(request, acceptPtr, acceptLen, multiple) {
      const input = Object.assign(document.createElement("input"), { type: "file", multiple: !!multiple,
        accept: text(acceptPtr, acceptLen) });
      let answered = false;
      const finish = async (files) => {
        if (answered) return; answered = true;
        for (const f of files) {
          const bytes = new Uint8Array(await f.arrayBuffer()), name = encoder.encode(f.name);
          const np = exports.macro_web_alloc(name.length || 1), dp = exports.macro_web_alloc(bytes.length || 1);
          u8().set(name, np); u8().set(bytes, dp);
          exports.macro_web_picked_file(request, np, name.length, dp, bytes.length);
          exports.macro_web_free(np); exports.macro_web_free(dp);
        }
        exports.macro_web_picked_done(request);
      };
      input.addEventListener("change", () => finish([...input.files]));
      input.addEventListener("cancel", () => finish([])); // Chrome 113+, Firefox 91+, Safari 16.4+
      input.click(); // allowed within a few seconds of a key press or click (transient user activation)
    },
  };

  // ---------------------------------------------------------------- per-user storage
  // IndexedDB (binary, asynchronous, quota = a share of the disk) with localStorage as the fallback (about 5 MB of
  // strings, so files are base64-encoded there). Everything is read once before the engine starts; afterwards
  // writes are fire-and-forget, in order. Storage is "best effort" unless the browser grants persist().
  const mimeOf = (n) => ({ png: "image/png", json: "application/json", txt: "text/plain" })[n.split(".").pop().toLowerCase()] || "application/octet-stream";
  const storage = {
    db: null, prefix: "", persistAsked: false, chain: Promise.resolve(),
    async open(app) {
      this.prefix = "macro:" + app + ":";
      if (new URLSearchParams(location.search).has("noidb")) { // tests: pretend IndexedDB is missing
        console.warn("MacroEngine: IndexedDB disabled by the noidb flag, saving to localStorage (small files only)");
        return;
      }
      try {
        this.db = await new Promise((resolve, reject) => {
          const req = indexedDB.open("macro:" + app, 1);
          req.onupgradeneeded = () => req.result.createObjectStore("files");
          req.onsuccess = () => resolve(req.result);
          req.onerror = () => reject(req.error);
        });
      } catch (e) { console.warn("MacroEngine: IndexedDB unavailable, saving to localStorage (small files only)", e); }
    },
    async loadAll() { // -> [[key, Uint8Array]]
      if (this.db) {
        return new Promise((resolve) => {
          const out = [], tx = this.db.transaction("files", "readonly"), cursor = tx.objectStore("files").openCursor();
          cursor.onsuccess = () => { const c = cursor.result; if (c) { out.push([c.key, new Uint8Array(c.value)]); c.continue(); } else resolve(out); };
          cursor.onerror = () => resolve(out);
        });
      }
      const out = [];
      try {
        for (let i = 0; i < localStorage.length; i++) {
          const k = localStorage.key(i);
          if (k.startsWith(this.prefix)) out.push([k.slice(this.prefix.length), Uint8Array.from(atob(localStorage.getItem(k)), (c) => c.charCodeAt(0))]);
        }
      } catch (_) { /* storage disabled */ }
      return out;
    },
    put(key, bytes) {
      if (!this.persistAsked && navigator.storage?.persist) { this.persistAsked = true; navigator.storage.persist().catch(() => {}); }
      if (this.db) {
        this.chain = this.chain.then(() => new Promise((resolve) => {
          const tx = this.db.transaction("files", "readwrite"), store = tx.objectStore("files");
          bytes ? store.put(bytes.buffer, key) : store.delete(key);
          tx.oncomplete = tx.onerror = tx.onabort = () => resolve();
        }));
        return;
      }
      try {
        if (!bytes) { localStorage.removeItem(this.prefix + key); return; }
        let s = ""; for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
        localStorage.setItem(this.prefix + key, btoa(s));
      } catch (e) { console.error("MacroEngine: could not save", key, e); }
    },
  };

  async function restoreStorage(app) {
    await storage.open(app);
    const files = await storage.loadAll();
    for (const [key, bytes] of files) {
      const k = encoder.encode(key);
      const kp = exports.macro_web_alloc(k.length), dp = exports.macro_web_alloc(bytes.length || 1);
      u8().set(k, kp); u8().set(bytes, dp);
      exports.macro_web_restore_file(kp, k.length, dp, bytes.length);
      exports.macro_web_free(kp); exports.macro_web_free(dp);
    }
    return files.length;
  }

  // ---------------------------------------------------------------- audio (Web Audio pulls from miniaudio)
  let audioCtx = null;
  function resumeAudio() {
    if (audioCtx) { if (audioCtx.state !== "running") audioCtx.resume(); return; }
    audioCtx = new AudioContext({ sampleRate: 48000 });
    const node = audioCtx.createScriptProcessor(1024, 0, 2);
    node.onaudioprocess = (ev) => {
      const frames = ev.outputBuffer.length;
      const ptr = exports.macro_web_audio_render(frames);
      const data = new Float32Array(memory.buffer, ptr, frames * 2);
      const l = ev.outputBuffer.getChannelData(0), r = ev.outputBuffer.getChannelData(1);
      for (let i = 0; i < frames; i++) { l[i] = data[2 * i]; r[i] = data[2 * i + 1]; }
    };
    node.connect(audioCtx.destination);
  }

  let mic = null; // { stream, ctx, source, node }
  async function openMic(sampleRate, channels) {
    closeMic();
    try {
      const stream = await navigator.mediaDevices.getUserMedia({ audio: { channelCount: channels, echoCancellation: true, noiseSuppression: true } });
      const ctx = new AudioContext({ sampleRate });
      const source = ctx.createMediaStreamSource(stream);
      const node = ctx.createScriptProcessor(1024, channels, channels);
      node.onaudioprocess = (ev) => {
        const frames = ev.inputBuffer.length, ch = Math.min(channels, ev.inputBuffer.numberOfChannels);
        const ptr = exports.macro_web_mic_buffer();
        const out = new Float32Array(memory.buffer, ptr, frames * channels);
        for (let c = 0; c < channels; c++) {
          const data = ev.inputBuffer.getChannelData(Math.min(c, ch - 1));
          for (let i = 0; i < frames; i++) out[i * channels + c] = data[i];
        }
        exports.macro_web_mic_push(frames * channels);
      };
      const mute = ctx.createGain(); mute.gain.value = 0; // the processor only runs while connected to the output
      source.connect(node); node.connect(mute); mute.connect(ctx.destination);
      mic = { stream, ctx, source, node };
      exports.macro_web_mic_state(1);
    } catch (e) {
      console.warn("microphone:", e.message);
      exports.macro_web_mic_state(2);
    }
  }
  function closeMic() {
    if (!mic) return;
    mic.node.disconnect(); mic.source.disconnect();
    mic.stream.getTracks().forEach((t) => t.stop());
    mic.ctx.close();
    mic = null;
  }

  // ---------------------------------------------------------------- assets
  async function preloadAssets(base) {
    const listing = await fetch(base + "files.txt").then(r => r.ok ? r.text() : "");
    const files = listing.split("\n").map(s => s.trim()).filter(s => s && !s.startsWith("#"));
    await Promise.all(files.map(async (path) => {
      const res = await fetch(base + path);
      if (!res.ok) { console.warn("missing asset", path); return; }
      const bytes = new Uint8Array(await res.arrayBuffer());
      const nameBytes = encoder.encode(path);
      const namePtr = exports.macro_web_alloc(nameBytes.length), dataPtr = exports.macro_web_alloc(bytes.length);
      u8().set(nameBytes, namePtr); u8().set(bytes, dataPtr);
      exports.macro_web_add_file(namePtr, nameBytes.length, dataPtr, bytes.length);
      exports.macro_web_free(namePtr); exports.macro_web_free(dataPtr);
    }));
    return files.length;
  }

  // ---------------------------------------------------------------- start
  function writeChannel(name, values) {
    const nameBytes = encoder.encode(name);
    const namePtr = exports.macro_web_alloc(nameBytes.length), dataPtr = exports.macro_web_alloc(values.length * 4);
    u8().set(nameBytes, namePtr);
    new Float32Array(memory.buffer, dataPtr, values.length).set(values);
    exports.macro_web_write_channel(namePtr, nameBytes.length, dataPtr, values.length);
    exports.macro_web_free(namePtr); exports.macro_web_free(dataPtr);
  }

  // renderer: "auto" (WebGPU when the browser has it, else WebGL2), "webgpu", "webgl". A canvas keeps the first kind
  // of context it is asked for, so the choice is made here, before the engine starts.
  async function start({ canvas: c, wasm, wasmThreads = null, threads = -1, assets = "assets/", seed = 0, channels = {}, scale = 1,
                         initialPages = 1024, maximumPages = 8192, app = document.title || "MacroEngine", renderer = "auto", runInBackground = false, env = {} }) {
    canvas = c;
    environment = Object.entries(env).map(([k, v]) => encoder.encode(k + "=" + v));
    resolutionScale = Math.min(1, Math.max(0.25, Number(scale) || 1));
    const threaded = !!wasmThreads && threads !== 0 && self.crossOriginIsolated === true;
    threadOption = threads;
    wasmModule = await WebAssembly.compileStreaming(fetch(threaded ? wasmThreads : wasm));
    Object.assign(macroImports, wasmBridge(() => memory, () => exports)); // (mods in the page's engine)
    const imports = { wasi_snapshot_preview1: wasi, webgl, macro: macroImports };
    // Builds that link the gfx renderer import its WebGPU half (macro_webgpu.js, optional on the page): without
    // it, every call answers 0 and gfx falls back to its software backend.
    let webgpu = false;
    if (WebAssembly.Module.imports(wasmModule).some((i) => i.module === "wgpu")) {
      const haveJs = typeof MacroWebGpu !== "undefined";
      if (haveJs && renderer !== "webgl") webgpu = await MacroWebGpu.init({ canvas });
      const ready = webgpu || (haveJs && await MacroWebGpu.init({}));
      imports.wgpu = ready ? MacroWebGpu.imports(() => memory) : new Proxy({}, { get: () => () => 0 });
    }
    if (renderer === "webgpu" && !webgpu) console.warn("MacroEngine web: WebGPU is not available here - drawing with WebGL2");
    if (!webgpu) {
      gl = canvas.getContext("webgl2", { antialias: true, alpha: false, premultipliedAlpha: false });
      if (!gl) throw new Error("Neither WebGPU nor WebGL2 is available in this browser");
    }
    console.log(`MacroEngine web: drawing with ${webgpu ? "WebGPU (gfx)" : "WebGL2"}`);
    if (threaded) {
      // Must match the module's declared limits (build.zig: initial_memory / max_memory).
      memory = new WebAssembly.Memory({ initial: initialPages, maximum: maximumPages, shared: true });
      imports.env = { memory };
    }
    instance = await WebAssembly.instantiate(wasmModule, imports);
    exports = instance.exports;
    if (!threaded) memory = exports.memory;
    console.log(threaded ? "MacroEngine web: threaded build (shared memory, Web Workers)"
                         : "MacroEngine web: single-threaded build" + (wasmThreads && !self.crossOriginIsolated ? " (page is not cross-origin isolated)" : ""));
    if (exports._initialize) exports._initialize(); // WASI reactor: run C/C++ static constructors
    const count = await preloadAssets(assets);
    console.log(`MacroEngine web: ${count} asset files preloaded, ${await restoreStorage(app)} saved files restored`);
    installInput();
    for (const [name, values] of Object.entries(channels)) writeChannel(name, values);
    const r = canvas.getBoundingClientRect();
    if (!exports.macro_web_init(r.width, r.height, seed || Math.floor(Math.random() * 1e9), webgpu ? 1 : 0)) throw new Error("engine initialisation failed");
    // Until the user enables audio (browsers require a gesture), keep miniaudio's clock running by
    // mixing and discarding in real time - otherwise every sound started meanwhile would play at once later.
    let lastDrain = performance.now();
    const drainSilently = () => {
      const now = performance.now();
      let frames = Math.min(48000, Math.round((now - lastDrain) * 48));
      lastDrain = now;
      if (audioCtx && audioCtx.state === "running") return;
      while (frames > 0) { const n = Math.min(frames, 4096); exports.macro_web_audio_render(n); frames -= n; }
    };
    let quit = false;
    const step = (timestamp) => {
      drainSilently();
      pollGamepads();
      if (!exports.macro_web_frame(timestamp)) { quit = true; console.log("MacroEngine: quit requested"); }
    };
    const frame = (timestamp) => { step(timestamp); if (!quit) requestAnimationFrame(frame); };
    requestAnimationFrame(frame);
    // runInBackground: a hidden tab gets no animation frames, so a voice chat or a networked game would stop. While
    // hidden, a Worker's timer (throttled far less than the page's) drives frames at 50 Hz; animation frames take over
    // again when the page is visible. Off by default: most games should pause and save power in the background.
    if (runInBackground) {
      let ticker = null;
      document.addEventListener("visibilitychange", () => {
        if (document.hidden && !ticker && !quit) {
          const url = URL.createObjectURL(new Blob(["setInterval(() => postMessage(0), 20);"], { type: "text/javascript" }));
          ticker = new Worker(url);
          ticker.onmessage = () => { if (document.hidden && !quit) step(performance.now()); };
        } else if (!document.hidden && ticker) {
          ticker.terminate(), ticker = null;
        }
      });
    }
  }

  // storage / restoreStorage: exposed for the file system storage tests (tools/web/fs_web_tests.html); the
  // engine start() uses them through the same objects.
  return { start, onLog: null, get exports() { return exports; }, get memory() { return memory; }, get workers() { return workers.length; },
           get storage() { return storage; }, restoreStorage, wasmBridge, httpImports, imageImports };
})();
