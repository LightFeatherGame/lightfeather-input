#pragma once
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <unordered_map>
#include <array>

// ------------------------------------------------------------
// LightFeather Input v1.2.0
// Keyboard, mouse, text, action bindings, contexts/chords,
// analog axis/trigger bindings, hold/repeat, input buffering,
// binding capture + save/load, event queue, tunable sensitivity,
// relative mouse, XInput gamepad.
//
// Performance: allocation-free event ring, resolved context stack,
// O(1) direct-mapped per-frame action memo and action timers,
// flat action buffer, zero-allocation binding capture,
// idle-gamepad polling skip.
//
// Coordinate convention: all axes are screen-space (+Y is DOWN),
// matching window coordinates and MouseDX/MouseDY. XInput's native
// +Y-up thumbsticks are flipped in PollGamepads (see invertGamepadY).
// ------------------------------------------------------------
namespace lightfeather {

inline constexpr const char* kInputVersion = "1.5.7";

// Internal defaults, flag bits and device masks shared by the .cpp files.
// Named here so public API defaults stay readable without raw numeric literals.
namespace input_detail {

// --- InputSettings defaults ---
constexpr float kDefaultMouseSensitivity = 1.0f;
constexpr float kDefaultGamepadDeadZone = 0.18f;
constexpr float kDefaultGamepadSensitivity = 1.0f;

// --- Binding defaults ---
constexpr float kDefaultAxisThreshold = 0.5f;    // digital axis/trigger threshold
constexpr float kDefaultTriggerThreshold = 0.35f;
constexpr float kDefaultAxisDirection = 1.0f;    // +1 = positive axis direction

// --- Timing defaults, in seconds ---
constexpr float kDefaultDoublePressWindow = 0.30f;
constexpr float kDefaultKeyRepeatInterval = 0.25f;
constexpr float kDefaultSequenceMaxGap = 0.35f;
constexpr float kDefaultActionInitialDelay = 0.35f;
constexpr float kDefaultActionRepeatInterval = 0.10f;
constexpr float kDefaultActionBufferWindow = 0.15f;

// --- Shared unit ranges, signs and setting clamps ---
constexpr float kAxisMin = 0.0f;
constexpr float kAxisMax = 1.0f;
constexpr float kDirectionPositive = 1.0f;
constexpr float kDirectionNegative = -1.0f;
constexpr float kDigitalStrength = 1.0f;
constexpr float kNormalYScale = 1.0f;
constexpr float kInvertYScale = -1.0f;
constexpr float kMinMouseSensitivity = 0.05f;
constexpr float kMaxMouseSensitivity = 8.0f;
constexpr float kMinGamepadSensitivity = 0.05f;
constexpr float kMaxGamepadSensitivity = 8.0f;
constexpr float kMinDeadZone = 0.0f;
constexpr float kMaxDeadZone = 0.9f;

// --- State sentinels ---
constexpr float kNeverPressed = -1.0f;    // "this input was never pressed"
constexpr float kNoPreviousPress = 0.0f;  // any timestamp < 0 is the sentinel

// --- Per-frame action cache flag bits (m_actionCache / ActionFlags) ---
constexpr uint8_t kActionFlagDown = 1 << 0;
constexpr uint8_t kActionFlagPressed = 1 << 1;
constexpr uint8_t kActionFlagReleased = 1 << 2;
constexpr uint32_t kInitialActionCacheStamp = 1; // 0 means "unused entry"
constexpr uint32_t kInvalidActionId = 0xFFFFFFFFu; // empty slot sentinel
constexpr size_t kActionSlotCount = 256;          // power of two for direct mapping
constexpr size_t kActionSlotMask = kActionSlotCount - 1;
constexpr size_t kActionBufferCapacity = 64;     // flat, allocation-free press buffer
constexpr int kRelativeRecenterSlop = 8;         // px of drift before resetting cursor

// --- XInput button bit masks (XINPUT_GAMEPAD_* equivalents) ---
constexpr uint16_t kXInputDPadUp = 0x0001;
constexpr uint16_t kXInputDPadDown = 0x0002;
constexpr uint16_t kXInputDPadLeft = 0x0004;
constexpr uint16_t kXInputDPadRight = 0x0008;
constexpr uint16_t kXInputStart = 0x0010;
constexpr uint16_t kXInputBack = 0x0020;
constexpr uint16_t kXInputLeftThumb = 0x0040;
constexpr uint16_t kXInputRightThumb = 0x0080;
constexpr uint16_t kXInputLeftShoulder = 0x0100;
constexpr uint16_t kXInputRightShoulder = 0x0200;
constexpr uint16_t kXInputA = 0x1000;
constexpr uint16_t kXInputB = 0x2000;
constexpr uint16_t kXInputX = 0x4000;
constexpr uint16_t kXInputY = 0x8000;

} // namespace input_detail

enum class MouseButton {
    Left = 0, Right = 1, Middle = 2, X1 = 3, X2 = 4, Count = 5
};

enum class GamepadButton : uint16_t {
    DPadUp    = input_detail::kXInputDPadUp,
    DPadDown  = input_detail::kXInputDPadDown,
    DPadLeft  = input_detail::kXInputDPadLeft,
    DPadRight = input_detail::kXInputDPadRight,
    Start     = input_detail::kXInputStart,
    Back      = input_detail::kXInputBack,
    LeftThumb = input_detail::kXInputLeftThumb,
    RightThumb= input_detail::kXInputRightThumb,
    LeftShoulder  = input_detail::kXInputLeftShoulder,
    RightShoulder = input_detail::kXInputRightShoulder,
    A = input_detail::kXInputA, B = input_detail::kXInputB,
    X = input_detail::kXInputX, Y = input_detail::kXInputY
};

enum class GamepadAxis {
    LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger
};

enum class GamepadTrigger { Left, Right };

enum class InputDevice { None, KeyboardMouse, Gamepad };

struct Axis2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct InputSettings {
    float mouseSensitivity = input_detail::kDefaultMouseSensitivity;
    bool invertMouseY = false;
    float gamepadDeadZone = input_detail::kDefaultGamepadDeadZone;
    float gamepadSensitivity = input_detail::kDefaultGamepadSensitivity;
    // false (default): gamepad stick +Y = DOWN (screen-space, matches mouse/keys).
    // true: native XInput convention (+Y = UP).
    bool invertGamepadY = false;
    // true: radial dead zone + clamp stick vector to unit length (smooth diagonals).
    bool radialGamepadDeadZone = false;
    size_t maxTextLength = 0; // 0 = unlimited
};

struct GamepadState {
    bool connected = false;
    uint16_t buttons = 0;
    uint16_t prevButtons = 0;
    float leftX = 0.0f;
    float leftY = 0.0f;
    float rightX = 0.0f;
    float rightY = 0.0f;
    float leftTrigger = 0.0f;
    float rightTrigger = 0.0f;
    float prevLeftX = 0.0f;
    float prevLeftY = 0.0f;
    float prevRightX = 0.0f;
    float prevRightY = 0.0f;
    float prevLeftTrigger = 0.0f;
    float prevRightTrigger = 0.0f;

