# Brief for GLM: browser networking for a p2p engine, and WebAssembly binary size (22 Dec 2026)

This is research and review only. Do not write engine code; suggestion diffs are welcome, clearly marked.

Deliver one markdown report (under about 4,000 words) with:
- recommendations;
- costs and latency in numbers;
- browser support as of today (Chrome, Firefox, Safari, mobile);
- sources with links;
- a licence note for every codebase.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public). A C++20 engine. The web build is
  `-Dtarget=wasm32-wasi` with no Emscripten: our own JS glue in `apps/web/macro_web.js` and `macro_webgpu.js`, host
  in `apps/web/web_main.cpp`.
- **Native networking** (`modules/net/`):
  - **PeerTransport:** UDP, X25519 handshake, XChaCha20-Poly1305, reliable / unreliable channels, congestion
    control.
  - **MeshNode:** peers link directly (hole punching) or relay through a neighbour or the server.
  - **Rendezvous server and relay:** `apps/tools/macro_relay.cpp`, `Rendezvous.hpp`.
  - **Rooms and invite codes.**
  - **ChatRoom:** voice (Opus) + text, `macro/net/ChatRoom.hpp`.
- **Browser transports:** declared in `INetTransport.hpp` (`WebSocketTransport`, `WebRtcTransport`) but not
  implemented. We are implementing WebSocket first:
  - the browser connects with wss to the relay;
  - everything relays through the server.

## Questions

1. **Transports for real-time games and voice in browsers:** WebSocket (TCP: head-of-line blocking), WebTransport
   (QUIC datagrams + streams), WebRTC data channels (SCTP over DTLS, unreliable / unordered mode) and WebRTC media
   (Opus with the browser's echo cancellation).
   - Compare latency under loss, jitter, CPU cost and handshake time.
   - Cover NAT traversal (STUN / TURN needs) and Safari / iOS support.
   - Cover server requirements: certificates, HTTP/3, the libraries needed in a C++ server (permissive only).
2. **Mixing native and browser peers in one room.** Native peers speak our UDP protocol; browsers cannot. Options:
   - the relay bridges them;
   - native peers also speak WebRTC data channels (libdatachannel is MPL-2.0: check whether that is usable);
   - a WebTransport server in the relay.

   Recommend an architecture and order of work. Note that browsers need a secure context for the microphone.
3. **Certificates for LAN / home use:**
   - self-signed vs mkcert vs WebTransport `serverCertificateHashes` (14-day certs);
   - how a game host on a home network can serve https / wss without a domain;
   - Let's Encrypt via DNS for the hosted relay.
4. **WASM binary size.** Our largest test build is about 9.7 MB of .wasm (zig, `-Doptimize=fast`). Evaluate:
   - `-Doptimize=ReleaseSmall`;
   - Binaryen `wasm-opt -Oz`, `--strip-debug`;
   - removing dead code with `--gc-sections`;
   - splitting into lazy-loaded modules;
   - Brotli on the wire;
   - the tool https://github.com/sudo-kw/wasmshake: what it does, its licence, its maturity, and its reported gains vs
     wasm-opt.

   Also estimate the size cost of the parts we vendor (Opus, image decoders, meshoptimizer etc.) and how to measure
   per-module size (twiggy is MIT/Apache).

## Licence rule

Only permissive code (MIT, BSD, zlib, Apache-2.0, public domain) may be adapted. MPL-2.0 is file-level copyleft:
say what that would mean for us. GPL / LGPL / non-commercial sources are for reading only, and must be marked as
such.
