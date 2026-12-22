# Browser networking and wasm size — research review for Macro

**Date:** 22 December 2026 · **Scope:** research and review only — no engine code; snippets are clearly marked as suggestions. Repository reviewed: [kenjiShizuka8965/Macro](https://github.com/kenjiShizuka8965/Macro) (public; **zlib licence**; README says vendored code is permissive). Browser-support data pulled from MDN browser-compat-data on **22 Dec 2026**; latency/size figures are cited or explicitly labelled as estimates/derivations.

---

## 1. Recommendations

1. **Ship the WebSocket transport first, exactly as planned.** It is the only transport identical on every browser (including older iOS Safari), needs nothing new server-side beyond a TLS-terminating WebSocket endpoint, and fits your relay-centric design (browser → wss → relay → native UDP room).
2. **Plan WebTransport as the second transport, not a WebSocket fallback.** Since Safari/iOS 26.4 (24 Mar 2026) it is Baseline in all four engines, so one HTTP/3 endpoint serves all evergreen browsers. Use QUIC datagrams for game state; keep wss for older WebKit.
3. **Voice for browsers should be WebRTC media, not wasm Opus.** The browser's Opus codec, jitter buffering and microphone echo cancellation come free, the relay forwards Opus payloads without transcoding, and it removes ~200–300 KB of vendored Opus from the wasm build.
4. **Bridge native and browser peers at the relay.** It is the only architecture that works today without touching the native protocol, and it keeps rooms/invite codes in one place. Native peers speak WebRTC only later, if relay bandwidth ever justifies it.
5. **libdatachannel is usable, but only unmodified** under your permissive-only adaptation rule (MPL-2.0 is file-level copyleft — see §3.2). Plan voice/media termination at the relay with it, or hand-roll DTLS-SRTP with OpenSSL + libsrtp (both permissive).
6. **Certificates:** Let's Encrypt via DNS-01 for the hosted relay; mkcert (BSD-3) for your own dev devices; `serverCertificateHashes` unlocks only *WebTransport* on LAN, never wss/https. A page served over plain http on a LAN IP cannot get the microphone at all (secure-context requirement), so https is a hard requirement for browser voice.
7. **WASM size:** do not switch the whole engine to `ReleaseSmall` yet. The order with the best size-per-risk is: measure (twiggy) → `wasm-opt -Oz --strip-debug --strip-producers` → Brotli on the wire → then try `ReleaseSmall` as an experiment. Expect roughly **9.7 MB → ~6–7 MB optimized → ~1.5–2 MB on the wire** (estimates; see §5).
8. **`--gc-sections` is already on by default** in the wasm linker, so expect nothing from it unless someone disabled it (§5.1).
9. **wasmshake (MIT) is interesting but immature** — 87 stars, 24 commits, no releases, self-reported numbers; it targets prebuilt npm blobs, not engine code you build yourself. Watch it; keep it out of the pipeline (§5.6).

---

## 2. Q1 — Transports for real-time games and voice in browsers

### 2.1 Browser support today (retrieved 22 Dec 2026)

| Transport | Chrome / Android | Firefox / Android | Safari / iOS | Notes |
|---|---|---|---|---|
| WebSocket (wss) | all, for ~a decade | all | all | RFC 6455; `wss` from https pages is required (mixed content) |
| WebRTC data channels | 24+ (2013) | 22+ (2013) | 11+ (2017) | mobile mirrors desktop; unreliable/unordered supported |
| WebRTC media (Opus/AEC) | yes | yes | yes (11+) | same WebRTC stack; iOS mirrors Safari |
| WebTransport | **97+** (Jan 2022) | **114+** (Jun 2023) | **26.4+** (24 Mar 2026) | Baseline since Safari 26.4; secure contexts only; HTTP/3 |

Sources: MDN browser-compat-data for `WebTransport` and `RTCDataChannel` (versions above are the `version_added` values retrieved today); Apple's Safari 26.4 release notes list WebTransport. WebTransport now covers all evergreen browsers, but un-updated iOS Safari (26.4 shipped 9 months ago) still needs the wss fallback — feature-detect `window.WebTransport`.

The WebTransport spec requires HTTPS URLs and declares the interface `[SecureContext]`; a session runs over HTTP/3 (QUIC, unreliable datagrams supported) or HTTP/2 (reliable-only fallback in the spec — browser implementations use HTTP/3).

### 2.2 Latency under loss, jitter, handshake, CPU

| Property | WebSocket (TCP+TLS) | WebTransport (QUIC datagrams/streams) | WebRTC data channels (SCTP/DTLS) | WebRTC media |
|---|---|---|---|---|
| Loss behaviour | head-of-line blocking: every lost segment stalls all later bytes ≥ 1 RTT, worse if the retransmit timer fires | datagrams: per-packet, dropped on loss, no stall; streams: HOL only inside one stream | unreliable+unordered (`maxRetransmits:0`): lost message dropped, no stall; ordered+reliable behaves like TCP | RTP with concealment; designed for loss |
| Handshake | ≈2 RTT cold (TCP 1 RTT + TLS 1.3 1 RTT, upgrade request piggybacked) — derivation from RFC 6455/8446 | **1 RTT** cold; **0-RTT** on resumption (RFC 9000/9001) | ICE gathering + STUN (1 RTT) + connectivity checks + **DTLS 2 RTT**; ≈1–2 s typical in practice | same setup, plus SRTP |
| Ordering | strictly ordered bytes | per stream / none for datagrams | configurable per channel | per media stream |
| CPU cost | lowest (kernel TCP) | moderate (userspace QUIC in browser) | moderate–high (DTLS + SCTP) | **highest on mobile** (AEC + Opus encode/decode) |

**Under loss, in numbers.** HPBN's worked example: a 120 KB message over SCTP becomes ~107 packets (≈1,150 B payload after ~130 B of IP/UDP/DTLS/SCTP overhead); at 1% loss at least one packet likely drops — so keep unreliable messages within one packet. A WS/TCP stream at 20 messages/s and 1% loss stalls ≥1 RTT roughly every ~5 s (20 × 0.01). QUIC datagrams and unreliable data channels just drop the packet, which a 30–60 Hz game protocol absorbs with interpolation.

**Handshake in numbers.** QUIC combines transport and crypto handshakes (1 RTT; 0-RTT resumption per RFC 9001) — roughly one round trip faster than wss cold, and much faster on reconnect. WebRTC is the slowest: ICE gathering/STUN + checks, then a DTLS handshake that "adds extra latency to setup" at 2 round trips (HPBN); ~1–2 s is a reasonable planning number with STUN only.

**Jitter and CPU.** WebRTC media hides arrival jitter in an adaptive de-jitter buffer (tens of ms under real network jitter); with datagrams or WS you handle jitter yourself — interpolation for 30–60 Hz state, buffering for voice. No vendor publishes per-byte CPU numbers, so treat this ranking as engineering expectation: WS cheapest (kernel TCP), QUIC somewhat heavier per byte (userspace crypto + ACK processing), data channels similar, WebRTC media clearly the heaviest on phones (AEC + Opus encode; 20 ms default frames, 6–510 kbit/s range, ~32 kbit/s typical mono voice). `echoCancellation` is a capture (getUserMedia) constraint, so the browser's AEC is available regardless of which transport carries the audio.

### 2.3 NAT traversal

WebSocket and WebTransport are client-connects-to-server: only the relay needs a public IP, and no STUN/TURN exists in the data path. WebRTC P2P needs STUN (RFC 8489) for candidate discovery and TURN (RFC 8656) as relay fallback — HPBN cites ~8% of users unable to connect directly, and every TURN-relayed stream doubles its traffic on the TURN box. Your rendezvous relay is already TURN-by-another-name for native peers, so the browser path reuses it unchanged.

### 2.4 Server requirements, permissive C++ libraries

- **wss relay:** any TLS-terminating server on TCP 443. In C++: µWebSockets (Apache-2.0, but the README adds unusual "forks must rename" wording — review before commercial use) or hand-rolled RFC 6455, consistent with your own-glue philosophy.
- **WebTransport relay:** HTTP/3 over QUIC — UDP 443, ALPN `h3`, QUIC datagrams (RFC 9221), and the WebTransport CONNECT/SETTINGS machinery. Permissive C/C++ candidates (licences verified):
  - **lsquic** — **MIT**; QUIC v1/v2 + HTTP/3 + datagrams (RFC 9221) + WebTransport (draft stage); production-proven in LiteSpeed. The most complete C option.
  - **msquic** — **MIT**; raw QUIC only (C API + C++ wrappers); HTTP/3/WebTransport are DIY.
  - **quiche** (Cloudflare) — **BSD-2-Clause**; Rust core, thin C API, `libquiche.a` links into C/C++; WebTransport via its h3 module.
  - **ngtcp2/nghttp3** — **MIT**; building blocks, HTTP/3/WebTransport on top is DIY. **picoquic** — **MIT**. **mvfst** (Meta) — **MIT**.
- **TURN (if P2P later):** coturn — BSD-3-Clause.
- A CDN/ingress terminating HTTP/3 must pass WebTransport through; support varies by provider — verify before relying on one.

### 2.5 Verdict for Macro

wss now (chat, lobby, room state, invite codes) → WebTransport datagrams second (tick-rate game state, wss fallback for pre-26.4 Safari) → WebRTC data channels only for browser↔browser P2P (mesh connection counts grow quadratically; HPBN notes meshes saturate uplinks) → WebRTC media for voice. Server-side: one WebSocket endpoint now; one HTTP/3+WebTransport endpoint later (lsquic fits best); SRTP termination at the relay (§3.1).

---

## 3. Q2 — Mixing native and browser peers in one room

### 3.1 Architecture: bridge at the relay (recommended)

Browsers cannot speak your UDP protocol (no raw UDP or sockets), so *something* must translate. The three options:

- **Relay bridges** (recommended now): the relay terminates wss per browser peer and speaks native UDP into the room. Rooms, invite codes and the handshake stay as they are; the browser protocol just needs a framing that maps onto your reliable/unreliable channels. Cost: all browser traffic double-hops through the relay, and game state rides TCP until WebTransport lands.
- **Native peers speak WebRTC data channels** (libdatachannel): true P2P browser↔native, but every native peer becomes a WebRTC endpoint (ICE/DTLS/SCTP in the engine, TURN for the ~8% hard-NAT cases, a signalling channel). Do this later, only if relay bandwidth hurts.
- **WebTransport server in the relay:** the same bridge with QUIC datagrams replacing TCP on the browser leg — the natural phase-2 upgrade of option 1, not a separate architecture.

**Suggested order of work** (matches your "WebSocket first" plan):

1. `WebSocketTransport`: wss → relay; bridge into `PeerTransport` channels at the relay; rooms/invite codes unchanged.
2. Secure serving (§4) — required before the microphone works.
3. Voice: browser = WebRTC media (Opus + AEC) → relay terminates DTLS-SRTP and repacketizes Opus into the existing `ChatRoom` UDP path. Same codec both sides — **no transcoding**, just depacketization; watch frame duration (20 ms default) and jitter.
4. WebTransport datagram leg (lsquic or quiche at the relay) with wss fallback.
5. Optional: native peers speak data channels (libdatachannel) for P2P offload.

**Bandwidth/cost math** (computed): at 32 kbit/s mono a listener consumes ≈ **14.4 MB/h**; 1 speaker + 8 listeners puts ≈ **115 MB/h** of egress on the relay (≈461 MB/h at 32 listeners); each client downloads 4 kB/s steady. A TURN-relayed peer (the ~8%) doubles its stream on the TURN box.

### 3.2 libdatachannel under your licence rule

libdatachannel (data channels, media transport, WebSockets; ~2.8k stars) is **MPL-2.0** since v0.18, with sub-modules libjuice (ICE, **MPL-2.0**), usrsctp (**BSD-3**), libsrtp (**BSD**). MPL-2.0 is *file-level* copyleft: **using it unmodified** imposes nothing on your zlib-licensed engine. **Modifying an MPL-2.0 file** obliges you to publish that file (with modifications) under MPL-2.0; the rest of the engine is unaffected. Since your house rule says only permissive code may be *adapted*, compliant uses are: vendor it unmodified (submodule updates), or wrap it behind your `INetTransport` interface from outside — but don't patch its sources. No permissive C++ WebRTC stack replaces it (libwebrtc is BSD-3-Clause but a giant custom build; GStreamer's webrtcbin is LGPL → reading-only under your rule; Pion is MIT but Go). The fully-permissive DIY fallback: DTLS-SRTP termination with OpenSSL (Apache-2.0) + libsrtp — more work, clean licences.

