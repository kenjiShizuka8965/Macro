# Online, Steam and modding: the plan

This is how networking, voice, platform services (Steam) and mods fit together. It was written after reading the
Steamworks SDK 1.65 headers. The SDK itself is not in this repository: its licence (the Steamworks SDK Access
Agreement) doesn't allow redistributing it, and this repository is public. Each machine points the build at its
own copy with `-Dsteamworks_sdk=PATH`.

## 1. What Steamworks offers, and what we build ourselves

| Area | Steamworks (header) | Ours | How they fit |
|---|---|---|---|
| P2P **data** | `ISteamNetworkingSockets` / `ISteamNetworkingMessages`: connections to a SteamID through Valve's relay network (SDR). NAT traversal, encryption, no port forwarding, IPs hidden | ENet UDP transport (exists); LAN discovery; direct WAN by invite code / QR (IPv6, or IPv4 with port forwarding) | A **transport backend** under our session: `ITransport` gets a Steam implementation. Replication, rollback and voice don't change |
| Matchmaking / lobbies / server browser | `ISteamMatchmaking` (lobbies, lobby data, invites), `ISteamGameServer` + server lists | LAN discovery + invite codes; later our own lobby service | `IMatchmaking` interface: LAN, invite code, Steam backends |
| **Voice** | `ISteamUser::StartVoiceRecording / GetVoice / DecompressVoice`: mic capture + compression (Opus inside); **you** send the bytes over your own channel | Mic capture exists (`IAudioInput`); add an Opus encoder / decoder (libopus, BSD) | Voice is always **our** pipeline: capture → encode → a net channel → decode → a **voice emitter in the world**, so HRTF, distance, occlusion, ray-traced acoustics and proximity apply exactly as to any sound. Steam's capture / codec is an optional source on Steam builds |
| Identity, friends, names, avatars | `ISteamUser` (SteamID), `ISteamFriends` (persona names, avatars as RGBA, rich presence, invites, overlay) | Local profile (name, avatar picture) | `IPlatformServices::LocalUser()`, `UserName(id)`, `UserAvatar(id)` → a `Texture` |
| Achievements, stats, leaderboards | `ISteamUserStats` | Local achievements file | same interface, local backend |
| Cloud saves | `ISteamRemoteStorage` (+ Auto-Cloud with no code) | `save://` | the `save://` mount gets a sync backend |
| **Workshop (mods)** | `ISteamUGC`: create / update an item, upload a folder, subscribe, download, query | Local mods folder; later our own mod index | the **mod manager** talks to a `IModSource` (local, our index, Steam Workshop) |
| Inventory / items | `ISteamInventory` | none (only with a game that needs it) | optional interface |
| Controllers | `ISteamInput` (action sets, glyphs, gyro via `GetMotionData`, rumble, LEDs, haptics), `isteamdualsense.h` (adaptive trigger effects) | Our gamepad backends (SDL3 planned) | A **gamepad backend** that reads Steam Input when the game runs under Steam |
| Timeline, screenshots, Remote Play | `ISteamTimeline`, `ISteamScreenshots`, `ISteamRemotePlay` | F12 screenshots | hooks: our screenshots also go to Steam's library |

**How the module is shaped.** A `steam` module provides the interfaces above when the SDK is present and Steam is
running. Without the SDK, or with Steam not running, the local backends answer instead.
- **Linking:** it uses the flat C API (`steam_api_flat.h`), which avoids C++ ABI issues between compilers, and links
  `steam_api` (dll / so / dylib from `redistributable_bin`, shipped next to the game: that redistribution is allowed).
- **Callbacks:** `SteamAPI_RunCallbacks` runs once a frame in the module's BeginFrame, and the results become engine
  events: `LobbyInviteEvent`, `ModDownloadedEvent` and so on.
- **Testing:** app ID 480 (Spacewar), Valve's public test app, until the game has its own.

## 2. Networking layers (bottom to top)

1. **Transports:**
   - loopback (tests);
   - ENet UDP (direct IPv4 / IPv6);
   - Steam Networking Sockets (relay);
   - later, WebRTC data channels for the browser.
2. **Finding peers:**
   - **LAN:** a UDP broadcast / IPv6 multicast beacon on a fixed port: "MacroEngine game X v Y, session name, players, port". Clients list what answers within a second.
   - **WAN:** an invite code carries the public address(es), port, game and version, plus a session key. It's shown as text and as a QR code (we already draw text; a QR encoder is ~300 lines). IPv6 usually connects directly. IPv4 needs a forwarded port, or UPnP / NAT-PMP / PCP to open one automatically (worth adding: most home routers allow it). A STUN-style "what's my address" call needs a server, so it waits for our own service.
   - **Steam:** lobbies and friends' invites.
