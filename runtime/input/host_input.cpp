#include "host_input.h"
#include "log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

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
    for (SDL_Gamepad*& pad : m_pads)
        if (pad != nullptr)
            SDL_CloseGamepad(pad), pad = nullptr;
}

bool HostInput::Init(SDL_Window* window, const std::string& bindings_path)
{
    m_window = window;
    m_bindings = LoadBindings(bindings_path);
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
            LOG_INPUT(INFO, "Gamepad \"%s\" connected as user %u", SDL_GetGamepadName(m_pads[user]), user);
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
                std::lock_guard lock(m_mutex);
                m_applied_vibration[user] = 0;
            }
        return;
    case SDL_EVENT_MOUSE_MOTION:
        if (m_captured && m_bindings.mouse_aim_direct)
        {
            std::lock_guard lock(m_mutex);
            m_look_dx += e.motion.xrel, m_look_dy += e.motion.yrel;
        }
        else if (m_captured)
            m_mouse_dx += e.motion.xrel, m_mouse_dy += e.motion.yrel;
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!m_captured && e.button.button == SDL_BUTTON_LEFT)
            SetMouseCaptured(true); // the capturing click is not passed on
        return;
    case SDL_EVENT_KEY_DOWN:
        if (e.key.scancode == SDL_SCANCODE_F10)
            SetMouseCaptured(false);
        return;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        m_focused = false;
        SetMouseCaptured(false);
        return;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        m_focused = true;
        return;
    default:
        return;
    }
}

bool HostInput::TakeLookDelta(float& yaw_degrees, float& pitch_degrees)
{
    if (!m_bindings.mouse_aim_direct)
        return false;
    std::lock_guard lock(m_mutex);
    const float scale = kMouseDegreesPerCount * m_bindings.mouse_sensitivity;
    yaw_degrees = m_look_dx * scale;
    pitch_degrees = (m_bindings.invert_y ? m_look_dy : -m_look_dy) * scale; // mouse up (dy < 0) looks up
    m_look_dx = m_look_dy = 0;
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
    for (const Binding& b : m_bindings.list)
        if (b.mouse ? (mouse & SDL_BUTTON_MASK(b.code)) != 0 : keys[b.code])
            held[size_t(b.control)] = true;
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
    const uint64_t now_ns = SDL_GetTicksNS();
    const Kernel::PadState keyboard_mouse = ReadKeyboardMouse(now_ns);
    m_last_update_ns = now_ns;
    std::lock_guard lock(m_mutex);
    for (uint32_t user = 0; user < kUsers; user++)
    {
        Kernel::PadState s;
        if (m_pads[user] != nullptr)
            s = ReadGamepad(m_pads[user]);
        if (user == 0)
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
    }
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
