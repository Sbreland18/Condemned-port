#include "host_input.h"
#include "log.h"
#include "port_config.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
    // XINPUT_GAMEPAD_* button bits.
    constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kStart = 0x0010, kBack = 0x0020,
                       kLeftThumb = 0x0040, kRightThumb = 0x0080, kLeftShoulder = 0x0100, kRightShoulder = 0x0200,
                       kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000;

    // SDL gamepad buttons in the order of SDL_GamepadButton 0-14 (south, east, west, north,
    // back, guide, start, left stick, right stick, left shoulder, right shoulder, dpad up,
    // down, left, right), as Xenia's sdl_input_driver maps them. Guide is not passed on.
    constexpr uint16_t kGamepadButtons[15] = {kA,         kB,          kX,            kY,             kBack,
                                              0,          kStart,      kLeftThumb,    kRightThumb,    kLeftShoulder,
                                              kRightShoulder, kUp,     kDown,         kLeft,          kRight};

    constexpr float kMouseDegreesPerCount = 0.066f;  // direct aim at sensitivity 1 (0.022 x 3)
    constexpr float kMouseFullDeflection = 1500.0f; // mouse counts per second for a full right stick at sensitivity 1
    // Keyboard and mouse controls that are gamepad buttons (bindings.h Control order).
    constexpr uint16_t kControlButtons[] = {kA, kB, kX, kY, kLeftShoulder, kRightShoulder, kLeftThumb, kRightThumb, kStart, kBack,
                                            kUp, kDown, kLeft, kRight};
    constexpr float kMouseSmoothingS = 0.03f;       // velocity smoothing time constant

    // Keystroke key slots (VK_PAD_* from XInput.h, as kernel_input.cpp's script uses them).
    enum : uint32_t
    {
        kSlotButtons = 0, // 14 buttons, kSlotKeys order
        kSlotLeftTrigger = 14,
        kSlotRightTrigger,
        kSlotLeftThumbUp,
        kSlotLeftThumbDown,
        kSlotLeftThumbRight,
        kSlotLeftThumbLeft,
        kSlotRightThumbUp,
        kSlotRightThumbDown,
        kSlotRightThumbRight,
        kSlotRightThumbLeft,
        kSlotCount
    };
    static_assert(kSlotCount == 24);
    constexpr struct
    {
        uint16_t button, virtual_key;
    } kSlotKeys[14] = {{kA, 0x5800},         {kB, 0x5801},          {kX, 0x5802},     {kY, 0x5803},
                       {kRightShoulder, 0x5804}, {kLeftShoulder, 0x5805}, {kUp, 0x5810},    {kDown, 0x5811},
                       {kLeft, 0x5812},      {kRight, 0x5813},      {kStart, 0x5814}, {kBack, 0x5815},
                       {kLeftThumb, 0x5816}, {kRightThumb, 0x5817}};
    constexpr uint16_t kSlotVirtualKeys[10] = {0x5806, 0x5807, 0x5820, 0x5821, 0x5822, 0x5823, 0x5830, 0x5831, 0x5832, 0x5833};
    constexpr uint8_t kTriggerThreshold = 30;     // XINPUT_GAMEPAD_TRIGGER_THRESHOLD
    constexpr int16_t kThumbThreshold = 16384;    // half deflection counts as a direction key
    constexpr uint64_t kRepeatDelayNs = 400'000'000, kRepeatIntervalNs = 100'000'000;
    constexpr size_t kMaxQueuedKeystrokes = 64;

    // Gyro aim. SDL reports the turn rate in radians per second, counter-clockwise positive
    // seen from the positive end of each axis, for a controller held in front of you with X to
    // the right and Y up (SDL_sensor.h): data[1] > 0 turns left, data[0] > 0 tilts the far end
    // of the controller up.
    constexpr float kDegreesPerRadian = 57.2957795f;
    constexpr float kGyroDeadZoneDps = 0.5f;   // below this rate (degrees/s) the controller is at rest
    constexpr float kGyroMaxSampleS = 0.05f;   // longer gaps (paused stream) are not integrated

    // DualSense effects report (DS5EffectsState_t in SDL's src/joystick/hidapi/SDL_hidapi_ps5.c,
    // sent with SDL_SendGamepadEffect): byte 0 enable bits (0x04 right trigger, 0x08 left
    // trigger), bytes 10-20 right trigger effect, 21-31 left trigger effect; 47 bytes. The
    // effect bytes are the presets of SDL's test/testcontroller.c: clear, constant resistance,
    // resistance with vibration.
    constexpr size_t kDs5EffectsSize = 47;
    constexpr uint8_t kTriggerEffects[4][11] = {
        {},
        {0x05, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},    // kTriggerOff: clear
        {0x01, 0, 110, 0, 0, 0, 0, 0, 0, 0, 0},  // kTriggerResist: constant resistance
        {0x06, 15, 63, 128, 0, 0, 0, 0, 0, 0, 0}, // kTriggerVibrate: resistance and vibration
    };
    constexpr uint8_t kTriggerOff = 1, kTriggerResist = 2, kTriggerVibrate = 3;

    int16_t ClampAxis(float v)
    {
        return int16_t(std::clamp(v, -32768.0f, 32767.0f));
    }

    // The larger deflection of two axes (keyboard/mouse merged with a gamepad).
    int16_t Merge(int16_t a, int16_t b)
    {
        return std::abs(int(a)) >= std::abs(int(b)) ? a : b;
    }
}