### 3.3 Secure context for the microphone

`getUserMedia` is **only available in secure contexts** (MDN): the page must be served over https (or `localhost`); a LAN IP over plain http is *not* secure, so browser voice is impossible there even if wss worked. The §4 certificate problem therefore applies to serving the client itself, not just the wss leg.

---

## 4. Q3 — Certificates for LAN / home use

| Option | What it unlocks | Effort / trust model | Catch |
|---|---|---|---|
| Self-signed cert | nothing usable in browsers without click-through warnings; WebTransport only via `serverCertificateHashes` | zero infra | wss/https still show fatal warnings; every visitor needs a bypass |
| mkcert (BSD-3) | trusted https/wss on devices with its root CA installed | easy on desktop; **manual rootCA install on iOS/Android** (+ "enable full trust"); dev-only per its README, CA key must never be shared | one install per device; does not scale to friends |
| WebTransport `serverCertificateHashes` | WebTransport over QUIC with a self-signed cert, pinned by SHA-256 | trivial; generate a short cert per session | **spec: certificate "validity period MUST NOT exceed two weeks"**, X.509v3, HTTPS only, secure context, no connection pooling. Covers **only WebTransport** — never wss/https |
| Let's Encrypt DNS-01 | fully trusted https/wss/WebTransport for the hosted relay | automation + DNS provider API; free; 90-day default (renew ~60 days), or the **shortlived ≈6-day profile**; wildcards require DNS-01 | DNS API credentials are a risk — LE recommends scoped credentials or issuing off-server |