    bool IsDown(GamepadButton b) const { return (buttons & (uint16_t)b) != 0; }
    bool WasPressed(GamepadButton b) const {
        return (buttons & (uint16_t)b) != 0 && (prevButtons & (uint16_t)b) == 0;
    }
    bool WasReleased(GamepadButton b) const {
        return (buttons & (uint16_t)b) == 0 && (prevButtons & (uint16_t)b) != 0;
    }

    float AxisValue(GamepadAxis axis) const;
    float PrevAxisValue(GamepadAxis axis) const;
    bool IsAxisDown(GamepadAxis axis, float threshold,
                    float direction = input_detail::kDefaultAxisDirection) const;
    bool WasAxisPressed(GamepadAxis axis, float threshold,
                        float direction = input_detail::kDefaultAxisDirection) const;
    bool WasAxisReleased(GamepadAxis axis, float threshold,
                         float direction = input_detail::kDefaultAxisDirection) const;

    bool AnyButtonDown() const { return buttons != 0; }
    bool AnyButtonPressed() const { return (buttons & static_cast<uint16_t>(~prevButtons)) != 0; }
    // Radial magnitude of a stick pair (0..1, clamped).
    float StickMagnitude(GamepadAxis xAxis, GamepadAxis yAxis) const;
    float LeftStickMagnitude() const { return StickMagnitude(GamepadAxis::LeftX, GamepadAxis::LeftY); }
    float RightStickMagnitude() const { return StickMagnitude(GamepadAxis::RightX, GamepadAxis::RightY); }
};

struct InputEvent {
    enum class Type {
        KeyDown, KeyUp,
        MouseDown, MouseUp,
        MouseMove, MouseWheel,
        Char,
        GamepadConnected, GamepadDisconnected,
        GamepadButtonDown, GamepadButtonUp,
        GamepadAxis
    };

    Type type = Type::KeyDown;
    uint32_t code = 0; // virtual key, mouse button, UTF-16 char, gamepad button or axis
    int x = 0;
    int y = 0;
    int delta = 0;
    float value = 0.0f; // gamepad axis value; pad index in x for gamepad events
    float time = 0.0f;  // seconds on the Input clock when the event was emitted
};

class Input;

// Named binding set placed on the Input context stack (e.g. "menu", "gameplay").
class InputContext {
public:
    struct Binding {
        enum class Source { Key, Mouse, Gamepad, Axis } source = Source::Key;
        uint32_t code = 0;
        float threshold = input_detail::kDefaultAxisThreshold;  // for Source::Axis
        float direction = input_detail::kDefaultAxisDirection;  // +1 or -1 for Source::Axis

        bool operator==(const Binding& o) const {
            return source == o.source && code == o.code &&
                   threshold == o.threshold && direction == o.direction;
        }
        bool operator!=(const Binding& o) const { return !(*this == o); }
    };

    using ActionId = uint32_t;

    void Bind(ActionId action, uint32_t vk);
    void Bind(ActionId action, MouseButton button);
    void Bind(ActionId action, GamepadButton button);
    void Bind(ActionId action, GamepadTrigger trigger, float threshold = input_detail::kDefaultTriggerThreshold);
    // Digital action from an analog axis: fires when axis * direction >= threshold.
    void BindAxis(ActionId action, GamepadAxis axis, float threshold = input_detail::kDefaultAxisThreshold,
                  float direction = input_detail::kDefaultAxisDirection);
    // All keys must be held; fires as "pressed" when any of them goes down.
    void BindChord(ActionId action, const std::vector<uint32_t>& keys);
    void BindChord(ActionId action, std::initializer_list<uint32_t> keys) {
        BindChord(action, std::vector<uint32_t>(keys));
    }
    void Bind(ActionId action, const Binding& binding);
    void Clear();
    void ClearAction(ActionId action);
    // Replace all bindings of an action (used by runtime rebinding).
    void SetBindings(ActionId action, const std::vector<Binding>& bindings);
    const std::vector<Binding>& GetBindings(ActionId action) const;
    const std::vector<std::vector<uint32_t>>& GetChords(ActionId action) const;

    bool HasAction(ActionId action) const;
    bool IsActionDown(const Input& input, ActionId action) const;
    bool ActionPressed(const Input& input, ActionId action) const;
    bool ActionReleased(const Input& input, ActionId action) const;
    uint8_t ActionFlags(const Input& input, ActionId action) const;
    float ActionAxis(const Input& input, ActionId negative, ActionId positive) const;
    // Analog 0..1 strength of an action (stick deflection, trigger pull, or 1 when digital).
    float ActionValue(const Input& input, ActionId action) const;

private:
    friend class Input;