HostInput::~HostInput()
{
    for (uint32_t user = 0; user < kUsers; user++)
        if (m_pads[user] != nullptr)
        {
            SetTriggerEffect(user, kTriggerOff); // a DualSense keeps its effect after we exit
            SDL_CloseGamepad(m_pads[user]);
            m_pads[user] = nullptr;
        }
}

void HostInput::SetTriggerEffect(uint32_t user, uint8_t effect)
{
    SDL_Gamepad* pad = m_pads[user];
    if (pad == nullptr || SDL_GetGamepadType(pad) != SDL_GAMEPAD_TYPE_PS5 || m_trigger_effect[user] == effect)
        return;
    if (m_trigger_effect[user] == 0 && effect == kTriggerOff)
        return; // nothing was sent: nothing to clear
    uint8_t report[kDs5EffectsSize] = {};
    report[0] = 0x04 | 0x08;
    memcpy(report + 10, kTriggerEffects[effect], 11);
    memcpy(report + 21, kTriggerEffects[effect], 11);
    if (!SDL_SendGamepadEffect(pad, report, int(sizeof(report))))
        LOG_INPUT(WARN, "DualSense trigger effect for user %u failed: %s", user, SDL_GetError());
    m_trigger_effect[user] = effect;
}

void HostInput::OnGyro(uint32_t user, const float rate[3], uint64_t sensor_ns)
{
    const uint64_t last = m_gyro_ns[user];
    m_gyro_ns[user] = sensor_ns;
    if (last == 0 || sensor_ns <= last || !m_focused)
        return;
    const float dt = float(sensor_ns - last) * 1e-9f;
    if (dt > kGyroMaxSampleS)
        return;
    const float pitch_dps = rate[0] * kDegreesPerRadian, yaw_dps = rate[1] * kDegreesPerRadian;
    if (std::sqrt(pitch_dps * pitch_dps + yaw_dps * yaw_dps) < kGyroDeadZoneDps)
        return;
    const float scale = dt * m_bindings.gyro_sensitivity;
    std::lock_guard lock(m_mutex);
    m_gyro_yaw += -yaw_dps * scale;
    m_gyro_pitch += (m_bindings.invert_y ? -pitch_dps : pitch_dps) * scale;
}

bool HostInput::Init(SDL_Window* window, const std::string& bindings_path)
{
    m_window = window;
    m_bindings_path = bindings_path;
    m_bindings = LoadBindings(bindings_path);
    m_owned = m_bindings;
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
    {
        LOG_INPUT(ERROR, "SDL_InitSubSystem(GAMEPAD) failed: %s (keyboard and mouse only)", SDL_GetError());
        return false;
    }
    LOG_INPUT(INFO, "Input: keyboard and mouse on user 0 (click the window to capture the mouse, F10 to release); "
                    "gamepads take users 0-3 as they connect");
    return true;
}

void HostInput::SetMouseCaptured(bool captured)
{
    if (captured == m_captured || m_window == nullptr)
        return;
    if (!SDL_SetWindowRelativeMouseMode(m_window, captured))
    {
        LOG_INPUT(WARN, "Relative mouse mode could not be %s: %s", captured ? "enabled" : "disabled", SDL_GetError());
        return;
    }
    m_captured = captured;
    m_mouse_dx = m_mouse_dy = m_mouse_vx = m_mouse_vy = 0;
    std::lock_guard lock(m_mutex);
    m_look_dx = m_look_dy = 0;
}