3. **Session:** client-server (exists; the snapshots and player events now run end to end) and **P2P rollback**
   (`RollbackSession` exists in the net module but isn't driven by `NetModule` yet: the next networking task).
4. **Channels:** reliable / unreliable already exist. Voice gets its own unreliable channel (20 ms Opus frames,
   jitter buffer on the receiver).

**CI:**
- **Same machine:** the net job (a server + 2 clients) runs today.
- **Next, across machines:** each runner's net job announces itself on the LAN beacon with its commit, and pairs
  with another runner testing the same commit within a time window.

## 3. Voice in the world

**Pipeline:**
`IAudioInput` → noise gate / echo-friendly gain → Opus 48 kHz mono 20 ms (~24 kbit/s) → net voice channel →
receiver jitter buffer (40–80 ms) → Opus decode (packet-loss concealment) → `AudioRingBuffer` →
`IAudioDevice::PlayStream` on a voice that belongs to the **speaker's entity**.

That voice carries the entity's `SpatialEmitter`, so:
- **proximity** is the emitter's range;
- **HRTF** is binaural;
- **walls and rooms** come from ray-traced acoustics (occlusion, reverb zones);
- **radio / phone** effects are a filter on that emitter;
- **"global" party chat** is a non-spatial voice on the Voice bus.

**Settings:**
- push-to-talk / voice activity;
- input device (exists);
- voice volume (a `Voice` bus);
- mute per player.

## 4. Mods: how people make them elsewhere, and what we offer

**How other games do it:**
- **Stormworks, Space Engineers, Cities: Skylines (assets):** the game itself is the editor. You build in game,
  press "publish", and the game uploads the folder to the Workshop through `ISteamUGC`. That's what you did.
- **Garry's Mod (code):** an addon is a folder (`lua/`, `models/`, `materials/` and an `addon.json`) in the
  game's `addons/` directory. Authors write **Lua** in any text editor (VS Code with a GLua extension is common).
  The game loads the folder directly while developing, with live reload. To publish, `gmad.exe` packs the folder
  into a `.gma` file, and `gmpublish.exe` uploads it to the Workshop. Both tools ship with the game.
- **Factorio:** a zip of Lua and assets with an `info.json`. The API is fully documented online. The game has a
  built-in mod portal browser, and publishing is a website upload.
- **Skyrim / Fallout:** the official Creation Kit (a separate editor download), and a community mod manager (Vortex, MO2) that handles load order.
- **Minecraft Java:** Java mods built with a community toolchain (Fabric / Forge) and an IDE such as IntelliJ.
- **Roblox:** a full IDE (Studio) with Lua scripting and publishing built in.

**The pattern** is the same each time: **a mod is a folder with a manifest**, the game loads that folder in a
development mode, a packer turns it into one file, and an uploader publishes it. Logic is a scripting language the
game sandboxes.

**Ours:**
- **A mod is a folder:** `mod.json` (id, name, version, engine and game versions, dependencies, load order hints, permissions), `assets/` (overrides and additions: `mods://` already layers over `game://`), and optional `logic.wasm`.
- **Logic is WebAssembly:**
  - **Languages:** any language that builds to wasm: C or C++ with zig, Rust, AssemblyScript, Zig.
  - **Sandbox:** the engine runs it with an interpreter or JIT, metered by fuel / instruction limits and capability-gated.
  - **API:** the mod declares what it needs ("read input", "spawn entities", "UI page", "network") and gets only that. It is versioned, small and C-ABI, the same style as the game-module API.
  - **Effect on the engine:** wasm keeps mods portable (the web build too), safe (no file or network access unless granted) and hot-reloadable.
- **The mod SDK:**
  - the engine's mod API header;
  - a `macro mod` command line: `new` (template), `build` (zig to wasm), `run` (launches the game with the mod folder live-reloading), `pack` (one `.macromod` zip), `validate` (manifest, size, permissions) and `publish` (to a mod source);
  - docs in `docs/guide/`, in the same style as the learning guide.

  No special IDE: VS Code / any editor, with the header giving completion.
- **Mod manager (built-in UI):**
  - browse / subscribe / enable / order / update / remove;
  - dependency and version checks;
  - a per-mod permissions prompt.

  It talks to `IModSource` backends: the local folder, our own index (later), and the Steam Workshop through the steam module. For asset-only mods, the game can offer in-game "publish", as Stormworks does.

## 5. Order of work (proposed)

1. **Voice:** Opus (vendor libopus, BSD), a voice channel, a voice emitter; tested by loopback in the module tests and by the net_test pair on CI.
2. **LAN discovery and invite codes** with a QR code; UPnP / PCP port mapping.
3. **Rollback through NetModule** (P2P sessions).
4. **The steam module:**
   - the flat API, identity / friends / avatars, achievements and stats;
   - Steam Networking Sockets as a transport, lobbies;
   - Steam Input as a gamepad backend;
   - UGC for the mod manager.
5. **Mods:** manifest and loader (assets first), then the wasm runtime and mod API, then the SDK CLI, then the mod manager UI.
