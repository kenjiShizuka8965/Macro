#pragma once
// VR subsystem interface: head and eye poses, controllers, frame pacing and submission to a headset.
// Backends (modules/vr): a desktop simulator now; OpenXR (Quest via Link / standalone, SteamVR, Vision Pro via its
// own runtime later). AR is mixed reality on a VR headset: the passthrough camera image behind the scene
// (VrBlendMode::AlphaBlend; the views clear to alpha 0), optionally with the headset's environment depth for
// occlusion. Rendering stays with IRenderer3D: one view per eye (RecordEyes below).

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "macro/core/Math.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/render/RenderIds.hpp"

namespace macro {

class IRenderDevice;

/// How the headset combines the app's image with the world.
enum class VrBlendMode : std::uint8_t {
    Opaque,     ///< VR: the app's image only
    AlphaBlend, ///< AR on a VR headset (Quest passthrough, Vision Pro): camera image where the app's alpha < 1
    Additive,   ///< see-through displays (HoloLens-style): black is transparent
};

/// A tracked pose in the stage space (metres, y up, -z forward).
struct VrPose {
    Vec3 position{};
    Quat orientation{};
    Mat4 Matrix() const noexcept { return Mat4::Translation(position) * Mat4::Rotation(orientation); }
    Mat4 View() const noexcept { return Matrix().Inverse(); }
};

/// A field of view as angles from the view direction (radians; left and down negative). Headsets give asymmetric ones.
struct VrFov {
    float left = -0.8f, right = 0.8f, up = 0.8f, down = -0.8f;
};

/// Projection for a field of view, depth 0..1 like Camera3D's (Render3D's BeginView with matrices takes it).
inline Mat4 ProjectionFromFov(const VrFov& fov, float zNear, float zFar) noexcept {
    const float l = std::tan(fov.left), r = std::tan(fov.right), u = std::tan(fov.up), d = std::tan(fov.down);
    Mat4 m = Mat4::Perspective(1.0f, 1.0f, zNear, zFar); // depth terms
    m.m[0][0] = 2.0f / (r - l), m.m[1][1] = 2.0f / (u - d);
    m.m[2][0] = (r + l) / (r - l), m.m[2][1] = (u + d) / (u - d);
    return m;
}

struct VrEye {
    VrPose pose;
    VrFov fov;
};

struct VrFrame {
    bool shouldRender = false; ///< false while the headset is off or the app is hidden: skip drawing, still EndFrame
    VrPose head;
    std::array<VrEye, 2> eyes{}; ///< 0 = left, 1 = right
    double predictedSeconds = 0; ///< when the frame will be shown (animate to this time)
    /// The app has input focus (OpenXR FOCUSED). Visible but not focused (a system menu on top): keep drawing,
    /// ignore controller input - controllers report inactive then.
    bool focused = true;
    /// The play space was re-centred (the user held the system button): poses jumped. Set on the first frame whose
    /// poses are in the new space - reset smoothing, reposition the player rig, re-anchor UI.
    bool recentered = false;
};

enum class VrHand : std::uint8_t { Left, Right };

struct VrController {
    bool active = false; ///< tracked this frame
    VrPose grip, aim;    ///< where the hand holds it; the pointing ray (-z of aim)
    float trigger = 0, squeeze = 0;
    Vec2 stick{};
    std::uint32_t buttons = 0; ///< VrButton bits
};
enum VrButton : std::uint32_t { kVrButtonA = 1, kVrButtonB = 2, kVrButtonStick = 4, kVrButtonMenu = 8 };

/// What a tracker (Vive / Tundra / SlimeVR...; OpenXR's tracker role paths) is attached to. Body roles feed SolveBody;
/// the others are environment trackers: things in the room the app follows (a prop or tool in the hand, a mixed
/// reality capture camera, a chair or table, a keyboard), each with its own pose.
enum class VrTrackerRole : std::uint8_t {
    Waist, Chest, LeftFoot, RightFoot, LeftKnee, RightKnee, LeftElbow, RightElbow, LeftShoulder, RightShoulder,
    LeftWrist, RightWrist,                          // body
    Camera, Keyboard, Prop, Furniture, Other,       // environment
};
inline constexpr bool IsBodyRole(VrTrackerRole r) noexcept { return r <= VrTrackerRole::RightWrist; }

struct VrTracker {
    std::uint32_t id = 0; ///< stable while connected
    VrTrackerRole role = VrTrackerRole::Other;
    std::array<char, 32> name{}; ///< the runtime's serial or the user's label ("bat", "desk")
    bool active = false;  ///< tracked this frame
    VrPose pose;
    Vec3 velocity{};
};

/// Humanoid body joints (the VRM / Unity humanoid set, so a glTF avatar's skin can be driven by name).
enum class VrBodyJoint : std::uint8_t {
    Hips, Spine, Chest, UpperChest, Neck, Head,
    LeftShoulder, LeftUpperArm, LeftLowerArm, LeftHand,
    RightShoulder, RightUpperArm, RightLowerArm, RightHand,
    LeftUpperLeg, LeftLowerLeg, LeftFoot, LeftToes,
    RightUpperLeg, RightLowerLeg, RightFoot, RightToes,
    Count,
};
inline constexpr std::size_t kVrBodyJoints = std::size_t(VrBodyJoint::Count);

/// Where a body pose came from: the runtime's body tracking (Quest's inside-out body tracking), solved from
/// trackers + head + hands (IK), or guessed from head and hands only (upper body + inferred legs).
enum class VrBodySource : std::uint8_t { None, Runtime, Trackers, Inferred };

struct VrBody {
    VrBodySource source = VrBodySource::None;
    std::array<VrPose, kVrBodyJoints> joints{};      ///< stage space
    std::array<bool, kVrBodyJoints> tracked{};       ///< measured (true) or filled in (false)
    float height = 1.75f;                            ///< the user's standing height (calibration), metres
    const VrPose& operator[](VrBodyJoint j) const { return joints[std::size_t(j)]; }
};

/// Articulated hand (OpenXR XR_EXT_hand_tracking's 26 joints: palm, wrist, then thumb..little from the base).
inline constexpr std::size_t kVrHandJoints = 26;
struct VrHandSkeleton {
    bool active = false;
    std::array<VrPose, kVrHandJoints> joints{};
    std::array<float, kVrHandJoints> radii{}; ///< metres; 0 = this joint is not tracked this frame (pose invalid)
};

/// Eye tracking (OpenXR: XR_EXT_eye_gaze_interaction for the gaze; vendor extensions for per-eye data). Poses in
/// stage space; the gaze looks along -z. Uses: foveated rendering, gaze UI, avatar eyes.
struct VrEyes {
    bool active = false;
    VrPose gaze;                       ///< combined (cyclopean) gaze
    std::array<VrPose, 2> eye{};       ///< per eye when the runtime gives them (else both = gaze)
    std::array<float, 2> openness{1, 1};
    std::array<float, 2> pupilMillimetres{};
    float sampleAgeMs = 0;             ///< how old the eye sample is at the predicted display time (0: unknown)
    double sampleTime = 0;             ///< the sample's time in seconds (runtime clock; 0: unknown): a new value = a fresh sample
};

/// One eye-tracker sample: when it was taken and where the gaze pointed (stage space, the head pose of that moment).
struct VrGazeSample {
    double time = 0;   ///< seconds, runtime clock (VrEyes::sampleTime's)
    Vec3 origin{}, direction{0, 0, -1};
};

/// Foveated rendering with layers: per eye a second image covering only `fov` (a window inside the eye's view, around
/// the gaze) at full pixel density, drawn by the runtime over the (lower resolution) eye images. With `insetOnly` the
/// eye images are left out: only the window around the gaze is shown (a "foveated only" demonstration).
struct VrInsetLayer {
    std::array<TextureId, 2> images{}; ///< invalid: no inset this frame
    std::array<VrFov, 2> fov{};
    std::array<int, 2> size{};         ///< the images' pixel size
    /// With `posed`: each inset is its own camera looking along the gaze (pose: the eye's position, turned to the gaze;
    /// fov symmetric) - a small view tangent to the sphere of directions at the gaze, so the window keeps its angular
    /// size and shape anywhere in the field of view (a window cut from the eye's flat image plane stretches away from
    /// the centre). Without: the window is a part of the eye's own image plane (fov inside the eye's).
    std::array<VrPose, 2> pose{};
    bool posed = false;
    bool insetOnly = false;
};

/// Face expressions as the 52 ARKit blendshapes (the common avatar standard: glTF / VRM morph targets match by these
/// names). OpenXR backends map XR_FB_face_tracking2, XR_HTC_facial_tracking or Pico's sets onto them.
enum class VrFaceShape : std::uint8_t {
    EyeBlinkLeft, EyeLookDownLeft, EyeLookInLeft, EyeLookOutLeft, EyeLookUpLeft, EyeSquintLeft, EyeWideLeft,
    EyeBlinkRight, EyeLookDownRight, EyeLookInRight, EyeLookOutRight, EyeLookUpRight, EyeSquintRight, EyeWideRight,
    JawForward, JawLeft, JawRight, JawOpen,
    MouthClose, MouthFunnel, MouthPucker, MouthLeft, MouthRight, MouthSmileLeft, MouthSmileRight, MouthFrownLeft,
    MouthFrownRight, MouthDimpleLeft, MouthDimpleRight, MouthStretchLeft, MouthStretchRight, MouthRollLower,
    MouthRollUpper, MouthShrugLower, MouthShrugUpper, MouthPressLeft, MouthPressRight, MouthLowerDownLeft,
    MouthLowerDownRight, MouthUpperUpLeft, MouthUpperUpRight,
    BrowDownLeft, BrowDownRight, BrowInnerUp, BrowOuterUpLeft, BrowOuterUpRight,
    CheekPuff, CheekSquintLeft, CheekSquintRight, NoseSneerLeft, NoseSneerRight, TongueOut,
    Count,
};
inline constexpr std::size_t kVrFaceShapes = std::size_t(VrFaceShape::Count);
/// The ARKit name of a shape ("jawOpen"), for matching morph targets.
std::string_view FaceShapeName(VrFaceShape shape);

struct VrFace {
    bool active = false;
    bool upperTracked = false, lowerTracked = false; ///< eyes/brows and mouth/jaw are separate sensors on some headsets
    std::array<float, kVrFaceShapes> weights{};      ///< 0..1
    float operator[](VrFaceShape s) const { return weights[std::size_t(s)]; }
};

/// The headset as the runtime describes it (OpenXR: xrGetSystemProperties + the view configuration).
struct VrSystemInfo {
    std::string_view runtime;         ///< "Oculus", "SteamVR/OpenXR", "Monado", "simulator"
    std::string_view system;          ///< headset name ("Meta Quest 3")
    std::uint32_t vendorId = 0;
    float refreshRate = 90.0f;        ///< Hz
    bool handTracking = false, bodyTracking = false, passthrough = false, environmentDepth = false;
    bool eyeTracking = false, faceTracking = false;
};

/// A controller's 3D model: glTF (binary) from the runtime when it has one (XR_FB_render_model,
/// XR_MSFT_controller_model), else empty: the app picks a bundled model by `profile` (the interaction profile path,
/// "/interaction_profiles/oculus/touch_controller"; WebXR input profiles has glTF models for most) or a generic one.
struct VrControllerModel {
    std::string_view profile;
    std::span<const std::byte> glb;
};

class IVrSystem {
public:
    virtual ~IVrSystem() = default;
    virtual std::string_view BackendName() const = 0;
    virtual VrSystemInfo Info() const = 0;
    /// The controller in `hand` (its profile changes when the user swaps controllers or puts them down for hands).
    virtual VrControllerModel ControllerModel(VrHand hand) const = 0;
    /// A headset (or the simulator) is there.
    virtual bool Available() const = 0;
    /// A session is running on a real headset: the user is looking at it, not at the desktop window, so the engine
    /// must not slow down when that window loses focus (the background frame cap held VR at 15 fps).
    virtual bool Presenting() const { return false; }
    /// Pixel size per eye that the runtime recommends (render targets for RecordEyes).
    virtual std::array<int, 2> RecommendedEyeSize() const = 0;
    virtual bool Supports(VrBlendMode mode) const = 0;
    /// Opaque for VR, AlphaBlend for passthrough AR; false (unchanged) when not supported.
    virtual bool SetBlendMode(VrBlendMode mode) = 0;
    virtual VrBlendMode BlendMode() const = 0;
    /// Waits for the headset's next frame and predicts the poses for when it is shown.
    virtual VrFrame BeginFrame() = 0;
    /// Hands the eyes' images (render targets, left then right) to the headset; empty = nothing drawn this frame.
    virtual void EndFrame(std::span<const TextureId> eyeImages) = 0;
    /// The eye images' pixel size, when not RecommendedEyeSize (the headset's buffers are sized to match: no rescale).
    virtual void SetEyeImageSize(std::array<int, 2> size) { (void)size; }
    /// The foveated inset for the next EndFrame (VrInsetLayer); call each frame it is wanted. False: not supported.
    virtual bool SetInsetLayer(const VrInsetLayer& inset) { (void)inset; return false; }
    /// Eye-tracker latency compensation: the gaze's eye-in-head part is old (sampleAgeMs); with this on, the head's
    /// rotation since the sample is taken back out, so a gaze held on a world point stays on it while the head turns.
    virtual void SetGazeCompensation(bool on) { (void)on; }
    /// Every eye sample since the last call, oldest first (a thread polls the tracker faster than frames come: the
    /// tracker may run at 115-250 Hz while frames are 72-120). Each is put in stage space with the head pose of its own
    /// moment. Returns how many were written into `out`; 0 where the backend has no sampler.
    virtual std::size_t TakeGazeSamples(std::span<VrGazeSample> out) { (void)out; return 0; }
    virtual VrController Controller(VrHand hand) const = 0;
    /// Hands tracked without controllers (camera hand tracking); inactive when unavailable.
    virtual VrHandSkeleton HandSkeleton(VrHand hand) const = 0;
    /// Every tracker the runtime knows, body and environment (connected or not; check active, IsBodyRole).
    virtual std::span<const VrTracker> Trackers() const = 0;
    /// The body pose for this frame: the runtime's body tracking when it has it, else solved from the trackers.
    virtual VrBody Body() const = 0;
    virtual VrEyes Eyes() const = 0;
    virtual VrFace Face() const = 0;
    /// The VR module calls this on the render thread after each frame was drawn, with the device's context current
    /// (IRenderHooks): the backend copies the submitted eye images into the headset and paces the next frame.
    virtual void OnRenderThread(IRenderDevice& device) { (void)device; }
    /// Same thread, before the frame is drawn (Vulkan: the eye images are copied inside the frame, so the headset's
    /// images are acquired and handed to IRenderDevice::ExportView here).
    virtual void BeforeRenderThread(IRenderDevice& device) { (void)device; }
};

/// Solves a body from what is tracked: head (always), hands (controller grips; null = not held), and any full-body
/// trackers (waist, feet, knees, elbows, chest...). Missing joints are placed from standard body proportions of
/// `height`; knees and elbows come from two-bone IK (bending forward / down and out) unless a tracker gives them.
/// Orientation: hips and chest from their trackers or the head's yaw; hands and feet from their trackers; the rest
/// follow the body's yaw (enough for avatars; per-bone twist is TODO).
VrBody SolveBody(const VrPose& head, const VrPose* leftHand, const VrPose* rightHand, std::span<const VrTracker> trackers, float height);

/// Two-bone IK: the middle joint (elbow, knee) for a chain from `root` to `target` with bone lengths a and b, bending
/// towards `pole` (a point). The target is clamped to the chain's reach.
Vec3 TwoBoneMiddle(Vec3 root, Vec3 target, float a, float b, Vec3 pole);

/// Records both eyes of a frame with `renderer` (IRenderer3D or anything with its BeginView/EndView):
/// draw(eyeIndex, viewProjection) submits the eye's draws (e.g. Scene3D::Draw(renderer, viewProjection)).
/// In AlphaBlend mode the clear's alpha is forced to 0 so the passthrough shows where nothing is drawn.
template <typename Renderer, typename Fn>
void RecordEyes(Renderer& renderer, const VrFrame& frame, VrBlendMode mode, std::span<const TextureId, 2> targets, float zNear,
                float zFar, Color clear, Fn&& draw) {
    if (mode != VrBlendMode::Opaque) { clear.a = 0.0f; }
    for (int eye = 0; eye < 2; ++eye) {
        const Mat4 view = frame.eyes[std::size_t(eye)].pose.View();
        const Mat4 projection = ProjectionFromFov(frame.eyes[std::size_t(eye)].fov, zNear, zFar);
        renderer.BeginView(targets[std::size_t(eye)], view, projection, clear);
        draw(eye, projection * view);
        renderer.EndView();
    }
}

} // namespace macro