    bool TriggerBinding(const Input& input, const Binding& b,
                        bool down, bool edgeDown, bool edgeUp) const;
    bool ChordDown(const Input& input, const std::vector<uint32_t>& chord) const;
    bool ChordPressed(const Input& input, const std::vector<uint32_t>& chord) const;

    std::unordered_map<ActionId, std::vector<Binding>> m_bindings;
    std::unordered_map<ActionId, std::vector<std::vector<uint32_t>>> m_chords;
};

// Fast single-threaded input. For multi-threaded access wrap it in
// ThreadSafeInput (below) or keep one Input per thread.
class Input {
public:
    static constexpr int KeyCount = 256;
    static constexpr int MouseButtonCount = (int)MouseButton::Count;
    static constexpr int MaxGamepads = 4;
    static constexpr int GamepadAxisCount = 6; // LeftX/Y, RightX/Y, Left/RightTrigger
    using ActionId = InputContext::ActionId;
    using Binding = InputContext::Binding;

    Input();

    // --- Frame lifecycle ---
    void BeginFrame();
    void Tick(float dt);
    void BeginFrame(float dt) { BeginFrame(); Tick(dt); }
    float Time() const { return m_clock; }
    InputDevice LastInputDevice() const { return m_lastDevice; }

    // --- Keyboard raw state ---
    void OnKeyDown(uint32_t vk);
    void OnKeyUp(uint32_t vk);

    bool IsDown(uint32_t vk) const { return vk < KeyCount && m_keys[vk]; }
    bool WasPressed(uint32_t vk) const { return vk < KeyCount && m_keys[vk] && !m_prevKeys[vk]; }
    bool WasReleased(uint32_t vk) const { return vk < KeyCount && !m_keys[vk] && m_prevKeys[vk]; }

    float HoldTime(uint32_t vk) const { return vk < KeyCount ? m_holdTime[vk] : 0.0f; }
    bool WasDoublePressed(uint32_t vk, float window = input_detail::kDefaultDoublePressWindow) const;
    bool WasRepeated(uint32_t vk, float interval = input_detail::kDefaultKeyRepeatInterval) const;
    bool AnyKeyDown() const;
    bool AnyKeyPressed() const;
    int HeldKeyCount() const;
    bool AnyInputDown() const;
    bool AnyInputPressed() const;

    // --- Mouse raw state ---
    void OnMouseDown(int button);
    void OnMouseUp(int button);
    void OnMouseMove(int x, int y);
    void OnMouseWheel(float delta);
    // Raw mouse deltas (WM_INPUT): unaffected by cursor clipping/pointer lock.
    void OnRawMouseMove(int dx, int dy);
    void UseRawMouse(bool enabled) { m_useRawMouse = enabled; }
    bool IsUsingRawMouse() const { return m_useRawMouse; }

    bool IsMouseDown(int button) const {
        return button >= 0 && button < MouseButtonCount && m_mouse[button];
    }
    bool MousePressed(int button) const {
        return button >= 0 && button < MouseButtonCount && m_mouse[button] && !m_prevMouse[button];
    }
    bool MouseReleased(int button) const {
        return button >= 0 && button < MouseButtonCount && !m_mouse[button] && m_prevMouse[button];
    }

    int MouseX() const { return m_mouseX; }
    int MouseY() const { return m_mouseY; }
    int MouseDX() const { return m_useRawMouse ? m_rawDX : m_mouseDX; }
    int MouseDY() const { return m_useRawMouse ? m_rawDY : m_mouseDY; }
    int RawMouseDX() const { return m_rawDX; }
    int RawMouseDY() const { return m_rawDY; }
    float WheelDelta() const { return m_wheelDelta; }
    float ConsumeWheel() { const float d = m_wheelDelta; m_wheelDelta = 0.0f; return d; }
    bool MouseMoved() const { return MouseDX() != 0 || MouseDY() != 0; }
    bool WheelMoved() const { return m_wheelDelta != 0.0f; }
    void SetMousePosition(int x, int y); // state only (does not move OS cursor)
    void ClearMouseDelta() { m_mouseDX = m_mouseDY = m_rawDX = m_rawDY = 0; m_wheelDelta = 0.0f; }
    bool AnyMouseButtonDown() const;
    bool AnyMouseButtonPressed() const;
    int HeldMouseButtonCount() const;

    // Relative mouse (pointer lock) for FPS-style camera control
    void EnableRelativeMouse(void* hwnd, bool enable);
    bool IsRelativeMouse() const { return m_relativeMouse; }

    // --- Text input ---
    void OnChar(wchar_t ch);
    std::wstring ConsumeText();
    void ClearText();
    // Editable text buffer with a cursor (backspace/delete/insert at position).
    void SetText(const std::wstring& text);
    const std::wstring& Text() const { return m_text; }
    size_t TextCursor() const { return m_textCursor; }
    void MoveTextCursor(int delta);
    void DeleteTextAtCursor();
    void InsertText(const std::wstring& text);

    // --- Settings ---
    // Clamps sensitivities/dead zones to sane ranges before applying.
    void SetSettings(const InputSettings& s);
    const InputSettings& GetSettings() const { return m_settings; }
    void SetTextLimit(size_t maxLength);
    size_t TextLimit() const { return m_settings.maxTextLength; }

    // --- Context stack ---
    InputContext& AddContext(const std::string& name);
    InputContext* GetContext(const std::string& name);
    const InputContext* GetContext(const std::string& name) const;
    bool RemoveContext(const std::string& name);
    void PushContext(const std::string& name);
    // Pushes only if the context is not already on the stack.
    void PushContextUnique(const std::string& name);
    // Replaces the stack with [default, name]; returns false if name is unknown.
    bool SetActiveContext(const std::string& name);
    void PopContext();
    // Pops up to and including the named context; returns false if not active.
    bool PopContext(const std::string& name);
    void ClearContexts();
    std::string ActiveContextName() const;
    const InputContext* ActiveContext() const;
    bool IsContextActive(const std::string& name) const;
    size_t ContextStackDepth() const { return m_contextStack.size(); }