**A game host on a home network without a domain:** a *browser-trusted* wss/https endpoint needs a trusted cert for a *name*, or a pinned WebTransport connection. Concretely:

- *Same-machine play:* `localhost` is a secure context — nothing to deploy.
- *LAN play from other devices:* mkcert + per-device root install (workable for your own household), or WebTransport with `serverCertificateHashes` (no warnings, but rotate the ≤14-day cert in your JS glue — and it only helps the WebTransport leg; you still need trusted https to serve the page).
- *Friends on the internet:* you need a name plus reachability, which is exactly the hosted relay. Home hosting additionally requires port forwarding or a tunnel, because DNS-01 solves *issuance*, not reachability. This is a second argument for relay-first: the game host stays behind NAT with outbound-only connections, and browsers talk wss to the relay.

**For the hosted relay, Let's Encrypt via DNS-01** is the right fit: wildcards work, no dependency on port 80 reachability, and it automates with certbot (**Apache-2.0**) or lego (**MIT**); acme.sh is GPL-3.0 — reading-only under your rule. LE notes shorter lifetimes are coming industry-wide (the 45-day profile exists "in preparation" for CA/Browser limits), so automation is not optional.

---

## 5. Q4 — WASM binary size (9.7 MB today)

Baseline: your largest test build is ~9.7 MB of `.wasm` from zig (`-Doptimize=fast`, i.e. ReleaseFast), `wasm32-wasi`, no Emscripten. All deltas below are estimates except where measured/cited; measure on your own binary before committing.

