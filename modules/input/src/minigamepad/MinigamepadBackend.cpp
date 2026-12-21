// minigamepad backend for IGamepadBackend (XInput/DirectInput, evdev, IOKit, Web Gamepad API).
// Rumble: XInput pads on Windows (XInputSetState), force-feedback (FF_RUMBLE) on Linux. Motion: Linux exposes a
// DualSense / DualShock 4 / Switch controller's IMU as a second evdev device ("... Motion Sensors", same unique id),
// read here beside the pad.
#include <array>
#include <cstring>
#include <cstdio>
#include <string>
#include "macro/input/IGamepadBackend.hpp"
#define MG_NATIVE // expose struct layouts (mg_gamepads, mg_gamepad)
/* Plain external functions. Left undefined, the header declares everything `inline`, and MSVC then emits no
   symbols for C code (unresolved externals); clang happened to. Must match in the .c and the .cpp that include it. */
#define MG_API
#include "minigamepad.h"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace macro {
namespace {

GamepadButton Translate(mg_button b, bool& ok) {
    ok = true;
    switch (b) {
        case MG_BUTTON_SOUTH: return GamepadButton::South;
        case MG_BUTTON_EAST: return GamepadButton::East;
        case MG_BUTTON_WEST: return GamepadButton::West;
        case MG_BUTTON_NORTH: return GamepadButton::North;
        case MG_BUTTON_LEFT_SHOULDER: return GamepadButton::LeftShoulder;
        case MG_BUTTON_RIGHT_SHOULDER: return GamepadButton::RightShoulder;
        case MG_BUTTON_BACK: return GamepadButton::Back;
        case MG_BUTTON_START: return GamepadButton::Start;
        case MG_BUTTON_GUIDE: return GamepadButton::Guide;
        case MG_BUTTON_LEFT_STICK: return GamepadButton::LeftStick;
        case MG_BUTTON_RIGHT_STICK: return GamepadButton::RightStick;
        case MG_BUTTON_DPAD_UP: return GamepadButton::DpadUp;
        case MG_BUTTON_DPAD_DOWN: return GamepadButton::DpadDown;
        case MG_BUTTON_DPAD_LEFT: return GamepadButton::DpadLeft;
        case MG_BUTTON_DPAD_RIGHT: return GamepadButton::DpadRight;
        default: ok = false; return GamepadButton::South;
    }
}

#if defined(_WIN32)
using XInputSetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
XInputSetStateFn LoadXInputSetState() {
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
        if (HMODULE m = LoadLibraryA(dll)) {
            if (auto f = reinterpret_cast<XInputSetStateFn>(reinterpret_cast<void*>(GetProcAddress(m, "XInputSetState")))) { return f; }
        }
    }
    return nullptr;
}
#endif

#if defined(__linux__) && !defined(__ANDROID__)
bool TestBit(const unsigned long* bits, int bit) { return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1ul; }

/// The pad's IMU node: an accelerometer-property evdev device with the same unique id (MAC) or "<name> Motion Sensors".
int OpenMotionSensors(int padFd, const char* padName) {
    char uniq[64] = {};
    if (ioctl(padFd, EVIOCGUNIQ(sizeof(uniq) - 1), uniq) < 0) { uniq[0] = 0; }
    DIR* dir = opendir("/dev/input");
    if (!dir) { return -1; }
    int found = -1;
    while (dirent* e = readdir(dir)) {
        if (std::strncmp(e->d_name, "event", 5) != 0) { continue; }
        const std::string path = std::string("/dev/input/") + e->d_name;
        const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) { continue; }
        unsigned long props[(INPUT_PROP_CNT + 8 * sizeof(long) - 1) / (8 * sizeof(long))] = {};
        char name[256] = {}, id[64] = {};
        ioctl(fd, EVIOCGPROP(sizeof(props)), props);
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        if (ioctl(fd, EVIOCGUNIQ(sizeof(id) - 1), id) < 0) { id[0] = 0; }
        const bool accelerometer = TestBit(props, INPUT_PROP_ACCELEROMETER);
        const bool sameId = uniq[0] && std::strcmp(uniq, id) == 0;
        const bool sameName = std::string(name) == std::string(padName) + " Motion Sensors";
        if (accelerometer && (sameId || sameName)) { found = fd; break; }
        close(fd);
    }
    closedir(dir);
    return found;
}
#endif

class MinigamepadBackend final : public IGamepadBackend {
public:
    ~MinigamepadBackend() override { Shutdown(); } // RAII: the HID manager / device fds are released even without Shutdown()
    bool Initialize() override {
        m_pads = std::make_unique<mg_gamepads>();
        std::memset(m_pads.get(), 0, sizeof(mg_gamepads));
        mg_gamepads_init(m_pads.get());
        m_initialised = true;
        return true;
    }

