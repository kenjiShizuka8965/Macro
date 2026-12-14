# OpenXR and Steamworks: integration notes (8 Dec 2026)

Research notes for TODO item 21 (Steamworks next to OpenXR) and the design document's `IXrSystem` (section on VR).
Nothing here is built yet. Items marked *verify* were not confirmed from a primary source.

## OpenXR

### What we would ship
- **Loader:** Khronos' OpenXR-SDK (generated headers + loader source, no Python step needed). The headers, the XML registry
  and the loader sources are dual-licensed Apache-2.0 OR MIT; the rest of the SDK repo is Apache-2.0. Both are fine to
  vendor in `vendor/openxr` next to Box2D/RGFW.
- By default the loader builds as a static library on Windows and as a shared library on Linux/macOS; a static build is
  possible everywhere, which fits our "static, few dependencies" goal (TODO 19).
- Since SDK 1.0.6 the loader allows one active `XrInstance` per process.
- The loader finds the *active runtime* (SteamVR, Meta, Monado, WMR...) from a manifest; it can also inject API layers
  (validation layer during development).
- Android needs `xrInitializeLoaderKHR` (fetched through `xrGetInstanceProcAddress` with a null instance) with the
  Android loader-init struct before anything else.
- macOS: the loader builds, but there is no mainstream OpenXR runtime there (*verify* current state; Apple Vision Pro
  uses its own API). Plan: OpenXR on Windows/Linux/Android first.

### Graphics binding (our gfx Vulkan backend)
- Use `XR_KHR_vulkan_enable2` (the older `XR_KHR_vulkan_enable` is superseded). The runtime dictates part of the Vulkan
  setup: call `xrGetVulkanGraphicsRequirementsKHR` first, then create the VkInstance / pick the VkPhysicalDevice / create
  the VkDevice *through* OpenXR (enable2 has `xrCreateVulkanInstanceKHR`, `xrGetVulkanGraphicsDevice2KHR`,
  `xrCreateVulkanDeviceKHR`) so the runtime can add the extensions it needs.
- Consequence for `VulkanBackend.cpp`: instance/device creation must accept an "XR hook" (a callback that wraps
  vkCreateInstance / vkCreateDevice), and the physical device choice must come from OpenXR, not `MACRO_VK_DEVICE`.
- Session: `XrGraphicsBindingVulkanKHR{instance, physicalDevice, device, queueFamilyIndex, queueIndex}` passed in
  `xrCreateSession`. Vulkan 1.1+ guarantees multiview (one pass for both eyes) - worth using in the 3D renderer.
- Swapchains are runtime-owned images (`xrCreateSwapchain`, `xrEnumerateSwapchainImages` -> VkImages): our frame graph
  needs a "present into an external image" sink (today Present = our own swapchain or a window blit).

### Frame loop (fits Engine::RunFrame)
1. Poll events (`xrPollEvent`): session state changes (READY -> `xrBeginSession`, STOPPING -> `xrEndSession`, EXITING /
   LOSS_PENDING -> quit or recreate). Map to EventBus events like the window events.
2. `xrWaitFrame` - the runtime throttles the app and returns the **predicted display time** of the next frame. This
   replaces our vsync wait / frame limiter while a session runs.
3. `xrBeginFrame`, then locate views for the predicted time (`xrLocateViews`: per-eye pose + FOV), render each view.
4. `xrEndFrame` with the composition layers (projection layer, optional quad layers for UI) and the same predicted time.
- Every `xrWaitFrame` must be paired with an `xrBeginFrame`; a later `xrWaitFrame` blocks until the previous frame was
  begun (it does not wait for `xrEndFrame`), so simulation of frame N+1 can overlap GPU work of frame N - matches our
  render thread (main thread = wait/begin + simulate, render thread = render + end; *verify* thread rules per runtime).
- Input: actions + action sets (`xrCreateAction`, `xrSuggestInteractionProfileBindings`, `xrSyncActions`) - the same
  idea as our InputModule actions, so XR controllers become another binding source; poses become spaces
  (`xrLocateSpace`) for hand/controller transforms.

### Engine work list (when 3D exists)
- `IXrSystem` in platform (design doc): views (pose + projection) into the same view list as split-screen.
- gfx: external-image Present sink; Vulkan creation hooks; multiview later.
- Audio: head pose drives the HRTF listener.
- Testing without a headset: Monado (open-source runtime) has a simulated device on Linux - usable in CI here (*verify*).

## Steamworks

### Licensing and distribution
- The SDK is downloaded from the partner site after accepting the Steamworks SDK Access Agreement; it is not open
  source. **Do not vendor it in the repo.** Build option instead: `-Dsteamworks=<path to sdk>`; without it the Steam
  module compiles to a stub.
- Ship `steam_api64.dll` / `libsteam_api.so` / `libsteam_api.dylib` from `redistributable_bin` next to the executable.
- Licences: Valve's page says permissive licences (MIT, BSD, Apache-2.0) combine fine with the SDK; copyleft (GPL) code
  linked with it is a problem for distribution on Steam. Our engine is our own code + permissive vendors (Box2D MIT,
  RGFW zlib, miniaudio public domain/MIT-0, stb) - fine. Keep checking new dependencies against this.

### API shape
- `SteamAPI_Init` (newer SDKs: `SteamAPI_InitFlat` for non-C++ callers since 1.59, and `SteamAPI_InitSafe`) before any
  interface call; `SteamAPI_Shutdown` at exit. `SteamAPI_RestartAppIfNecessary(appId)` first when launched outside Steam.
- Interfaces through global accessors (`SteamUserStats()`, `SteamFriends()`, `SteamInput()`...). A flat C API
  (`steam_api_flat.h`) exists - simpler to bind, and lets us `dlopen` the library at run time so the game still starts
  without Steam.
- Callbacks: either `SteamAPI_RunCallbacks()` every frame (Valve suggests >10 Hz), or **manual dispatch**
  (`SteamAPI_ManualDispatch_Init` once, then per frame `SteamAPI_ManualDispatch_RunFrame(pipe)` and a
  `GetNextCallback` / `FreeLastCallback` loop; async call results come as `SteamAPICallCompleted_t` and are fetched with
  `SteamAPI_ManualDispatch_GetAPICallResult`). Manual dispatch fits us: one BeginFrame loop translating callbacks into
  EventBus events, no C++ callback macros, no hidden threads.
- Threads: Steam keeps per-thread memory; threads other than the one that runs callbacks should call
  `SteamAPI_ReleaseCurrentThreadMemory` now and then (job workers if they ever call Steam - better: they don't).

### Engine design proposal
- `modules/steam` (optional, like audio): `SteamModule` loads the library, initialises, pumps manual dispatch in
  BeginFrame, publishes events (overlay activated -> pause the game, achievement stored, lobby invites).
- Engine-neutral interfaces so games do not depend on Steam: `IAchievements` (unlock/progress/stats; backends: Steam,
  local file for non-Steam builds), `IOnlineIdentity` (name, avatar), `ILobby` later for networking.
- Input: Steam Input (`ISteamInput`) as another binding source in InputModule (action sets map to our action names).
- Networking: Valve's GameNetworkingSockets is open source (BSD-3, *verify*) - the transport for INetTransport even
  without Steam, with the Steam relay network when the Steam module is present.
- Overlay: needs our presentation path to be hookable (Vulkan/GL present); the overlay pauses via
  `GameOverlayActivated_t`.

### Testing
- Needs an App ID (480 = Valve's SpaceWar test app is the usual dev ID) and a running Steam client logged in - so this
  needs the user's machine; nothing to test in the cloud box. The stub path and the event translation can be unit tested.