### 5.1 Where the bytes go, and what each knob does

| Technique | Expected effect (est.) | Notes |
|---|---|---|
| `-Doptimize=ReleaseSmall` | ~20–40% smaller; **slower code, no safety checks** | LLVM `-Oz`; risky for the hot loop; decide per measurement, not globally |
| `wasm-opt -Oz` + `--strip-debug --strip-producers` | further ~10–25%; name/producer sections are often large | Binaryen (**Apache-2.0**); pass your build's feature flags so SIMD/atomics survive |
| `--gc-sections` | **≈0 — already the wasm default**: lld docs state "the linker defaults to `--gc-sections`", stripping unused functions/data | helps only if disabled or `--export-all` was forced |
| Brotli on the wire | **3.7× (brotli-11), 2.7–3.1× (gzip-9) — measured** on two real production wasm binaries in this sandbox | see §5.3 |
| Lazy-loaded modules | download-only savings; high complexity without Emscripten | see §5.4 |
| Drop vendored Opus (if voice is WebRTC) | ~200–300 KB off the binary | see §5.5 |

### 5.2 Measuring per-module size (twiggy)

twiggy (MIT OR Apache-2.0; **archived 14 Mar 2026**, read-only — still usable as a static analyser) profiles the call graph: `twiggy top` (largest items), `twiggy paths` (why a function is retained), `twiggy dominators` (what one removal would free), `twiggy diff` (before/after builds). For *vendored-module* attribution, build with and without a module and `twiggy diff` the two binaries — most precise when each vendor lib is its own static library section. Install with `cargo install twiggy`.

