#include "lightfeather_input.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace lightfeather {
namespace {

using input_detail::kNeverPressed;
using input_detail::kNoPreviousPress;

// --- Bindings config format ---
constexpr const char* kBindingsHeader = "# lightfeather-input bindings v1";
constexpr const char* kDefaultContextName = "default";
constexpr const char* kSourceKey = "key";
constexpr const char* kSourceMouse = "mouse";
constexpr const char* kSourceGamepad = "pad";
constexpr const char* kSourceAxis = "axis";
constexpr const char* kSourceChord = "chord";
constexpr const char* kSourceSeq = "seq";
constexpr char kCommentPrefix = '#';

// --- Value ranges ---
// Avoid division by ~0 when a binding's threshold is at the top of the range.
constexpr float kAxisStrengthEpsilon = 0.0001f;
// Minimum axis deflection captured as a rebind.
constexpr float kAxisCaptureThreshold = 0.5f;
// Fallback threshold when a serialized axis binding omits it.
constexpr float kDefaultAxisThreshold = 0.5f;

// --- Mouse / relative mouse ---
constexpr int kWindowRectCenterDivisor = 2;

// --- Text editing ---
constexpr wchar_t kBackspaceChar = L'\b';
constexpr wchar_t kDeleteChar = L'\x7f';
constexpr wchar_t kFirstPrintableChar = L' '; // 32
constexpr size_t kTextEraseCount = 1;

// --- Context stack and timers ---
constexpr size_t kMinContextStackDepth = 1; // "default" always remains on the stack
constexpr float kMinActionRepeatInterval = 0.01f; // avoids runaway repeats at tiny intervals

// Per-frame action results, combined in one cache entry.
enum class ActionFlag : uint8_t {
    Down = input_detail::kActionFlagDown,
    Pressed = input_detail::kActionFlagPressed,
    Released = input_detail::kActionFlagReleased
};
constexpr uint8_t ToMask(ActionFlag flag) { return (uint8_t)flag; }

const char* SourceName(InputContext::Binding::Source s) {
    switch (s) {
    case InputContext::Binding::Source::Key:    return kSourceKey;
    case InputContext::Binding::Source::Mouse:  return kSourceMouse;
    case InputContext::Binding::Source::Gamepad:return kSourceGamepad;
    case InputContext::Binding::Source::Axis:   return kSourceAxis;
    }
    return kSourceKey;
}

bool ParseSource(const std::string& s, InputContext::Binding::Source& out) {
    if (s == kSourceKey)   { out = InputContext::Binding::Source::Key; return true; }
    if (s == kSourceMouse) { out = InputContext::Binding::Source::Mouse; return true; }
    if (s == kSourceGamepad) { out = InputContext::Binding::Source::Gamepad; return true; }
    if (s == kSourceAxis)  { out = InputContext::Binding::Source::Axis; return true; }
    return false;
}

InputContext::Binding NormalizeBinding(InputContext::Binding b) {
    if (b.source == InputContext::Binding::Source::Axis) {
        b.threshold = std::clamp(b.threshold, input_detail::kAxisMin, input_detail::kAxisMax);
        b.direction = b.direction >= input_detail::kAxisMin ? input_detail::kDirectionPositive
                                                            : input_detail::kDirectionNegative;
    } else {
        b.threshold = input_detail::kAxisMin;
        b.direction = input_detail::kDirectionPositive;
    }
    return b;
}

} // namespace