    // Legacy/default bindings (live in the "default" context at the bottom of the stack)
    void Bind(ActionId action, uint32_t vk);
    void Bind(ActionId action, MouseButton button);
    void Bind(ActionId action, GamepadButton button);
    void Bind(ActionId action, GamepadTrigger trigger, float threshold = input_detail::kDefaultTriggerThreshold);
    void BindAxis(ActionId action, GamepadAxis axis, float threshold = input_detail::kDefaultAxisThreshold,
                  float direction = input_detail::kDefaultAxisDirection);
    void BindChord(ActionId action, const std::vector<uint32_t>& keys);
    void BindChord(ActionId action, std::initializer_list<uint32_t> keys) {
        BindChord(action, std::vector<uint32_t>(keys));
    }
    void Bind(ActionId action, const Binding& binding);
    void ClearAction(ActionId action);
    void SetBindings(ActionId action, const std::vector<Binding>& bindings);
    const std::vector<Binding>& GetBindings(ActionId action) const;
    void ClearBindings();
    void ClearAllBindings();

    bool IsActionDown(ActionId action) const;
    bool ActionPressed(ActionId action) const;
    bool ActionReleased(ActionId action) const;
    float ActionAxis(ActionId negative, ActionId positive) const;
    // Analog strength: 0..1 from axis bindings, 1 for digital, 0 when idle.
    float ActionValue(ActionId action) const;
    float ActionValue(ActionId negative, ActionId positive) const;
    Axis2 ActionVector(ActionId left, ActionId right, ActionId up, ActionId down) const;
    // Key sequence (combo): fires ActionPressed when keys are pressed in order
    // within maxGap seconds (e.g. double-tap {VK_LEFT, VK_LEFT}).
    void BindSequence(ActionId action, const std::vector<uint32_t>& keys,
                      float maxGap = input_detail::kDefaultSequenceMaxGap);
    void ClearSequence(ActionId action);
    void ClearSequences();
    // Time since the action went down (0 if not held).
    float ActionHoldTime(ActionId action) const;
    bool WasActionDoublePressed(ActionId action,
                                float window = input_detail::kDefaultDoublePressWindow) const;
    // Fires once on press, then repeatedly while held (menu scrolling, etc.).
    bool ActionRepeated(ActionId action, float initialDelay = input_detail::kDefaultActionInitialDelay,
                        float repeatInterval = input_detail::kDefaultActionRepeatInterval) const;

    // --- Input buffering (press buffering for combos / cooldowns) ---
    void BufferAction(ActionId action, float window = input_detail::kDefaultActionBufferWindow);
    bool WasActionBuffered(ActionId action) const;
    bool ConsumeAction(ActionId action);
    float BufferedActionRemaining(ActionId action) const;
    void ClearActionBuffers();

    // --- Config / rebinding ---
    std::string SerializeBindings() const;
    bool DeserializeBindings(const std::string& text);
    bool SaveBindings(const std::string& path) const;
    bool LoadBindings(const std::string& path);
    // Reads queued events and returns the first key/mouse/gamepad press as a Binding.
    bool CaptureBinding(Binding& out);

    struct BindingConflict {
        std::string context;
        ActionId action = 0;
        Binding binding;
        std::vector<uint32_t> chord; // non-empty for chord conflicts
    };
    // Reports bindings that share the same physical trigger across contexts/actions.
    std::vector<BindingConflict> FindBindingConflicts() const;

    // --- Event queue ---
    // Fixed-capacity ring buffer: pushing never allocates; the oldest event is
    // dropped when full. PollEventsInto reuses the caller's vector capacity.
    static constexpr size_t EventCapacity = 1024;
    std::vector<InputEvent> PollEvents();
    void PollEventsInto(std::vector<InputEvent>& out);
    void PeekEventsInto(std::vector<InputEvent>& out) const; // non-destructive
    size_t EventCount() const { return m_eventCount; }
    void ClearEvents();

    // --- Gamepad ---
    // DirectInput fallback (for non-XInput pads such as a DualShock 3 over HID):
    // give the input the window handle once so the fallback can be created.
    void SetWindowHandle(void* hwnd);
    bool IsUsingDirectInput() const { return m_diConnected; }
    const GamepadState& GetGamepad(int index = 0) const;
    bool IsGamepadConnected(int index = 0) const;
    bool IsAnyGamepadConnected() const;
    int ConnectedGamepadCount() const;
    int FirstConnectedGamepadIndex() const;
    bool AnyGamepadButtonDown(int index = 0) const;
    bool AnyGamepadButtonPressed(int index = 0) const;
    float GamepadAxisValue(GamepadAxis axis, int index = 0) const;
    bool SetVibration(int index, float leftMotor, float rightMotor);
    // Fades motors linearly to zero over duration seconds (updated by Tick).
    bool SetVibrationTimed(int index, float leftMotor, float rightMotor, float duration);
    bool IsVibrating(int index = 0) const;
    void StopVibration(int index = 0) { SetVibration(index, 0.0f, 0.0f); }
    // Stops only pads whose motors were actually started.
    void StopAllVibration();

    void Reset();

private:
    friend class InputContext;