### 5.3 Suggested pipeline (SUGGESTION — clearly marked, not applied; research-only brief)

```bash
# after the existing zig build step
wasm-opt -Oz --strip-debug --strip-producers macro.wasm -o macro.opt.wasm
brotli -f -q 11 macro.opt.wasm -o macro.opt.wasm.br   # serve with Content-Encoding: br
twiggy top macro.opt.wasm | head -40
twiggy diff macro.old.wasm macro.opt.wasm              # keep a size budget in CI
```

Also try `-Doptimize=ReleaseSmall` once and compare `twiggy diff` plus a frame-time check. Serve Brotli precompressed or via `Content-Encoding: br`; decompression cost is negligible next to 3.7× less download: at 10 Mbps, 9.7 MB ≈ 7.8 s vs ≈ 2.1 s for ~2.6 MB (arithmetic).

### 5.4 Lazy-loaded modules — honest assessment

Without Emscripten, wasm dynamic linking (side modules) is DIY: on a `wasi` browser target you must manually wire imports, shared memory, heap layout and lazy fetch + `instantiateStreaming`. The win is download-only (each module still parses). Worth it only if the binary has a genuinely separable half (editor tooling, optional backend) and only after Brotli makes splitting unnecessary. Recommendation: **not now**.

### 5.5 Size cost of the vendored parts

- **Opus:** ~200–300 KB extra wasm (webaudio-node excluded Opus for exactly this reason); a comparable 5-codec decoder bundle measures 267 KB; Opus is BSD-3 (Xiph). If browser voice rides WebRTC media, the browser already ships Opus — **drop the vendored copy from the wasm build** (keep it for native).
- **Image decoders (stb_image etc.):** no public number; expect tens to a few hundred KB depending on enabled formats — restrict `STBI_ONLY_*` to what you ship and use the variant-diff method (§5.2). stb is public domain/MIT dual.
- **meshoptimizer (MIT):** codec code is small; no public number — measure. Its runtime cost is negligible next to Opus.
- `twiggy top`/`diff` should confirm all of this before you cut anything.

### 5.6 wasmshake — what it does, licence, maturity, gains

**What it does:** a zero-dependency WebAssembly tree-shaker written in Odin, with post-AST TypeScript bundler plugins (Vite/Rollup/Rolldown/esbuild). It prunes *prebuilt* binaries without recompilation: call-graph and `call_indirect` pruning, 3-way code↔data↔table relocation GC, Wizer-style pre-initialisation, cold-block pruning, multi-chunk lazy splitting, and strict `.d.ts` generation so removed exports fail at TypeScript compile time.

**Licence:** MIT — permissive, so it *may* be adapted under your rule.

**Maturity:** early-stage — **87 stars, 1 fork, 24 commits, no releases or packages**; gains are self-reported ("measured live in V8 … 100% unseen-input parity"). Adopting it also implies adding a bundler plugin to your plain-JS glue.

**Reported gains vs wasm-opt:** the README's table reports −98% (Biome wasm: 63.47→1.29 MiB), −96.8% (@ffmpeg/core: 30.64 MiB→996 KiB), −98.9% (onnxruntime-web), −93.6% (duckdb-wasm), −74.4% (tiktoken), −49.3% (pglite). **No published head-to-head against wasm-opt** — the framing is "zero Binaryen", not "beats Binaryen". Those targets embed huge amounts of unreachable vendor code; your engine is built from your own sources, where LLVM `-Oz` + the linker's default `--gc-sections` + `wasm-opt -Oz` already remove everything statically unreachable, so the realistic ceiling is far below −90%, likely near the pglite end for a tight engine binary. `call_indirect` pruning is also risky for a C++ engine with virtual dispatch.