    void Shutdown() override {
#if defined(__linux__) && !defined(__ANDROID__)
        for (int i = 0; i < kMaxGamepads; ++i) {
            if (m_initialised) { SetRumble(i, 0.0f, 0.0f); }
            ReleaseExtra(i);
        }
#endif
        if (m_initialised) { mg_gamepads_free(m_pads.get()); }
        m_initialised = false;
    }

    void Poll(std::span<GamepadState, kMaxGamepads> states, EventBus& events) override {
        if (!m_initialised) { return; }
        mg_gamepads_poll(m_pads.get());
        mg_event e;
        while (mg_gamepads_check_event(m_pads.get(), &e)) {
            const int index = e.gamepad ? static_cast<int>(e.gamepad->index) : -1;
            if (index < 0 || index >= kMaxGamepads) { continue; }
            if (e.type == MG_EVENT_GAMEPAD_CONNECT) {
                GamepadConnectedEvent ev{index, {}};
                std::strncpy(ev.name.data(), e.gamepad->name, ev.name.size() - 1);
                events.Publish(ev);
            } else if (e.type == MG_EVENT_GAMEPAD_DISCONNECT) {
                states[static_cast<std::size_t>(index)] = GamepadState{};
#if defined(__linux__) && !defined(__ANDROID__)
                ReleaseExtra(index);
#endif
                events.Publish(GamepadDisconnectedEvent{index});
            } else if (e.type == MG_EVENT_BUTTON_PRESS || e.type == MG_EVENT_BUTTON_RELEASE) {
                bool ok = false;
                const GamepadButton b = Translate(e.button, ok);
                if (ok) { events.Publish(GamepadButtonEvent{index, b, e.type == MG_EVENT_BUTTON_PRESS}); }
            }
        }
        for (int i = 0; i < kMaxGamepads; ++i) {
            const mg_gamepad& pad = m_pads->gamepads[i];
            GamepadState& s = states[static_cast<std::size_t>(i)];
            s.connected = pad.connected;
            if (!pad.connected) { continue; }
            std::strncpy(s.name.data(), pad.name, s.name.size() - 1);
            for (int b = 0; b < MG_BUTTON_COUNT; ++b) {
                bool ok = false;
                const GamepadButton gb = Translate(static_cast<mg_button>(b), ok);
                if (ok) { s.buttons[static_cast<std::size_t>(gb)] = pad.buttons[b].current; }
            }
            auto axis = [&](mg_axis a) { return pad.axes[a].supported ? pad.axes[a].value : 0.0f; };
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftX)] = axis(MG_AXIS_LEFT_X);
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftY)] = -axis(MG_AXIS_LEFT_Y); // engine convention: +Y up
            s.axes[static_cast<std::size_t>(GamepadAxis::RightX)] = axis(MG_AXIS_RIGHT_X);
            s.axes[static_cast<std::size_t>(GamepadAxis::RightY)] = -axis(MG_AXIS_RIGHT_Y);
            // minigamepad reports triggers as -1 (released) .. 1 (pressed); engine uses 0..1.
            auto trigger = [&](mg_axis a) { return pad.axes[a].supported ? (pad.axes[a].value + 1.0f) * 0.5f : 0.0f; };
            s.axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)] = trigger(MG_AXIS_LEFT_TRIGGER);
            s.axes[static_cast<std::size_t>(GamepadAxis::RightTrigger)] = trigger(MG_AXIS_RIGHT_TRIGGER);
#if defined(__linux__) && !defined(__ANDROID__)
            PollMotion(i, pad, s);
#elif defined(_WIN32)
            s.hasRumble = pad.src.xinput_index != 0;