void HostInput::HandleEvent(const SDL_Event& e)
{
    switch (e.type)
    {
    case SDL_EVENT_GAMEPAD_ADDED:
    {
        for (SDL_Gamepad* pad : m_pads)
            if (pad != nullptr && SDL_GetGamepadID(pad) == e.gdevice.which)
                return; // already open
        for (uint32_t user = 0; user < kUsers; user++)
        {
            if (m_pads[user] != nullptr)
                continue;
            m_pads[user] = SDL_OpenGamepad(e.gdevice.which);
            if (m_pads[user] == nullptr)
            {
                LOG_INPUT(WARN, "Gamepad %u could not be opened: %s", unsigned(e.gdevice.which), SDL_GetError());
                return;
            }
            SDL_SetGamepadPlayerIndex(m_pads[user], int(user));
            const bool gyro = m_bindings.gyro_aim && SDL_GamepadHasSensor(m_pads[user], SDL_SENSOR_GYRO) &&
                              SDL_SetGamepadSensorEnabled(m_pads[user], SDL_SENSOR_GYRO, true);
            const bool ps5 = SDL_GetGamepadType(m_pads[user]) == SDL_GAMEPAD_TYPE_PS5;
            m_gyro_ns[user] = 0;
            m_trigger_effect[user] = 0;
            m_just_connected = int(user);
            LOG_INPUT(INFO, "Gamepad \"%s\" connected as user %u (gyro aim %s%s)", SDL_GetGamepadName(m_pads[user]), user,
                      gyro ? "on" : "off", ps5 ? (m_bindings.adaptive_triggers ? ", adaptive triggers on" : ", adaptive triggers off") : "");
            return;
        }
        LOG_INPUT(WARN, "Gamepad %u connected, but users 0-3 all have one", unsigned(e.gdevice.which));
        return;
    }
    case SDL_EVENT_GAMEPAD_REMOVED:
        for (uint32_t user = 0; user < kUsers; user++)
            if (m_pads[user] != nullptr && SDL_GetGamepadID(m_pads[user]) == e.gdevice.which)
            {
                LOG_INPUT(INFO, "Gamepad of user %u disconnected", user);
                SDL_CloseGamepad(m_pads[user]);
                m_pads[user] = nullptr;
                m_gyro_ns[user] = 0;
                m_trigger_effect[user] = 0;
                std::lock_guard lock(m_mutex);
                m_applied_vibration[user] = 0;
            }
        return;
    case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
        if (e.gsensor.sensor == SDL_SENSOR_GYRO && m_bindings.gyro_aim)
            for (uint32_t user = 0; user < kUsers; user++)
                if (m_pads[user] != nullptr && SDL_GetGamepadID(m_pads[user]) == e.gsensor.which)
                    OnGyro(user, e.gsensor.data, e.gsensor.sensor_timestamp);
        return;
    case SDL_EVENT_MOUSE_MOTION:
        if (Port::AchievementList::IsOpen())
            return; // the list has the screen; the player's view stays still
        if (m_captured && Port::Photo::Active())
        {
            const float scale = kMouseDegreesPerCount * m_bindings.mouse_sensitivity;
            m_photo_pending.turn[0] += e.motion.xrel * scale;
            m_photo_pending.turn[1] += (m_bindings.invert_y ? e.motion.yrel : -e.motion.yrel) * scale;
        }
        else if (m_captured && m_bindings.mouse_aim_direct)
        {
            std::lock_guard lock(m_mutex);
            m_look_dx += e.motion.xrel, m_look_dy += e.motion.yrel;
        }
        else if (m_captured)
            m_mouse_dx += e.motion.xrel, m_mouse_dy += e.motion.yrel;
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (Port::AchievementList::IsOpen() && (e.button.button == SDL_BUTTON_RIGHT || e.button.button == SDL_BUTTON_X1))
        {
            Port::AchievementList::RequestToggle(); // right click or the mouse's back button closes it
            return;
        }
        if (!m_captured && e.button.button == SDL_BUTTON_LEFT)
            SetMouseCaptured(true); // the capturing click is not passed on
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        if (Port::AchievementList::IsOpen())
            Port::AchievementList::Move(e.wheel.y > 0 ? -1 : e.wheel.y < 0 ? 1 : 0);
        else if (Port::Photo::Active())
            m_photo_pending.zoom += e.wheel.y;
        return;
    case SDL_EVENT_KEY_DOWN:
        if (e.key.scancode == SDL_SCANCODE_F10)
            SetMouseCaptured(false);
        if (Port::AchievementList::IsOpen())
        {
            // The list takes the keyboard (repeats too, for holding a key down the list).
            switch (e.key.scancode)
            {
            case SDL_SCANCODE_UP:
                Port::AchievementList::Move(-1);
                break;
            case SDL_SCANCODE_DOWN:
                Port::AchievementList::Move(1);
                break;
            case SDL_SCANCODE_PAGEUP:
                Port::AchievementList::Move(-kListPage);
                break;
            case SDL_SCANCODE_PAGEDOWN:
                Port::AchievementList::Move(kListPage);
                break;
            case SDL_SCANCODE_HOME:
                Port::AchievementList::Move(-1'000'000);
                break;
            case SDL_SCANCODE_END:
                Port::AchievementList::Move(1'000'000);
                break;
            case SDL_SCANCODE_F4:
            case SDL_SCANCODE_ESCAPE:
                if (!e.key.repeat)
                    Port::AchievementList::RequestToggle();
                break;
            default:
                break;
            }
            return;
        }
        if (e.key.repeat)
            return;
        if (e.key.scancode == SDL_SCANCODE_F4 && !Port::Photo::Active())
        {
            Port::AchievementList::RequestToggle();
            return;
        }
        if (e.key.scancode == SDL_SCANCODE_F9 || (e.key.scancode == SDL_SCANCODE_ESCAPE && Port::Photo::Active()))
        {
            if (e.key.scancode == SDL_SCANCODE_F9 || Port::Photo::Active())
                Port::Photo::RequestToggle();
            m_photo_pending = {};
            return;
        }
        if (Port::Photo::Active())
            switch (e.key.scancode)
            {
            case SDL_SCANCODE_H:
                m_photo_pending.toggle_hud = true;
                break;
            case SDL_SCANCODE_B:
                m_photo_pending.toggle_dof = true;
                break;
            case SDL_SCANCODE_R:
                m_photo_pending.reset = true;
                break;
            case SDL_SCANCODE_LEFTBRACKET:
                m_photo_pending.dof_strength -= 1;
                break;
            case SDL_SCANCODE_RIGHTBRACKET:
                m_photo_pending.dof_strength += 1;
                break;
            case SDL_SCANCODE_MINUS:
                m_photo_pending.zoom -= 1;
                break;
            case SDL_SCANCODE_EQUALS:
                m_photo_pending.zoom += 1;
                break;
            default:
                break;
            }
        return;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    {
        m_focused = false;
        SetMouseCaptured(false);
        std::lock_guard lock(m_mutex);
        m_gyro_yaw = m_gyro_pitch = 0;
        return;
    }
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        m_focused = true;
        return;
    default:
        return;
    }
}