    void PushEvent(InputEvent::Type type, uint32_t code = 0, int x = 0, int y = 0,
                   int delta = 0, float value = 0.0f);
    void PollGamepads(float dt);
    void UpdateVibration(float dt);
    void PollDirectInput(bool rescan);
    bool InitDirectInput();
    void EmitGamepadEvents(int index, uint16_t prevButtons, const float prevAxes[6]);
    const InputContext* FindContextForAction(ActionId action) const;
    void RebuildContextCache();
    uint8_t ActionFlags(ActionId action) const;
    void InvalidateActionCache() const;
    void UpdateSequences(uint32_t vk);
    void ResetKeyboardState();
    void ResetMouseState();
    void ResetActionState();
    void ResetGamepadState();
    struct ActionTiming {
        ActionId id = input_detail::kInvalidActionId;
        float downTime = input_detail::kNeverPressed;
        float repeatTime = input_detail::kNeverPressed;
        float lastPressTime = input_detail::kNeverPressed;
        float prevPressTime = input_detail::kNeverPressed;
    };
    ActionTiming* FindTiming(ActionId action) const;
    ActionTiming& EnsureTiming(ActionId action) const;
    void ClearTiming(ActionId action) const;
    void ClearActionState(ActionId action);

    struct SequenceState {
        ActionId action = 0;
        std::vector<uint32_t> keys;
        float maxGap = input_detail::kDefaultSequenceMaxGap;
        size_t progress = 0;
        float lastTime = 0.0f;
        bool triggered = false;
    };

    // Direct-mapped per-frame memo of action results: each action is resolved
    // once per frame instead of re-walking bindings on every query.
    struct ActionCacheEntry {
        ActionId id = input_detail::kInvalidActionId;
        uint8_t flags = 0; // input_detail::kActionFlagDown / Pressed / Released
        uint32_t stamp = 0;
    };
    static constexpr size_t ActionCacheSize = input_detail::kActionSlotCount;
    static constexpr size_t ActionCacheMask = input_detail::kActionSlotMask;

    bool m_keys[KeyCount] = {};
    bool m_prevKeys[KeyCount] = {};
    float m_holdTime[KeyCount] = {};
    float m_lastPressTime[KeyCount] = {};
    float m_prevPressTime[KeyCount] = {};
    mutable float m_lastRepeatTime[KeyCount] = {};
    float m_clock = 0.0f;

    bool m_mouse[MouseButtonCount] = {};
    bool m_prevMouse[MouseButtonCount] = {};
    int m_mouseX = 0;
    int m_mouseY = 0;
    int m_mouseDX = 0;
    int m_mouseDY = 0;
    int m_rawDX = 0;
    int m_rawDY = 0;
    bool m_useRawMouse = false;
    float m_wheelDelta = 0.0f;

    bool m_relativeMouse = false;
    void* m_relativeHwnd = nullptr;
    int m_relativeCenterX = 0;
    int m_relativeCenterY = 0;
    int m_relativeLastX = 0;
    int m_relativeLastY = 0;

    InputSettings m_settings;
    std::wstring m_text;
    size_t m_textCursor = 0;
    InputDevice m_lastDevice = InputDevice::None;
    std::vector<SequenceState> m_sequences;
    InputEvent m_eventBuffer[EventCapacity];
    size_t m_eventHead = 0;
    size_t m_eventCount = 0;
    std::unordered_map<std::string, InputContext> m_contexts;
    std::vector<std::string> m_contextStack;
    std::vector<const InputContext*> m_contextCache; // resolved stack, no string hashing
    mutable ActionCacheEntry m_actionCache[ActionCacheSize];
    mutable uint32_t m_actionCacheStamp = input_detail::kInitialActionCacheStamp;
    mutable ActionTiming m_actionTiming[input_detail::kActionSlotCount];
    struct ActionBufferEntry {
        ActionId id = input_detail::kInvalidActionId;
        float expiry = 0.0f;
    };
    ActionBufferEntry m_actionBuffers[input_detail::kActionBufferCapacity];
    std::array<GamepadState, MaxGamepads> m_gamepads;
    uint32_t m_connectedMask = 0;
    uint32_t m_rumbleMask = 0; // pads with motors started (avoid needless driver calls)
    float m_rumbleDuration[MaxGamepads] = {};
    float m_rumbleElapsed[MaxGamepads] = {};
    float m_rumbleLeft[MaxGamepads] = {};
    float m_rumbleRight[MaxGamepads] = {};
    float m_gamepadRescan = 0.0f;
    uint8_t m_gamepadFailures[MaxGamepads] = {}; // tolerate transient XInput errors (e.g. rumble)

    // DirectInput fallback state (opaque pointers keep dinput.h out of the header).
    void* m_hwnd = nullptr;
    void* m_di = nullptr;
    void* m_diPad = nullptr;
    bool m_diConnected = false;
    bool m_diPlaystation = false;
    uint16_t m_diPrevButtons = 0;
    float m_diPrevAxes[GamepadAxisCount] = {};
};

// Human-readable names for rebinding UI / debug overlays.
// KeyName falls back to "VK_<code>" for unmapped virtual keys.
const char* KeyName(uint32_t vk);
const char* MouseButtonName(MouseButton button);
const char* GamepadButtonName(GamepadButton button);
const char* GamepadAxisName(GamepadAxis axis);
std::string BindingName(const InputContext::Binding& binding);

// ------------------------------------------------------------
// Thread-safe facade over Input.
//
// Input itself is intentionally lock-free/single-threaded for the game loop.
// When several threads share one input source (e.g. a window thread posting
// events while a worker reads actions), wrap it in ThreadSafeInput.
//
// Every call is serialized by one mutex. For multi-call sequences that must be
// consistent (poll + query + reset), use WithLock(fn): fn runs while the lock
// is held. WithLock refuses to return references/pointers, so internal state
// cannot escape the critical section.
// ------------------------------------------------------------
class ThreadSafeInput {
public:
    using ActionId = Input::ActionId;
    using Binding = Input::Binding;
    using BindingConflict = Input::BindingConflict;

