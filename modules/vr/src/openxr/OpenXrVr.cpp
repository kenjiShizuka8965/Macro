// OpenXR backend for IVrSystem (SteamVR, Meta's runtime, Monado...). The loader is linked statically
// (vendor/openxr, built from the OpenXR SDK sources). Graphics: Vulkan (XR_KHR_vulkan_enable, --renderer gfx, Windows
// and Linux) or OpenGL on Windows (XR_KHR_opengl_enable, --renderer gl); the eye images the app rendered are copied
// into the runtime's swapchain images.
//
// Threads: everything that touches the XR session runs in OnRenderThread (the render thread, GL context current):
// end the previous XR frame with the eye images, then wait for / begin the next one and locate the views,
// controllers, hands and eyes into a snapshot that the main thread reads (BeginFrame, Controller, ...). The app
// thus renders frame N with the poses predicted for frame N, and it is shown when the render thread ends it.
//
// Supported now: head/eyes, controllers (action system: Touch, Index, Vive, simple; SteamVR remaps others such as
// PS VR2's Sense), XR_EXT_hand_tracking, XR_EXT_eye_gaze_interaction, trackers via XR_HTCX_vive_tracker_interaction
// (roles from SteamVR's Manage Trackers; body roles feed SolveBody). TODO: XR_MNDX_xdev_space (Monado), body (XR_FB/META/HTC/BD body tracking), face (XR_FB_face_tracking2 / XR_HTC_facial_tracking),
// passthrough (XR_FB_passthrough), controller models (XR_FB_render_model), Vulkan binding, Linux/Android.

#include "macro/core/Log.hpp"
#include "macro/vr/OpenXrVr.hpp"

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <string>
#include <type_traits>
#include <vector>

#include "macro/core/render/IRenderDevice.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <unknwn.h> // IUnknown, used by openxr_platform.h
#include <GL/gl.h>  // glDisable (opengl32)
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_OPENGL
#endif
#include <vulkan/vulkan.h> // types only (vendor/vulkan): the renderer owns the Vulkan objects
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

namespace macro {

namespace {

VrPose ToPose(const XrPosef& p) {
    return {{p.position.x, p.position.y, p.position.z}, Quat{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}};
}

bool HasExtension(const std::vector<XrExtensionProperties>& all, const char* name) {
    for (const auto& e : all) {
        if (std::strcmp(e.extensionName, name) == 0) { return true; }
    }
    return false;
}

#if defined(_WIN32)
// The few GL 3.0 entry points the copy needs (framebuffer blit), loaded with wglGetProcAddress.
struct GlBlit {
    void(WINAPI* genFramebuffers)(int, unsigned*) = nullptr;
    void(WINAPI* deleteFramebuffers)(int, const unsigned*) = nullptr;
    void(WINAPI* bindFramebuffer)(unsigned, unsigned) = nullptr;
    void(WINAPI* framebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int) = nullptr;
    void(WINAPI* blitFramebuffer)(int, int, int, int, int, int, int, int, unsigned, unsigned) = nullptr;
    unsigned readFbo = 0, drawFbo = 0;
    bool Load() {
        auto get = [](auto& fn, const char* name) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(wglGetProcAddress(name)); return fn != nullptr; };
        return get(genFramebuffers, "glGenFramebuffers") && get(deleteFramebuffers, "glDeleteFramebuffers") && get(bindFramebuffer, "glBindFramebuffer") &&
               get(framebufferTexture2D, "glFramebufferTexture2D") && get(blitFramebuffer, "glBlitFramebuffer");
    }
};
constexpr unsigned kGlTexture2D = 0x0DE1, kGlSrgb8Alpha8 = 0x8C43, kGlRgba8 = 0x8058;
constexpr unsigned kGlReadFramebuffer = 0x8CA8, kGlDrawFramebuffer = 0x8CA9, kGlColorAttachment0 = 0x8CE0, kGlColorBufferBit = 0x4000,
                   kGlNearest = 0x2600, kGlFramebufferSrgb = 0x8DB9;
#endif

} // namespace

struct OpenXrVr::State {
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace stage = XR_NULL_HANDLE, head = XR_NULL_HANDLE;
    XrSessionState sessionState = XR_SESSION_STATE_UNKNOWN;
    bool running = false, frameBegun = false, failed = false;
    XrTime recenterAt = 0;
    bool viewsValid = false; ///< this frame's views located with a valid orientation (else: end it with no layers)   ///< REFERENCE_SPACE_CHANGE_PENDING: the change time; reported once poses at or after it are located
    std::string runtimeName, systemName;
    std::uint32_t vendorId = 0;
    std::array<int, 2> eyeSize{1440, 1584};
    std::vector<XrEnvironmentBlendMode> blendModes;
    bool handExt = false, eyeGazeExt = false, eyeGazeSupported = false, viveTrackerExt = false, bodyExt = false, bodySupported = false;
    // XR_FB_body_tracking (Quest's inside-out upper body: Link / Air Link, developer runtime features on)
    XrBodyTrackerFB bodyTracker = XR_NULL_HANDLE;
    PFN_xrCreateBodyTrackerFB createBodyTracker = nullptr;
    PFN_xrDestroyBodyTrackerFB destroyBodyTracker = nullptr;
    PFN_xrLocateBodyJointsFB locateBodyJoints = nullptr;

    struct Swapchain {
        XrSwapchain handle = XR_NULL_HANDLE;
        std::int32_t width = 0, height = 0;
#if defined(_WIN32)
        std::vector<XrSwapchainImageOpenGLKHR> images;
#endif
        std::vector<XrSwapchainImageVulkanKHR> vkImages;
        bool acquired = false; ///< Vulkan: acquired in BeforeRenderThread, released after the frame executed
    };
    bool vulkan = false;   ///< Graphics::Vulkan: the gfx renderer's Vulkan device, eyes exported inside its frame
    bool exported = false; ///< Vulkan: this frame's eyes were handed to ExportView
    std::array<Swapchain, 2> swapchains{};
    std::array<Swapchain, 2> insets{};      ///< foveated inset layer (VrInsetLayer), made at its first use
    std::array<int, 2> wantEye{};           ///< SetEyeImageSize: the eye swapchains follow (0: recommended)
    bool gazeCompensation = true;
    VrEyes lastGaze;        ///< held through blinks (eye tracking flickered on / off every blink)
    XrTime lastGazeTime = 0;
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    std::array<XrView, 2> views{};

    // actions
    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction gripPose = XR_NULL_HANDLE, aimPose = XR_NULL_HANDLE, trigger = XR_NULL_HANDLE, squeeze = XR_NULL_HANDLE, stick = XR_NULL_HANDLE;
    XrAction buttonA = XR_NULL_HANDLE, buttonB = XR_NULL_HANDLE, stickClick = XR_NULL_HANDLE, menu = XR_NULL_HANDLE, gaze = XR_NULL_HANDLE;
    std::array<XrPath, 2> handPaths{};
    std::array<XrSpace, 2> gripSpaces{}, aimSpaces{};
    XrSpace gazeSpace = XR_NULL_HANDLE;
    // the gaze sampler: a thread polling the eye tracker (each fresh sample, put in stage space with the head pose of
    // its moment) into a ring the app takes with TakeGazeSamples
    std::thread gazeThread;
    std::atomic<bool> gazeRun{false};
    std::atomic<XrTime> latestTime{0}; ///< the newest predicted display time (the sampler asks for the latest sample by it)
    std::mutex gazeMutex;
    std::vector<VrGazeSample> gazeRing;
    // XR_HTCX_vive_tracker_interaction (SteamVR: Vive / Tundra / SlimeVR-as-Vive trackers assigned a role in
    // SteamVR's "Manage Trackers"): one pose action, one subaction path per role.
    XrAction trackerPose = XR_NULL_HANDLE;
    std::vector<XrPath> trackerPaths;
    std::vector<VrTrackerRole> trackerRoles;
    std::vector<XrSpace> trackerSpaces;
    std::vector<VrTracker> trackers; // snapshot (render thread writes, BeginFrame copies)
    std::array<XrHandTrackerEXT, 2> handTrackers{};
    PFN_xrCreateHandTrackerEXT createHandTracker = nullptr;
    PFN_xrDestroyHandTrackerEXT destroyHandTracker = nullptr;
    PFN_xrLocateHandJointsEXT locateHandJoints = nullptr;
#if defined(_WIN32)
    GlBlit blit;
#endif
    std::int64_t swapchainFormat = 0;