**Verdict:** a promising, cleanly licensed tool for shrinking *third-party prebuilt wasm artifacts*; not a fit for your pipeline today, since your binary is built from your own sources where LLVM + linker GC + `wasm-opt` already remove everything statically unreachable. Revisit if you ever ship someone else's prebuilt wasm, and watch its commit/release cadence.

### 5.7 Expected end state (estimates)

Strip + `wasm-opt -Oz` should land ~9.7 MB → ~7–8 MB; Brotli-11 (~3.7×, measured on comparable binaries) puts the wire payload at **2–2.5 MB**. With ReleaseSmall (if frame times allow) the binary plausibly reaches ~6 MB and the wire ~1.5–1.8 MB; dropping vendored Opus trims ~0.2–0.3 MB more. Estimates — sanity-check with `twiggy diff`.

---

## 6. Licence notes for every codebase mentioned

House rule: permissive (MIT, BSD, zlib, Apache-2.0, public domain) may be adapted; MPL-2.0 usable with the file-level caveats in §3.2; GPL/LGPL/non-commercial are **reading-only** and marked ✗.

| Codebase | Licence | Usable | Note |
|---|---|---|---|
| Macro (the repo under review) | zlib | ✓ | permissive; public repo |
| zig | MIT (Expat) | ✓ | toolchain |
| Binaryen (`wasm-opt`) | Apache-2.0 | ✓ | size optimizer |
| wabt (`wasm-objdump` etc.) | Apache-2.0 | ✓ | inspection |
| twiggy | MIT OR Apache-2.0 | ✓ | archived 14 Mar 2026, read-only |
| wasmshake | MIT | ✓ | early-stage (§5.6) |
| mkcert | BSD-3-Clause | ✓ | dev-only per its README |
| certbot | Apache-2.0 | ✓ | ACME client |
| lego | MIT | ✓ | ACME client |
| acme.sh | GPL-3.0 | ✗ | reading only |
| coturn | BSD-3-Clause | ✓ | TURN/STUN server |
| lsquic | MIT | ✓ | bundles BoringSSL (mixed ISC/OpenSSL-style/Apache components) — review third-party notices when vendoring |
| msquic | MIT | ✓ | raw QUIC only |
| ngtcp2 / nghttp3 | MIT | ✓ | QUIC/HTTP-3 building blocks |
| picoquic | MIT | ✓ | QUIC implementation |
| mvfst | MIT | ✓ | QUIC (C++) |
| quiche | BSD-2-Clause | ✓ | Rust core + thin C API; BoringSSL dependency |
| libdatachannel | MPL-2.0 | ⚠ | use unmodified (§3.2) |
| libjuice | MPL-2.0 | ⚠ | same file-level rule |
| usrsctp | BSD-3-Clause | ✓ | SCTP |
| libsrtp | BSD (Cisco) | ✓ | SRTP |
| OpenSSL 3.x | Apache-2.0 | ✓ | TLS/DTLS |
| Mbed TLS | Apache-2.0 | ✓ | alternative TLS |
| µWebSockets | Apache-2.0 | ✓(⚠) | README adds unusual wording — review before commercial use |
| Pion (Go) | MIT | ✓ | only if a Go relay component is acceptable |
| libwebrtc | BSD-3-Clause | ✓(✗) | permissive but huge/custom build — not recommended |
| GStreamer webrtcbin | LGPL | ✗ | reading only |
| libwebsockets | LGPL-2.1 (+ static exception) | ✗ | reading only under your rule |
| Opus | BSD-3-Clause (Xiph et al.) | ✓ | drop from wasm if WebRTC voice |
| meshoptimizer | MIT | ✓ | |
| stb | public domain / MIT dual | ✓ | |
| zlib | zlib | ✓ | |
| Brotli | MIT | ✓ | |

---

## 7. Sources