    ThreadSafeInput() = default;
    ThreadSafeInput(const ThreadSafeInput&) = delete;
    ThreadSafeInput& operator=(const ThreadSafeInput&) = delete;

    template <class F>
    auto WithLock(F&& fn) -> decltype(fn(std::declval<Input&>())) {
        static_assert(!std::is_reference<decltype(fn(std::declval<Input&>()))>::value,
                      "WithLock: do not return references to locked input state");
        std::lock_guard<std::mutex> lock(m_mutex);
        return fn(m_input);
    }
    template <class F>
    auto WithLock(F&& fn) const -> decltype(fn(std::declval<const Input&>())) {
        static_assert(!std::is_reference<decltype(fn(std::declval<const Input&>()))>::value,
                      "WithLock: do not return references to locked input state");
        std::lock_guard<std::mutex> lock(m_mutex);
        return fn(m_input);
    }

    // --- Frame lifecycle ---
    void BeginFrame() { WithLock([](Input& i) { i.BeginFrame(); }); }
    void Tick(float dt) { WithLock([dt](Input& i) { i.Tick(dt); }); }
    void BeginFrame(float dt) { WithLock([dt](Input& i) { i.BeginFrame(dt); }); }
    float Time() const { return WithLock([](const Input& i) { return i.Time(); }); }
    InputDevice LastInputDevice() const { return WithLock([](const Input& i) { return i.LastInputDevice(); }); }

    // --- Raw input ---
    void OnKeyDown(uint32_t vk) { WithLock([vk](Input& i) { i.OnKeyDown(vk); }); }
    void OnKeyUp(uint32_t vk) { WithLock([vk](Input& i) { i.OnKeyUp(vk); }); }
    void OnMouseDown(int b) { WithLock([b](Input& i) { i.OnMouseDown(b); }); }
    void OnMouseUp(int b) { WithLock([b](Input& i) { i.OnMouseUp(b); }); }
    void OnMouseMove(int x, int y) { WithLock([x, y](Input& i) { i.OnMouseMove(x, y); }); }
    void OnMouseWheel(float d) { WithLock([d](Input& i) { i.OnMouseWheel(d); }); }
    void OnRawMouseMove(int dx, int dy) { WithLock([dx, dy](Input& i) { i.OnRawMouseMove(dx, dy); }); }
    void OnChar(wchar_t ch) { WithLock([ch](Input& i) { i.OnChar(ch); }); }

    bool IsDown(uint32_t vk) const { return WithLock([vk](const Input& i) { return i.IsDown(vk); }); }
    bool WasPressed(uint32_t vk) const { return WithLock([vk](const Input& i) { return i.WasPressed(vk); }); }
    bool WasReleased(uint32_t vk) const { return WithLock([vk](const Input& i) { return i.WasReleased(vk); }); }
    float HoldTime(uint32_t vk) const { return WithLock([vk](const Input& i) { return i.HoldTime(vk); }); }
    bool WasDoublePressed(uint32_t vk, float window = input_detail::kDefaultDoublePressWindow) const {
        return WithLock([vk, window](const Input& i) { return i.WasDoublePressed(vk, window); });
    }
    bool WasRepeated(uint32_t vk, float interval = input_detail::kDefaultKeyRepeatInterval) const {
        return WithLock([vk, interval](const Input& i) { return i.WasRepeated(vk, interval); });
    }
    bool AnyKeyDown() const { return WithLock([](const Input& i) { return i.AnyKeyDown(); }); }
    bool AnyKeyPressed() const { return WithLock([](const Input& i) { return i.AnyKeyPressed(); }); }
    int HeldKeyCount() const { return WithLock([](const Input& i) { return i.HeldKeyCount(); }); }
    bool AnyInputDown() const { return WithLock([](const Input& i) { return i.AnyInputDown(); }); }
    bool AnyInputPressed() const { return WithLock([](const Input& i) { return i.AnyInputPressed(); }); }

    void UseRawMouse(bool enabled) { WithLock([enabled](Input& i) { i.UseRawMouse(enabled); }); }
    bool IsUsingRawMouse() const { return WithLock([](const Input& i) { return i.IsUsingRawMouse(); }); }
    bool IsMouseDown(int b) const { return WithLock([b](const Input& i) { return i.IsMouseDown(b); }); }
    bool MousePressed(int b) const { return WithLock([b](const Input& i) { return i.MousePressed(b); }); }
    bool MouseReleased(int b) const { return WithLock([b](const Input& i) { return i.MouseReleased(b); }); }
    int MouseX() const { return WithLock([](const Input& i) { return i.MouseX(); }); }
    int MouseY() const { return WithLock([](const Input& i) { return i.MouseY(); }); }
    int MouseDX() const { return WithLock([](const Input& i) { return i.MouseDX(); }); }
    int MouseDY() const { return WithLock([](const Input& i) { return i.MouseDY(); }); }
    int RawMouseDX() const { return WithLock([](const Input& i) { return i.RawMouseDX(); }); }
    int RawMouseDY() const { return WithLock([](const Input& i) { return i.RawMouseDY(); }); }
    float WheelDelta() const { return WithLock([](const Input& i) { return i.WheelDelta(); }); }
    float ConsumeWheel() { return WithLock([](Input& i) { return i.ConsumeWheel(); }); }
    bool MouseMoved() const { return WithLock([](const Input& i) { return i.MouseMoved(); }); }
    bool WheelMoved() const { return WithLock([](const Input& i) { return i.WheelMoved(); }); }
    void SetMousePosition(int x, int y) { WithLock([x, y](Input& i) { i.SetMousePosition(x, y); }); }
    void ClearMouseDelta() { WithLock([](Input& i) { i.ClearMouseDelta(); }); }
    bool AnyMouseButtonDown() const { return WithLock([](const Input& i) { return i.AnyMouseButtonDown(); }); }
    bool AnyMouseButtonPressed() const { return WithLock([](const Input& i) { return i.AnyMouseButtonPressed(); }); }
    int HeldMouseButtonCount() const { return WithLock([](const Input& i) { return i.HeldMouseButtonCount(); }); }