    // snapshot for the main thread
    std::mutex mutex;
    VrFrame frame;
    std::array<VrController, 2> controllers{};
    std::array<VrHandSkeleton, 2> hands{};
    VrEyes eyes;
    std::array<TextureId, 2> submitted{};
    VrInsetLayer inset;   ///< for the next submitted frame (images invalid: none)
    VrInsetLayer insetRT; ///< the render thread's copy for the frame it is copying
    std::vector<VrTracker> trackersShared; ///< latest trackers for the main thread (copied out in BeginFrame)
    VrBody runtimeBody;                    ///< from XR_FB_body_tracking (source None when not tracking)
    VrBlendMode mode = VrBlendMode::Opaque;
};

/// Stops the gaze sampler (before the session and its spaces go).
template <typename State>
void StopGazeSampler(State& s) {
    s.gazeRun = false;
    if (s.gazeThread.joinable()) { s.gazeThread.join(); }
}

/// Starts the gaze sampler: ~500 polls a second, keeping each sample once (by its time).
template <typename State>
void StartGazeSampler(State& s) {
    if (s.gazeThread.joinable() || !s.gazeSpace || !s.head) { return; }
    s.gazeRun = true;
    s.gazeThread = std::thread([&s] {
        XrTime last = 0;
        while (s.gazeRun) {
            std::this_thread::sleep_for(std::chrono::microseconds(2000));
            const XrTime t = s.latestTime.load();
            if (t == 0) { continue; }
            XrEyeGazeSampleTimeEXT sample{XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
            XrSpaceLocation inHead{XR_TYPE_SPACE_LOCATION};
            inHead.next = &sample;
            if (xrLocateSpace(s.gazeSpace, s.head, t, &inHead) != XR_SUCCESS || !(inHead.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ||
                sample.time <= 0 || sample.time == last) { continue; }
            last = sample.time;
            XrSpaceLocation head{XR_TYPE_SPACE_LOCATION}; // the head when the eyes were sampled
            if (xrLocateSpace(s.head, s.stage, sample.time, &head) != XR_SUCCESS || !(head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) { continue; }
            const VrPose h = ToPose(head.pose), g = ToPose(inHead.pose);
            VrGazeSample out;
            out.time = double(sample.time) * 1e-9;
            out.origin = h.position + h.orientation.Rotate(g.position);
            out.direction = (h.orientation * g.orientation).Rotate({0, 0, -1});
            std::lock_guard lock(s.gazeMutex);
            if (s.gazeRing.size() < 512) { s.gazeRing.push_back(out); }
        }
    });
}

/// (Re)makes one swapchain at width x height in the session's format (the eyes, or a foveated inset).
template <typename State, typename Swapchain> // (templates: the types are OpenXrVr's private ones)
bool MakeSwapchain(State& s, Swapchain& sc, int width, int height) {
    if (sc.handle) { xrDestroySwapchain(sc.handle), sc.handle = XR_NULL_HANDLE; }
    sc.acquired = false;
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    ci.format = s.swapchainFormat, ci.sampleCount = 1, ci.width = std::uint32_t(width), ci.height = std::uint32_t(height);
    ci.faceCount = 1, ci.arraySize = 1, ci.mipCount = 1;
    if (XrResult r = xrCreateSwapchain(s.session, &ci, &sc.handle); r != XR_SUCCESS) {
        // No handle (it's undefined after a failure), and the size it was asked for: FitSwapchains doesn't retry the
        // same size every frame (it would log every frame); a different size tries again.
        sc.handle = XR_NULL_HANDLE, sc.width = std::int32_t(width), sc.height = std::int32_t(height);
        LogPrintf(LogLevel::Error, "[openxr] xrCreateSwapchain %dx%d failed (%d)\n", width, height, int(r));
        return false;
    }
    sc.width = std::int32_t(ci.width), sc.height = std::int32_t(ci.height);
    std::uint32_t n = 0;
    if (XrResult r = xrEnumerateSwapchainImages(sc.handle, 0, &n, nullptr); r != XR_SUCCESS || n == 0) { LogPrintf(LogLevel::Warning, "[openxr] xrEnumerateSwapchainImages failed (%d)\n", int(r)); return false; }
    if (s.vulkan) {
        sc.vkImages.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
        if (XrResult r = xrEnumerateSwapchainImages(sc.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.vkImages.data())); r != XR_SUCCESS) {
            LogPrintf(LogLevel::Warning, "[openxr] xrEnumerateSwapchainImages failed (%d)\n", int(r)); return false;
        }
    } else {
#if defined(_WIN32)
        sc.images.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR});
        if (XrResult r = xrEnumerateSwapchainImages(sc.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data())); r != XR_SUCCESS) {
            LogPrintf(LogLevel::Warning, "[openxr] xrEnumerateSwapchainImages failed (%d)\n", int(r)); return false;
        }
#endif
    }
    return true;
}

OpenXrVr::OpenXrVr(Graphics graphics) : m_state(std::make_unique<State>()) {
    m_state->vulkan = graphics == Graphics::Vulkan;
    Start();
}

OpenXrVr::~OpenXrVr() {
    State& s = *m_state;
    StopGazeSampler(s);
    if (s.bodyTracker && s.destroyBodyTracker) { s.destroyBodyTracker(s.bodyTracker); }
    for (auto& h : s.handTrackers) {
        if (h && s.destroyHandTracker) { s.destroyHandTracker(h); }
    }
    for (auto* set : {&s.swapchains, &s.insets}) {
        for (auto& sc : *set) {
            if (sc.handle) { xrDestroySwapchain(sc.handle); }
        }
    }
    if (s.session) { xrDestroySession(s.session); } // destroys its spaces too
    if (s.actionSet) { xrDestroyActionSet(s.actionSet); }
    if (s.instance) { xrDestroyInstance(s.instance); }
}

std::string_view OpenXrVr::LastError() const { return m_error; }

bool OpenXrVr::Fail(const char* what, long long result) {
    m_error = std::string(what) + " failed (" + std::to_string(result) + ")";
    m_state->failed = true;
    return false;
}

