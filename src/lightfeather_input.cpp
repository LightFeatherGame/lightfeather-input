#include "lightfeather_input.h"
#include <windows.h>
#include <algorithm>
#include <fstream>
#include <sstream>

namespace lightfeather {
namespace {

// --- Bindings config format ---
constexpr const char* kBindingsHeader = "# lightfeather-input bindings v1";
constexpr const char* kDefaultContextName = "default";
constexpr const char* kSourceKey = "key";
constexpr const char* kSourceMouse = "mouse";
constexpr const char* kSourceGamepad = "pad";
constexpr const char* kSourceAxis = "axis";
constexpr const char* kSourceChord = "chord";
constexpr char kCommentPrefix = '#';

// --- State sentinels and value ranges ---
// Sentinel for "this input was never pressed" timestamps.
constexpr float kNeverPressed = -1.0f;
// Any press timestamp below 0 is the never-pressed sentinel.
constexpr float kNoPreviousPress = 0.0f;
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

} // namespace

// ------------------------------------------------------------
// InputContext
// ------------------------------------------------------------
void InputContext::Bind(ActionId action, uint32_t vk) {
    m_bindings[action].push_back({ Binding::Source::Key, vk, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, MouseButton button) {
    m_bindings[action].push_back({ Binding::Source::Mouse, (uint32_t)button, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, GamepadButton button) {
    m_bindings[action].push_back({ Binding::Source::Gamepad, (uint16_t)button, input_detail::kAxisMin, input_detail::kDirectionPositive });
}
void InputContext::Bind(ActionId action, GamepadTrigger trigger, float threshold) {
    BindAxis(action, trigger == GamepadTrigger::Left ? GamepadAxis::LeftTrigger
                                                     : GamepadAxis::RightTrigger,
             threshold, input_detail::kDirectionPositive);
}
void InputContext::BindAxis(ActionId action, GamepadAxis axis, float threshold, float direction) {
    threshold = threshold < input_detail::kAxisMin ? input_detail::kAxisMin : (threshold > input_detail::kAxisMax ? input_detail::kAxisMax : threshold);
    m_bindings[action].push_back({ Binding::Source::Axis, (uint32_t)axis,
                                   threshold, direction >= input_detail::kAxisMin ? input_detail::kDirectionPositive
                                                                    : input_detail::kDirectionNegative });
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
    m_bindings[action] = bindings;
    m_chords.erase(action);
}
const std::vector<InputContext::Binding>& InputContext::GetBindings(ActionId action) const {
    static const std::vector<Binding> empty;
    auto it = m_bindings.find(action);
    return it == m_bindings.end() ? empty : it->second;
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

void Input::BeginFrame() {
    std::memcpy(m_prevKeys, m_keys, sizeof(m_keys));
    std::memcpy(m_prevMouse, m_mouse, sizeof(m_mouse));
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
    if (!m_actionBuffers.empty()) {
        for (auto it = m_actionBuffers.begin(); it != m_actionBuffers.end();) {
            if (m_clock >= it->second) it = m_actionBuffers.erase(it);
            else ++it;
        }
    }
    InvalidateActionCache();
    PollGamepads(dt);
}

void Input::SetSettings(const InputSettings& s) {
    m_settings = s;
    m_settings.mouseSensitivity =
        (std::max)(input_detail::kMinMouseSensitivity, (std::min)(m_settings.mouseSensitivity, input_detail::kMaxMouseSensitivity));
    m_settings.gamepadSensitivity = (std::max)(input_detail::kMinGamepadSensitivity, m_settings.gamepadSensitivity);
    m_settings.gamepadDeadZone =
        (std::max)(input_detail::kMinDeadZone, (std::min)(m_settings.gamepadDeadZone, input_detail::kMaxDeadZone));
    InvalidateActionCache();
}

void Input::OnKeyDown(uint32_t vk) {
    if (vk >= KeyCount) return;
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

void Input::OnMouseDown(int button) {
    if (button < 0 || button >= MouseButtonCount) return;
    m_mouse[button] = true;
    PushEvent(InputEvent::Type::MouseDown, (uint32_t)button);
    InvalidateActionCache();
}

void Input::OnMouseUp(int button) {
    if (button < 0 || button >= MouseButtonCount) return;
    m_mouse[button] = false;
    PushEvent(InputEvent::Type::MouseUp, (uint32_t)button);
    InvalidateActionCache();
}

void Input::OnMouseMove(int x, int y) {
    const float sens = m_settings.mouseSensitivity;
    const float invY = m_settings.invertMouseY ? input_detail::kInvertYScale : input_detail::kNormalYScale;

    if (m_relativeMouse && m_relativeHwnd) {
        int dx = (int)((x - m_relativeCenterX) * sens);
        int dy = (int)((y - m_relativeCenterY) * sens * invY);
        // With raw input the WM_INPUT deltas are authoritative; don't double count.
        if (!m_useRawMouse) {
            m_mouseDX += dx;
            m_mouseDY += dy;
        }
        m_mouseX = m_relativeCenterX;
        m_mouseY = m_relativeCenterY;
        SetCursorPos(m_relativeCenterX, m_relativeCenterY);
        // Raw input already queued an accurate MouseMove event.
        if (!m_useRawMouse) PushEvent(InputEvent::Type::MouseMove, 0, dx, dy);
        return;
    }

    if (m_mouseX != 0 || m_mouseY != 0 || (x == 0 && y == 0)) {
        m_mouseDX += (int)((x - m_mouseX) * sens);
        m_mouseDY += (int)((y - m_mouseY) * sens * invY);
    }
    m_mouseX = x;
    m_mouseY = y;
    PushEvent(InputEvent::Type::MouseMove, 0, x, y);
}

void Input::OnMouseWheel(float delta) {
    m_wheelDelta += delta;
    PushEvent(InputEvent::Type::MouseWheel, 0, 0, 0, (int)delta);
}

void Input::OnRawMouseMove(int dx, int dy) {
    if (!m_useRawMouse) return;
    const float sens = m_settings.mouseSensitivity;
    const float invY = m_settings.invertMouseY ? input_detail::kInvertYScale : input_detail::kNormalYScale;
    m_rawDX += (int)(dx * sens);
    m_rawDY += (int)(dy * sens * invY);
    PushEvent(InputEvent::Type::MouseMove, 0, dx, dy);
}

void Input::EnableRelativeMouse(void* hwnd, bool enable) {
    HWND h = (HWND)hwnd;
    if (enable && h) {
        RECT rect;
        GetWindowRect(h, &rect);
        m_relativeCenterX = (rect.left + rect.right) / kWindowRectCenterDivisor;
        m_relativeCenterY = (rect.top + rect.bottom) / kWindowRectCenterDivisor;
        m_relativeHwnd = hwnd;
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
    if (ch == kBackspaceChar) {
        if (m_textCursor > 0) {
            m_text.erase(m_textCursor - 1, kTextEraseCount);
            --m_textCursor;
        }
    } else if (ch == kDeleteChar) {
        if (m_textCursor < m_text.size()) m_text.erase(m_textCursor, kTextEraseCount);
    } else if (ch >= kFirstPrintableChar) {
        m_text.insert(m_textCursor, kTextEraseCount, ch);
        ++m_textCursor;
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
    m_text.insert(m_textCursor, text);
    m_textCursor += text.size();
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

void Input::PushContext(const std::string& name) {
    if (m_contexts.find(name) != m_contexts.end()) {
        m_contextStack.push_back(name);
        RebuildContextCache();
    }
}

void Input::PopContext() {
    if (m_contextStack.size() > kMinContextStackDepth) {
        m_contextStack.pop_back();
        RebuildContextCache();
    }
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

void Input::Bind(ActionId action, uint32_t vk) { AddContext(kDefaultContextName).Bind(action, vk); }
void Input::Bind(ActionId action, MouseButton button) { AddContext(kDefaultContextName).Bind(action, button); }
void Input::Bind(ActionId action, GamepadButton button) { AddContext(kDefaultContextName).Bind(action, button); }
void Input::Bind(ActionId action, GamepadTrigger trigger, float threshold) {
    AddContext(kDefaultContextName).Bind(action, trigger, threshold);
}
void Input::BindAxis(ActionId action, GamepadAxis axis, float threshold, float direction) {
    AddContext(kDefaultContextName).BindAxis(action, axis, threshold, direction);
}
void Input::ClearBindings() { AddContext(kDefaultContextName).Clear(); }

void Input::InvalidateActionCache() const {
    if (++m_actionCacheStamp == 0) {
        m_actionCacheStamp = input_detail::kInitialActionCacheStamp;
        for (auto& e : m_actionCache) e.stamp = 0;
    }
}

uint8_t Input::ActionFlags(ActionId action) const {
    for (const auto& e : m_actionCache) {
        if (e.stamp == m_actionCacheStamp && e.id == action) return e.flags;
    }
    uint8_t flags = 0;
    if (const auto* ctx = FindContextForAction(action)) {
        if (ctx->IsActionDown(*this, action)) flags |= ToMask(ActionFlag::Down);
        if (ctx->ActionPressed(*this, action)) flags |= ToMask(ActionFlag::Pressed);
        if (ctx->ActionReleased(*this, action)) flags |= ToMask(ActionFlag::Released);
    }
    for (const auto& seq : m_sequences) {
        if (seq.action == action && seq.triggered) {
            flags |= ToMask(ActionFlag::Pressed); // sequence completion acts as a press
            break;
        }
    }
    // Keep hold/repeat timers tied to real edges, not to the first query.
    if (flags & ToMask(ActionFlag::Pressed)) {
        m_actionDownTime[action] = m_clock;
    } else if ((flags & ToMask(ActionFlag::Down)) &&
               m_actionDownTime.find(action) == m_actionDownTime.end()) {
        m_actionDownTime[action] = m_clock;
    }
    if (!(flags & ToMask(ActionFlag::Down))) {
        m_actionDownTime.erase(action);
        m_actionRepeatTime.erase(action);
    }
    ActionCacheEntry& slot = m_actionCache[m_actionCacheNext];
    m_actionCacheNext = (m_actionCacheNext + 1) % ActionCacheSize;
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
    auto it = m_actionDownTime.find(action);
    return it == m_actionDownTime.end() ? 0.0f : m_clock - it->second;
}

bool Input::ActionRepeated(ActionId action, float initialDelay, float repeatInterval) const {
    if (initialDelay < 0.0f) initialDelay = 0.0f;
    if (repeatInterval < kMinActionRepeatInterval) repeatInterval = kMinActionRepeatInterval;
    const float hold = ActionHoldTime(action);
    if (hold < initialDelay) return false;
    auto it = m_actionRepeatTime.find(action);
    if (it == m_actionRepeatTime.end() || m_clock >= it->second) {
        m_actionRepeatTime[action] = m_clock + repeatInterval;
        return true;
    }
    return false;
}

void Input::BufferAction(ActionId action, float window) {
    m_actionBuffers[action] = m_clock + (window > 0.0f ? window : 0.0f);
}

bool Input::WasActionBuffered(ActionId action) const {
    auto it = m_actionBuffers.find(action);
    return it != m_actionBuffers.end() && m_clock < it->second;
}

bool Input::ConsumeAction(ActionId action) {
    if (!WasActionBuffered(action)) return false;
    m_actionBuffers.erase(action);
    return true;
}

float Input::BufferedActionRemaining(ActionId action) const {
    auto it = m_actionBuffers.find(action);
    if (it == m_actionBuffers.end() || m_clock >= it->second) return 0.0f;
    return it->second - m_clock;
}

void Input::ClearActionBuffers() { m_actionBuffers.clear(); }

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
    return out.str();
}

bool Input::DeserializeBindings(const std::string& text) {
    for (auto& kv : m_contexts) kv.second.Clear();
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == kCommentPrefix) continue;
        std::istringstream ls(line);
        std::string ctx, actionStr, src;
        if (!(ls >> ctx >> actionStr >> src)) continue;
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
        threshold = threshold < input_detail::kAxisMin ? input_detail::kAxisMin : (threshold > input_detail::kAxisMax ? input_detail::kAxisMax : threshold);
        direction = direction >= input_detail::kAxisMin ? input_detail::kDirectionPositive : input_detail::kDirectionNegative;
        ctxObj.m_bindings[action].push_back({ source, code, threshold, direction });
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
    // Rebindings are rare, so a temporary copy keeps the ring buffer simple.
    std::vector<InputEvent> events;
    events.reserve(m_eventCount);
    PollEventsInto(events);

    size_t consumed = 0;
    bool found = false;
    for (size_t i = 0; i < events.size() && !found; ++i) {
        const auto& ev = events[i];
        switch (ev.type) {
        case InputEvent::Type::KeyDown:
            out = { Binding::Source::Key, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1;
            found = true;
            break;
        case InputEvent::Type::MouseDown:
            out = { Binding::Source::Mouse, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1;
            found = true;
            break;
        case InputEvent::Type::GamepadButtonDown:
            out = { Binding::Source::Gamepad, ev.code, input_detail::kAxisMin, input_detail::kDirectionPositive };
            consumed = i + 1;
            found = true;
            break;
        case InputEvent::Type::GamepadAxis:
            if (std::abs(ev.value) >= kAxisCaptureThreshold) {
                out = { Binding::Source::Axis, ev.code, kAxisCaptureThreshold,
                        ev.value >= input_detail::kAxisMin ? input_detail::kDirectionPositive : input_detail::kDirectionNegative };
                consumed = i + 1;
                found = true;
            }
            break;
        default:
            break;
        }
    }
    // Put unconsumed events back (everything on failure, the tail on success).
    for (size_t i = found ? consumed : 0; i < events.size(); ++i) {
        const auto& ev = events[i];
        PushEvent(ev.type, ev.code, ev.x, ev.y, ev.delta, ev.value);
    }
    return found;
}

void Input::PushEvent(InputEvent::Type type, uint32_t code, int x, int y,
                      int delta, float value) {
    // Ring buffer: no allocation; the oldest event is overwritten when full.
    if (m_eventCount == EventCapacity) {
        m_eventHead = (m_eventHead + 1) % EventCapacity;
        --m_eventCount;
    }
    m_eventBuffer[(m_eventHead + m_eventCount) % EventCapacity] = { type, code, x, y, delta, value };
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
    std::memset(m_keys, 0, sizeof(m_keys));
    std::memset(m_prevKeys, 0, sizeof(m_prevKeys));
    std::memset(m_holdTime, 0, sizeof(m_holdTime));
    std::memset(m_lastRepeatTime, 0, sizeof(m_lastRepeatTime));
    for (int i = 0; i < KeyCount; ++i) {
        m_lastPressTime[i] = kNeverPressed;
        m_prevPressTime[i] = kNeverPressed;
    }
    m_actionDownTime.clear();
    m_actionRepeatTime.clear();
    m_actionBuffers.clear();
    std::memset(m_mouse, 0, sizeof(m_mouse));
    std::memset(m_prevMouse, 0, sizeof(m_prevMouse));
    m_mouseX = m_mouseY = m_mouseDX = m_mouseDY = 0;
    m_rawDX = m_rawDY = 0;
    m_wheelDelta = 0.0f;
    m_text.clear();
    m_textCursor = 0;
    for (auto& seq : m_sequences) {
        seq.progress = 0;
        seq.triggered = false;
    }
    m_eventHead = 0;
    m_eventCount = 0;
    for (auto& e : m_actionCache) e = ActionCacheEntry{};
    m_actionCacheNext = 0;
    m_actionCacheStamp = input_detail::kInitialActionCacheStamp;
    m_connectedMask = 0;
    m_gamepadRescan = 0.0f;
    for (auto& f : m_gamepadFailures) f = 0;
    m_diPrevButtons = 0;
    m_diConnected = false;
    m_diPlaystation = false;
    for (auto& a : m_diPrevAxes) a = 0.0f;
    // Never leave rumble motors running (focus loss, screen changes, crashes).
    StopAllVibration();
    for (auto& gp : m_gamepads) gp = GamepadState{};
}

} // namespace lightfeather