bool HostInput::TakeLookDelta(float& yaw_degrees, float& pitch_degrees)
{
    std::lock_guard lock(m_mutex); // m_bindings changes under it (ApplyBindings)
    if (!m_bindings.mouse_aim_direct && !m_bindings.gyro_aim)
        return false;
    if (Port::Photo::Active() || Port::AchievementList::IsOpen()) // the player's view stays still
    {
        yaw_degrees = pitch_degrees = 0;
        m_look_dx = m_look_dy = 0;
        m_gyro_yaw = m_gyro_pitch = 0;
        return true;
    }
    const float scale = kMouseDegreesPerCount * m_bindings.mouse_sensitivity;
    yaw_degrees = m_look_dx * scale + m_gyro_yaw;
    pitch_degrees = (m_bindings.invert_y ? m_look_dy : -m_look_dy) * scale + m_gyro_pitch; // mouse up (dy < 0) looks up
    m_look_dx = m_look_dy = 0;
    m_gyro_yaw = m_gyro_pitch = 0;
    return true;
}

Kernel::PadState HostInput::ReadGamepad(SDL_Gamepad* pad) const
{
    Kernel::PadState s;
    for (int b = 0; b < 15; b++)
        if (kGamepadButtons[b] != 0 && SDL_GetGamepadButton(pad, SDL_GamepadButton(b)))
            s.buttons |= kGamepadButtons[b];
    // SDL axes: sticks -32768..32767 with Y positive down; triggers 0..32767. XInput: Y
    // positive up (~v, as Xenia), triggers 0..255 (v >> 7).
    s.thumb_lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    s.thumb_ly = int16_t(~SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
    s.thumb_rx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    s.thumb_ry = int16_t(~SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
    s.left_trigger = uint8_t(std::max<int>(0, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) >> 7);
    s.right_trigger = uint8_t(std::max<int>(0, SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) >> 7);
    return s;
}

Kernel::PadState HostInput::ReadKeyboardMouse(uint64_t now_ns)
{
    Kernel::PadState s;
    const float dt = m_last_update_ns == 0 ? 0.0f : float(now_ns - m_last_update_ns) * 1e-9f;
    // Mouse: smoothed velocity of the relative motion drives the right stick.
    if (dt > 0)
    {
        const float a = 1.0f - std::exp(-dt / kMouseSmoothingS);
        m_mouse_vx += (m_mouse_dx / dt - m_mouse_vx) * a;
        m_mouse_vy += (m_mouse_dy / dt - m_mouse_vy) * a;
    }
    m_mouse_dx = m_mouse_dy = 0;
    if (!m_focused)
        return s;
    // Which controls are held (mouse buttons only while the mouse is captured).
    bool held[size_t(Control::Count)] = {};
    const bool* keys = SDL_GetKeyboardState(nullptr);
    const SDL_MouseButtonFlags mouse = m_captured ? SDL_GetMouseState(nullptr, nullptr) : 0;
    // Alt+Enter toggles borderless fullscreen (presenter.cpp): Enter held with Alt is not a press.
    const bool alt = keys[SDL_SCANCODE_LALT] || keys[SDL_SCANCODE_RALT];
    // In menus the MenuBack inputs are B and nothing else (Escape is also Start by default).
    const bool menu = Port::MenuActive();
    auto is_menu_back = [&](const Binding& x) {
        for (const Binding& m : m_bindings.list)
            if (m.control == Control::MenuBack && m.mouse == x.mouse && m.code == x.code)
                return true;
        return false;
    };
    for (const Binding& b : m_bindings.list)
    {
        if (!b.mouse && alt && (b.code == SDL_SCANCODE_RETURN || b.code == SDL_SCANCODE_KP_ENTER))
            continue;
        if (!(b.mouse ? (mouse & SDL_BUTTON_MASK(b.code)) != 0 : keys[b.code]))
            continue;
        if (b.control == Control::MenuBack)
            held[size_t(Control::B)] |= menu;
        else if (!menu || !is_menu_back(b))
            held[size_t(b.control)] = true;
    }
    for (size_t c = 0; c < std::size(kControlButtons); c++)
        if (held[c])
            s.buttons |= kControlButtons[c];
    if (held[size_t(Control::LeftTrigger)])
        s.left_trigger = 255;
    if (held[size_t(Control::RightTrigger)])
        s.right_trigger = 255;
    auto axis = [&](Control negative, Control positive) { return float(held[size_t(positive)]) - float(held[size_t(negative)]); };
    float x = axis(Control::MoveLeft, Control::MoveRight), y = axis(Control::MoveBack, Control::MoveForward);
    if (x != 0 && y != 0)
        x *= 0.70710678f, y *= 0.70710678f;
    const float speed = held[size_t(Control::Walk)] ? 0.5f : 1.0f;
    s.thumb_lx = ClampAxis(x * speed * 32767.0f);
    s.thumb_ly = ClampAxis(y * speed * 32767.0f);
    float rx = axis(Control::LookLeft, Control::LookRight), ry = axis(Control::LookDown, Control::LookUp);
    if (m_captured)
    {
        const float full = kMouseFullDeflection / m_bindings.mouse_sensitivity;
        rx += m_mouse_vx / full;
        ry += (m_bindings.invert_y ? m_mouse_vy : -m_mouse_vy) / full; // mouse down looks down
    }
    s.thumb_rx = ClampAxis(rx * 32767.0f);
    s.thumb_ry = ClampAxis(ry * 32767.0f);
    return s;
}
void HostInput::QueueKeystrokes(uint32_t user, const Kernel::PadState& pad, uint64_t now_ns)
{
    bool down[kSlotCount];
    for (uint32_t i = 0; i < 14; i++)
        down[kSlotButtons + i] = (pad.buttons & kSlotKeys[i].button) != 0;
    down[kSlotLeftTrigger] = pad.left_trigger > kTriggerThreshold;
    down[kSlotRightTrigger] = pad.right_trigger > kTriggerThreshold;
    down[kSlotLeftThumbUp] = pad.thumb_ly > kThumbThreshold;
    down[kSlotLeftThumbDown] = pad.thumb_ly < -kThumbThreshold;
    down[kSlotLeftThumbRight] = pad.thumb_lx > kThumbThreshold;
    down[kSlotLeftThumbLeft] = pad.thumb_lx < -kThumbThreshold;
    down[kSlotRightThumbUp] = pad.thumb_ry > kThumbThreshold;
    down[kSlotRightThumbDown] = pad.thumb_ry < -kThumbThreshold;
    down[kSlotRightThumbRight] = pad.thumb_rx > kThumbThreshold;
    down[kSlotRightThumbLeft] = pad.thumb_rx < -kThumbThreshold;
    for (uint32_t slot = 0; slot < kSlotCount; slot++)
    {
        Held& h = m_held[user][slot];
        uint16_t flags = 0;
        if (down[slot] && h.down_ns == 0)
            flags = 1, h.down_ns = h.repeat_ns = now_ns; // key down
        else if (!down[slot] && h.down_ns != 0)
            flags = 2, h.down_ns = 0; // key up
        else if (down[slot] && now_ns - h.down_ns >= kRepeatDelayNs && now_ns - h.repeat_ns >= kRepeatIntervalNs)
            flags = 1 | 4, h.repeat_ns = now_ns; // repeat (down | repeat, as Xenia)
        if (flags == 0)
            continue;
        const uint16_t vk = slot < 14 ? kSlotKeys[slot].virtual_key : kSlotVirtualKeys[slot - 14];
        if (m_keystrokes.size() >= kMaxQueuedKeystrokes)
            m_keystrokes.pop_front(); // the title is not reading them: keep the newest
        m_keystrokes.push_back({vk, flags, uint8_t(user)});
    }
}

void HostInput::Update()
{
    std::optional<Bindings> changed;
    {
        std::lock_guard lock(m_mutex);
        changed.swap(m_new_bindings);
    }
    if (changed)
        ApplyBindings(std::move(*changed));
    const uint64_t now_ns = SDL_GetTicksNS();
    const float seconds = m_last_update_ns == 0 ? 0.0f : std::min(0.1f, float(now_ns - m_last_update_ns) * 1e-9f);
    const Kernel::PadState keyboard_mouse = ReadKeyboardMouse(now_ns);
    m_last_update_ns = now_ns;
    std::array<Kernel::PadState, kUsers> gamepads{};
    for (uint32_t user = 0; user < kUsers; user++)
        if (m_pads[user] != nullptr)
            gamepads[user] = ReadGamepad(m_pads[user]);
    UpdatePhotoMode(gamepads, seconds);
    UpdateAchievementList(gamepads, now_ns);
    UpdatePrompts(gamepads, std::exchange(m_just_connected, -1));
    // In Photo Mode and while the achievement list is open the title sees idle pads (held
    // buttons are released as keystrokes).
    const bool active = Port::Photo::Active() || Port::AchievementList::IsOpen();
    if (m_photo_was_active && !active)
        m_photo_release = true;
    m_photo_was_active = active;
    if (m_photo_release)
    {
        bool any = keyboard_mouse.buttons != 0 || keyboard_mouse.left_trigger != 0 || keyboard_mouse.right_trigger != 0;
        for (const Kernel::PadState& p : gamepads)
            any |= p.buttons != 0;
        m_photo_release = any;
    }
    const bool photo = active || m_photo_release;
    std::lock_guard lock(m_mutex);
    for (uint32_t user = 0; user < kUsers; user++)
    {
        Kernel::PadState s;
        if (m_pads[user] != nullptr && !photo)
            s = gamepads[user];
        if (user == 0 && !photo)
        {
            s.buttons |= keyboard_mouse.buttons;
            s.left_trigger = std::max(s.left_trigger, keyboard_mouse.left_trigger);
            s.right_trigger = std::max(s.right_trigger, keyboard_mouse.right_trigger);
            s.thumb_lx = Merge(s.thumb_lx, keyboard_mouse.thumb_lx);
            s.thumb_ly = Merge(s.thumb_ly, keyboard_mouse.thumb_ly);
            s.thumb_rx = Merge(s.thumb_rx, keyboard_mouse.thumb_rx);
            s.thumb_ry = Merge(s.thumb_ry, keyboard_mouse.thumb_ry);
        }
        m_connected[user] = user == 0 || m_pads[user] != nullptr; // user 0 always has the keyboard
        m_state[user] = m_connected[user] ? s : Kernel::PadState{};
        if (m_connected[user])
            QueueKeystrokes(user, s, now_ns);
        // Vibration requested by the guest, applied here on the main thread. A rumble lasts at
        // most its duration, so a held request is renewed every 5 s.
        if (m_pads[user] != nullptr &&
            (m_vibration[user] != m_applied_vibration[user] || (m_vibration[user] != 0 && now_ns - m_vibration_ns[user] > 5'000'000'000ull)))
        {
            SDL_RumbleGamepad(m_pads[user], uint16_t(m_vibration[user] >> 16), uint16_t(m_vibration[user]), 10000);
            m_applied_vibration[user] = m_vibration[user];
            m_vibration_ns[user] = now_ns;
        }
        // DualSense triggers: resistance while the game has focus, vibrating while it rumbles.
        if (m_pads[user] != nullptr && m_bindings.adaptive_triggers)
            SetTriggerEffect(user, !m_focused ? kTriggerOff : m_vibration[user] != 0 ? kTriggerVibrate : kTriggerResist);
    }
}

void HostInput::UpdateAchievementList(const std::array<Kernel::PadState, kUsers>& pads, uint64_t now_ns)
{
    // Back + left stick click opens or closes it; while open: d-pad or left stick up / down
    // (repeating every 120 ms after 350 ms held), bumpers a page, B closes.
    int direction = 0;
    for (uint32_t user = 0; user < kUsers; user++)
    {
        const uint16_t now = pads[user].buttons, before = m_list_buttons[user];
        const uint16_t pressed = now & ~before;
        m_list_buttons[user] = now;
        const uint16_t combo = kBack | kLeftThumb;
        if ((now & combo) == combo && (before & combo) != combo && !Port::Photo::Active())
        {
            Port::AchievementList::RequestToggle();
            continue;
        }
        if (!Port::AchievementList::IsOpen())
            continue;
        if (pressed & kB)
            Port::AchievementList::RequestToggle();
        if (pressed & kLeftShoulder)
            Port::AchievementList::Move(-kListPage);
        if (pressed & kRightShoulder)
            Port::AchievementList::Move(kListPage);
        if ((now & kUp) != 0 || pads[user].thumb_ly > 16000)
            direction = -1;
        else if ((now & kDown) != 0 || pads[user].thumb_ly < -16000)
            direction = 1;
    }
    if (!Port::AchievementList::IsOpen() || direction == 0)
    {
        m_list_direction = 0;
        return;
    }
    if (direction != m_list_direction)
    {
        Port::AchievementList::Move(direction);
        m_list_direction = direction;
        m_list_repeat_ns = now_ns + 350'000'000ull;
    }
    else if (now_ns >= m_list_repeat_ns)
    {
        Port::AchievementList::Move(direction);
        m_list_repeat_ns = now_ns + 120'000'000ull;
    }
}

void HostInput::UpdatePhotoMode(const std::array<Kernel::PadState, kUsers>& pads, float seconds)
{
    using Port::Photo::Controls;
    // Gamepad presses (rising edges), and the toggle: Back + right stick click.
    uint16_t pressed = 0, held = 0;
    for (uint32_t user = 0; user < kUsers; user++)
    {
        const uint16_t now = pads[user].buttons;
        pressed |= now & ~m_photo_buttons[user];
        held |= now;
        const uint16_t combo = kBack | kRightThumb;
        if ((now & combo) == combo && (m_photo_buttons[user] & combo) != combo)
            Port::Photo::RequestToggle();
        m_photo_buttons[user] = now;
    }
    if (!Port::Photo::Active())
    {
        m_photo_pending = {};
        return;
    }
    if (pressed & kB)
    {
        Port::Photo::RequestToggle();
        m_photo_pending = {};
        return;
    }
    Controls c = m_photo_pending;
    m_photo_pending = {};
    if (m_focused)
    {
        const bool* keys = SDL_GetKeyboardState(nullptr);
        auto key_axis = [&](SDL_Scancode minus, SDL_Scancode plus) { return float(keys[plus]) - float(keys[minus]); };
        c.move[0] += key_axis(SDL_SCANCODE_A, SDL_SCANCODE_D);
        c.move[1] += key_axis(SDL_SCANCODE_Q, SDL_SCANCODE_E);
        c.move[2] += key_axis(SDL_SCANCODE_S, SDL_SCANCODE_W);
        c.roll += key_axis(SDL_SCANCODE_Z, SDL_SCANCODE_C);
        if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT])
            c.speed = 4.0f;
        else if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL])
            c.speed = 0.25f;
    }
    // Gamepads: left stick moves, right stick turns (120 degrees a second at full tilt),
    // triggers move down / up, bumpers zoom (8 steps a second), A held is faster.
    auto stick = [](int16_t v) {
        const float f = float(v) / 32767.0f;
        return std::fabs(f) < 0.2f ? 0.0f : std::clamp((f - std::copysign(0.2f, f)) / 0.8f, -1.0f, 1.0f);
    };
    for (const Kernel::PadState& p : pads)
    {
        c.move[0] += stick(p.thumb_lx);
        c.move[2] += stick(p.thumb_ly);
        c.move[1] += float(p.right_trigger) / 255.0f - float(p.left_trigger) / 255.0f;
        c.turn[0] += stick(p.thumb_rx) * 120.0f * seconds;
        c.turn[1] += stick(p.thumb_ry) * (m_bindings.invert_y ? -120.0f : 120.0f) * seconds;
        c.zoom += (float((p.buttons & kRightShoulder) != 0) - float((p.buttons & kLeftShoulder) != 0)) * 8.0f * seconds;
    }
    for (float& m : c.move)
        m = std::clamp(m, -1.0f, 1.0f);
    if (held & kA)
        c.speed = 4.0f;
    c.toggle_hud |= (pressed & kY) != 0;
    c.toggle_dof |= (pressed & kX) != 0;
    c.reset |= (pressed & kLeftThumb) != 0;
    c.dof_strength += float((pressed & kUp) != 0) - float((pressed & kDown) != 0);
    Port::Photo::Steer(c, seconds);
}

void HostInput::UpdatePrompts(const std::array<Kernel::PadState, kUsers>& pads, int connected)
{
    auto playstation = [](SDL_Gamepad* pad) {
        switch (SDL_GetGamepadType(pad))
        {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return true;
        default: return false;
        }
    };
    // Used: a button, a trigger past a third, or a stick past half way (not drift).
    constexpr int kStick = 16384, kTrigger = 85;
    for (uint32_t user = 0; user < kUsers; user++)
    {
        const Kernel::PadState& p = pads[user];
        if (m_pads[user] == nullptr)
            continue;
        const bool used = p.buttons != 0 || p.left_trigger > kTrigger || p.right_trigger > kTrigger ||
                          std::abs(int(p.thumb_lx)) > kStick || std::abs(int(p.thumb_ly)) > kStick ||
                          std::abs(int(p.thumb_rx)) > kStick || std::abs(int(p.thumb_ry)) > kStick;
        if (used || (int(user) == connected && !m_pad_used))
        {
            m_last_pad_playstation = playstation(m_pads[user]);
            m_pad_used |= used;
        }
    }
    const Bindings::Prompts setting = m_bindings.prompts;
    const bool ps = setting == Bindings::Prompts::PlayStation || (setting == Bindings::Prompts::Auto && m_last_pad_playstation);
    const int set = int(ps ? Port::PromptSet::PlayStation : Port::PromptSet::Xbox);
    if (set == m_prompts_shown)
        return;
    m_prompts_shown = set;
    Port::SetPromptSet(Port::PromptSet(set));
    LOG_INPUT(INFO, "Button prompts: %s (%s)", ps ? "PlayStation" : "Xbox",
              setting == Bindings::Prompts::Auto ? "ButtonPrompts = auto, the gamepad last used" : "ButtonPrompts");
}

void HostInput::ApplyBindings(Bindings bindings)
{
    const bool gyro_was = m_bindings.gyro_aim;
    {
        std::lock_guard lock(m_mutex);
        m_bindings = std::move(bindings);
        if (!m_bindings.gyro_aim)
            m_gyro_yaw = m_gyro_pitch = 0;
    }
    for (uint32_t user = 0; user < kUsers; user++)
    {
        if (m_pads[user] == nullptr)
            continue;
        if (m_bindings.gyro_aim != gyro_was && SDL_GamepadHasSensor(m_pads[user], SDL_SENSOR_GYRO))
        {
            SDL_SetGamepadSensorEnabled(m_pads[user], SDL_SENSOR_GYRO, m_bindings.gyro_aim);
            m_gyro_ns[user] = 0;
        }
        if (!m_bindings.adaptive_triggers)
            SetTriggerEffect(user, kTriggerOff); // Update sets them again while on
    }
    LOG_INPUT(INFO, "Input options: mouse sensitivity %.2f, invert Y %s, gyro aim %s x%.2f, adaptive triggers %s",
              double(m_bindings.mouse_sensitivity), m_bindings.invert_y ? "on" : "off", m_bindings.gyro_aim ? "on" : "off",
              double(m_bindings.gyro_sensitivity), m_bindings.adaptive_triggers ? "on" : "off");
}

namespace
{
    // The options of bindings.ini set from PC Settings, as the file writes them.
    std::string OptionText(const Bindings& b, const char* name)
    {
        char s[32] = "";
        if (_stricmp(name, "MouseSensitivity") == 0)
            snprintf(s, sizeof(s), "%g", double(b.mouse_sensitivity));
        else if (_stricmp(name, "GyroSensitivity") == 0)
            snprintf(s, sizeof(s), "%g", double(b.gyro_sensitivity));
        else if (_stricmp(name, "InvertY") == 0)
            return b.invert_y ? "on" : "off";
        else if (_stricmp(name, "GyroAim") == 0)
            return b.gyro_aim ? "on" : "off";
        else if (_stricmp(name, "AdaptiveTriggers") == 0)
            return b.adaptive_triggers ? "on" : "off";
        else if (_stricmp(name, "ButtonPrompts") == 0)
            return b.prompts == Bindings::Prompts::Auto ? "auto" : b.prompts == Bindings::Prompts::Xbox ? "xbox" : "playstation";
        return s;
    }
}

std::string HostInput::GetSetting(const char* name) const
{
    return OptionText(m_owned, name);
}

bool HostInput::SetSetting(const char* name, const std::string& value)
{
    if (OptionText(m_owned, name).empty() || m_bindings_path.empty())
        return false;
    // Written to the file and the whole file read again, so the value is checked as at start-up.
    const std::string before = OptionText(m_owned, name);
    if (!Port::WriteIniValue(m_bindings_path, name, value))
        return false;
    Bindings b = LoadBindings(m_bindings_path);
    const bool ok = OptionText(b, name) != before || value == before;
    m_owned = b;
    std::lock_guard lock(m_mutex);
    m_new_bindings = std::move(b);
    return ok;
}

bool HostInput::GetPad(uint32_t user, Kernel::PadState& out)
{
    if (user >= kUsers)
        return false;
    std::lock_guard lock(m_mutex);
    out = m_state[user];
    return m_connected[user];
}

bool HostInput::PopKeystroke(uint32_t user, Kernel::Keystroke& out)
{
    std::lock_guard lock(m_mutex);
    for (auto it = m_keystrokes.begin(); it != m_keystrokes.end(); ++it)
        if (user == 0xFF || it->user == user)
        {
            out = *it;
            m_keystrokes.erase(it);
            return true;
        }
    return false;
}

bool HostInput::SetVibration(uint32_t user, uint16_t left, uint16_t right)
{
    if (user >= kUsers)
        return false;
    std::lock_guard lock(m_mutex);
    if (!m_connected[user])
        return false;
    m_vibration[user] = uint32_t(left) << 16 | right; // keyboard-only user 0: nothing to vibrate
    return true;
}