/// Instance and system (no graphics yet): enough to know whether a headset is there and what it is.
bool OpenXrVr::Start() {
    State& s = *m_state;
    std::uint32_t count = 0;
    if (xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr) != XR_SUCCESS) { return Fail("no OpenXR runtime: xrEnumerateInstanceExtensionProperties", 0); }
    std::vector<XrExtensionProperties> available(count, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, count, &count, available.data());
    std::vector<const char*> enable;
    if (s.vulkan) {
        if (!HasExtension(available, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME)) { return Fail("runtime without XR_KHR_vulkan_enable", 0); }
        enable.push_back(XR_KHR_VULKAN_ENABLE_EXTENSION_NAME);
    } else {
#if defined(_WIN32)
        if (!HasExtension(available, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME)) { return Fail("runtime without XR_KHR_opengl_enable", 0); }
        enable.push_back(XR_KHR_OPENGL_ENABLE_EXTENSION_NAME);
#else
        return Fail("OpenXR with OpenGL: Windows only (Vulkan: --renderer gfx)", 0);
#endif
    }
    s.handExt = HasExtension(available, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    s.eyeGazeExt = HasExtension(available, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
    if (s.handExt) { enable.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME); }
    if (s.eyeGazeExt) { enable.push_back(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME); }
    s.bodyExt = HasExtension(available, XR_FB_BODY_TRACKING_EXTENSION_NAME);
    if (s.bodyExt) { enable.push_back(XR_FB_BODY_TRACKING_EXTENSION_NAME); }
    s.viveTrackerExt = HasExtension(available, XR_HTCX_VIVE_TRACKER_INTERACTION_EXTENSION_NAME);
    if (s.viveTrackerExt) { enable.push_back(XR_HTCX_VIVE_TRACKER_INTERACTION_EXTENSION_NAME); }

    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strncpy(info.applicationInfo.applicationName, "MacroEngine", XR_MAX_APPLICATION_NAME_SIZE - 1);
    std::strncpy(info.applicationInfo.engineName, "MacroEngine", XR_MAX_ENGINE_NAME_SIZE - 1);
    info.applicationInfo.apiVersion = XR_API_VERSION_1_0; // 1.0 is what every runtime accepts
    info.enabledExtensionCount = std::uint32_t(enable.size()), info.enabledExtensionNames = enable.data();
    if (XrResult r = xrCreateInstance(&info, &s.instance); r != XR_SUCCESS) { return Fail("xrCreateInstance", r); }
    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(s.instance, &ip);
    s.runtimeName = ip.runtimeName;

    XrSystemGetInfo sys{XR_TYPE_SYSTEM_GET_INFO};
    sys.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (XrResult r = xrGetSystem(s.instance, &sys, &s.system); r != XR_SUCCESS) { return Fail("no headset: xrGetSystem", r); }
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    XrSystemEyeGazeInteractionPropertiesEXT gazeProps{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
    XrSystemBodyTrackingPropertiesFB bodyProps{XR_TYPE_SYSTEM_BODY_TRACKING_PROPERTIES_FB};
    if (s.eyeGazeExt) { sp.next = &gazeProps; }
    if (s.bodyExt) { bodyProps.next = sp.next, sp.next = &bodyProps; }
    xrGetSystemProperties(s.instance, s.system, &sp);
    s.bodySupported = s.bodyExt && bodyProps.supportsBodyTracking;
    s.systemName = sp.systemName, s.vendorId = sp.vendorId;
    s.eyeGazeSupported = s.eyeGazeExt && gazeProps.supportsEyeGazeInteraction;

    std::uint32_t viewCount = 0;
    xrEnumerateViewConfigurationViews(s.instance, s.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount, nullptr);
    std::vector<XrViewConfigurationView> views(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    xrEnumerateViewConfigurationViews(s.instance, s.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, viewCount, &viewCount, views.data());
    if (viewCount >= 1) { s.eyeSize = {int(views[0].recommendedImageRectWidth), int(views[0].recommendedImageRectHeight)}; }
    std::uint32_t modes = 0;
    xrEnumerateEnvironmentBlendModes(s.instance, s.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &modes, nullptr);
    s.blendModes.resize(modes);
    xrEnumerateEnvironmentBlendModes(s.instance, s.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, modes, &modes, s.blendModes.data());
    if (s.vulkan && !SetUpVulkan()) { return false; }
    CreateActions();
    return true;
}

/// Vulkan: the runtime names the GPU and the instance / device extensions it needs; the renderer reads that when it
/// creates its device (GetVulkanDeviceRequest), which is why OpenXrVr is constructed before the engine initialises.
bool OpenXrVr::SetUpVulkan() {
    State& s = *m_state;
    PFN_xrGetVulkanGraphicsRequirementsKHR requirements = nullptr;
    PFN_xrGetVulkanInstanceExtensionsKHR instanceExtensions = nullptr;
    PFN_xrGetVulkanDeviceExtensionsKHR deviceExtensions = nullptr;
    PFN_xrGetVulkanGraphicsDeviceKHR graphicsDevice = nullptr;
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&requirements));
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanInstanceExtensionsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&instanceExtensions));
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanDeviceExtensionsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&deviceExtensions));
    xrGetInstanceProcAddr(s.instance, "xrGetVulkanGraphicsDeviceKHR", reinterpret_cast<PFN_xrVoidFunction*>(&graphicsDevice));
    XrGraphicsRequirementsVulkanKHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if (!requirements || requirements(s.instance, s.system, &req) != XR_SUCCESS) { return Fail("xrGetVulkanGraphicsRequirementsKHR", 0); }
    if (!instanceExtensions || !deviceExtensions || !graphicsDevice) { return Fail("XR_KHR_vulkan_enable functions missing", 0); }
    auto list = [&](PFN_xrGetVulkanInstanceExtensionsKHR get) { // space-separated names
        std::uint32_t n = 0;
        get(s.instance, s.system, 0, &n, nullptr);
        std::string text(n, '\0');
        if (n) { get(s.instance, s.system, n, &n, text.data()); }
        std::vector<std::string> names;
        std::string word;
        for (char c : text) {
            if (c == ' ' || c == '\0') {
                if (!word.empty()) { names.push_back(word), word.clear(); }
            } else {
                word += c;
            }
        }
        if (!word.empty()) { names.push_back(word); }
        return names;
    };
    VulkanDeviceRequest request;
    request.instanceExtensions = list(instanceExtensions);
    request.deviceExtensions = list(reinterpret_cast<PFN_xrGetVulkanInstanceExtensionsKHR>(deviceExtensions)); // same signature
    const XrInstance instance = s.instance;
    const XrSystemId system = s.system;
    request.pickPhysicalDevice = [graphicsDevice, instance, system](std::uint64_t vkInstance) -> std::uint64_t {
        VkPhysicalDevice device = VK_NULL_HANDLE;
        graphicsDevice(instance, system, reinterpret_cast<VkInstance>(static_cast<std::uintptr_t>(vkInstance)), &device);
        return reinterpret_cast<std::uintptr_t>(device);
    };
    request.minApiVersion = VK_MAKE_API_VERSION(0, XR_VERSION_MAJOR(req.minApiVersionSupported), XR_VERSION_MINOR(req.minApiVersionSupported), 0);
    SetVulkanDeviceRequest(std::move(request));
    return true;
}