    // --- Text ---
    void SetText(const std::wstring& text) { WithLock([&text](Input& i) { i.SetText(text); }); }
    std::wstring Text() const { return WithLock([](const Input& i) { return i.Text(); }); }
    size_t TextCursor() const { return WithLock([](const Input& i) { return i.TextCursor(); }); }
    void MoveTextCursor(int delta) { WithLock([delta](Input& i) { i.MoveTextCursor(delta); }); }
    void DeleteTextAtCursor() { WithLock([](Input& i) { i.DeleteTextAtCursor(); }); }
    void InsertText(const std::wstring& text) { WithLock([&text](Input& i) { i.InsertText(text); }); }
    std::wstring ConsumeText() { return WithLock([](Input& i) { return i.ConsumeText(); }); }
    void ClearText() { WithLock([](Input& i) { i.ClearText(); }); }

    // --- Settings / window ---
    void SetSettings(const InputSettings& s) { WithLock([&s](Input& i) { i.SetSettings(s); }); }
    InputSettings GetSettings() const { return WithLock([](const Input& i) { return i.GetSettings(); }); }
    void SetTextLimit(size_t maxLength) { WithLock([maxLength](Input& i) { i.SetTextLimit(maxLength); }); }
    size_t TextLimit() const { return WithLock([](const Input& i) { return i.TextLimit(); }); }
    void SetWindowHandle(void* hwnd) { WithLock([hwnd](Input& i) { i.SetWindowHandle(hwnd); }); }
    bool IsUsingDirectInput() const { return WithLock([](const Input& i) { return i.IsUsingDirectInput(); }); }
    void EnableRelativeMouse(void* hwnd, bool enable) {
        WithLock([hwnd, enable](Input& i) { i.EnableRelativeMouse(hwnd, enable); });
    }
    bool IsRelativeMouse() const { return WithLock([](const Input& i) { return i.IsRelativeMouse(); }); }

    // --- Contexts (names by value; use WithLock for InputContext access) ---
    void PushContext(const std::string& name) { WithLock([&name](Input& i) { i.PushContext(name); }); }
    void PushContextUnique(const std::string& name) {
        WithLock([&name](Input& i) { i.PushContextUnique(name); });
    }
    bool SetActiveContext(const std::string& name) {
        return WithLock([&name](Input& i) { return i.SetActiveContext(name); });
    }
    void PopContext() { WithLock([](Input& i) { i.PopContext(); }); }
    bool PopContext(const std::string& name) {
        return WithLock([&name](Input& i) { return i.PopContext(name); });
    }
    void ClearContexts() { WithLock([](Input& i) { i.ClearContexts(); }); }
    bool RemoveContext(const std::string& name) { return WithLock([&name](Input& i) { return i.RemoveContext(name); }); }
    bool IsContextActive(const std::string& name) const {
        return WithLock([&name](const Input& i) { return i.IsContextActive(name); });
    }
    size_t ContextStackDepth() const { return WithLock([](const Input& i) { return i.ContextStackDepth(); }); }
    std::string ActiveContextName() const {
        return WithLock([](const Input& i) { return i.ActiveContextName(); });
    }

    // --- Default-context bindings ---
    void Bind(ActionId a, uint32_t vk) { WithLock([a, vk](Input& i) { i.Bind(a, vk); }); }
    void Bind(ActionId a, MouseButton b) { WithLock([a, b](Input& i) { i.Bind(a, b); }); }
    void Bind(ActionId a, GamepadButton b) { WithLock([a, b](Input& i) { i.Bind(a, b); }); }
    void Bind(ActionId a, GamepadTrigger t, float threshold = input_detail::kDefaultTriggerThreshold) {
        WithLock([a, t, threshold](Input& i) { i.Bind(a, t, threshold); });
    }
    void BindAxis(ActionId a, GamepadAxis axis, float threshold = input_detail::kDefaultAxisThreshold,
                  float dir = input_detail::kDefaultAxisDirection) {
        WithLock([a, axis, threshold, dir](Input& i) { i.BindAxis(a, axis, threshold, dir); });
    }
    void BindChord(ActionId a, const std::vector<uint32_t>& keys) {
        WithLock([a, &keys](Input& i) { i.BindChord(a, keys); });
    }
    void Bind(ActionId a, const Binding& b) { WithLock([a, &b](Input& i) { i.Bind(a, b); }); }
    void ClearAction(ActionId a) { WithLock([a](Input& i) { i.ClearAction(a); }); }
    void SetBindings(ActionId a, const std::vector<Binding>& bindings) {
        WithLock([a, &bindings](Input& i) { i.SetBindings(a, bindings); });
    }
    std::vector<Binding> GetBindings(ActionId a) const {
        return WithLock([a](const Input& i) { return i.GetBindings(a); });
    }
    void ClearBindings() { WithLock([](Input& i) { i.ClearBindings(); }); }
    void ClearAllBindings() { WithLock([](Input& i) { i.ClearAllBindings(); }); }