// ------------------------------------------------------------
// InputContext
// ------------------------------------------------------------
void InputContext::Bind(ActionId action, uint32_t vk) {
    Bind(action, Binding{ Binding::Source::Key, vk, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, MouseButton button) {
    Bind(action, Binding{ Binding::Source::Mouse, (uint32_t)button, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, GamepadButton button) {
    Bind(action, Binding{ Binding::Source::Gamepad, (uint16_t)button, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, GamepadTrigger trigger, float threshold) {
    BindAxis(action, trigger == GamepadTrigger::Left ? GamepadAxis::LeftTrigger
                                                     : GamepadAxis::RightTrigger,
             threshold, input_detail::kDirectionPositive);
}
void InputContext::BindAxis(ActionId action, GamepadAxis axis, float threshold, float direction) {
    Bind(action, Binding{ Binding::Source::Axis, (uint32_t)axis, threshold, direction });
}
void InputContext::Bind(ActionId action, const Binding& binding) {
    m_bindings[action].push_back(NormalizeBinding(binding));
}
void InputContext::BindChord(ActionId action, const std::vector<uint32_t>& keys) {
    if (!keys.empty()) m_chords[action].push_back(keys);
}
void InputContext::Clear() {
    m_bindings.clear();
    m_chords.clear();
}
void InputContext::ClearAction(ActionId action) {
    m_bindings.erase(action);
    m_chords.erase(action);
}
void InputContext::SetBindings(ActionId action, const std::vector<Binding>& bindings) {
    auto& dst = m_bindings[action];
    dst.clear();
    dst.reserve(bindings.size());
    for (const auto& b : bindings) dst.push_back(NormalizeBinding(b));
    m_chords.erase(action);
}
const std::vector<InputContext::Binding>& InputContext::GetBindings(ActionId action) const {
    static const std::vector<Binding> empty;
    auto it = m_bindings.find(action);
    return it == m_bindings.end() ? empty : it->second;
}
const std::vector<std::vector<uint32_t>>& InputContext::GetChords(ActionId action) const {
    static const std::vector<std::vector<uint32_t>> empty;
    auto it = m_chords.find(action);
    return it == m_chords.end() ? empty : it->second;
}

bool InputContext::HasAction(ActionId action) const {
    return m_bindings.find(action) != m_bindings.end() || m_chords.find(action) != m_chords.end();
}

bool InputContext::ChordDown(const Input& input, const std::vector<uint32_t>& chord) const {
    for (uint32_t vk : chord) {
        if (!input.IsDown(vk)) return false;
    }
    return true;
}

bool InputContext::ChordPressed(const Input& input, const std::vector<uint32_t>& chord) const {
    if (!ChordDown(input, chord)) return false;
    for (uint32_t vk : chord) {
        if (input.WasPressed(vk)) return true;
    }
    return false;
}

bool InputContext::TriggerBinding(const Input& input, const Binding& b,
                                  bool down, bool edgeDown, bool edgeUp) const {
    switch (b.source) {
    case Binding::Source::Key:
        return down ? (edgeDown ? input.WasPressed((uint32_t)b.code) : input.IsDown((uint32_t)b.code))
                    : (edgeUp ? input.WasReleased((uint32_t)b.code) : !input.IsDown((uint32_t)b.code));
    case Binding::Source::Mouse:
        return down ? (edgeDown ? input.MousePressed((int)b.code) : input.IsMouseDown((int)b.code))
                    : (edgeUp ? input.MouseReleased((int)b.code) : !input.IsMouseDown((int)b.code));
    case Binding::Source::Gamepad: {
        const auto& gp = input.GetGamepad();
        auto btn = (GamepadButton)b.code;
        return down ? (edgeDown ? gp.WasPressed(btn) : gp.IsDown(btn))
                    : (edgeUp ? gp.WasReleased(btn) : !gp.IsDown(btn));
    }
    case Binding::Source::Axis: {
        const auto& gp = input.GetGamepad();
        auto axis = (GamepadAxis)b.code;
        return down ? (edgeDown ? gp.WasAxisPressed(axis, b.threshold, b.direction)
                                : gp.IsAxisDown(axis, b.threshold, b.direction))
                    : (edgeUp ? gp.WasAxisReleased(axis, b.threshold, b.direction)
                              : !gp.IsAxisDown(axis, b.threshold, b.direction));
    }
    }
    return false;
}

bool InputContext::IsActionDown(const Input& input, ActionId action) const {
    auto it = m_bindings.find(action);
    if (it != m_bindings.end()) {
        for (const auto& b : it->second) {
            if (TriggerBinding(input, b, true, false, false)) return true;
        }
    }
    auto cit = m_chords.find(action);
    if (cit != m_chords.end()) {
        for (const auto& c : cit->second) {
            if (ChordDown(input, c)) return true;
        }
    }
    return false;
}

bool InputContext::ActionPressed(const Input& input, ActionId action) const {
    auto it = m_bindings.find(action);
    if (it != m_bindings.end()) {
        for (const auto& b : it->second) {
            if (TriggerBinding(input, b, true, true, false)) return true;
        }
    }
    auto cit = m_chords.find(action);
    if (cit != m_chords.end()) {
        for (const auto& c : cit->second) {
            if (ChordPressed(input, c)) return true;
        }
    }
    return false;
}

bool InputContext::ActionReleased(const Input& input, ActionId action) const {
    auto it = m_bindings.find(action);
    if (it == m_bindings.end()) return false;
    for (const auto& b : it->second) {
        if (TriggerBinding(input, b, false, false, true)) return true;
    }
    return false;
}

uint8_t InputContext::ActionFlags(const Input& input, ActionId action) const {
    uint8_t flags = 0;
    auto it = m_bindings.find(action);
    if (it != m_bindings.end()) {
        for (const auto& b : it->second) {
            if (TriggerBinding(input, b, true, false, false)) {
                flags |= input_detail::kActionFlagDown;
                if (TriggerBinding(input, b, true, true, false)) flags |= input_detail::kActionFlagPressed;
            } else if (TriggerBinding(input, b, false, false, true)) {
                flags |= input_detail::kActionFlagReleased;
            }
            if ((flags & (input_detail::kActionFlagDown | input_detail::kActionFlagPressed |
                          input_detail::kActionFlagReleased)) ==
                (input_detail::kActionFlagDown | input_detail::kActionFlagPressed |
                 input_detail::kActionFlagReleased)) {
                return flags;
            }
        }
    }
    auto cit = m_chords.find(action);
    if (cit != m_chords.end()) {
        for (const auto& c : cit->second) {
            if (ChordDown(input, c)) {
                flags |= input_detail::kActionFlagDown;
                if (ChordPressed(input, c)) flags |= input_detail::kActionFlagPressed;
                break;
            }
        }
    }
    return flags;
}

float InputContext::ActionAxis(const Input& input, ActionId negative, ActionId positive) const {
    float v = 0.0f;
    if (IsActionDown(input, negative)) v -= input_detail::kAxisMax;
    if (IsActionDown(input, positive)) v += input_detail::kAxisMax;
    return v;
}

float InputContext::ActionValue(const Input& input, ActionId action) const {
    float best = 0.0f;
    auto it = m_bindings.find(action);
    if (it != m_bindings.end()) {
        const auto& gp = input.GetGamepad();
        for (const auto& b : it->second) {
            switch (b.source) {
            case Binding::Source::Axis: {
                const float v = gp.AxisValue((GamepadAxis)b.code) * b.direction;
                if (v >= b.threshold) {
                    const float range = input_detail::kAxisMax - b.threshold;
                    const float strength = range > kAxisStrengthEpsilon
                        ? (std::min)(input_detail::kAxisMax, (v - b.threshold) / range)
                        : input_detail::kDigitalStrength;
                    best = (std::max)(best, strength);
                }
                break;
            }
            default:
                if (TriggerBinding(input, b, true, false, false)) best = input_detail::kDigitalStrength;
                break;
            }
        }
    }
    auto cit = m_chords.find(action);
    if (cit != m_chords.end()) {
        for (const auto& c : cit->second) {
            if (ChordDown(input, c)) best = input_detail::kDigitalStrength;
        }
    }
    return best;
}

// ------------------------------------------------------------
// Input
// ------------------------------------------------------------
Input::Input() {
    AddContext(kDefaultContextName);
    m_contextStack.push_back(kDefaultContextName);
    for (int i = 0; i < KeyCount; ++i) {
        m_lastPressTime[i] = kNeverPressed;
        m_prevPressTime[i] = kNeverPressed;
    }
    RebuildContextCache();
}

void Input::ResetKeyboardState() {
    std::memset(m_keys, 0, sizeof(m_keys));
    std::memset(m_prevKeys, 0, sizeof(m_prevKeys));
    std::memset(m_holdTime, 0, sizeof(m_holdTime));
    std::memset(m_lastRepeatTime, 0, sizeof(m_lastRepeatTime));
    for (int i = 0; i < KeyCount; ++i) {
        m_lastPressTime[i] = kNeverPressed;
        m_prevPressTime[i] = kNeverPressed;
    }
}

void Input::ResetMouseState() {
    std::memset(m_mouse, 0, sizeof(m_mouse));
    std::memset(m_prevMouse, 0, sizeof(m_prevMouse));
    m_mouseX = m_mouseY = m_mouseDX = m_mouseDY = 0;
    m_rawDX = m_rawDY = 0;
    m_wheelDelta = 0.0f;
    m_relativeLastX = m_relativeLastY = 0;
}

void Input::ResetActionState() {
    for (auto& t : m_actionTiming) t = ActionTiming{};
    for (auto& b : m_actionBuffers) b = ActionBufferEntry{};
    for (auto& seq : m_sequences) {
        seq.progress = 0;
        seq.triggered = false;
    }
    for (auto& e : m_actionCache) e = ActionCacheEntry{};
    m_actionCacheStamp = input_detail::kInitialActionCacheStamp;
}

void Input::ResetGamepadState() {
    m_connectedMask = 0;
    m_gamepadRescan = 0.0f;
    for (auto& f : m_gamepadFailures) f = 0;
    for (int i = 0; i < MaxGamepads; ++i) {
        m_rumbleDuration[i] = 0.0f; m_rumbleElapsed[i] = 0.0f;
        m_rumbleLeft[i] = 0.0f; m_rumbleRight[i] = 0.0f;
    }
    m_diPrevButtons = 0;
    m_diConnected = false;
    m_diPlaystation = false;
    for (auto& a : m_diPrevAxes) a = 0.0f;
    StopAllVibration();
    for (auto& gp : m_gamepads) gp = GamepadState{};
}

void Input::BeginFrame() {
    std::memcpy(m_prevKeys, m_keys, sizeof(m_keys));
    std::memcpy(m_prevMouse, m_mouse, sizeof(m_prevMouse));
    m_mouseDX = 0;
    m_mouseDY = 0;
    m_rawDX = 0;
    m_rawDY = 0;
    m_wheelDelta = 0.0f;
    for (auto& seq : m_sequences) seq.triggered = false;
    InvalidateActionCache();
}

void Input::Tick(float dt) {
    m_clock += dt;
    for (int i = 0; i < KeyCount; ++i) {
        if (m_keys[i]) {
            m_holdTime[i] += dt;
        } else {
            m_holdTime[i] = 0.0f;
            m_lastRepeatTime[i] = m_clock;
        }
    }
    for (auto& b : m_actionBuffers) {
        if (b.id != input_detail::kInvalidActionId && m_clock >= b.expiry) {
            b.id = input_detail::kInvalidActionId;
        }
    }
    InvalidateActionCache();
    UpdateVibration(dt);
    PollGamepads(dt);
}

void Input::SetSettings(const InputSettings& s) {
    m_settings = s;
    m_settings.mouseSensitivity =
        (std::max)(input_detail::kMinMouseSensitivity, (std::min)(m_settings.mouseSensitivity, input_detail::kMaxMouseSensitivity));
    m_settings.gamepadSensitivity =
        (std::max)(input_detail::kMinGamepadSensitivity,
                   (std::min)(m_settings.gamepadSensitivity, input_detail::kMaxGamepadSensitivity));
    m_settings.gamepadDeadZone =
        (std::max)(input_detail::kMinDeadZone, (std::min)(m_settings.gamepadDeadZone, input_detail::kMaxDeadZone));
    if (m_settings.maxTextLength > 0 && m_text.size() > m_settings.maxTextLength) {
        m_text.resize(m_settings.maxTextLength);
        if (m_textCursor > m_text.size()) m_textCursor = m_text.size();
    }
    InvalidateActionCache();
}

void Input::SetTextLimit(size_t maxLength) {
    m_settings.maxTextLength = maxLength;
    if (maxLength > 0 && m_text.size() > maxLength) {
        m_text.resize(maxLength);
        if (m_textCursor > maxLength) m_textCursor = maxLength;
    }
}

void Input::OnKeyDown(uint32_t vk) {
    if (vk >= KeyCount) return;
    m_lastDevice = InputDevice::KeyboardMouse;
    if (!m_keys[vk]) {
        m_prevPressTime[vk] = m_lastPressTime[vk];
        m_lastPressTime[vk] = m_clock;
        m_lastRepeatTime[vk] = m_clock;
        m_holdTime[vk] = 0.0f;
    }
    m_keys[vk] = true;
    // Ignore OS auto-repeat: event queue contains only real key presses.
    if (!m_prevKeys[vk]) {
        PushEvent(InputEvent::Type::KeyDown, vk);
        UpdateSequences(vk);
    }
    InvalidateActionCache();
}

void Input::OnKeyUp(uint32_t vk) {
    if (vk >= KeyCount) return;
    m_lastDevice = InputDevice::KeyboardMouse;
    m_keys[vk] = false;
    PushEvent(InputEvent::Type::KeyUp, vk);
    InvalidateActionCache();
}

bool Input::WasDoublePressed(uint32_t vk, float window) const {
    // The sentinel avoids treating the very first press (t≈0) as a double.
    if (vk >= KeyCount || !WasPressed(vk) || m_prevPressTime[vk] < kNoPreviousPress) return false;
    return (m_lastPressTime[vk] - m_prevPressTime[vk]) <= window;
}

bool Input::WasRepeated(uint32_t vk, float interval) const {
    if (vk >= KeyCount || !m_keys[vk]) return false;
    if (m_clock - m_lastRepeatTime[vk] < interval) return false;
    m_lastRepeatTime[vk] = m_clock;
    return true;
}

bool Input::AnyKeyDown() const {
    for (int i = 0; i < KeyCount; ++i) {
        if (m_keys[i]) return true;
    }
    return false;
}

bool Input::AnyKeyPressed() const {
    for (int i = 0; i < KeyCount; ++i) {
        if (m_keys[i] && !m_prevKeys[i]) return true;
    }
    return false;
}

int Input::HeldKeyCount() const {
    int count = 0;
    for (int i = 0; i < KeyCount; ++i) count += m_keys[i] ? 1 : 0;
    return count;
}

bool Input::AnyMouseButtonDown() const {
    for (int i = 0; i < MouseButtonCount; ++i) {
        if (m_mouse[i]) return true;
    }
    return false;
}

bool Input::AnyMouseButtonPressed() const {
    for (int i = 0; i < MouseButtonCount; ++i) {
        if (m_mouse[i] && !m_prevMouse[i]) return true;
    }
    return false;
}

int Input::HeldMouseButtonCount() const {
    int count = 0;
    for (int i = 0; i < MouseButtonCount; ++i) count += m_mouse[i] ? 1 : 0;
    return count;
}

void Input::SetMousePosition(int x, int y) {
    m_mouseX = x;
    m_mouseY = y;
}

bool Input::AnyInputDown() const {
    if (AnyKeyDown() || AnyMouseButtonDown()) return true;
    for (int i = 0; i < MaxGamepads; ++i) {
        if (m_gamepads[i].connected && m_gamepads[i].AnyButtonDown()) return true;
    }
    return false;
}

bool Input::AnyInputPressed() const {
    if (AnyKeyPressed() || AnyMouseButtonPressed()) return true;
    for (int i = 0; i < MaxGamepads; ++i) {
        if (m_gamepads[i].connected && m_gamepads[i].AnyButtonPressed()) return true;
    }
    return false;
}

void Input::OnMouseDown(int button) {
    if (button < 0 || button >= MouseButtonCount) return;
    m_lastDevice = InputDevice::KeyboardMouse;
    m_mouse[button] = true;
    PushEvent(InputEvent::Type::MouseDown, (uint32_t)button);
    InvalidateActionCache();
}

void Input::OnMouseUp(int button) {
    if (button < 0 || button >= MouseButtonCount) return;
    m_lastDevice = InputDevice::KeyboardMouse;
    m_mouse[button] = false;
    PushEvent(InputEvent::Type::MouseUp, (uint32_t)button);
    InvalidateActionCache();
}

void Input::OnMouseMove(int x, int y) {
    const float sens = m_settings.mouseSensitivity;
    const float invY = m_settings.invertMouseY ? input_detail::kInvertYScale : input_detail::kNormalYScale;

    if (m_relativeMouse && m_relativeHwnd) {
        int dx = (int)((x - m_relativeLastX) * sens);
        int dy = (int)((y - m_relativeLastY) * sens * invY);
        m_relativeLastX = x;
        m_relativeLastY = y;
        // With raw input the WM_INPUT deltas are authoritative; don't double count.
        if (!m_useRawMouse) {
            if (dx != 0 || dy != 0) m_lastDevice = InputDevice::KeyboardMouse;
            m_mouseDX += dx;
            m_mouseDY += dy;
            PushEvent(InputEvent::Type::MouseMove, 0, dx, dy);
        }
        m_mouseX = m_relativeCenterX;
        m_mouseY = m_relativeCenterY;
        // Avoid a SetCursorPos syscall per event; recenter only after drift.
        if (std::abs(x - m_relativeCenterX) > input_detail::kRelativeRecenterSlop ||
            std::abs(y - m_relativeCenterY) > input_detail::kRelativeRecenterSlop) {
            SetCursorPos(m_relativeCenterX, m_relativeCenterY);
            m_relativeLastX = m_relativeCenterX;
            m_relativeLastY = m_relativeCenterY;
        }
        return;
    }

    if (m_mouseX != 0 || m_mouseY != 0 || (x == 0 && y == 0)) {
        const int dx = (int)((x - m_mouseX) * sens);
        const int dy = (int)((y - m_mouseY) * sens * invY);
        if (dx != 0 || dy != 0) m_lastDevice = InputDevice::KeyboardMouse;
        m_mouseDX += dx;
        m_mouseDY += dy;
    }
    m_mouseX = x;
    m_mouseY = y;
    PushEvent(InputEvent::Type::MouseMove, 0, x, y);
}

void Input::OnMouseWheel(float delta) {
    m_lastDevice = InputDevice::KeyboardMouse;
    m_wheelDelta += delta;
    PushEvent(InputEvent::Type::MouseWheel, 0, 0, 0, (int)delta, delta);
}

void Input::OnRawMouseMove(int dx, int dy) {
    if (!m_useRawMouse) return;
    if (dx != 0 || dy != 0) m_lastDevice = InputDevice::KeyboardMouse;
    const float sens = m_settings.mouseSensitivity;
    const float invY = m_settings.invertMouseY ? input_detail::kInvertYScale : input_detail::kNormalYScale;
    const int sx = (int)(dx * sens);
    const int sy = (int)(dy * sens * invY);
    m_rawDX += sx;
    m_rawDY += sy;
    PushEvent(InputEvent::Type::MouseMove, 0, sx, sy);
}

void Input::EnableRelativeMouse(void* hwnd, bool enable) {
    HWND h = (HWND)hwnd;
    if (enable && h) {
        RECT rect;
        GetWindowRect(h, &rect);
        m_relativeCenterX = (rect.left + rect.right) / kWindowRectCenterDivisor;
        m_relativeCenterY = (rect.top + rect.bottom) / kWindowRectCenterDivisor;
        m_relativeHwnd = hwnd;
        m_relativeLastX = m_relativeCenterX;
        m_relativeLastY = m_relativeCenterY;
        // ShowCursor is a counter: hide/show only on transitions, otherwise
        // repeated calls (e.g. on WM_SIZE) leave the cursor hidden forever.
        if (!m_relativeMouse) {
            m_relativeMouse = true;
            ShowCursor(FALSE);
        }
        SetCursorPos(m_relativeCenterX, m_relativeCenterY);
        ClipCursor(&rect);
    } else if (m_relativeMouse) {
        m_relativeMouse = false;
        m_relativeHwnd = nullptr;
        ShowCursor(TRUE);
        ClipCursor(nullptr);
    }
}

void Input::OnChar(wchar_t ch) {
    m_lastDevice = InputDevice::KeyboardMouse;
    if (ch == kBackspaceChar) {
        if (m_textCursor > 0) {
            m_text.erase(m_textCursor - 1, kTextEraseCount);
            --m_textCursor;
        }
    } else if (ch == kDeleteChar) {
        if (m_textCursor < m_text.size()) m_text.erase(m_textCursor, kTextEraseCount);
    } else if (ch >= kFirstPrintableChar) {
        if (m_settings.maxTextLength == 0 || m_text.size() < m_settings.maxTextLength) {
            m_text.insert(m_textCursor, kTextEraseCount, ch);
            ++m_textCursor;
        }
    }
    PushEvent(InputEvent::Type::Char, (uint32_t)ch);
}

std::wstring Input::ConsumeText() {
    std::wstring out;
    out.swap(m_text);
    m_textCursor = 0;
    return out;
}

void Input::ClearText() {
    m_text.clear();
    m_textCursor = 0;
}

void Input::SetText(const std::wstring& text) {
    m_text = text;
    if (m_settings.maxTextLength > 0 && m_text.size() > m_settings.maxTextLength) {
        m_text.resize(m_settings.maxTextLength);
    }
    m_textCursor = m_text.size();
}

void Input::MoveTextCursor(int delta) {
    const long long pos = (long long)m_textCursor + delta;
    m_textCursor = pos < 0 ? 0 : (pos > (long long)m_text.size() ? m_text.size() : (size_t)pos);
}

void Input::DeleteTextAtCursor() {
    if (m_textCursor < m_text.size()) m_text.erase(m_textCursor, kTextEraseCount);
}

void Input::InsertText(const std::wstring& text) {
    size_t count = text.size();
    if (m_settings.maxTextLength > 0) {
        const size_t room = m_text.size() < m_settings.maxTextLength
            ? m_settings.maxTextLength - m_text.size() : 0;
        if (count > room) count = room;
        if (count == 0) return;
    }
    m_text.insert(m_textCursor, text, 0, count);
    m_textCursor += count;
}

InputContext& Input::AddContext(const std::string& name) {
    auto it = m_contexts.find(name);
    if (it != m_contexts.end()) return it->second;
    return m_contexts.emplace(name, InputContext{}).first->second;
}

InputContext* Input::GetContext(const std::string& name) {
    auto it = m_contexts.find(name);
    return it == m_contexts.end() ? nullptr : &it->second;
}

const InputContext* Input::GetContext(const std::string& name) const {
    auto it = m_contexts.find(name);
    return it == m_contexts.end() ? nullptr : &it->second;
}

bool Input::RemoveContext(const std::string& name) {
    if (name == kDefaultContextName) return false; // default context is permanent
    auto it = m_contexts.find(name);
    if (it == m_contexts.end()) return false;
    m_contexts.erase(it);
    m_contextStack.erase(std::remove(m_contextStack.begin(), m_contextStack.end(), name),
                         m_contextStack.end());
    RebuildContextCache();
    return true;
}

bool Input::IsContextActive(const std::string& name) const {
    return std::find(m_contextStack.begin(), m_contextStack.end(), name) != m_contextStack.end();
}

void Input::PushContext(const std::string& name) {
    if (m_contexts.find(name) != m_contexts.end()) {
        m_contextStack.push_back(name);
        RebuildContextCache();
    }
}

void Input::PushContextUnique(const std::string& name) {
    if (!IsContextActive(name)) PushContext(name);
}

bool Input::SetActiveContext(const std::string& name) {
    if (m_contexts.find(name) == m_contexts.end()) return false;
    m_contextStack.resize(kMinContextStackDepth);
    m_contextStack[0] = kDefaultContextName;
    m_contextStack.push_back(name);
    RebuildContextCache();
    return true;
}

void Input::PopContext() {
    if (m_contextStack.size() > kMinContextStackDepth) {
        m_contextStack.pop_back();
        RebuildContextCache();
    }
}

bool Input::PopContext(const std::string& name) {
    auto it = std::find(m_contextStack.begin(), m_contextStack.end(), name);
    if (it == m_contextStack.end()) return false;
    m_contextStack.erase(it, m_contextStack.end());
    if (m_contextStack.empty()) m_contextStack.push_back(kDefaultContextName);
    RebuildContextCache();
    return true;
}

void Input::ClearContexts() {
    AddContext(kDefaultContextName);
    m_contextStack.clear();
    m_contextStack.push_back(kDefaultContextName);
    RebuildContextCache();
}

std::string Input::ActiveContextName() const {
    return m_contextStack.empty() ? std::string() : m_contextStack.back();
}

const InputContext* Input::ActiveContext() const {
    if (m_contextCache.empty()) return nullptr;
    return m_contextCache.back();
}

void Input::RebuildContextCache() {
    m_contextCache.clear();
    m_contextCache.reserve(m_contextStack.size());
    for (const auto& name : m_contextStack) {
        auto it = m_contexts.find(name);
        if (it != m_contexts.end()) m_contextCache.push_back(&it->second);
    }
    InvalidateActionCache();
}

const InputContext* Input::FindContextForAction(ActionId action) const {
    for (auto it = m_contextCache.rbegin(); it != m_contextCache.rend(); ++it) {
        if ((*it)->HasAction(action)) return *it;
    }
    return nullptr;
}

void Input::Bind(ActionId action, uint32_t vk) { AddContext(kDefaultContextName).Bind(action, vk); InvalidateActionCache(); }
void Input::Bind(ActionId action, MouseButton button) { AddContext(kDefaultContextName).Bind(action, button); InvalidateActionCache(); }
void Input::Bind(ActionId action, GamepadButton button) { AddContext(kDefaultContextName).Bind(action, button); InvalidateActionCache(); }
void Input::Bind(ActionId action, GamepadTrigger trigger, float threshold) {
    AddContext(kDefaultContextName).Bind(action, trigger, threshold);
    InvalidateActionCache();
}
void Input::BindAxis(ActionId action, GamepadAxis axis, float threshold, float direction) {
    AddContext(kDefaultContextName).BindAxis(action, axis, threshold, direction);
    InvalidateActionCache();
}
void Input::BindChord(ActionId action, const std::vector<uint32_t>& keys) {
    AddContext(kDefaultContextName).BindChord(action, keys);
    InvalidateActionCache();
}
void Input::Bind(ActionId action, const Binding& binding) {
    AddContext(kDefaultContextName).Bind(action, binding);
    InvalidateActionCache();
}
void Input::ClearAction(ActionId action) {
    AddContext(kDefaultContextName).ClearAction(action);
    ClearActionState(action);
    InvalidateActionCache();
}
void Input::SetBindings(ActionId action, const std::vector<Binding>& bindings) {
    AddContext(kDefaultContextName).SetBindings(action, bindings);
    InvalidateActionCache();
}
const std::vector<Input::Binding>& Input::GetBindings(ActionId action) const {
    static const std::vector<Binding> empty;
    const auto it = m_contexts.find(kDefaultContextName);
    return it == m_contexts.end() ? empty : it->second.GetBindings(action);
}
void Input::ClearBindings() { AddContext(kDefaultContextName).Clear(); InvalidateActionCache(); }
void Input::ClearAllBindings() {
    for (auto& kv : m_contexts) kv.second.Clear();
    m_sequences.clear();
    ResetActionState();
}

void Input::InvalidateActionCache() const {
    if (++m_actionCacheStamp == 0) {
        m_actionCacheStamp = input_detail::kInitialActionCacheStamp;
        for (auto& e : m_actionCache) e.stamp = 0;
    }
}

Input::ActionTiming* Input::FindTiming(ActionId action) const {
    const size_t mask = input_detail::kActionSlotMask;
    size_t i = (size_t)action & mask;
    for (size_t n = 0; n < input_detail::kActionSlotCount; ++n) {
        ActionTiming& e = m_actionTiming[(i + n) & mask];
        if (e.id == action) return &e;
        if (e.id == input_detail::kInvalidActionId) return nullptr;
    }
    return nullptr;
}

Input::ActionTiming& Input::EnsureTiming(ActionId action) const {
    const size_t mask = input_detail::kActionSlotMask;
    size_t i = (size_t)action & mask;
    ActionTiming* firstFree = nullptr;
    for (size_t n = 0; n < input_detail::kActionSlotCount; ++n) {
        ActionTiming& e = m_actionTiming[(i + n) & mask];
        if (e.id == action) return e;
        if (e.id == input_detail::kInvalidActionId) {
            if (!firstFree) firstFree = &e;
            break; // linear probing: first empty ends the cluster for this hash
        }
    }
    ActionTiming& slot = firstFree ? *firstFree : m_actionTiming[i]; // fallback: overwrite home slot
    slot = ActionTiming{};
    slot.id = action;
    slot.downTime = kNeverPressed;
    slot.repeatTime = kNeverPressed;
    slot.lastPressTime = kNeverPressed;
    slot.prevPressTime = kNeverPressed;
    return slot;
}

void Input::ClearTiming(ActionId action) const {
    if (ActionTiming* t = FindTiming(action)) {
        t->downTime = kNeverPressed;
        t->repeatTime = kNeverPressed;
        t->lastPressTime = kNeverPressed;
        t->prevPressTime = kNeverPressed;
    }
}

void Input::ClearActionState(ActionId action) {
    ClearTiming(action);
    for (auto& b : m_actionBuffers) {
        if (b.id == action) b = ActionBufferEntry{};
    }
}

uint8_t Input::ActionFlags(ActionId action) const {
    ActionCacheEntry& slot = m_actionCache[action & ActionCacheMask];
    if (slot.stamp == m_actionCacheStamp && slot.id == action) return slot.flags;
    uint8_t flags = 0;
    if (const auto* ctx = FindContextForAction(action)) {
        flags = ctx->ActionFlags(*this, action);
    }
    for (const auto& seq : m_sequences) {
        if (seq.action == action && seq.triggered) {
            flags |= ToMask(ActionFlag::Pressed); // sequence completion acts as a press
            break;
        }
    }
    // Keep hold/repeat/double-press timers tied to real edges, not to the first query.
    if (flags & (ToMask(ActionFlag::Pressed) | ToMask(ActionFlag::Down))) {
        ActionTiming& t = EnsureTiming(action);
        if (flags & ToMask(ActionFlag::Pressed)) {
            t.downTime = m_clock;
            t.repeatTime = kNeverPressed;
            t.prevPressTime = t.lastPressTime;
            t.lastPressTime = m_clock;
        } else if (t.downTime < kNoPreviousPress) {
            t.downTime = m_clock;
        }
    } else if (ActionTiming* t = FindTiming(action)) {
        t->downTime = kNeverPressed;
        t->repeatTime = kNeverPressed;
    }
    slot.id = action;
    slot.flags = flags;
    slot.stamp = m_actionCacheStamp;
    return flags;
}

bool Input::IsActionDown(ActionId action) const { return (ActionFlags(action) & ToMask(ActionFlag::Down)) != 0; }
bool Input::ActionPressed(ActionId action) const { return (ActionFlags(action) & ToMask(ActionFlag::Pressed)) != 0; }
bool Input::ActionReleased(ActionId action) const { return (ActionFlags(action) & ToMask(ActionFlag::Released)) != 0; }
float Input::ActionAxis(ActionId negative, ActionId positive) const {
    const auto* neg = FindContextForAction(negative);
    const auto* pos = FindContextForAction(positive);
    float v = 0.0f;
    if (neg && neg->IsActionDown(*this, negative)) v -= input_detail::kAxisMax;
    if (pos && pos->IsActionDown(*this, positive)) v += input_detail::kAxisMax;
    return v;
}

float Input::ActionValue(ActionId action) const {
    const auto* ctx = FindContextForAction(action);
    return ctx ? ctx->ActionValue(*this, action) : 0.0f;
}

float Input::ActionValue(ActionId negative, ActionId positive) const {
    return ActionValue(positive) - ActionValue(negative);
}

Axis2 Input::ActionVector(ActionId left, ActionId right, ActionId up, ActionId down) const {
    return { ActionValue(left, right), ActionValue(up, down) };
}

void Input::BindSequence(ActionId action, const std::vector<uint32_t>& keys, float maxGap) {
    if (keys.empty()) return;
    if (maxGap <= 0.0f) maxGap = input_detail::kDefaultSequenceMaxGap;
    for (auto& s : m_sequences) {
        if (s.action == action) {
            s.keys = keys;
            s.maxGap = maxGap;
            s.progress = 0;
            s.triggered = false;
            InvalidateActionCache();
            return;
        }
    }
    SequenceState s;
    s.action = action;
    s.keys = keys;
    s.maxGap = maxGap;
    m_sequences.push_back(std::move(s));
    InvalidateActionCache();
}

void Input::ClearSequence(ActionId action) {
    const auto oldSize = m_sequences.size();
    m_sequences.erase(std::remove_if(m_sequences.begin(), m_sequences.end(),
                                     [action](const SequenceState& s) { return s.action == action; }),
                      m_sequences.end());
    if (m_sequences.size() != oldSize) InvalidateActionCache();
}

void Input::ClearSequences() {
    if (!m_sequences.empty()) {
        m_sequences.clear();
        InvalidateActionCache();
    }
}

void Input::UpdateSequences(uint32_t vk) {
    for (auto& s : m_sequences) {
        if (s.keys.empty()) continue;
        if (vk == s.keys[s.progress]) {
            if (s.progress > 0 && (m_clock - s.lastTime) > s.maxGap) {
                s.progress = (vk == s.keys[0]) ? 1 : 0;
            } else {
                ++s.progress;
            }
            s.lastTime = m_clock;
            if (s.progress >= s.keys.size()) {
                s.triggered = true;
                s.progress = 0;
            }
        } else if (vk == s.keys[0]) {
            s.progress = 1;
            s.lastTime = m_clock;
        } else {
            s.progress = 0;
        }
    }
}

float Input::ActionHoldTime(ActionId action) const {
    if (!IsActionDown(action)) return 0.0f; // timers are cleared by ActionFlags
    const ActionTiming* t = FindTiming(action);
    return t ? m_clock - t->downTime : 0.0f;
}

bool Input::WasActionDoublePressed(ActionId action, float window) const {
    if (!(ActionFlags(action) & ToMask(ActionFlag::Pressed))) return false;
    const ActionTiming* t = FindTiming(action);
    return t && t->prevPressTime >= kNoPreviousPress &&
           (t->lastPressTime - t->prevPressTime) <= window;
}

bool Input::ActionRepeated(ActionId action, float initialDelay, float repeatInterval) const {
    if (initialDelay < 0.0f) initialDelay = 0.0f;
    if (repeatInterval < kMinActionRepeatInterval) repeatInterval = kMinActionRepeatInterval;
    const float hold = ActionHoldTime(action);
    if (hold < initialDelay) return false;
    ActionTiming& t = EnsureTiming(action);
    if (t.repeatTime < kNoPreviousPress || m_clock >= t.repeatTime) {
        t.repeatTime = m_clock + repeatInterval;
        return true;
    }
    return false;
}

void Input::BufferAction(ActionId action, float window) {
    const float expiry = m_clock + (window > 0.0f ? window : 0.0f);
    for (auto& b : m_actionBuffers) {
        if (b.id == action) { b.expiry = expiry; return; }
    }
    for (auto& b : m_actionBuffers) {
        if (b.id == input_detail::kInvalidActionId) { b.id = action; b.expiry = expiry; return; }
    }
    // Full: overwrite the entry with the soonest expiry.
    auto* oldest = &m_actionBuffers[0];
    for (auto& b : m_actionBuffers) {
        if (b.expiry < oldest->expiry) oldest = &b;
    }
    oldest->id = action;
    oldest->expiry = expiry;
}

bool Input::WasActionBuffered(ActionId action) const {
    for (const auto& b : m_actionBuffers) {
        if (b.id == action) return m_clock < b.expiry;
    }
    return false;
}

bool Input::ConsumeAction(ActionId action) {
    for (auto& b : m_actionBuffers) {
        if (b.id == action && m_clock < b.expiry) {
            b.id = input_detail::kInvalidActionId;
            return true;
        }
    }
    return false;
}

float Input::BufferedActionRemaining(ActionId action) const {
    for (const auto& b : m_actionBuffers) {
        if (b.id == action) return m_clock < b.expiry ? b.expiry - m_clock : 0.0f;
    }
    return 0.0f;
}

void Input::ClearActionBuffers() {
    for (auto& b : m_actionBuffers) b.id = input_detail::kInvalidActionId;
}

std::string Input::SerializeBindings() const {
    // Sorted output: stable diffs and reproducible configs (unordered_map order
    // would otherwise change between runs).
    std::vector<std::string> contextNames;
    contextNames.reserve(m_contexts.size());
    for (const auto& kv : m_contexts) contextNames.push_back(kv.first);
    std::sort(contextNames.begin(), contextNames.end());

    std::ostringstream out;
    out << kBindingsHeader << '\n';
    for (const auto& ctx : contextNames) {
        const auto& ctxObj = m_contexts.at(ctx);
        std::vector<ActionId> actions;
        actions.reserve(ctxObj.m_bindings.size() + ctxObj.m_chords.size());
        for (const auto& bkv : ctxObj.m_bindings) actions.push_back(bkv.first);
        for (const auto& ckv : ctxObj.m_chords) {
            if (ctxObj.m_bindings.find(ckv.first) == ctxObj.m_bindings.end())
                actions.push_back(ckv.first);
        }
        std::sort(actions.begin(), actions.end());
        for (ActionId action : actions) {
            auto bit = ctxObj.m_bindings.find(action);
            if (bit != ctxObj.m_bindings.end()) {
                for (const auto& b : bit->second) {
                    out << ctx << ' ' << action << ' ' << SourceName(b.source)
                        << ' ' << b.code << ' ' << b.threshold << ' ' << b.direction << '\n';
                }
            }
            auto cit = ctxObj.m_chords.find(action);
            if (cit != ctxObj.m_chords.end()) {
                for (const auto& chord : cit->second) {
                    out << ctx << ' ' << action << ' ' << kSourceChord;
                    for (uint32_t vk : chord) out << ' ' << vk;
                    out << '\n';
                }
            }
        }
    }
    for (const auto& seq : m_sequences) {
        out << kSourceSeq << ' ' << seq.action << ' ' << seq.maxGap;
        for (uint32_t vk : seq.keys) out << ' ' << vk;
        out << '\n';
    }
    return out.str();
}

bool Input::DeserializeBindings(const std::string& text) {
    for (auto& kv : m_contexts) kv.second.Clear();
    m_sequences.clear();
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == kCommentPrefix) continue;
        std::istringstream ls(line);
        std::string ctx, actionStr, src;
        if (!(ls >> ctx >> actionStr >> src)) continue;
        if (ctx == kSourceSeq) {
            // Format: seq <action> <maxGap> <k1> <k2> ...
            unsigned int action = 0;
            float maxGap = input_detail::kDefaultSequenceMaxGap;
            try { action = static_cast<unsigned int>(std::stoul(actionStr)); }
            catch (...) { continue; }
            try { maxGap = std::stof(src); } catch (...) { continue; }
            std::vector<uint32_t> keys;
            uint32_t vk;
            while (ls >> vk) keys.push_back(vk);
            BindSequence(action, keys, maxGap);
            continue;
        }
        unsigned int action = 0;
        try { action = static_cast<unsigned int>(std::stoul(actionStr)); }
        catch (...) { continue; }
        auto& ctxObj = AddContext(ctx);
        if (src == kSourceChord) {
            std::vector<uint32_t> chord;
            uint32_t vk;
            while (ls >> vk) chord.push_back(vk);
            ctxObj.BindChord(action, chord);
            continue;
        }
        Binding::Source source;
        if (!ParseSource(src, source)) continue;
        unsigned int code = 0;
        float threshold = kDefaultAxisThreshold, direction = input_detail::kDirectionPositive;
        if (!(ls >> code)) continue;
        if (!(ls >> threshold)) threshold = kDefaultAxisThreshold;
        if (!(ls >> direction)) direction = input_detail::kDirectionPositive;
        ctxObj.m_bindings[action].push_back(NormalizeBinding({ source, code, threshold, direction }));
    }
    InvalidateActionCache();
    return true;
}

bool Input::SaveBindings(const std::string& path) const {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << SerializeBindings();
    return file.good();
}

bool Input::LoadBindings(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream ss;
    ss << file.rdbuf();
    return DeserializeBindings(ss.str());
}

bool Input::CaptureBinding(Binding& out) {
    // Scan the ring without heap allocation (rare path, but keeps the no-alloc story).
    size_t consumed = 0;
    bool found = false;
    Binding candidate;
    for (size_t i = 0; i < m_eventCount && !found; ++i) {
        const auto& ev = m_eventBuffer[(m_eventHead + i) % EventCapacity];
        switch (ev.type) {
        case InputEvent::Type::KeyDown:
            candidate = { Binding::Source::Key, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1; found = true; break;
        case InputEvent::Type::MouseDown:
            candidate = { Binding::Source::Mouse, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1; found = true; break;
        case InputEvent::Type::GamepadButtonDown:
            candidate = { Binding::Source::Gamepad, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1; found = true; break;
        case InputEvent::Type::GamepadAxis:
            if (std::abs(ev.value) >= kAxisCaptureThreshold) {
                candidate = { Binding::Source::Axis, ev.code, kAxisCaptureThreshold,
                              ev.value >= input_detail::kAxisMin ? input_detail::kDirectionPositive
                                                                 : input_detail::kDirectionNegative };
                consumed = i + 1; found = true;
            }
            break;
        default:
            break;
        }
    }
    if (!found) return false;
    out = candidate;
    // Drop consumed prefix; keep tail.
    m_eventHead = (m_eventHead + consumed) % EventCapacity;
    m_eventCount -= consumed;
    return true;
}

std::vector<Input::BindingConflict> Input::FindBindingConflicts() const {
    struct Entry {
        std::string context;
        ActionId action;
        Binding binding;
        std::vector<uint32_t> chord;
        bool isChord;
    };
    std::vector<Entry> entries;
    std::vector<std::string> contextNames;
    contextNames.reserve(m_contexts.size());
    for (const auto& kv : m_contexts) contextNames.push_back(kv.first);
    std::sort(contextNames.begin(), contextNames.end());
    for (const std::string& ctx : contextNames) {
        const InputContext& c = m_contexts.at(ctx);
        std::vector<ActionId> actions;
        actions.reserve(c.m_bindings.size() + c.m_chords.size());
        for (const auto& b : c.m_bindings) actions.push_back(b.first);
        for (const auto& ch : c.m_chords) actions.push_back(ch.first);
        std::sort(actions.begin(), actions.end());
        actions.erase(std::unique(actions.begin(), actions.end()), actions.end());
        for (ActionId action : actions) {
            auto bit = c.m_bindings.find(action);
            if (bit != c.m_bindings.end()) {
                for (const auto& b : bit->second) {
                    entries.push_back({ ctx, action, b, {}, false });
                }
            }
            auto cit = c.m_chords.find(action);
            if (cit != c.m_chords.end()) {
                for (const auto& ch : cit->second) {
                    entries.push_back({ ctx, action, {}, ch, true });
                }
            }
        }
    }

    auto sameTrigger = [](const Entry& a, const Entry& b) {
        if (a.isChord != b.isChord) return false;
        if (a.isChord) {
            if (a.chord.size() != b.chord.size()) return false;
            std::vector<uint32_t> sa = a.chord, sb = b.chord;
            std::sort(sa.begin(), sa.end());
            std::sort(sb.begin(), sb.end());
            return sa == sb;
        }
        if (a.binding.source != b.binding.source || a.binding.code != b.binding.code) return false;
        if (a.binding.source == Binding::Source::Axis) {
            return a.binding.direction == b.binding.direction;
        }
        return true;
    };

    std::vector<BindingConflict> out;
    for (size_t i = 0; i < entries.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (sameTrigger(entries[i], entries[j])) {
                out.push_back({ entries[i].context, entries[i].action, entries[i].binding, entries[i].chord });
                break;
            }
        }
    }
    return out;
}

void Input::PushEvent(InputEvent::Type type, uint32_t code, int x, int y,
                      int delta, float value) {
    // Ring buffer: no allocation; the oldest event is overwritten when full.
    if (m_eventCount == EventCapacity) {
        m_eventHead = (m_eventHead + 1) % EventCapacity;
        --m_eventCount;
    }
    m_eventBuffer[(m_eventHead + m_eventCount) % EventCapacity] = { type, code, x, y, delta, value, m_clock };
    ++m_eventCount;
}

void Input::PollEventsInto(std::vector<InputEvent>& out) {
    out.reserve(out.size() + m_eventCount);
    for (size_t i = 0; i < m_eventCount; ++i) {
        out.push_back(m_eventBuffer[(m_eventHead + i) % EventCapacity]);
    }
    m_eventHead = 0;
    m_eventCount = 0;
}

void Input::PeekEventsInto(std::vector<InputEvent>& out) const {
    out.reserve(out.size() + m_eventCount);
    for (size_t i = 0; i < m_eventCount; ++i) {
        out.push_back(m_eventBuffer[(m_eventHead + i) % EventCapacity]);
    }
}

std::vector<InputEvent> Input::PollEvents() {
    std::vector<InputEvent> out;
    PollEventsInto(out);
    return out;
}

void Input::ClearEvents() {
    m_eventHead = 0;
    m_eventCount = 0;
}

void Input::Reset() {
    ResetKeyboardState();
    ResetMouseState();
    ResetActionState();
    m_text.clear();
    m_textCursor = 0;
    m_lastDevice = InputDevice::None;
    m_eventHead = 0;
    m_eventCount = 0;
    ResetGamepadState();
}

// ------------------------------------------------------------
// Human-readable names (rebinding UI / debug overlays)
// ------------------------------------------------------------
const char* KeyName(uint32_t vk) {
    switch (vk) {
    case VK_BACK: return "Backspace";
    case VK_TAB: return "Tab";
    case VK_RETURN: return "Enter";
    case VK_SHIFT: return "Shift";
    case VK_CONTROL: return "Ctrl";
    case VK_MENU: return "Alt";
    case VK_PAUSE: return "Pause";
    case VK_CAPITAL: return "CapsLock";
    case VK_ESCAPE: return "Esc";
    case VK_SPACE: return "Space";
    case VK_PRIOR: return "PageUp";
    case VK_NEXT: return "PageDown";
    case VK_END: return "End";
    case VK_HOME: return "Home";
    case VK_LEFT: return "Left";
    case VK_UP: return "Up";
    case VK_RIGHT: return "Right";
    case VK_DOWN: return "Down";
    case VK_INSERT: return "Insert";
    case VK_DELETE: return "Delete";
    case VK_LWIN: return "LWin";
    case VK_RWIN: return "RWin";
    case VK_NUMPAD0: return "Num0";
    case VK_NUMPAD1: return "Num1";
    case VK_NUMPAD2: return "Num2";
    case VK_NUMPAD3: return "Num3";
    case VK_NUMPAD4: return "Num4";
    case VK_NUMPAD5: return "Num5";
    case VK_NUMPAD6: return "Num6";
    case VK_NUMPAD7: return "Num7";
    case VK_NUMPAD8: return "Num8";
    case VK_NUMPAD9: return "Num9";
    case VK_MULTIPLY: return "Num*";
    case VK_ADD: return "Num+";
    case VK_SUBTRACT: return "Num-";
    case VK_DECIMAL: return "Num.";
    case VK_DIVIDE: return "Num/";
    case VK_F1: return "F1";
    case VK_F2: return "F2";
    case VK_F3: return "F3";
    case VK_F4: return "F4";
    case VK_F5: return "F5";
    case VK_F6: return "F6";
    case VK_F7: return "F7";
    case VK_F8: return "F8";
    case VK_F9: return "F9";
    case VK_F10: return "F10";
    case VK_F11: return "F11";
    case VK_F12: return "F12";
    case VK_LSHIFT: return "LShift";
    case VK_RSHIFT: return "RShift";
    case VK_LCONTROL: return "LCtrl";
    case VK_RCONTROL: return "RCtrl";
    case VK_LMENU: return "LAlt";
    case VK_RMENU: return "RAlt";
    case VK_OEM_1: return ";";
    case VK_OEM_PLUS: return "=";
    case VK_OEM_COMMA: return ",";
    case VK_OEM_MINUS: return "-";
    case VK_OEM_PERIOD: return ".";
    case VK_OEM_2: return "/";
    case VK_OEM_3: return "`";
    case VK_OEM_4: return "[";
    case VK_OEM_5: return "\\";
    case VK_OEM_6: return "]";
    case VK_OEM_7: return "'";
    default: break;
    }
    static const char* kDigits[] = { "0","1","2","3","4","5","6","7","8","9" };
    static const char* kLetters[] = {
        "A","B","C","D","E","F","G","H","I","J","K","L","M",
        "N","O","P","Q","R","S","T","U","V","W","X","Y","Z"
    };
    if (vk >= '0' && vk <= '9') return kDigits[vk - '0'];
    if (vk >= 'A' && vk <= 'Z') return kLetters[vk - 'A'];
    static thread_local char unknown[16];
    std::snprintf(unknown, sizeof(unknown), "VK_%u", vk);
    return unknown;
}

const char* MouseButtonName(MouseButton button) {
    switch (button) {
    case MouseButton::Left: return "LMB";
    case MouseButton::Right: return "RMB";
    case MouseButton::Middle: return "MMB";
    case MouseButton::X1: return "X1";
    case MouseButton::X2: return "X2";
    default: return "Unknown";
    }
}

const char* GamepadButtonName(GamepadButton button) {
    switch (button) {
    case GamepadButton::DPadUp: return "DPadUp";
    case GamepadButton::DPadDown: return "DPadDown";
    case GamepadButton::DPadLeft: return "DPadLeft";
    case GamepadButton::DPadRight: return "DPadRight";
    case GamepadButton::Start: return "Start";
    case GamepadButton::Back: return "Back";
    case GamepadButton::LeftThumb: return "LThumb";
    case GamepadButton::RightThumb: return "RThumb";
    case GamepadButton::LeftShoulder: return "LB";
    case GamepadButton::RightShoulder: return "RB";
    case GamepadButton::A: return "A";
    case GamepadButton::B: return "B";
    case GamepadButton::X: return "X";
    case GamepadButton::Y: return "Y";
    default: return "Unknown";
    }
}

const char* GamepadAxisName(GamepadAxis axis) {
    switch (axis) {
    case GamepadAxis::LeftX: return "LeftX";
    case GamepadAxis::LeftY: return "LeftY";
    case GamepadAxis::RightX: return "RightX";
    case GamepadAxis::RightY: return "RightY";
    case GamepadAxis::LeftTrigger: return "LeftTrigger";
    case GamepadAxis::RightTrigger: return "RightTrigger";
    default: return "Unknown";
    }
}

std::string BindingName(const InputContext::Binding& binding) {
    using B = InputContext::Binding;
    switch (binding.source) {
    case B::Source::Key: return KeyName(binding.code);
    case B::Source::Mouse: return MouseButtonName(static_cast<MouseButton>(binding.code));
    case B::Source::Gamepad: return GamepadButtonName(static_cast<GamepadButton>(binding.code));
    case B::Source::Axis: {
        std::string name = GamepadAxisName(static_cast<GamepadAxis>(binding.code));
        name += binding.direction >= 0.0f ? "+" : "-";
        return name;
    }
    }
    return "Unknown";
}

} // namespace lightfeather