void OpenXrVr::CreateActions() {
    State& s = *m_state;
    XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(setInfo.actionSetName, "macro"), std::strcpy(setInfo.localizedActionSetName, "MacroEngine");
    if (xrCreateActionSet(s.instance, &setInfo, &s.actionSet) != XR_SUCCESS) { return; }
    xrStringToPath(s.instance, "/user/hand/left", &s.handPaths[0]);
    xrStringToPath(s.instance, "/user/hand/right", &s.handPaths[1]);
    auto action = [&](XrAction& out, const char* name, XrActionType type, bool perHand = true) {
        XrActionCreateInfo a{XR_TYPE_ACTION_CREATE_INFO};
        std::strcpy(a.actionName, name), std::strcpy(a.localizedActionName, name);
        a.actionType = type;
        if (perHand) { a.countSubactionPaths = 2, a.subactionPaths = s.handPaths.data(); }
        xrCreateAction(s.actionSet, &a, &out);
    };
    action(s.gripPose, "grip", XR_ACTION_TYPE_POSE_INPUT);
    action(s.aimPose, "aim", XR_ACTION_TYPE_POSE_INPUT);
    action(s.trigger, "trigger", XR_ACTION_TYPE_FLOAT_INPUT);
    action(s.squeeze, "squeeze", XR_ACTION_TYPE_FLOAT_INPUT);
    action(s.stick, "stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
    action(s.buttonA, "button_a", XR_ACTION_TYPE_BOOLEAN_INPUT);
    action(s.buttonB, "button_b", XR_ACTION_TYPE_BOOLEAN_INPUT);
    action(s.stickClick, "stick_click", XR_ACTION_TYPE_BOOLEAN_INPUT);
    action(s.menu, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT);
    if (s.eyeGazeSupported) { action(s.gaze, "gaze", XR_ACTION_TYPE_POSE_INPUT, false); }
    if (s.viveTrackerExt) {
        static constexpr std::pair<const char*, VrTrackerRole> kRoles[] = {
            {"waist", VrTrackerRole::Waist}, {"chest", VrTrackerRole::Chest}, {"left_foot", VrTrackerRole::LeftFoot},
            {"right_foot", VrTrackerRole::RightFoot}, {"left_knee", VrTrackerRole::LeftKnee}, {"right_knee", VrTrackerRole::RightKnee},
            {"left_elbow", VrTrackerRole::LeftElbow}, {"right_elbow", VrTrackerRole::RightElbow},
            {"left_shoulder", VrTrackerRole::LeftShoulder}, {"right_shoulder", VrTrackerRole::RightShoulder},
            {"camera", VrTrackerRole::Camera}, {"keyboard", VrTrackerRole::Keyboard}, {"handheld_object", VrTrackerRole::Prop},
        };
        for (const auto& [role, ours] : kRoles) {
            XrPath p;
            if (xrStringToPath(s.instance, (std::string("/user/vive_tracker_htcx/role/") + role).c_str(), &p) == XR_SUCCESS) {
                s.trackerPaths.push_back(p), s.trackerRoles.push_back(ours);
            }
        }
        XrActionCreateInfo a{XR_TYPE_ACTION_CREATE_INFO};
        std::strcpy(a.actionName, "tracker"), std::strcpy(a.localizedActionName, "tracker");
        a.actionType = XR_ACTION_TYPE_POSE_INPUT;
        a.countSubactionPaths = std::uint32_t(s.trackerPaths.size()), a.subactionPaths = s.trackerPaths.data();
        if (xrCreateAction(s.actionSet, &a, &s.trackerPose) != XR_SUCCESS) { s.trackerPose = XR_NULL_HANDLE; }
    }

    // Suggested bindings per controller family (the runtime picks the one matching the hardware; SteamVR remaps the
    // rest, e.g. PS VR2 Sense, through its binding UI).
    struct Binding { XrAction action; const char* path; };
    auto suggest = [&](const char* profile, std::initializer_list<Binding> bindings) {
        std::vector<XrActionSuggestedBinding> list;
        for (const Binding& b : bindings) {
            XrPath p;
            if (xrStringToPath(s.instance, b.path, &p) == XR_SUCCESS) { list.push_back({b.action, p}); }
        }
        XrPath profilePath;
        xrStringToPath(s.instance, profile, &profilePath);
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = profilePath, suggested.countSuggestedBindings = std::uint32_t(list.size()), suggested.suggestedBindings = list.data();
        xrSuggestInteractionProfileBindings(s.instance, &suggested);
    };
    suggest("/interaction_profiles/khr/simple_controller",
            {{s.gripPose, "/user/hand/left/input/grip/pose"}, {s.gripPose, "/user/hand/right/input/grip/pose"}, {s.aimPose, "/user/hand/left/input/aim/pose"},
             {s.aimPose, "/user/hand/right/input/aim/pose"}, {s.trigger, "/user/hand/left/input/select/click"}, {s.trigger, "/user/hand/right/input/select/click"},
             {s.menu, "/user/hand/left/input/menu/click"}, {s.menu, "/user/hand/right/input/menu/click"}});
    suggest("/interaction_profiles/oculus/touch_controller",
            {{s.gripPose, "/user/hand/left/input/grip/pose"}, {s.gripPose, "/user/hand/right/input/grip/pose"}, {s.aimPose, "/user/hand/left/input/aim/pose"},
             {s.aimPose, "/user/hand/right/input/aim/pose"}, {s.trigger, "/user/hand/left/input/trigger/value"}, {s.trigger, "/user/hand/right/input/trigger/value"},
             {s.squeeze, "/user/hand/left/input/squeeze/value"}, {s.squeeze, "/user/hand/right/input/squeeze/value"},
             {s.stick, "/user/hand/left/input/thumbstick"}, {s.stick, "/user/hand/right/input/thumbstick"},
             {s.stickClick, "/user/hand/left/input/thumbstick/click"}, {s.stickClick, "/user/hand/right/input/thumbstick/click"},
             {s.buttonA, "/user/hand/left/input/x/click"}, {s.buttonA, "/user/hand/right/input/a/click"},
             {s.buttonB, "/user/hand/left/input/y/click"}, {s.buttonB, "/user/hand/right/input/b/click"}, {s.menu, "/user/hand/left/input/menu/click"}});
    suggest("/interaction_profiles/valve/index_controller",
            {{s.gripPose, "/user/hand/left/input/grip/pose"}, {s.gripPose, "/user/hand/right/input/grip/pose"}, {s.aimPose, "/user/hand/left/input/aim/pose"},
             {s.aimPose, "/user/hand/right/input/aim/pose"}, {s.trigger, "/user/hand/left/input/trigger/value"}, {s.trigger, "/user/hand/right/input/trigger/value"},
             {s.squeeze, "/user/hand/left/input/squeeze/value"}, {s.squeeze, "/user/hand/right/input/squeeze/value"},
             {s.stick, "/user/hand/left/input/thumbstick"}, {s.stick, "/user/hand/right/input/thumbstick"},
             {s.stickClick, "/user/hand/left/input/thumbstick/click"}, {s.stickClick, "/user/hand/right/input/thumbstick/click"},
             {s.buttonA, "/user/hand/left/input/a/click"}, {s.buttonA, "/user/hand/right/input/a/click"},
             {s.buttonB, "/user/hand/left/input/b/click"}, {s.buttonB, "/user/hand/right/input/b/click"}});
    suggest("/interaction_profiles/htc/vive_controller",
            {{s.gripPose, "/user/hand/left/input/grip/pose"}, {s.gripPose, "/user/hand/right/input/grip/pose"}, {s.aimPose, "/user/hand/left/input/aim/pose"},
             {s.aimPose, "/user/hand/right/input/aim/pose"}, {s.trigger, "/user/hand/left/input/trigger/value"}, {s.trigger, "/user/hand/right/input/trigger/value"},
             {s.squeeze, "/user/hand/left/input/squeeze/click"}, {s.squeeze, "/user/hand/right/input/squeeze/click"},
             {s.stick, "/user/hand/left/input/trackpad"}, {s.stick, "/user/hand/right/input/trackpad"},
             {s.stickClick, "/user/hand/left/input/trackpad/click"}, {s.stickClick, "/user/hand/right/input/trackpad/click"},
             {s.menu, "/user/hand/left/input/menu/click"}, {s.menu, "/user/hand/right/input/menu/click"}});
    if (s.eyeGazeSupported) { suggest("/interaction_profiles/ext/eye_gaze_interaction", {{s.gaze, "/user/eyes_ext/input/gaze_ext/pose"}}); }
    if (s.trackerPose) {
        std::vector<XrActionSuggestedBinding> list;
        for (XrPath role : s.trackerPaths) {
            char buffer[XR_MAX_PATH_LENGTH];
            std::uint32_t n = 0;
            XrPath p;
            if (xrPathToString(s.instance, role, sizeof(buffer), &n, buffer) == XR_SUCCESS &&
                xrStringToPath(s.instance, (std::string(buffer) + "/input/grip/pose").c_str(), &p) == XR_SUCCESS) {
                list.push_back({s.trackerPose, p});
            }
        }
        XrPath profilePath;
        xrStringToPath(s.instance, "/interaction_profiles/htc/vive_tracker_htcx", &profilePath);
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = profilePath, suggested.countSuggestedBindings = std::uint32_t(list.size()), suggested.suggestedBindings = list.data();
        xrSuggestInteractionProfileBindings(s.instance, &suggested);
    }
}

/// Session, spaces, swapchains, hand trackers: on the render thread with the GL context current.
bool OpenXrVr::CreateSession(IRenderDevice& device) {
    State& s = *m_state;
    XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
    info.systemId = s.system;
    XrGraphicsBindingVulkanKHR vkBinding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
#if defined(_WIN32)
    XrGraphicsBindingOpenGLWin32KHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR};
#endif
    if (s.vulkan) { // the renderer's own device: the compositor reads the images we export into
        const NativeGraphics g = device.Native();
        if (g.api != NativeGraphics::Api::Vulkan) { return Fail("VR with Vulkan needs --renderer gfx on the Vulkan backend", 0); }
        vkBinding.instance = reinterpret_cast<VkInstance>(static_cast<std::uintptr_t>(g.instance));
        vkBinding.physicalDevice = reinterpret_cast<VkPhysicalDevice>(static_cast<std::uintptr_t>(g.physicalDevice));
        vkBinding.device = reinterpret_cast<VkDevice>(static_cast<std::uintptr_t>(g.device));
        vkBinding.queueFamilyIndex = g.queueFamily, vkBinding.queueIndex = g.queueIndex;
        info.next = &vkBinding;
    } else {
#if defined(_WIN32)
    PFN_xrGetOpenGLGraphicsRequirementsKHR requirements = nullptr;
    xrGetInstanceProcAddr(s.instance, "xrGetOpenGLGraphicsRequirementsKHR", reinterpret_cast<PFN_xrVoidFunction*>(&requirements));
    XrGraphicsRequirementsOpenGLKHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR};
    if (!requirements || requirements(s.instance, s.system, &req) != XR_SUCCESS) { return Fail("xrGetOpenGLGraphicsRequirementsKHR", 0); }
    if (!s.blit.Load()) { return Fail("OpenGL 3.0 framebuffer functions not found", 0); }
    s.blit.genFramebuffers(1, &s.blit.readFbo), s.blit.genFramebuffers(1, &s.blit.drawFbo);
    binding.hDC = wglGetCurrentDC(), binding.hGLRC = wglGetCurrentContext();
    if (!binding.hDC || !binding.hGLRC) { return Fail("no current OpenGL context (VR needs the OpenGL renderer)", 0); }
    info.next = &binding;
#else
        return Fail("OpenXR with OpenGL: Windows only (Vulkan: --renderer gfx)", 0);
#endif
    }
    if (XrResult r = xrCreateSession(s.instance, &info, &s.session); r != XR_SUCCESS) { return Fail("xrCreateSession", r); }

    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.orientation.w = 1;
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; // floor-level room space
    if (xrCreateReferenceSpace(s.session, &space, &s.stage) != XR_SUCCESS) {
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        xrCreateReferenceSpace(s.session, &space, &s.stage);
    }
    space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    xrCreateReferenceSpace(s.session, &space, &s.head);

    // Swapchains: sRGB when offered (the app's eye images hold display-ready, sRGB-encoded bytes).
    std::uint32_t formatCount = 0;
    xrEnumerateSwapchainFormats(s.session, 0, &formatCount, nullptr);
    std::vector<std::int64_t> formats(formatCount);
    xrEnumerateSwapchainFormats(s.session, formatCount, &formatCount, formats.data());
    if (s.vulkan) { // the gfx view images are linear: an sRGB image makes the blit encode them
        s.swapchainFormat = 0;
        for (std::int64_t want : {std::int64_t(VK_FORMAT_R8G8B8A8_SRGB), std::int64_t(VK_FORMAT_B8G8R8A8_SRGB)}) {
            if (!s.swapchainFormat && std::find(formats.begin(), formats.end(), want) != formats.end()) { s.swapchainFormat = want; }
        }
        if (!s.swapchainFormat) { return Fail("the runtime offers no sRGB Vulkan swapchain format", 0); }
    } else {
#if defined(_WIN32)
        s.swapchainFormat = kGlRgba8;
        for (std::int64_t f : formats) {
            if (f == kGlSrgb8Alpha8) { s.swapchainFormat = f; }
        }
#endif
    }
    for (auto& sc : s.swapchains) {
        if (!MakeSwapchain(s, sc, s.eyeSize[0], s.eyeSize[1])) { return false; }
    }

    if (s.actionSet) {
        XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attach.countActionSets = 1, attach.actionSets = &s.actionSet;
        if (XrResult r = xrAttachSessionActionSets(s.session, &attach); r != XR_SUCCESS) { // controllers unavailable, the headset still works
            LogPrintf(LogLevel::Warning, "[openxr] xrAttachSessionActionSets failed (%d): no controller input\n", int(r));
        }
        for (int h = 0; h < 2; ++h) {
            XrActionSpaceCreateInfo as{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            as.poseInActionSpace.orientation.w = 1, as.subactionPath = s.handPaths[std::size_t(h)];
            as.action = s.gripPose, xrCreateActionSpace(s.session, &as, &s.gripSpaces[std::size_t(h)]);
            as.action = s.aimPose, xrCreateActionSpace(s.session, &as, &s.aimSpaces[std::size_t(h)]);
        }
        for (XrPath role : s.trackerPose ? s.trackerPaths : std::vector<XrPath>{}) {
            XrActionSpaceCreateInfo as{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            as.poseInActionSpace.orientation.w = 1, as.action = s.trackerPose, as.subactionPath = role;
            XrSpace space = XR_NULL_HANDLE;
            xrCreateActionSpace(s.session, &as, &space);
            s.trackerSpaces.push_back(space);
        }
        if (s.gaze) {
            XrActionSpaceCreateInfo as{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            as.poseInActionSpace.orientation.w = 1, as.action = s.gaze;
            xrCreateActionSpace(s.session, &as, &s.gazeSpace);
        }
    }
    if (s.bodySupported) {
        xrGetInstanceProcAddr(s.instance, "xrCreateBodyTrackerFB", reinterpret_cast<PFN_xrVoidFunction*>(&s.createBodyTracker));
        xrGetInstanceProcAddr(s.instance, "xrDestroyBodyTrackerFB", reinterpret_cast<PFN_xrVoidFunction*>(&s.destroyBodyTracker));
        xrGetInstanceProcAddr(s.instance, "xrLocateBodyJointsFB", reinterpret_cast<PFN_xrVoidFunction*>(&s.locateBodyJoints));
        XrBodyTrackerCreateInfoFB bt{XR_TYPE_BODY_TRACKER_CREATE_INFO_FB};
        bt.bodyJointSet = XR_BODY_JOINT_SET_DEFAULT_FB;
        if (s.createBodyTracker) { s.createBodyTracker(s.session, &bt, &s.bodyTracker); }
    }
    if (s.handExt) {
        xrGetInstanceProcAddr(s.instance, "xrCreateHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&s.createHandTracker));
        xrGetInstanceProcAddr(s.instance, "xrDestroyHandTrackerEXT", reinterpret_cast<PFN_xrVoidFunction*>(&s.destroyHandTracker));
        xrGetInstanceProcAddr(s.instance, "xrLocateHandJointsEXT", reinterpret_cast<PFN_xrVoidFunction*>(&s.locateHandJoints));
        for (int h = 0; h < 2 && s.createHandTracker; ++h) {
            XrHandTrackerCreateInfoEXT ht{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            ht.hand = h == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT, ht.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            s.createHandTracker(s.session, &ht, &s.handTrackers[std::size_t(h)]);
        }
    }
    return true;
}

namespace {
/// Hands back every swapchain image acquired for the current frame.
template <typename S> void ReleaseAcquired(S& s) { // (S: OpenXrVr::State, private)
    for (auto* set : {&s.swapchains, &s.insets}) {
        for (auto& sc : *set) {
            if (sc.acquired && sc.handle) {
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(sc.handle, &release);
            }
            sc.acquired = false;
        }
    }
}
/// Ends a begun frame with no layers (the compositor keeps showing the last one).
template <typename S> void EndFrameEmpty(S& s) {
    if (!s.frameBegun || !s.session) { return; }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = s.frameState.predictedDisplayTime;
    end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    xrEndFrame(s.session, &end);
    s.frameBegun = false, s.exported = false;
}
} // namespace

void OpenXrVr::PollEvents() {
    State& s = *m_state;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    bool lose = false;
    const char* why = nullptr;
    while (xrPollEvent(s.instance, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_EVENTS_LOST) { // polled too slowly: state changes may be missing
            LogPrintf(LogLevel::Warning, "[openxr] %u events lost\n", reinterpret_cast<XrEventDataEventsLost*>(&event)->lostEventCount);
        } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) { // the runtime is going away: stop using XR at once
            lose = true, why = "the OpenXR runtime is shutting down (instance loss pending)";
        } else if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            const auto& change = *reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(&event);
            if (change.session == s.session) { s.recenterAt = std::max<XrTime>(change.changeTime, 1); }
        } else if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) { // (bindings are suggested for every profile: nothing to redo)
            XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
            char name[XR_MAX_PATH_LENGTH] = "none";
            std::uint32_t n = 0;
            if (xrGetCurrentInteractionProfile(s.session, s.handPaths[1], &profile) == XR_SUCCESS && profile.interactionProfile != XR_NULL_PATH) {
                xrPathToString(s.instance, profile.interactionProfile, sizeof(name), &n, name);
            }
            LogPrintf(LogLevel::Debug, "[openxr] controllers: %s\n", name); // (the app logs the profile; this repeats per event)
        } else if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto& changed = *reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
            s.sessionState = changed.state;
            if (changed.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                s.running = xrBeginSession(s.session, &begin) == XR_SUCCESS;
            } else if (changed.state == XR_SESSION_STATE_STOPPING) {
                // Balance this frame first: images acquired for it go back, and a begun frame is ended (no layers)
                // before the session ends - else xrBeginFrame / xrEndFrame and acquire / release fall out of step.
                ReleaseAcquired(s);
                EndFrameEmpty(s);
                xrEndSession(s.session), s.running = false, s.frameBegun = false;
            } else if (changed.state == XR_SESSION_STATE_EXITING) { // the user quit from the runtime's menu
                lose = true, why = "the OpenXR runtime ended the session (exiting)";
            } else if (changed.state == XR_SESSION_STATE_LOSS_PENDING) { // headset unplugged / runtime crashed
                lose = true, why = "the OpenXR session was lost (headset disconnected?)";
            }
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (lose) { // release everything that belongs to the session now; the app sees Failed() + LastError and goes flat
        ReleaseAcquired(s);
        if (s.running) { EndFrameEmpty(s), xrEndSession(s.session); }
        s.running = false, s.frameBegun = false;
        StopGazeSampler(s);
        for (auto& h : s.handTrackers) {
            if (h && s.destroyHandTracker) { s.destroyHandTracker(h); }
            h = XR_NULL_HANDLE;
        }
        if (s.bodyTracker && s.destroyBodyTracker) { s.destroyBodyTracker(s.bodyTracker); }
        s.bodyTracker = XR_NULL_HANDLE;
        for (auto* set : {&s.swapchains, &s.insets}) {
            for (auto& sc : *set) {
                if (sc.handle) { xrDestroySwapchain(sc.handle); }
                sc.handle = XR_NULL_HANDLE, sc.acquired = false;
            }
        }
        if (s.session) { xrDestroySession(s.session); }
        s.session = XR_NULL_HANDLE;
        Fail(why, 0);
    }
}

void OpenXrVr::OnRenderThread(IRenderDevice& device) {
    State& s = *m_state;
    if (!s.instance || s.failed) { return; }
    if (!s.session && !CreateSession(device)) { return; }
    PollEvents();
    if (!s.running) { // the session stopped after BeforeRenderThread acquired this frame's images: hand them back (audit F-015)
        ReleaseAcquired(s);
        return;
    }
    if (s.frameBegun) { SubmitFrame(device); }
    BeginNextFrame();
}

/// The eye swapchains follow SetEyeImageSize, the inset ones the inset's size (remade between frames when they change).
template <typename State> // (template: OpenXrVr::State is private)
void FitSwapchains(State& s, const std::array<int, 2>& want, const VrInsetLayer& inset, bool useInset) {
    for (auto& sc : s.swapchains) {
        const int w = want[0] > 0 ? want[0] : s.eyeSize[0], h = want[1] > 0 ? want[1] : s.eyeSize[1];
        if (!sc.acquired && (sc.width != w || sc.height != h)) { MakeSwapchain(s, sc, w, h); }
    }
    for (auto& sc : s.insets) {
        if (useInset && !sc.acquired && inset.size[0] > 0 && (!sc.handle || sc.width != inset.size[0] || sc.height != inset.size[1])) { MakeSwapchain(s, sc, inset.size[0], inset.size[1]); }
    }
}


/// Vulkan: acquire the swapchain images (eyes, and the foveated inset) and have the renderer copy the app's images
/// into them in this frame.
void OpenXrVr::BeforeRenderThread(IRenderDevice& device) {
    State& s = *m_state;
    if (!s.vulkan || !s.session || !s.running || !s.frameBegun || !s.frameState.shouldRender || !s.viewsValid) { return; }
    std::array<TextureId, 2> images;
    std::array<int, 2> want;
    {
        std::lock_guard lock(s.mutex);
        images = s.submitted, s.insetRT = s.inset, want = s.wantEye;
    }
    const VrInsetLayer& inset = s.insetRT;
    const bool useInset = inset.images[0].IsValid() && inset.images[1].IsValid();
    const bool useBase = images[0].IsValid() && images[1].IsValid() && !(useInset && inset.insetOnly);
    if (!useBase && !useInset) { return; }
    FitSwapchains(s, want, inset, useInset);
    bool ok = true;
    auto exportSet = [&](auto& set, const std::array<TextureId, 2>& from) {
        for (int eye = 0; eye < 2; ++eye) {
            auto& sc = set[std::size_t(eye)];
            if (!sc.handle) { ok = false; continue; }
            std::uint32_t index = 0;
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            if (xrAcquireSwapchainImage(sc.handle, &acquire, &index) != XR_SUCCESS) { ok = false; continue; }
            sc.acquired = true; // released in SubmitFrame (or on STOPPING) whatever happens below
            if (index >= sc.vkImages.size()) { ok = false; continue; } // acquired, but not an image we know: no export
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = XR_INFINITE_DURATION;
            if (xrWaitSwapchainImage(sc.handle, &wait) != XR_SUCCESS) { ok = false; continue; } // not ready: don't write it
            NativeImageTarget target;
            target.image = reinterpret_cast<std::uintptr_t>(sc.vkImages[index].image);
            target.width = std::uint32_t(sc.width), target.height = std::uint32_t(sc.height);
            target.layoutAfter = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; // what the compositor expects on release
            ok = device.ExportView(from[std::size_t(eye)], target) && ok;
        }
    };
    if (useBase) { exportSet(s.swapchains, images); }
    if (useInset) { exportSet(s.insets, inset.images); }
    s.exported = ok;
}


/// Copies the app's eye images into the swapchains and ends the XR frame begun last time.
void OpenXrVr::SubmitFrame(IRenderDevice& device) {
    State& s = *m_state;
    std::array<TextureId, 2> images;
    std::array<int, 2> want;
    VrBlendMode mode;
    {
        std::lock_guard lock(s.mutex);
        images = s.submitted, mode = s.mode, want = s.wantEye;
        if (!s.vulkan) { s.insetRT = s.inset; }
    }
    const VrInsetLayer& inset = s.insetRT;
    const bool useInset = inset.images[0].IsValid() && inset.images[1].IsValid();
    const bool useBase = images[0].IsValid() && images[1].IsValid() && !(useInset && inset.insetOnly);
    XrCompositionLayerProjectionView projViews[2]{}, insetViews[2]{};
    const bool canDraw = s.frameState.shouldRender && s.viewsValid;
    bool drawBase = canDraw && useBase, drawInset = canDraw && useInset;
    auto view = [&](XrCompositionLayerProjectionView& v, int eye, const auto& sc, const VrFov* fov) {
        v = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        v.pose = s.views[std::size_t(eye)].pose, v.fov = s.views[std::size_t(eye)].fov;
        if (fov) { v.fov = {fov->left, fov->right, fov->up, fov->down}; }
        if (fov && inset.posed) { // the inset's own camera, turned to the gaze
            const VrPose& q = inset.pose[std::size_t(eye)];
            v.pose.orientation = {q.orientation.x, q.orientation.y, q.orientation.z, q.orientation.w};
            v.pose.position = {q.position.x, q.position.y, q.position.z};
        }
        v.subImage.swapchain = sc.handle;
        v.subImage.imageRect = {{0, 0}, {sc.width, sc.height}};
    };
    if (s.vulkan) { // the copies ran inside the frame (BeforeRenderThread + ExportView): hand the images back
        for (auto* set : {&s.swapchains, &s.insets}) {
            for (auto& sc : *set) {
                if (!sc.acquired) { continue; }
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(sc.handle, &release);
                sc.acquired = false;
            }
        }
        drawBase = drawBase && s.exported, drawInset = drawInset && s.exported;
        s.exported = false;
    }
#if defined(_WIN32)
    if (!s.vulkan && (drawBase || drawInset)) { FitSwapchains(s, want, inset, useInset); }
    // The GL renderer draws 3D views upside down (row 0 = top, for the 2D pipeline); GL swapchain images want row 0 at
    // the bottom: blit flipped. sRGB conversion off: the bytes are already display-encoded.
    auto glCopy = [&](auto& set, const std::array<TextureId, 2>& from) {
        for (int eye = 0; eye < 2; ++eye) {
            auto& sc = set[std::size_t(eye)];
            const std::uint64_t source = device.NativeTexture(from[std::size_t(eye)]);
            if (!source || !sc.handle) { return false; }
            std::uint32_t index = 0;
            XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            if (xrAcquireSwapchainImage(sc.handle, &acquire, &index) != XR_SUCCESS) { return false; } // audit F-014
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = XR_INFINITE_DURATION;
            if (index >= sc.images.size() || xrWaitSwapchainImage(sc.handle, &wait) != XR_SUCCESS) { // acquired: always hand it back
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(sc.handle, &release);
                return false;
            }
            GlBlit& b = s.blit;
            glDisable(kGlFramebufferSrgb);
            b.bindFramebuffer(kGlReadFramebuffer, b.readFbo);
            b.framebufferTexture2D(kGlReadFramebuffer, kGlColorAttachment0, kGlTexture2D, unsigned(source), 0);
            b.bindFramebuffer(kGlDrawFramebuffer, b.drawFbo);
            b.framebufferTexture2D(kGlDrawFramebuffer, kGlColorAttachment0, kGlTexture2D, sc.images[index].image, 0);
            b.blitFramebuffer(0, 0, sc.width, sc.height, 0, sc.height, sc.width, 0, kGlColorBufferBit, kGlNearest);
            b.bindFramebuffer(kGlReadFramebuffer, 0), b.bindFramebuffer(kGlDrawFramebuffer, 0);
            XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            xrReleaseSwapchainImage(sc.handle, &release);
        }
        return true;
    };
    if (!s.vulkan) {
        if (drawBase) { drawBase = glCopy(s.swapchains, images); }
        if (drawInset) { drawInset = glCopy(s.insets, inset.images); }
    }
#else
    (void)device, (void)want;
    drawBase = drawBase && s.vulkan, drawInset = drawInset && s.vulkan;
#endif
    for (int eye = 0; eye < 2; ++eye) {
        view(projViews[eye], eye, s.swapchains[std::size_t(eye)], nullptr);
        view(insetViews[eye], eye, s.insets[std::size_t(eye)], &inset.fov[std::size_t(eye)]);
    }
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION}, insetLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    layer.space = s.stage, layer.viewCount = 2, layer.views = projViews;
    insetLayer.space = s.stage, insetLayer.viewCount = 2, insetLayer.views = insetViews; // (its narrower fov: the compositor places it over the eyes)
    if (mode != VrBlendMode::Opaque) { layer.layerFlags = insetLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; }
    const XrCompositionLayerBaseHeader* layers[2];
    std::uint32_t count = 0;
    if (drawBase) { layers[count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer); }
    if (drawInset) { layers[count++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&insetLayer); }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = s.frameState.predictedDisplayTime;
    end.environmentBlendMode = mode == VrBlendMode::AlphaBlend ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND
                               : mode == VrBlendMode::Additive ? XR_ENVIRONMENT_BLEND_MODE_ADDITIVE
                                                               : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    end.layerCount = count, end.layers = layers;
    xrEndFrame(s.session, &end);
    s.frameBegun = false;
}

/// Waits for the next frame, begins it and publishes its predicted poses for the main thread.
void OpenXrVr::BeginNextFrame() {
    State& s = *m_state;
    XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
    s.frameState = {XR_TYPE_FRAME_STATE};
    if (xrWaitFrame(s.session, &wait, &s.frameState) != XR_SUCCESS) { return; }
    XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(s.session, &begin))) { return; }
    s.frameBegun = true;
    const XrTime t = s.frameState.predictedDisplayTime;

    XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
    locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, locate.displayTime = t, locate.space = s.stage;
    XrViewState viewState{XR_TYPE_VIEW_STATE};
    std::uint32_t n = 0;
    s.views = {XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};
    const bool located = xrLocateViews(s.session, &locate, &viewState, 2, &n, s.views.data()) == XR_SUCCESS &&
                         (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);

    VrFrame frame;
    frame.shouldRender = s.frameState.shouldRender == XR_TRUE && located;
    s.viewsValid = located; // (no valid views: end the frame with no layers)
    frame.predictedSeconds = double(t) * 1e-9;
    frame.focused = s.sessionState == XR_SESSION_STATE_FOCUSED;
    if (s.recenterAt && t >= s.recenterAt) { frame.recentered = true, s.recenterAt = 0; } // poses are in the new space from here
    for (int eye = 0; eye < 2; ++eye) {
        const XrView& v = s.views[std::size_t(eye)];
        frame.eyes[std::size_t(eye)] = {ToPose(v.pose), {v.fov.angleLeft, v.fov.angleRight, v.fov.angleUp, v.fov.angleDown}};
    }
    XrSpaceLocation headLoc{XR_TYPE_SPACE_LOCATION};
    if (xrLocateSpace(s.head, s.stage, t, &headLoc) == XR_SUCCESS) { frame.head = ToPose(headLoc.pose); }
    s.latestTime = t;
    StartGazeSampler(s);

    std::array<VrController, 2> controllers{};
    std::array<VrHandSkeleton, 2> hands{};
    VrEyes eyes;
    std::vector<VrTracker>& trackers = s.trackers; // render-thread scratch; published under the lock below
    std::vector<VrTracker> published;
    if (s.actionSet && frame.focused) { // actions only mean something while focused (VISIBLE: a system overlay has the input)
        XrActiveActionSet active{s.actionSet, XR_NULL_PATH};
        XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
        sync.countActiveActionSets = 1, sync.activeActionSets = &active;
        xrSyncActions(s.session, &sync);
        for (int h = 0; h < 2; ++h) {
            VrController& c = controllers[std::size_t(h)];
            XrSpaceLocation grip{XR_TYPE_SPACE_LOCATION}, aim{XR_TYPE_SPACE_LOCATION};
            if (xrLocateSpace(s.gripSpaces[std::size_t(h)], s.stage, t, &grip) == XR_SUCCESS &&
                (grip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                c.active = true, c.grip = ToPose(grip.pose);
            }
            if (xrLocateSpace(s.aimSpaces[std::size_t(h)], s.stage, t, &aim) == XR_SUCCESS) { c.aim = ToPose(aim.pose); }
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
            get.subactionPath = s.handPaths[std::size_t(h)];
            XrActionStateFloat f{XR_TYPE_ACTION_STATE_FLOAT};
            get.action = s.trigger, xrGetActionStateFloat(s.session, &get, &f), c.trigger = f.currentState;
            get.action = s.squeeze, xrGetActionStateFloat(s.session, &get, &f), c.squeeze = f.currentState;
            XrActionStateVector2f v{XR_TYPE_ACTION_STATE_VECTOR2F};
            get.action = s.stick, xrGetActionStateVector2f(s.session, &get, &v), c.stick = {v.currentState.x, v.currentState.y};
            auto button = [&](XrAction a, std::uint32_t bit) {
                XrActionStateBoolean b{XR_TYPE_ACTION_STATE_BOOLEAN};
                get.action = a;
                if (xrGetActionStateBoolean(s.session, &get, &b) == XR_SUCCESS && b.currentState) { c.buttons |= bit; }
            };
            button(s.buttonA, kVrButtonA), button(s.buttonB, kVrButtonB), button(s.stickClick, kVrButtonStick), button(s.menu, kVrButtonMenu);
        }
        trackers.clear();
        for (std::size_t i = 0; i < s.trackerSpaces.size(); ++i) { // a role with nothing assigned stays inactive: skipped
            XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};
            get.action = s.trackerPose, get.subactionPath = s.trackerPaths[i];
            XrActionStatePose state{XR_TYPE_ACTION_STATE_POSE};
            if (!s.trackerSpaces[i] || xrGetActionStatePose(s.session, &get, &state) != XR_SUCCESS || !state.isActive) { continue; }
            XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            loc.next = &velocity;
            VrTracker tracker;
            tracker.id = std::uint32_t(i + 1), tracker.role = s.trackerRoles[i];
            char path[XR_MAX_PATH_LENGTH];
            std::uint32_t n = 0;
            if (xrPathToString(s.instance, s.trackerPaths[i], sizeof(path), &n, path) == XR_SUCCESS) { // "/user/vive_tracker_htcx/role/waist" -> "waist"
                const char* role = std::strrchr(path, '/');
                std::strncpy(tracker.name.data(), role ? role + 1 : path, tracker.name.size() - 1);
            }
            if (xrLocateSpace(s.trackerSpaces[i], s.stage, t, &loc) == XR_SUCCESS && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                tracker.active = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0, tracker.pose = ToPose(loc.pose);
                if (velocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) { tracker.velocity = {velocity.linearVelocity.x, velocity.linearVelocity.y, velocity.linearVelocity.z}; }
                trackers.push_back(tracker);
            }
        }
        if (s.gazeSpace) {
            XrEyeGazeSampleTimeEXT sample{XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
            XrSpaceLocation g{XR_TYPE_SPACE_LOCATION};
            g.next = &sample;
            if (xrLocateSpace(s.gazeSpace, s.stage, t, &g) == XR_SUCCESS && (g.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                VrPose gaze = ToPose(g.pose);
                const bool old = sample.time > 0 && sample.time < t;
                eyes.sampleAgeMs = old ? float(double(t - sample.time) * 1e-6) : 0.0f;
                eyes.sampleTime = sample.time > 0 ? double(sample.time) * 1e-9 : 0.0;
                // The eye-in-head part is from sample.time, combined with the head at t: during a head turn the gaze swings
                // with the head until a new sample arrives. Take the head's rotation since the sample back out (a held gaze
                // stays on its world point - the vestibulo-ocular reflex keeps it there).
                if (s.gazeCompensation && old && s.head && eyes.sampleAgeMs < 200.0f) {
                    XrSpaceLocation now{XR_TYPE_SPACE_LOCATION}, then{XR_TYPE_SPACE_LOCATION};
                    if (xrLocateSpace(s.head, s.stage, t, &now) == XR_SUCCESS && xrLocateSpace(s.head, s.stage, sample.time, &then) == XR_SUCCESS &&
                        (now.locationFlags & then.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                        gaze.orientation = (ToPose(then.pose).orientation * ToPose(now.pose).orientation.Conjugate()) * gaze.orientation;
                    }
                }
                eyes.active = true, eyes.gaze = gaze, eyes.eye = {gaze, gaze};
                s.lastGaze = eyes, s.lastGazeTime = t;
            } else if (s.lastGaze.active && t - s.lastGazeTime < 300000000) { // a blink or a dropped sample: hold the last gaze for 0.3 s
                eyes = s.lastGaze;
            }
        }
    }
    for (int h = 0; h < 2 && s.locateHandJoints; ++h) {
        if (!s.handTrackers[std::size_t(h)]) { continue; }
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        locations.jointCount = XR_HAND_JOINT_COUNT_EXT, locations.jointLocations = joints;
        XrHandJointsLocateInfoEXT info{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        info.baseSpace = s.stage, info.time = t;
        if (s.locateHandJoints(s.handTrackers[std::size_t(h)], &info, &locations) == XR_SUCCESS && locations.isActive) {
            VrHandSkeleton& hand = hands[std::size_t(h)];
            hand.active = (joints[XR_HAND_JOINT_WRIST_EXT].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
            for (std::size_t j = 0; j < kVrHandJoints; ++j) { // an untracked joint is invalidated (radius 0), never frozen
                const bool valid = (joints[j].locationFlags & (XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) ==
                                   (XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
                hand.joints[j] = valid ? ToPose(joints[j].pose) : VrPose{}, hand.radii[j] = valid ? joints[j].radius : 0.0f;
            }
        }
    }
    VrBody runtimeBody; // XR_FB_body_tracking: upper body (the default joint set has no legs)
    if (s.bodyTracker && s.locateBodyJoints) {
        XrBodyJointLocationFB joints[XR_BODY_JOINT_COUNT_FB];
        XrBodyJointLocationsFB locations{XR_TYPE_BODY_JOINT_LOCATIONS_FB};
        locations.jointCount = XR_BODY_JOINT_COUNT_FB, locations.jointLocations = joints;
        XrBodyJointsLocateInfoFB info{XR_TYPE_BODY_JOINTS_LOCATE_INFO_FB};
        info.baseSpace = s.stage, info.time = t;
        if (s.locateBodyJoints(s.bodyTracker, &info, &locations) == XR_SUCCESS && locations.isActive) {
            static constexpr std::pair<VrBodyJoint, int> kMap[] = {
                {VrBodyJoint::Hips, XR_BODY_JOINT_HIPS_FB}, {VrBodyJoint::Spine, XR_BODY_JOINT_SPINE_LOWER_FB},
                {VrBodyJoint::Chest, XR_BODY_JOINT_SPINE_UPPER_FB}, {VrBodyJoint::UpperChest, XR_BODY_JOINT_CHEST_FB},
                {VrBodyJoint::Neck, XR_BODY_JOINT_NECK_FB}, {VrBodyJoint::Head, XR_BODY_JOINT_HEAD_FB},
                {VrBodyJoint::LeftShoulder, XR_BODY_JOINT_LEFT_SHOULDER_FB}, {VrBodyJoint::LeftUpperArm, XR_BODY_JOINT_LEFT_ARM_UPPER_FB},
                {VrBodyJoint::LeftLowerArm, XR_BODY_JOINT_LEFT_ARM_LOWER_FB}, {VrBodyJoint::LeftHand, XR_BODY_JOINT_LEFT_HAND_WRIST_FB},
                {VrBodyJoint::RightShoulder, XR_BODY_JOINT_RIGHT_SHOULDER_FB}, {VrBodyJoint::RightUpperArm, XR_BODY_JOINT_RIGHT_ARM_UPPER_FB},
                {VrBodyJoint::RightLowerArm, XR_BODY_JOINT_RIGHT_ARM_LOWER_FB}, {VrBodyJoint::RightHand, XR_BODY_JOINT_RIGHT_HAND_WRIST_FB},
            };
            runtimeBody.source = VrBodySource::Runtime;
            for (const auto& [ours, theirs] : kMap) {
                const XrBodyJointLocationFB& j = joints[theirs];
                if (j.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) {
                    runtimeBody.joints[std::size_t(ours)] = ToPose(j.pose);
                    runtimeBody.tracked[std::size_t(ours)] = (j.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0;
                }
            }
        }
    }
    published = trackers;
    std::lock_guard lock(s.mutex);
    s.frame = frame, s.controllers = controllers, s.hands = hands, s.eyes = eyes;
    s.trackersShared.swap(published);
    s.runtimeBody = runtimeBody;
}

// ---- main thread ---------------------------------------------------------------------------------------------

bool OpenXrVr::Available() const { return m_state->instance && m_state->system != XR_NULL_SYSTEM_ID && !m_state->failed; }
bool OpenXrVr::Presenting() const { return m_state->session && m_state->running && !m_state->failed; }

std::array<int, 2> OpenXrVr::RecommendedEyeSize() const { return m_state->eyeSize; }

VrSystemInfo OpenXrVr::Info() const {
    const State& s = *m_state;
    VrSystemInfo info;
    info.runtime = s.runtimeName, info.system = s.systemName, info.vendorId = s.vendorId;
    info.handTracking = s.handExt, info.eyeTracking = s.eyeGazeSupported, info.bodyTracking = s.bodySupported;
    info.passthrough = Supports(VrBlendMode::AlphaBlend);
    return info;
}

VrControllerModel OpenXrVr::ControllerModel(VrHand hand) const {
    State& s = *m_state;
    if (!s.session) { return {}; }
    XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
    if (xrGetCurrentInteractionProfile(s.session, s.handPaths[hand == VrHand::Left ? 0 : 1], &state) != XR_SUCCESS || !state.interactionProfile) { return {}; }
    char buffer[XR_MAX_PATH_LENGTH];
    std::uint32_t length = 0;
    xrPathToString(s.instance, state.interactionProfile, sizeof buffer, &length, buffer);
    m_profile[hand == VrHand::Left ? 0 : 1] = std::string(buffer, length ? length - 1 : 0);
    return {m_profile[hand == VrHand::Left ? 0 : 1], {}};
}

bool OpenXrVr::Supports(VrBlendMode mode) const {
    const XrEnvironmentBlendMode want = mode == VrBlendMode::AlphaBlend ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND
                                        : mode == VrBlendMode::Additive ? XR_ENVIRONMENT_BLEND_MODE_ADDITIVE
                                                                        : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    for (XrEnvironmentBlendMode m : m_state->blendModes) {
        if (m == want) { return true; }
    }
    return false;
}

bool OpenXrVr::SetBlendMode(VrBlendMode mode) {
    if (!Supports(mode)) { return false; }
    std::lock_guard lock(m_state->mutex);
    m_state->mode = mode;
    return true;
}

VrBlendMode OpenXrVr::BlendMode() const {
    std::lock_guard lock(m_state->mutex);
    return m_state->mode;
}

VrFrame OpenXrVr::BeginFrame() {
    std::lock_guard lock(m_state->mutex);
    m_trackers = m_state->trackersShared; // Trackers() spans this copy until the next BeginFrame
    return m_state->frame;
}

void OpenXrVr::EndFrame(std::span<const TextureId> eyeImages) {
    std::lock_guard lock(m_state->mutex);
    m_state->submitted = {};
    for (std::size_t i = 0; i < eyeImages.size() && i < 2; ++i) { m_state->submitted[i] = eyeImages[i]; }
    m_state->inset = m_pendingInset, m_pendingInset = {}; // (an inset is for one frame: set it again for the next)
}

void OpenXrVr::SetEyeImageSize(std::array<int, 2> size) {
    std::lock_guard lock(m_state->mutex);
    m_state->wantEye = size;
}

std::size_t OpenXrVr::TakeGazeSamples(std::span<VrGazeSample> out) {
    State& s = *m_state;
    std::lock_guard lock(s.gazeMutex);
    const std::size_t n = std::min(out.size(), s.gazeRing.size());
    std::copy(s.gazeRing.end() - std::ptrdiff_t(n), s.gazeRing.end(), out.begin()); // (the newest n, oldest first)
    s.gazeRing.clear();
    return n;
}

bool OpenXrVr::SetInsetLayer(const VrInsetLayer& inset) {
    m_pendingInset = inset;
    return true;
}

void OpenXrVr::SetGazeCompensation(bool on) {
    std::lock_guard lock(m_state->mutex);
    m_state->gazeCompensation = on;
}

VrController OpenXrVr::Controller(VrHand hand) const {
    std::lock_guard lock(m_state->mutex);
    return m_state->controllers[hand == VrHand::Left ? 0 : 1];
}

VrHandSkeleton OpenXrVr::HandSkeleton(VrHand hand) const {
    std::lock_guard lock(m_state->mutex);
    return m_state->hands[hand == VrHand::Left ? 0 : 1];
}

VrBody OpenXrVr::Body() const {
    VrFrame frame;
    std::array<VrController, 2> c;
    {
        std::lock_guard lock(m_state->mutex);
        frame = m_state->frame, c = m_state->controllers;
    }
    VrBody runtime;
    {
        std::lock_guard lock(m_state->mutex);
        runtime = m_state->runtimeBody;
    }
    VrBody body = SolveBody(frame.head, c[0].active ? &c[0].grip : nullptr, c[1].active ? &c[1].grip : nullptr, m_trackers, m_height);
    if (runtime.source == VrBodySource::Runtime) { // the runtime's upper body over the solved one; legs stay solved
        for (std::size_t j = 0; j < kVrBodyJoints; ++j) {
            if (runtime.tracked[j]) { body.joints[j] = runtime.joints[j], body.tracked[j] = true; }
        }
        body.source = VrBodySource::Runtime;
    }
    return body;
}

VrEyes OpenXrVr::Eyes() const {
    std::lock_guard lock(m_state->mutex);
    return m_state->eyes;
}

} // namespace macro
