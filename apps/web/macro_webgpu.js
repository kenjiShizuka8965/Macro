// MacroEngine WebGPU runtime: the JavaScript half of the gfx WebGPU backend (modules/gfx/src/webgpu/).
//
// The C++ side decides everything (heap layout, shaders as WGSL text, the order of work); this file only turns its
// command list into WebGPU calls - the same "thin backend" rule as Vulkan. WebGPU needs an async start-up, so the
// device is requested before the WebAssembly module starts:
//
//   await MacroWebGpu.init({ canvas });             // optional canvas for Present; no WebGPU -> gfx uses software
//   imports.wgpu = MacroWebGpu.imports(() => memory);
//
// Commands (u32 words, see WebGpuBackend.cpp):
//   1 DISPATCH  pipeline root gx gy             compute pass
//   2 FILL      byteOffset bytes                clearBuffer (zeros)
//   3 RASTER    pipeline w h format clearPtr root vertices packPipeline packRoot loadPipeline loadRoot
//               flags x0 y0 x1 y1 (scissor; x1 <= x0 = none) (loadPipeline != 0: the target starts as a heap image - drawing onto a base image;
//                        flags bit 0: continue on the target as the previous RASTER left it, bit 1: do not pack it into
//                        the heap - the next RASTER continues on it)
//   4 READ      byteOffset bytes dstPtr statusPtr   copied to wasm memory after mapAsync; *statusPtr = 1
//   5 PRESENT   pipeline root width height      letterboxed into the canvas
//   6 MESH      pipeline w h format clearPtr root packPipeline packRoot loadPipeline loadRoot depthId loadDepth drawCount
//               then drawCount x (firstVertex vertexCount): a 3D pass with a depth32float buffer (by id and size, kept
//               between passes when loadDepth), draw d = instance d (its record); the target is then packed like RASTER
const MacroWebGpu = (() => {
  "use strict";
  let device = null, canvas = null, context = null, canvasFormat = "bgra8unorm", errors = 0, float32Blend = false;
  let heap = null, heapBytes = 0, roots = null, rootsBytes = 0;
  const pipelines = [null]; // id 0 = none
  const targets = new Map(); // "w,h,format" -> { texture, view, packGroup, lastUsed }
  const depths = new Map(); // "id,w,h" -> { texture, view } (depth32float, mesh passes); both swept by last use
  let heapGroupRW = null, heapGroupRO = null;
  // GPU timestamps per pass ("timestamp-query", where the browser offers it): [frame, [cmdOffset, ms]...] of the newest
  // frame the GPU finished; the engine takes them with wgpu.timings().
  let indirectFirstInstance = false, indirect = null, indirectBytes = 0, indirectUsed = 0; // GPU-counted mesh draws' arguments
  let subgroupSize = 0; // "subgroups" with one fixed size (min == max): SubgroupAdd's lanes are then well defined
  let timestamps = false, querySet = null, resolveBuffer = null, readPool = [], readsInFlight = 0, frameNo = 0, latestTimings = null;
  const kQueries = 512;
  let captureNext = null; // resolve function: the next presented frame is copied out (tests, web screenshots)
  let layoutRW = null, layoutRO = null, layoutPack = null;
  const TARGET_FORMATS = ["", "rgba8unorm", "rgba16float", "rgba32float"];

  async function init({ canvas: c = null, powerPreference = "high-performance" } = {}) {
    if (!navigator.gpu) { console.log("MacroEngine WebGPU: not available in this browser"); return false; }
    const adapter = await navigator.gpu.requestAdapter({ powerPreference });
    if (!adapter) { console.log("MacroEngine WebGPU: no adapter"); return false; }
    float32Blend = adapter.features.has("float32-blendable");
    timestamps = adapter.features.has("timestamp-query");
    indirectFirstInstance = adapter.features.has("indirect-first-instance"); // (indirect draws keep our instance = draw << 16 base)
    const ainfo = adapter.info || {};
    const subgroups = adapter.features.has("subgroups") && ainfo.subgroupMinSize > 0 && ainfo.subgroupMinSize === ainfo.subgroupMaxSize;
    device = await adapter.requestDevice({
      requiredFeatures: [...(float32Blend ? ["float32-blendable"] : []), ...(timestamps ? ["timestamp-query"] : []),
                         ...(indirectFirstInstance ? ["indirect-first-instance"] : []), ...(subgroups ? ["subgroups"] : [])],
      requiredLimits: {
        maxStorageBufferBindingSize: adapter.limits.maxStorageBufferBindingSize,
        maxBufferSize: adapter.limits.maxBufferSize,
      },
    });
    subgroupSize = subgroups ? ainfo.subgroupMinSize : 0;
    device.lost.then((info) => console.error("MacroEngine WebGPU: device lost:", info.message));
    device.onuncapturederror = (e) => { errors++; console.error("MacroEngine WebGPU error:", e.error.message); };
    const info = adapter.info || {};
    const name = `${info.vendor || ""} ${info.architecture || ""} ${info.description || ""}`.trim();
    console.log(`MacroEngine WebGPU: ${name || "adapter (the browser does not say which)"}`);
    const rw = { type: "storage" }, ro = { type: "read-only-storage" }, uni = { type: "uniform", hasDynamicOffset: true, minBindingSize: 16 };
    layoutRW = device.createBindGroupLayout({ entries: [
      { binding: 0, visibility: GPUShaderStage.COMPUTE, buffer: rw },
      { binding: 1, visibility: GPUShaderStage.COMPUTE, buffer: uni }] });
    layoutRO = device.createBindGroupLayout({ entries: [
      { binding: 0, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: ro },
      { binding: 1, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: uni }] });
    layoutPack = device.createBindGroupLayout({ entries: [
      { binding: 0, visibility: GPUShaderStage.COMPUTE, texture: { sampleType: "unfilterable-float" } }] });
    if (c) attachCanvas(c);
    return true;
  }

  function attachCanvas(c) {
    canvas = c;
    context = canvas.getContext("webgpu");
    canvasFormat = navigator.gpu.getPreferredCanvasFormat();
    context.configure({ device, format: canvasFormat, alphaMode: "opaque", usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC });
  }

  function bindGroups() {
    const rootBinding = { buffer: roots, offset: 0, size: 16 };
    heapGroupRW = device.createBindGroup({ layout: layoutRW, entries: [{ binding: 0, resource: { buffer: heap } }, { binding: 1, resource: rootBinding }] });
    heapGroupRO = device.createBindGroup({ layout: layoutRO, entries: [{ binding: 0, resource: { buffer: heap } }, { binding: 1, resource: rootBinding }] });
  }

  function target(w, h, format) {
    const key = `${w},${h},${format}`;
    let t = targets.get(key);
    if (!t) {
      const texture = device.createTexture({ size: [w, h], format: TARGET_FORMATS[format],
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING });
      const view = texture.createView();
      t = { texture, view, packGroup: device.createBindGroup({ layout: layoutPack, entries: [{ binding: 0, resource: view }] }), lastUsed: frameNo };
      targets.set(key, t);
    }
    t.lastUsed = frameNo;
    return t;
  }

  // Destroys targets and depth views unused for ~10 s (600 frames): a resize or a changed pass size would
  // otherwise grow the maps forever. Runs every ~2 s once warm; entries in flight are far newer than the cutoff.
  function sweepTargets() {
    if ((targets.size + depths.size) < 32 || frameNo % 120 !== 0) { return; }
    const cutoff = frameNo - 600;
    for (const [key, t] of targets) {
      if (t.lastUsed < cutoff) { t.texture.destroy(); targets.delete(key); }
    }
    for (const [key, d] of depths) {
      if (d.lastUsed < cutoff) { d.texture.destroy(); depths.delete(key); }
    }
  }

  // Copies the canvas texture out after this frame (canvas readback through drawImage/toDataURL is not reliable for
  // WebGPU canvases, e.g. headless): resolves capture() with an ImageData (RGBA).
  function captureCanvas(encoder, texture, w, h) {
    const resolve = captureNext;
    captureNext = null;
    const bytesPerRow = Math.ceil(w * 4 / 256) * 256;
    const buffer = device.createBuffer({ size: bytesPerRow * h, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
    encoder.copyTextureToBuffer({ texture }, { buffer, bytesPerRow }, [w, h]);
    queueMicrotask(() => buffer.mapAsync(GPUMapMode.READ).then(() => {
      const src = new Uint8Array(buffer.getMappedRange()), out = new ImageData(w, h);
      const bgra = canvasFormat.startsWith("bgra");
      for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
          const s = y * bytesPerRow + x * 4, d = (y * w + x) * 4;
          out.data[d] = src[s + (bgra ? 2 : 0)]; out.data[d + 1] = src[s + 1]; out.data[d + 2] = src[s + (bgra ? 0 : 2)]; out.data[d + 3] = 255;
        }
      }
      buffer.unmap(); buffer.destroy();
      resolve(out);
    }));
  }
  const capture = () => new Promise((resolve) => { captureNext = resolve; });

  function imports(getMemory) {
    const u8 = () => new Uint8Array(getMemory().buffer);
    const u32 = () => new Uint32Array(getMemory().buffer);
    const f32 = () => new Float32Array(getMemory().buffer);
    const text = (ptr, len) => new TextDecoder().decode(u8().slice(ptr, ptr + len));
    let readCount = 0;
    return {
      available() { return device ? 1 : 0; },
      error_count() { return errors; },
      has_canvas() { return context ? 1 : 0; },
      max_heap_kib() { return device ? Math.floor(Math.min(device.limits.maxStorageBufferBindingSize, device.limits.maxBufferSize) / 1024) : 0; },
      float32_blendable() { return float32Blend ? 1 : 0; },
      subgroup_size() { return subgroupSize; },
      // Newest finished frame's GPU pass times: words [frame, count, (cmdOffset, ms as f32)...]; 0 = nothing new.
      timings(ptr, maxWords) {
        if (!latestTimings || maxWords < 2) return 0;
        const { frame, items } = latestTimings;
        latestTimings = null;
        const n = Math.min(items.length / 2, (maxWords - 2) >> 1);
        const w = u32(), f = f32(), at = ptr / 4;
        w[at] = frame; w[at + 1] = n;
        for (let k = 0; k < n; k++) { w[at + 2 + k * 2] = items[k * 2]; f[at + 3 + k * 2] = items[k * 2 + 1]; }
        return 2 + n * 2;
      },
      // kind: 0 compute (heap rw), 1 raster (format, blend), 2 pack (compute + render target), 3 present
      // mesh (raster only): bit 4 = a mesh pass (depth32float attachment), bits 0-1 cull (0 none, 1 back, 2 front),
      // bit 2 depth test, bit 3 depth write. Front faces wind clockwise in the framebuffer (the y flip of WgslEmitter).
      pipeline(kind, ptr, len, format, blend, mesh) {
        const code = text(ptr, len);
        const label = ["kernel", "raster", "pack", "present"][kind];
        const module = device.createShaderModule({ code, label });
        module.getCompilationInfo().then((info) => {
          for (const m of info.messages) {
            if (m.type === "error") { errors++; console.error(`MacroEngine WGSL error (${label}) line ${m.lineNum}: ${m.message}\n${code}`); }
          }
        });
        let p;
        if (kind === 0 || kind === 2) {
          const layout = device.createPipelineLayout({ bindGroupLayouts: kind === 0 ? [layoutRW] : [layoutRW, layoutPack] });
          p = device.createComputePipeline({ layout, compute: { module, entryPoint: "main" } });
        } else {
          const blendState = blend === 1 ? { color: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha" }, alpha: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha" } }
                           : blend === 2 ? { color: { srcFactor: "src-alpha", dstFactor: "one" }, alpha: { srcFactor: "src-alpha", dstFactor: "one" } }
                           : blend === 3 ? { color: { srcFactor: "dst", dstFactor: "one-minus-src-alpha" }, alpha: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha" } } : undefined;
          const targetFormat = kind === 3 ? canvasFormat : TARGET_FORMATS[format];
          p = device.createRenderPipeline({
            layout: device.createPipelineLayout({ bindGroupLayouts: [layoutRO] }),
            vertex: { module, entryPoint: "vs" },
            fragment: { module, entryPoint: "fs", targets: [{ format: targetFormat, blend: blendState }] },
            primitive: (mesh & 16) ? { topology: ["triangle-list", "line-list", "point-list"][(mesh >> 5) & 3], frontFace: "cw",
                                       cullMode: ((mesh >> 5) & 3) ? "none" : ["none", "back", "front"][mesh & 3] }
                                   : { topology: "triangle-list", cullMode: "none" },
            depthStencil: (mesh & 16) ? { format: "depth32float", depthWriteEnabled: (mesh & 8) !== 0, depthCompare: (mesh & 4) ? "less-equal" : "always" } : undefined,
          });
        }
        pipelines.push(p);
        return pipelines.length - 1;
      },
      // Grow the heap to `bytes`, keeping the first `keepBytes` (histories, textures).
      heap(bytes, keepBytes) {
        const old = heap;
        heap = device.createBuffer({ size: bytes, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST | GPUBufferUsage.INDEX }); // (indexed meshes: the heap is the index buffer)
        heapBytes = bytes;
        // (never more than the old heap holds or the new one takes: asking past either end failed the copy, the frame
        // after it and - on swiftshader - the device)
        const keep = old ? Math.min(keepBytes, old.size, bytes) & ~3 : 0;
        if (old && keep > 0) {
          const e = device.createCommandEncoder();
          e.copyBufferToBuffer(old, 0, heap, 0, keep);
          device.queue.submit([e.finish()]);
        }
        if (old) device.queue.onSubmittedWorkDone().then(() => old.destroy());
        if (roots) bindGroups();
      },
      frame(stagedPtr, stagedBytes, frameBaseBytes, rootsPtr, rootCount, cmdPtr, cmdCount) {
        indirectUsed = 0;
        // Frame data and roots go in through the queue (ordered before this frame's commands, after earlier frames').
        if (stagedBytes > 0) device.queue.writeBuffer(heap, frameBaseBytes, getMemory().buffer, stagedPtr, stagedBytes);
        const needRoots = Math.max(1, rootCount) * 256;
        if (!roots || rootsBytes < needRoots) {
          if (roots) { const r = roots; device.queue.onSubmittedWorkDone().then(() => r.destroy()); }
          rootsBytes = Math.max(needRoots, rootsBytes * 2, 256 * 64);
          roots = device.createBuffer({ size: rootsBytes, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
          bindGroups();
        }
        if (rootCount > 0) {
          const spread = new Uint32Array(rootCount * 64), src = u32().subarray(rootsPtr / 4, rootsPtr / 4 + rootCount * 4);
          for (let i = 0; i < rootCount; i++) spread.set(src.subarray(i * 4, i * 4 + 4), i * 64);
          device.queue.writeBuffer(roots, 0, spread);
        }
        const cmd = u32().slice(cmdPtr / 4, cmdPtr / 4 + cmdCount);
        const encoder = device.createCommandEncoder();
        let pass = null, rasterPass = null;
        sweepTargets(); // per frame: drop targets / depths unused for ~10 s (window resizes would leak them)
        // Timestamps: each pass writes its begin/end query; passes[] remembers which command opened it.
        const passes = [];
        if (timestamps && !querySet) {
          querySet = device.createQuerySet({ type: "timestamp", count: kQueries });
          resolveBuffer = device.createBuffer({ size: kQueries * 8, usage: GPUBufferUsage.QUERY_RESOLVE | GPUBufferUsage.COPY_SRC });
        }
        // At most 8 timestamp read-backs in flight (frames beyond that are not timed): bounded memory on slow GPUs.
        const readBack = timestamps && (readPool.length || readsInFlight < 8)
          ? (readPool.pop() || device.createBuffer({ size: kQueries * 8, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST })) : null;
        const tw = (at) => {
          if (!readBack || passes.length * 2 + 2 > kQueries) return undefined;
          passes.push(at);
          return { querySet, beginningOfPassWriteIndex: passes.length * 2 - 2, endOfPassWriteIndex: passes.length * 2 - 1 };
        };
        const endPass = () => { if (pass) { pass.end(); pass = null; } };
        const reads = []; // [heapOffset, bytes, dstPtr, statusPtr]
        let readBytes = 0;
        for (let i = 0; i < cmd.length;) {
          switch (cmd[i]) {
            case 1: { // DISPATCH
              if (!pass) pass = encoder.beginComputePass({ timestampWrites: tw(i) });
              pass.setPipeline(pipelines[cmd[i + 1]]);
              pass.setBindGroup(0, heapGroupRW, [cmd[i + 2] * 256]);
              pass.dispatchWorkgroups(cmd[i + 3], cmd[i + 4]);
              i += 5; break;
            }
            case 2: endPass(); encoder.clearBuffer(heap, cmd[i + 1], cmd[i + 2]); i += 3; break;
            case 3: { // RASTER, then pack the target into the heap
              endPass();
              const [pipe, w, h, format, clearPtr, root, vertices, packPipe, packRoot, loadPipe, loadRoot, flags] = cmd.subarray(i + 1, i + 13);
              const sx0 = cmd[i + 13] | 0, sy0 = cmd[i + 14] | 0, sx1 = cmd[i + 15] | 0, sy1 = cmd[i + 16] | 0; // scissor, x1 <= x0 = none
              const t = target(w, h, format);
              const c = f32().subarray(clearPtr / 4, clearPtr / 4 + 4);
              // Layered draws share one render pass (flags bit 0 = continue the open one): the target is loaded and
              // stored once per chain - the big win on tile-based GPUs (phones, Apple), bandwidth everywhere.
              const rp = (flags & 1) && rasterPass ? rasterPass : encoder.beginRenderPass({ colorAttachments: [{ view: t.view,
                loadOp: (flags & 1) ? "load" : "clear", storeOp: "store", clearValue: { r: c[0], g: c[1], b: c[2], a: c[3] } }], timestampWrites: tw(i) });
              if (loadPipe) {
                rp.setPipeline(pipelines[loadPipe]);
                rp.setBindGroup(0, heapGroupRO, [loadRoot * 256]);
                rp.draw(3);
              }
              if (vertices >= 3) {
                // a scissor clamped to nothing draws nothing (WebGPU rejects a zero-extent scissor rect)
                let visible = true;
                if (sx1 > sx0) {
                  const x0 = Math.min(Math.max(sx0, 0), w), y0 = Math.min(Math.max(sy0, 0), h);
                  const sw = Math.max(Math.min(sx1, w) - x0, 0), sh = Math.max(Math.min(sy1, h) - y0, 0);
                  visible = sw > 0 && sh > 0;
                  if (visible) rp.setScissorRect(x0, y0, sw, sh);
                } else {
                  rp.setScissorRect(0, 0, w, h);
                }
                if (visible) {
                  rp.setPipeline(pipelines[pipe]);
                  rp.setBindGroup(0, heapGroupRO, [root * 256]);
                  rp.draw(vertices);
                }
              }
              if (flags & 2) { rasterPass = rp; i += 17; break; } // the next RASTER continues in this pass
              rasterPass = null;
              rp.end();
              if (!(flags & 2)) {
                const cp = encoder.beginComputePass({ timestampWrites: tw(i) });
                cp.setPipeline(pipelines[packPipe]);
                cp.setBindGroup(0, heapGroupRW, [packRoot * 256]);
                cp.setBindGroup(1, t.packGroup);
                cp.dispatchWorkgroups(Math.ceil(w / 8), Math.ceil(h / 8));
                cp.end();
              }
              i += 17; break;
            }
            case 4: endPass(); reads.push([cmd[i + 1], cmd[i + 2], cmd[i + 3], cmd[i + 4], readBytes]); readBytes += cmd[i + 2]; i += 5; break;
            case 6: { // MESH: render pass (colour + depth), one draw per mesh, then pack the target into the heap
              endPass();
              const [pipe, w, h, format, clearPtr, root, packPipe, packRoot, loadPipe, loadRoot, depthId, loadDepth, flags, drawCount] = cmd.subarray(i + 1, i + 15);
              const t = target(w, h, format);
              const c = f32().subarray(clearPtr / 4, clearPtr / 4 + 4);
              const dkey = `${depthId},${w},${h}`;
              let depth = depths.get(dkey);
              if (!depth) {
                const texture = device.createTexture({ size: [w, h], format: "depth32float", usage: GPUTextureUsage.RENDER_ATTACHMENT });
                depth = { texture, view: texture.createView(), lastUsed: frameNo };
                depths.set(dkey, depth);
              }
              depth.lastUsed = frameNo;
              // Chained mesh passes (flags bit 0 = continue the open pass, bit 1 = the next continues this one) share one
              // render pass: no pack into the heap, no reload of colour and depth between them.
              const continues = (flags & 1) && rasterPass;
              // GPU-counted draws (5th word: the count's heap word) draw indirectly: arguments written through the queue,
              // the instance count copied in from the heap before the render pass (not inside an open one).
              const indirectAt = new Array(drawCount).fill(-1);
              if (!continues && indirectFirstInstance) {
                const args = [];
                for (let d = 0; d < drawCount; d++) {
                  const at = i + 15 + d * 5, first = cmd[at], count = cmd[at + 1], index = cmd[at + 2], copies = cmd[at + 3], countWord = cmd[at + 4];
                  if (countWord === 0xffffffff || count === 0 || copies === 0) continue;
                  indirectAt[d] = args.length * 4; // (relative to this pass's arguments)
                  if (index !== 0xffffffff) args.push(count, 0, index, first, d << 16); else args.push(count, 0, first, d << 16, 0);
                }
                if (args.length) {
                  const bytes = args.length * 4;
                  if (!indirect || indirectUsed + bytes > indirectBytes) { // (a new buffer: the draws already recorded keep the old one)
                    indirectBytes = Math.max(indirectBytes * 2, 4096, bytes * 2);
                    indirect = device.createBuffer({ size: indirectBytes, usage: GPUBufferUsage.INDIRECT | GPUBufferUsage.COPY_DST });
                    indirectUsed = 0;
                  }
                  device.queue.writeBuffer(indirect, indirectUsed, new Uint32Array(args));
                  for (let d = 0; d < drawCount; d++) {
                    if (indirectAt[d] < 0) continue;
                    indirectAt[d] += indirectUsed;
                    encoder.copyBufferToBuffer(heap, cmd[i + 15 + d * 5 + 4] * 4, indirect, indirectAt[d] + 4, 4);
                  }
                  indirectUsed += bytes;
                }
              }
              const drawBuffer = indirect;
              const rp = continues ? rasterPass : encoder.beginRenderPass({
                colorAttachments: [{ view: t.view, loadOp: "clear", storeOp: "store", clearValue: { r: c[0], g: c[1], b: c[2], a: c[3] } }],
                depthStencilAttachment: { view: depth.view, depthLoadOp: loadDepth ? "load" : "clear", depthStoreOp: "store", depthClearValue: 1 },
                timestampWrites: tw(i) });
              if (loadPipe && !continues) {
                rp.setPipeline(pipelines[loadPipe]);
                rp.setBindGroup(0, heapGroupRO, [loadRoot * 256]);
                rp.draw(3);
              }
              rp.setPipeline(pipelines[pipe]);
              rp.setBindGroup(0, heapGroupRO, [root * 256]);
              let indexBound = false;
              for (let d = 0; d < drawCount; d++) {
                const first = cmd[i + 15 + d * 5], count = cmd[i + 16 + d * 5], index = cmd[i + 17 + d * 5], copies = cmd[i + 18 + d * 5];
                if (count === 0 || copies === 0) continue;
                // instance index = draw << 16 | copy (the shader splits it: record, InstanceIndex)
                if (index !== 0xffffffff) { // indexed: index words in the heap, `first` the base vertex
                  if (!indexBound) { rp.setIndexBuffer(heap, "uint32"); indexBound = true; }
                  if (indirectAt[d] >= 0) { rp.drawIndexedIndirect(drawBuffer, indirectAt[d]); continue; }
                  rp.drawIndexed(count, copies, index, first, d << 16);
                } else {
                  if (indirectAt[d] >= 0) { rp.drawIndirect(drawBuffer, indirectAt[d]); continue; }
                  rp.draw(count, copies, first, d << 16);
                }
              }
              const next = i + 15 + drawCount * 5;
              if (flags & 2) { rasterPass = rp; i = next; break; } // the next MESH continues in this pass
              rasterPass = null;
              rp.end();
              const cp = encoder.beginComputePass({ timestampWrites: tw(i) });
              cp.setPipeline(pipelines[packPipe]);
              cp.setBindGroup(0, heapGroupRW, [packRoot * 256]);
              cp.setBindGroup(1, t.packGroup);
              cp.dispatchWorkgroups(Math.ceil(w / 8), Math.ceil(h / 8));
              cp.end();
              i = next; break;
            }
            case 5: { // PRESENT
              endPass();
              if (context) {
                const [pipe, root, w, h] = cmd.subarray(i + 1, i + 5);
                const view = context.getCurrentTexture().createView();
                const cw = canvas.width, ch = canvas.height, scale = Math.min(cw / w, ch / h);
                const vw = Math.max(1, Math.round(w * scale)), vh = Math.max(1, Math.round(h * scale));
                const rp = encoder.beginRenderPass({ colorAttachments: [{ view, loadOp: "clear", storeOp: "store", clearValue: { r: 0, g: 0, b: 0, a: 1 } }],
                  timestampWrites: tw(i) });
                rp.setViewport(Math.floor((cw - vw) / 2), Math.floor((ch - vh) / 2), vw, vh, 0, 1);
                rp.setPipeline(pipelines[pipe]);
                rp.setBindGroup(0, heapGroupRO, [root * 256]);
                rp.draw(3);
                rp.end();
                if (captureNext) captureCanvas(encoder, view.texture || context.getCurrentTexture(), cw, ch);
              }
              i += 5; break;
            }
            default: console.error("MacroEngine WebGPU: bad command", cmd[i], "at", i); i = cmd.length;
          }
        }
        endPass();
        let staging = null;
        if (reads.length) {
          staging = device.createBuffer({ size: readBytes, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
          for (const [off, bytes, , , at] of reads) encoder.copyBufferToBuffer(heap, off, staging, at, bytes);
        }
        const frame = frameNo++;
        if (readBack && passes.length) {
          encoder.resolveQuerySet(querySet, 0, passes.length * 2, resolveBuffer, 0);
          encoder.copyBufferToBuffer(resolveBuffer, 0, readBack, 0, passes.length * 16);
        }
        device.queue.submit([encoder.finish()]);
        if (readBack && passes.length) {
          const list = passes.slice();
          readsInFlight++;
          readBack.mapAsync(GPUMapMode.READ, 0, list.length * 16).then(() => {
            const t = new BigUint64Array(readBack.getMappedRange(0, list.length * 16));
            const items = [];
            for (let k = 0; k < list.length; k++) {
              const ns = t[k * 2 + 1] > t[k * 2] ? Number(t[k * 2 + 1] - t[k * 2]) : 0;
              items.push(list[k], ns / 1e6);
            }
            latestTimings = { frame, items };
            readBack.unmap(); readPool.push(readBack); readsInFlight--;
          }, () => { readPool.push(readBack); readsInFlight--; });
        } else if (readBack) { readPool.push(readBack); }
        if (staging) {
          readCount++;
          staging.mapAsync(GPUMapMode.READ).then(() => {
            const data = new Uint8Array(staging.getMappedRange());
            for (const [, bytes, dst, status, at] of reads) {
              u8().set(data.subarray(at, at + bytes), dst);
              u32()[status / 4] = 1;
            }
            staging.unmap(); staging.destroy();
          }, (e) => {
            console.error("MacroEngine WebGPU: readback failed", e);
            for (const r of reads) { u32()[r[3] / 4] = 2; }
            try { staging.unmap(); } catch (e2) { /* a failed map may already be unmapped */ }
            staging.destroy();
          });
        }
      },
    };
  }

  return { init, attachCanvas, imports, capture, get device() { return device; }, get errors() { return errors; },
    // Debugging the GPU timestamps: whether they are on, and the newest frame not yet taken by the engine.
    get timestampState() { return { timestamps, frameNo, pooled: readPool.length, latest: latestTimings && latestTimings.items.length }; } };
})();
if (typeof module !== "undefined") module.exports = MacroWebGpu;