    // --- Actions ---
    bool IsActionDown(ActionId a) const { return WithLock([a](const Input& i) { return i.IsActionDown(a); }); }
    bool ActionPressed(ActionId a) const { return WithLock([a](const Input& i) { return i.ActionPressed(a); }); }
    bool ActionReleased(ActionId a) const { return WithLock([a](const Input& i) { return i.ActionReleased(a); }); }
    float ActionAxis(ActionId neg, ActionId pos) const {
        return WithLock([neg, pos](const Input& i) { return i.ActionAxis(neg, pos); });
    }
    float ActionValue(ActionId a) const { return WithLock([a](const Input& i) { return i.ActionValue(a); }); }
    float ActionValue(ActionId neg, ActionId pos) const {
        return WithLock([neg, pos](const Input& i) { return i.ActionValue(neg, pos); });
    }
    Axis2 ActionVector(ActionId left, ActionId right, ActionId up, ActionId down) const {
        return WithLock([left, right, up, down](const Input& i) { return i.ActionVector(left, right, up, down); });
    }
    float ActionHoldTime(ActionId a) const {
        return WithLock([a](const Input& i) { return i.ActionHoldTime(a); });
    }
    bool WasActionDoublePressed(ActionId a, float window = input_detail::kDefaultDoublePressWindow) const {
        return WithLock([a, window](const Input& i) { return i.WasActionDoublePressed(a, window); });
    }
    bool ActionRepeated(ActionId a, float initialDelay = input_detail::kDefaultActionInitialDelay,
                        float repeatInterval = input_detail::kDefaultActionRepeatInterval) const {
        return WithLock([a, initialDelay, repeatInterval](const Input& i) {
            return i.ActionRepeated(a, initialDelay, repeatInterval);
        });
    }
    void BindSequence(ActionId a, const std::vector<uint32_t>& keys,
                      float maxGap = input_detail::kDefaultSequenceMaxGap) {
        WithLock([a, &keys, maxGap](Input& i) { i.BindSequence(a, keys, maxGap); });
    }
    void ClearSequence(ActionId a) { WithLock([a](Input& i) { i.ClearSequence(a); }); }
    void ClearSequences() { WithLock([](Input& i) { i.ClearSequences(); }); }

    // --- Buffering ---
    void BufferAction(ActionId a, float window = input_detail::kDefaultActionBufferWindow) {
        WithLock([a, window](Input& i) { i.BufferAction(a, window); });
    }
    bool WasActionBuffered(ActionId a) const {
        return WithLock([a](const Input& i) { return i.WasActionBuffered(a); });
    }
    float BufferedActionRemaining(ActionId a) const {
        return WithLock([a](const Input& i) { return i.BufferedActionRemaining(a); });
    }
    bool ConsumeAction(ActionId a) { return WithLock([a](Input& i) { return i.ConsumeAction(a); }); }
    void ClearActionBuffers() { WithLock([](Input& i) { i.ClearActionBuffers(); }); }

    // --- Config / rebinding ---
    std::string SerializeBindings() const {
        return WithLock([](const Input& i) { return i.SerializeBindings(); });
    }
    bool DeserializeBindings(const std::string& text) {
        return WithLock([&text](Input& i) { return i.DeserializeBindings(text); });
    }
    bool SaveBindings(const std::string& path) const {
        return WithLock([&path](const Input& i) { return i.SaveBindings(path); });
    }
    bool LoadBindings(const std::string& path) {
        return WithLock([&path](Input& i) { return i.LoadBindings(path); });
    }
    bool CaptureBinding(Binding& out) { return WithLock([&out](Input& i) { return i.CaptureBinding(out); }); }
    std::vector<BindingConflict> FindBindingConflicts() const {
        return WithLock([](const Input& i) { return i.FindBindingConflicts(); });
    }

    // --- Events ---
    std::vector<InputEvent> PollEvents() { return WithLock([](Input& i) { return i.PollEvents(); }); }
    void PollEventsInto(std::vector<InputEvent>& out) {
        WithLock([&out](Input& i) { i.PollEventsInto(out); });
    }
    void PeekEventsInto(std::vector<InputEvent>& out) const {
        WithLock([&out](const Input& i) { i.PeekEventsInto(out); });
    }
    size_t EventCount() const { return WithLock([](const Input& i) { return i.EventCount(); }); }
    void ClearEvents() { WithLock([](Input& i) { i.ClearEvents(); }); }

    // --- Gamepad ---
    GamepadState Gamepad(int index = 0) const {
        return WithLock([index](const Input& i) { return i.GetGamepad(index); });
    }
    bool IsGamepadConnected(int index = 0) const {
        return WithLock([index](const Input& i) { return i.IsGamepadConnected(index); });
    }
    bool IsAnyGamepadConnected() const { return WithLock([](const Input& i) { return i.IsAnyGamepadConnected(); }); }
    int ConnectedGamepadCount() const { return WithLock([](const Input& i) { return i.ConnectedGamepadCount(); }); }
    int FirstConnectedGamepadIndex() const {
        return WithLock([](const Input& i) { return i.FirstConnectedGamepadIndex(); });
    }
    bool AnyGamepadButtonDown(int index = 0) const {
        return WithLock([index](const Input& i) { return i.AnyGamepadButtonDown(index); });
    }
    bool AnyGamepadButtonPressed(int index = 0) const {
        return WithLock([index](const Input& i) { return i.AnyGamepadButtonPressed(index); });
    }
    float GamepadAxisValue(GamepadAxis axis, int index = 0) const {
        return WithLock([axis, index](const Input& i) { return i.GamepadAxisValue(axis, index); });
    }
    bool SetVibration(int index, float left, float right) {
        return WithLock([index, left, right](Input& i) { return i.SetVibration(index, left, right); });
    }
    bool SetVibrationTimed(int index, float left, float right, float duration) {
        return WithLock([index, left, right, duration](Input& i) {
            return i.SetVibrationTimed(index, left, right, duration);
        });
    }
    bool IsVibrating(int index = 0) const {
        return WithLock([index](const Input& i) { return i.IsVibrating(index); });
    }
    void StopVibration(int index = 0) { WithLock([index](Input& i) { i.StopVibration(index); }); }
    void StopAllVibration() { WithLock([](Input& i) { i.StopAllVibration(); }); }

    void Reset() { WithLock([](Input& i) { i.Reset(); }); }

private:
    mutable std::mutex m_mutex;
    Input m_input;
};

} // namespace lightfeather