1. MDN browser-compat-data, `WebTransport` (Chrome 97, Firefox 114, Safari 26.4) and `RTCDataChannel` support, retrieved 22 Dec 2026 — https://developer.mozilla.org/en-US/docs/Web/API/WebTransport · https://developer.mozilla.org/en-US/docs/Web/API/RTCDataChannel
2. Apple, Safari 26.4 Release Notes (24 Mar 2026; WebTransport) — https://developer.apple.com/documentation/safari-release-notes/safari-26_4-release-notes
3. W3C WebTransport draft (cert-hash ≤ two weeks; `[SecureContext]`; HTTPS; HTTP/3) — https://w3c.github.io/webtransport/
4. High Performance Browser Networking, ch. 18 "WebRTC" (DTLS 2 RTT; TURN ~8%; SCTP ~130 B overhead, ≈1,150 B payloads; Opus 6–510 kbit/s) — https://hpbn.co/webrtc/
5. MDN, `MediaDevices.getUserMedia` (secure context only) — https://developer.mozilla.org/en-US/docs/Web/API/MediaDevices/getUserMedia
6. RFCs: 6455 WebSocket — https://www.rfc-editor.org/rfc/rfc6455 · 8446 TLS 1.3 — https://www.rfc-editor.org/rfc/rfc8446 · 9000/9001 QUIC/QUIC-TLS (1-RTT, 0-RTT) — https://www.rfc-editor.org/rfc/rfc9000 , https://www.rfc-editor.org/rfc/rfc9001 · 9221 datagrams — https://www.rfc-editor.org/rfc/rfc9221 · 8489/8656 STUN/TURN — https://www.rfc-editor.org/rfc/rfc8489 , https://www.rfc-editor.org/rfc/rfc8656
7. lsquic (MIT; HTTP/3, RFC 9221, WebTransport draft) — https://github.com/litespeedtech/lsquic · MsQuic (MIT; raw QUIC) — https://github.com/microsoft/msquic · quiche (BSD-2; thin C API; WebTransport via h3) — https://github.com/cloudflare/quiche · ngtcp2 (MIT) — https://github.com/ngtcp2/ngtcp2 · picoquic (MIT) — https://github.com/private-octopus/picoquic · mvfst (MIT) — https://github.com/facebook/mvfst
8. libdatachannel (MPL-2.0) — https://github.com/paullouisageneau/libdatachannel · coturn (BSD-3) — https://github.com/coturn/coturn · µWebSockets (Apache-2.0, README caveat) — https://github.com/uNetworking/uWebSockets
9. mkcert (BSD-3) — https://github.com/FiloSottile/mkcert · Let's Encrypt challenge types (DNS-01, wildcards, credential scoping) — https://letsencrypt.org/docs/challenge-types/ · certificate profiles (shortlived ≈6 days; 45-day profile; 90-day default) — https://letsencrypt.org/docs/profiles/ · https://letsencrypt.org/docs/faq/ · lego (MIT) — https://github.com/go-acme/lego · certbot (Apache-2.0) — https://github.com/certbot/certbot · acme.sh (GPL-3.0) — https://github.com/acmesh-official/acme.sh
10. LLVM lld WebAssembly linker docs (`--gc-sections` default) — https://lld.llvm.org/WebAssembly.html · zig optimize modes — https://ziglang.org/learn/overview/ · twiggy (MIT/Apache-2.0; archived 14 Mar 2026) — https://github.com/rustwasm/twiggy · wasmshake (MIT) — https://github.com/sudo-kw/wasmshake
11. webaudio-node wasm audio decoders (267 KB/5 codecs; Opus +200–300 KB rationale) — https://github.com/monteslu/webaudio-node/blob/main/docs/WASM_AUDIO_DECODERS.md
12. Licences verified from each repo: meshoptimizer (MIT) — https://github.com/zeux/meshoptimizer · Opus (BSD-3) — https://github.com/xiph/opus · stb (PD/MIT) — https://github.com/nothings/stb · Brotli (MIT) — https://github.com/google/brotli · Binaryen (Apache-2.0) — https://github.com/WebAssembly/binaryen · wabt (Apache-2.0) — https://github.com/WebAssembly/wabt · zig (MIT) — https://github.com/ziglang/zig · libjuice (MPL-2.0) — https://github.com/paullouisageneau/libjuice · Macro (zlib) — https://github.com/kenjiShizuka8965/Macro

*Compression ratios labelled "measured" were produced in this sandbox on two real production `.wasm` binaries (4.35 MB, 0.25 MB) with gzip -9 / brotli -q 11 — indicative, not a substitute for measuring the Macro binary. Other unmarked figures in §2/§5 are estimates or derivations, labelled as such.*