#endif
        }
    }

    bool SetRumble(int index, float low, float high) override {
        if (!m_initialised || index < 0 || index >= kMaxGamepads) { return false; }
        const mg_gamepad& pad = m_pads->gamepads[index];
        if (!pad.connected) { return false; }
#if defined(_WIN32)
        static const XInputSetStateFn setState = LoadXInputSetState();
        if (!setState || pad.src.xinput_index == 0) { return false; } // (DirectInput pads: no rumble here)
        XINPUT_VIBRATION v{static_cast<WORD>(low * 65535.0f), static_cast<WORD>(high * 65535.0f)};
        return setState(pad.src.xinput_index - 1, &v) == ERROR_SUCCESS;
#elif defined(__linux__) && !defined(__ANDROID__)
        Extra& x = m_extra[static_cast<std::size_t>(index)];
        const int fd = pad.src.fd;
        if (fd < 0) { return false; }
        if (low <= 0.0f && high <= 0.0f) {
            if (x.effect < 0) { return true; }
            input_event stop{};
            stop.type = EV_FF, stop.code = static_cast<__u16>(x.effect), stop.value = 0;
            return write(fd, &stop, sizeof(stop)) == static_cast<ssize_t>(sizeof(stop));
        }
        ff_effect effect{};
        effect.type = FF_RUMBLE;
        effect.id = static_cast<__s16>(x.effect); // -1: a new effect; else updated in place
        effect.u.rumble.strong_magnitude = static_cast<__u16>(low * 65535.0f);
        effect.u.rumble.weak_magnitude = static_cast<__u16>(high * 65535.0f);
        effect.replay.length = 0xffff; // ~65 s: "until changed" (InputModule stops timed rumble itself)
        if (ioctl(fd, EVIOCSFF, &effect) < 0) { return false; }
        x.effect = effect.id;
        input_event play{};
        play.type = EV_FF, play.code = static_cast<__u16>(x.effect), play.value = 1;
        return write(fd, &play, sizeof(play)) == static_cast<ssize_t>(sizeof(play));
#else
        (void)low, (void)high;
        return false;
#endif
    }

private:
#if defined(__linux__) && !defined(__ANDROID__)
    /// Per pad: the uploaded rumble effect and the motion-sensor node (with its units).
    struct Extra {
        int effect = -1;
        int motionFd = -1;
        bool probed = false; ///< looked for the motion node since the pad connected
        float accelPerG[3] = {1, 1, 1}, gyroPerDegree[3] = {1, 1, 1};
        int raw[6] = {};     ///< last ABS_X..ABS_RZ values
    };
    std::array<Extra, kMaxGamepads> m_extra{};

    void ReleaseExtra(int i) {
        Extra& x = m_extra[static_cast<std::size_t>(i)];
        if (x.motionFd >= 0) { close(x.motionFd); }
        x = Extra{};
    }

    /// Finds (once per connection) and reads the pad's motion node; fills gyro / accel.
    void PollMotion(int i, const mg_gamepad& pad, GamepadState& s) {
        Extra& x = m_extra[static_cast<std::size_t>(i)];
        if (!x.probed) {
            x.probed = true;
            x.motionFd = OpenMotionSensors(pad.src.fd, pad.name);
            if (x.motionFd >= 0) {
                for (int a = 0; a < 6; ++a) {
                    input_absinfo info{};
                    if (ioctl(x.motionFd, EVIOCGABS(ABS_X + a), &info) == 0) {
                        x.raw[a] = info.value;
                        const float res = info.resolution > 0 ? float(info.resolution) : 1.0f;
                        (a < 3 ? x.accelPerG[a] : x.gyroPerDegree[a - 3]) = res;
                    }
                }
            }
            // (the pad's own fd also takes force feedback when it has FF_RUMBLE)
            unsigned long ff[(FF_CNT + 8 * sizeof(long) - 1) / (8 * sizeof(long))] = {};
            m_rumble[static_cast<std::size_t>(i)] = ioctl(pad.src.fd, EVIOCGBIT(EV_FF, sizeof(ff)), ff) >= 0 && TestBit(ff, FF_RUMBLE);
        }
        s.hasRumble = m_rumble[static_cast<std::size_t>(i)];
        if (x.motionFd < 0) { return; }
        input_event ev{};
        while (read(x.motionFd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
            if (ev.type == EV_ABS && ev.code >= ABS_X && ev.code <= ABS_RZ) { x.raw[ev.code - ABS_X] = ev.value; }
        }
        constexpr float kRadiansPerDegree = 0.017453292f;
        s.hasMotion = true;
        s.accel = {float(x.raw[0]) / x.accelPerG[0], float(x.raw[1]) / x.accelPerG[1], float(x.raw[2]) / x.accelPerG[2]};
        s.gyro = {float(x.raw[3]) / x.gyroPerDegree[0] * kRadiansPerDegree, float(x.raw[4]) / x.gyroPerDegree[1] * kRadiansPerDegree,
                  float(x.raw[5]) / x.gyroPerDegree[2] * kRadiansPerDegree};
    }
    std::array<bool, kMaxGamepads> m_rumble{};
#endif
    std::unique_ptr<mg_gamepads> m_pads;
    bool m_initialised = false;
};

} // namespace

std::unique_ptr<IGamepadBackend> CreateDefaultGamepadBackend() { return std::make_unique<MinigamepadBackend>(); }

} // namespace macro
