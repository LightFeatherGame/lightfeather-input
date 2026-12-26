// Gamepad backends for lightfeather-input: XInput (primary) and DirectInput (fallback).
#include "lightfeather_input.h"
#include <windows.h>
#ifndef DIRECTINPUT_VERSION
#define DIRECTINPUT_VERSION 0x0800 // DirectInput 8.0 interface version required by dinput.h
#endif
#include <dinput.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace lightfeather {
namespace {

// ------------------------------------------------------------
// Tuning constants for the XInput and DirectInput backends.
// Shared unit ranges, signs and setting clamps live in input_detail (lightfeather_input.h).
// ------------------------------------------------------------
constexpr float kAxisEventThreshold = 0.25f;   // minimum axis change that emits a GamepadAxis event
constexpr float kGamepadRescanInterval = 2.0f; // seconds between rescans of disconnected slots (DirectInput EnumDevices is expensive)
constexpr uint8_t kGamepadFailureLimit = 8;    // transient XInput errors tolerated
constexpr float kStickFullScale = 32767.0f;    // int16_t full positive stick deflection
constexpr float kSliderFullScale = 65534.0f;   // DirectInput slider range (0..65534)
constexpr float kSliderOffset = 32767.0f;      // centers a slider before dividing by kSliderFullScale
constexpr float kByteAxisScale = 255.0f;       // XInput triggers are bytes
constexpr float kMotorScale = 65535.0f;        // rumble motors are 16-bit
constexpr uint8_t kButtonDownMask = 0x80;      // DIJOYSTATE2 button high bit
constexpr DWORD kXInputSuccess = 0;            // ERROR_SUCCESS from XInputGetState / XInputSetState
constexpr DWORD kPovUp = 0;                    // DirectInput POV angle in degrees, clockwise from up
constexpr DWORD kPovCentered = 0xFFFFFFFF;     // -1 indicates no POV direction
constexpr DWORD kPovRight = 9000;
constexpr DWORD kPovDown = 18000;
constexpr DWORD kPovLeft = 27000;
constexpr DWORD kPovHalfCircle = 18000;
constexpr DWORD kPovFullCircle = 36000;
constexpr DWORD kPovTolerance = 4500;
constexpr int kPrimaryGamepadIndex = 0;        // DirectInput fallback uses slot 0
constexpr size_t kFirstPovIndex = 0;
constexpr size_t kLeftSliderIndex = 0;
constexpr size_t kRightSliderIndex = 1;

bool ValidPadIndex(int index) {
    return index >= 0 && index < Input::MaxGamepads;
}

// Slot indices of GamepadState axes / m_diPrevAxes (matches GamepadAxis order).
enum class DiAxisIndex : size_t {
    LeftX = 0, LeftY = 1, RightX = 2, RightY = 3,
    LeftTrigger = 4, RightTrigger = 5, Count = 6
};

// XInput DLLs and exported entry points, tried in order.
constexpr const wchar_t* kXInputDllV14 = L"xinput1_4.dll";
constexpr const wchar_t* kXInputDllV910 = L"xinput9_1_0.dll";
constexpr const char* kXInputGetStateProc = "XInputGetState";
constexpr const char* kXInputSetStateProc = "XInputSetState";

// ------------------------------------------------------------
// XInput ABI loaded dynamically (no import library needed).
// ------------------------------------------------------------
struct XPadGamepad {
    uint16_t wButtons;
    uint8_t bLeftTrigger;
    uint8_t bRightTrigger;
    int16_t sThumbLX;
    int16_t sThumbLY;
    int16_t sThumbRX;
    int16_t sThumbRY;
};
struct XPadState {
    uint32_t dwPacketNumber;
    XPadGamepad Gamepad;
};
struct XPadVibration {
    uint16_t wLeftMotorSpeed;
    uint16_t wRightMotorSpeed;
};
using FnXInputGetState = DWORD (WINAPI*)(DWORD, XPadState*);
using FnXInputSetState = DWORD (WINAPI*)(DWORD, XPadVibration*);

template <class Fn>
Fn LoadProc(HMODULE dll, const char* name) {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
}

struct XInputApi {
    FnXInputGetState getState = nullptr;
    FnXInputSetState setState = nullptr;
    XInputApi() {
        HMODULE dll = LoadLibraryW(kXInputDllV14);
        if (!dll) dll = LoadLibraryW(kXInputDllV910);
        if (dll) {
            getState = LoadProc<FnXInputGetState>(dll, kXInputGetStateProc);
            setState = LoadProc<FnXInputSetState>(dll, kXInputSetStateProc);
        }
    }
};

const XInputApi& XInput() {
    static const XInputApi api;
    return api;
}

// ------------------------------------------------------------
// Device layouts as data tables.
// ------------------------------------------------------------
struct ButtonMap {
    int index; // XInput mask bit or DirectInput button index
    GamepadButton button;
};

constexpr ButtonMap kXInputButtons[] = {
    { input_detail::kXInputDPadUp,       GamepadButton::DPadUp },
    { input_detail::kXInputDPadDown,     GamepadButton::DPadDown },
    { input_detail::kXInputDPadLeft,     GamepadButton::DPadLeft },
    { input_detail::kXInputDPadRight,    GamepadButton::DPadRight },
    { input_detail::kXInputStart,        GamepadButton::Start },
    { input_detail::kXInputBack,         GamepadButton::Back },
    { input_detail::kXInputLeftThumb,    GamepadButton::LeftThumb },
    { input_detail::kXInputRightThumb,   GamepadButton::RightThumb },
    { input_detail::kXInputLeftShoulder, GamepadButton::LeftShoulder },
    { input_detail::kXInputRightShoulder,GamepadButton::RightShoulder },
    { input_detail::kXInputA,            GamepadButton::A },
    { input_detail::kXInputB,            GamepadButton::B },
    { input_detail::kXInputX,            GamepadButton::X },
    { input_detail::kXInputY,            GamepadButton::Y },
};

// Common Xbox-like DirectInput order.
constexpr ButtonMap kGenericPadButtons[] = {
    { 0, GamepadButton::A },
    { 1, GamepadButton::B },
    { 2, GamepadButton::X },
    { 3, GamepadButton::Y },
    { 4, GamepadButton::LeftShoulder },
    { 5, GamepadButton::RightShoulder },
    { 6, GamepadButton::Back },
    { 7, GamepadButton::Start },
    { 8, GamepadButton::LeftThumb },
    { 9, GamepadButton::RightThumb },
};

// DualShock 3 HID: 0 Select, 1 L3, 2 R3, 3 Start, 4-7 D-Pad,
// 8 L2, 9 R2, 10 L1, 11 R1, 12 Triangle, 13 Circle, 14 Cross, 15 Square.
constexpr ButtonMap kPlayStationPadButtons[] = {
    { 14, GamepadButton::A },
    { 13, GamepadButton::B },
    { 15, GamepadButton::X },
    { 12, GamepadButton::Y },
    { 10, GamepadButton::LeftShoulder },
    { 11, GamepadButton::RightShoulder },
    { 0, GamepadButton::Back },
    { 3, GamepadButton::Start },
    { 1, GamepadButton::LeftThumb },
    { 2, GamepadButton::RightThumb },
    { 4, GamepadButton::DPadUp },
    { 5, GamepadButton::DPadRight },
    { 6, GamepadButton::DPadDown },
    { 7, GamepadButton::DPadLeft },
};
constexpr int kPlayStationLeftTriggerButton = 8;
constexpr int kPlayStationRightTriggerButton = 9;

constexpr const char* kPlayStationHints[] = {
    "playstation", "dualshock", "dual shock", "sony", "ps3", "wireless controller"
};

enum class PadLayout { Generic, PlayStation };

struct LayoutTable {
    const ButtonMap* buttons;
    size_t count;
};

LayoutTable LayoutFor(PadLayout layout) {
    if (layout == PadLayout::PlayStation) {
        return { kPlayStationPadButtons, sizeof(kPlayStationPadButtons) / sizeof(kPlayStationPadButtons[0]) };
    }
    return { kGenericPadButtons, sizeof(kGenericPadButtons) / sizeof(kGenericPadButtons[0]) };
}

PadLayout DetectLayout(const std::string& product, const std::string& instance) {
    std::string name = product + " " + instance;
    for (auto& c : name) c = (char)std::tolower((unsigned char)c);
    for (const char* hint : kPlayStationHints) {
        if (name.find(hint) != std::string::npos) return PadLayout::PlayStation;
    }
    return PadLayout::Generic;
}

// ------------------------------------------------------------
// Axis helpers
// ------------------------------------------------------------
float ClampUnit(float v) {
    return v < input_detail::kAxisMin ? input_detail::kAxisMin
         : (v > input_detail::kAxisMax ? input_detail::kAxisMax : v);
}

float NormalizeStick(int16_t v, float deadZone, float sensitivity) {
    const float f = (float)v / kStickFullScale;
    deadZone = (std::max)(input_detail::kMinDeadZone, (std::min)(deadZone, input_detail::kMaxDeadZone));
    sensitivity = (std::max)(input_detail::kMinGamepadSensitivity,
                             (std::min)(sensitivity, input_detail::kMaxGamepadSensitivity));
    if (std::abs(f) < deadZone) return input_detail::kAxisMin;
    const float sign = f > input_detail::kAxisMin ? input_detail::kDirectionPositive
                                                  : input_detail::kDirectionNegative;
    return sign * (std::min)(input_detail::kAxisMax,
                             (std::abs(f) - deadZone) / (input_detail::kAxisMax - deadZone) * sensitivity);
}

void NormalizeStickRadial(int16_t xRaw, int16_t yRaw, float deadZone, float sensitivity,
                          float& outX, float& outY) {
    deadZone = (std::max)(input_detail::kMinDeadZone, (std::min)(deadZone, input_detail::kMaxDeadZone));
    sensitivity = (std::max)(input_detail::kMinGamepadSensitivity,
                             (std::min)(sensitivity, input_detail::kMaxGamepadSensitivity));
    const float x = (float)xRaw / kStickFullScale;
    const float y = (float)yRaw / kStickFullScale;
    const float mag = std::sqrt(x * x + y * y);
    if (mag <= deadZone || mag <= 0.00001f) {
        outX = input_detail::kAxisMin;
        outY = input_detail::kAxisMin;
        return;
    }
    const float scaled = (std::min)(input_detail::kAxisMax,
                                    ((mag - deadZone) / (input_detail::kAxisMax - deadZone)) * sensitivity);
    const float k = scaled / mag;
    outX = x * k;
    outY = y * k;
}

float SliderToUnit(LONG v) {
    return ClampUnit(((float)v + kSliderOffset) / kSliderFullScale);
}

uint16_t MapXInputButtons(uint16_t x) {
    uint16_t out = 0;
    for (const auto& map : kXInputButtons) {
        if (x & (uint16_t)map.index) out |= (uint16_t)map.button;
    }
    return out;
}

// First attached DirectInput gamepad, with its product name.
struct DiEnumResult {
    GUID guid = {};
    bool found = false;
    PadLayout layout = PadLayout::Generic;
};

BOOL CALLBACK DiEnumCallback(LPCDIDEVICEINSTANCEA instance, LPVOID ref) {
    auto* result = static_cast<DiEnumResult*>(ref);
    if (!result->found) {
        result->guid = instance->guidInstance;
        result->found = true;
        result->layout = DetectLayout(instance->tszProductName, instance->tszInstanceName);
    }
    return DIENUM_CONTINUE;
}

} // namespace

// ------------------------------------------------------------
// GamepadState
// ------------------------------------------------------------
float GamepadState::AxisValue(GamepadAxis axis) const {
    switch (axis) {
    case GamepadAxis::LeftX:        return leftX;
    case GamepadAxis::LeftY:        return leftY;
    case GamepadAxis::RightX:       return rightX;
    case GamepadAxis::RightY:       return rightY;
    case GamepadAxis::LeftTrigger:  return leftTrigger;
    case GamepadAxis::RightTrigger: return rightTrigger;
    }
    return 0.0f;
}

float GamepadState::PrevAxisValue(GamepadAxis axis) const {
    switch (axis) {
    case GamepadAxis::LeftX:        return prevLeftX;
    case GamepadAxis::LeftY:        return prevLeftY;
    case GamepadAxis::RightX:       return prevRightX;
    case GamepadAxis::RightY:       return prevRightY;
    case GamepadAxis::LeftTrigger:  return prevLeftTrigger;
    case GamepadAxis::RightTrigger: return prevRightTrigger;
    }
    return 0.0f;
}

bool GamepadState::IsAxisDown(GamepadAxis axis, float threshold, float direction) const {
    return connected && AxisValue(axis) * direction >= threshold;
}
bool GamepadState::WasAxisPressed(GamepadAxis axis, float threshold, float direction) const {
    return IsAxisDown(axis, threshold, direction)
        && PrevAxisValue(axis) * direction < threshold;
}
bool GamepadState::WasAxisReleased(GamepadAxis axis, float threshold, float direction) const {
    return !IsAxisDown(axis, threshold, direction)
        && PrevAxisValue(axis) * direction >= threshold;
}

float GamepadState::StickMagnitude(GamepadAxis xAxis, GamepadAxis yAxis) const {
    const float x = AxisValue(xAxis);
    const float y = AxisValue(yAxis);
    return ClampUnit(std::sqrt(x * x + y * y));
}

// ------------------------------------------------------------
// Input: gamepad device management
// ------------------------------------------------------------
const GamepadState& Input::GetGamepad(int index) const {
    static const GamepadState empty;
    if (!ValidPadIndex(index)) return empty;
    return m_gamepads[index];
}

bool Input::IsGamepadConnected(int index) const {
    return ValidPadIndex(index) && m_gamepads[index].connected;
}

bool Input::IsAnyGamepadConnected() const {
    for (int i = 0; i < MaxGamepads; ++i) {
        if (m_gamepads[i].connected) return true;
    }
    return false;
}

int Input::ConnectedGamepadCount() const {
    int count = 0;
    for (int i = 0; i < MaxGamepads; ++i) count += m_gamepads[i].connected ? 1 : 0;
    return count;
}

int Input::FirstConnectedGamepadIndex() const {
    for (int i = 0; i < MaxGamepads; ++i) {
        if (m_gamepads[i].connected) return i;
    }
    return -1;
}

bool Input::AnyGamepadButtonDown(int index) const {
    const auto& gp = GetGamepad(index);
    return gp.connected && gp.AnyButtonDown();
}

bool Input::AnyGamepadButtonPressed(int index) const {
    const auto& gp = GetGamepad(index);
    return gp.connected && gp.AnyButtonPressed();
}

float Input::GamepadAxisValue(GamepadAxis axis, int index) const {
    return GetGamepad(index).AxisValue(axis);
}

bool Input::SetVibration(int index, float leftMotor, float rightMotor) {
    const auto& api = XInput();
    if (!api.setState || !ValidPadIndex(index)) return false;
    leftMotor = (std::max)(input_detail::kAxisMin, (std::min)(leftMotor, input_detail::kAxisMax));
    rightMotor = (std::max)(input_detail::kAxisMin, (std::min)(rightMotor, input_detail::kAxisMax));
    XPadVibration vib;
    vib.wLeftMotorSpeed = (uint16_t)(leftMotor * kMotorScale);
    vib.wRightMotorSpeed = (uint16_t)(rightMotor * kMotorScale);
    const bool ok = api.setState((DWORD)index, &vib) == kXInputSuccess;
    if (ok) {
        const uint32_t bit = 1u << index;
        if (leftMotor > 0.0f || rightMotor > 0.0f) m_rumbleMask |= bit;
        else m_rumbleMask &= ~bit;
        m_rumbleDuration[index] = 0.0f;
        m_rumbleElapsed[index] = 0.0f;
        m_rumbleLeft[index] = leftMotor;
        m_rumbleRight[index] = rightMotor;
    }
    return ok;
}

bool Input::SetVibrationTimed(int index, float leftMotor, float rightMotor, float duration) {
    if (!ValidPadIndex(index)) return false;
    if (duration <= 0.0f) return SetVibration(index, 0.0f, 0.0f);
    const bool ok = SetVibration(index, leftMotor, rightMotor);
    if (ok) {
        m_rumbleDuration[index] = duration;
        m_rumbleElapsed[index] = 0.0f;
        m_rumbleLeft[index] = leftMotor;
        m_rumbleRight[index] = rightMotor;
    }
    return ok;
}

bool Input::IsVibrating(int index) const {
    if (!ValidPadIndex(index)) return false;
    return (m_rumbleMask & (1u << index)) != 0;
}

void Input::UpdateVibration(float dt) {
    if (m_rumbleMask == 0) return;
    const auto& api = XInput();
    if (!api.setState) return;
    for (int i = 0; i < MaxGamepads; ++i) {
        const uint32_t bit = 1u << i;
        if (!(m_rumbleMask & bit) || m_rumbleDuration[i] <= 0.0f) continue;
        m_rumbleElapsed[i] += dt;
        if (m_rumbleElapsed[i] >= m_rumbleDuration[i]) {
            SetVibration(i, 0.0f, 0.0f);
            continue;
        }
        const float t = 1.0f - (m_rumbleElapsed[i] / m_rumbleDuration[i]);
        XPadVibration vib;
        vib.wLeftMotorSpeed = (uint16_t)(m_rumbleLeft[i] * t * kMotorScale);
        vib.wRightMotorSpeed = (uint16_t)(m_rumbleRight[i] * t * kMotorScale);
        if (api.setState((DWORD)i, &vib) != kXInputSuccess) {
            m_rumbleMask &= ~bit;
            m_rumbleDuration[i] = 0.0f;
        }
    }
}

void Input::StopAllVibration() {
    for (int i = 0; i < MaxGamepads; ++i) {
        if (m_rumbleMask & (1u << i)) SetVibration(i, 0.0f, 0.0f);
        m_rumbleDuration[i] = 0.0f;
        m_rumbleElapsed[i] = 0.0f;
        m_rumbleLeft[i] = 0.0f;
        m_rumbleRight[i] = 0.0f;
    }
    m_rumbleMask = 0;
}

void Input::SetWindowHandle(void* hwnd) {
    m_hwnd = hwnd;
    if (m_diPad && hwnd) {
        static_cast<IDirectInputDevice8A*>(m_diPad)
            ->SetCooperativeLevel((HWND)hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
    }
}

bool Input::InitDirectInput() {
    if (m_diPad) return true;
    if (!m_hwnd) return false;

    // EnumDevices is expensive (HID probing). Throttle rescans so we don't
    // stall the main thread periodically when no DirectInput pad is present.
    static ULONGLONG s_lastScanMs = 0;
    const ULONGLONG now = GetTickCount64();
    if (s_lastScanMs != 0 && now - s_lastScanMs < 10000) return false;
    s_lastScanMs = now;

    IDirectInput8A* di = static_cast<IDirectInput8A*>(m_di);
    if (!di) {
        if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION,
                                     IID_IDirectInput8A, (void**)&di, nullptr)) || !di) {
            return false;
        }
        m_di = di;
    }

    DiEnumResult found;
    di->EnumDevices(DI8DEVCLASS_GAMECTRL, DiEnumCallback, &found, DIEDFL_ATTACHEDONLY);
    if (!found.found) return false;

    IDirectInputDevice8A* pad = nullptr;
    if (FAILED(di->CreateDevice(found.guid, &pad, nullptr)) || !pad) return false;
    pad->SetDataFormat(&c_dfDIJoystick2);
    pad->SetCooperativeLevel((HWND)m_hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
    pad->Acquire();
    m_diPad = pad;
    m_diPlaystation = found.layout == PadLayout::PlayStation;
    return true;
}

void Input::PollDirectInput(bool rescan) {
    // Enumerate only on periodic rescans when no device is present yet.
    if (!m_diPad && !rescan) return;
    if (!InitDirectInput()) return;

    auto* pad = static_cast<IDirectInputDevice8A*>(m_diPad);
    if (FAILED(pad->Poll())) pad->Acquire();
    DIJOYSTATE2 js = {};
    HRESULT hr = pad->GetDeviceState(sizeof(js), &js);
    if (FAILED(hr)) {
        pad->Acquire();
        hr = pad->GetDeviceState(sizeof(js), &js);
    }

    auto& gp = m_gamepads[kPrimaryGamepadIndex];
    if (FAILED(hr)) {
        if (m_diConnected) {
            m_diConnected = false;
            gp.connected = false;
            gp.buttons = 0;
            gp.leftX = gp.leftY = gp.rightX = gp.rightY = input_detail::kAxisMin;
            gp.leftTrigger = gp.rightTrigger = input_detail::kAxisMin;
            PushEvent(InputEvent::Type::GamepadDisconnected, 0, kPrimaryGamepadIndex);
        }
        return;
    }

    if (!m_diConnected) {
        m_diConnected = true;
        m_diPrevButtons = 0;
        for (auto& a : m_diPrevAxes) a = input_detail::kAxisMin;
        PushEvent(InputEvent::Type::GamepadConnected, 0, kPrimaryGamepadIndex);
    }

    const float dz = m_settings.gamepadDeadZone;
    const float sens = m_settings.gamepadSensitivity;
    // DirectInput reports device-native Y; invertGamepadY flips it if a pad
    // feels inverted (XInput sticks are flipped by default).
    const float diYSign = m_settings.invertGamepadY ? input_detail::kInvertYScale
                                                    : input_detail::kNormalYScale;

    uint16_t buttons = 0;
    const LayoutTable layout = LayoutFor(m_diPlaystation ? PadLayout::PlayStation : PadLayout::Generic);
    for (size_t i = 0; i < layout.count; ++i) {
        if (js.rgbButtons[layout.buttons[i].index] & kButtonDownMask) {
            buttons |= (uint16_t)layout.buttons[i].button;
        }
    }
    if (js.rgdwPOV[kFirstPovIndex] != kPovCentered) {
        const DWORD pov = js.rgdwPOV[kFirstPovIndex];
        auto isDir = [pov](DWORD deg) {
            DWORD d = pov > deg ? pov - deg : deg - pov;
            if (d > kPovHalfCircle) d = kPovFullCircle - d;
            return d < kPovTolerance;
        };
        if (isDir(kPovUp)) buttons |= (uint16_t)GamepadButton::DPadUp;
        if (isDir(kPovRight)) buttons |= (uint16_t)GamepadButton::DPadRight;
        if (isDir(kPovDown)) buttons |= (uint16_t)GamepadButton::DPadDown;
        if (isDir(kPovLeft)) buttons |= (uint16_t)GamepadButton::DPadLeft;
    }

    gp.connected = true;
    gp.buttons = buttons;
    if (m_settings.radialGamepadDeadZone) {
        NormalizeStickRadial((int16_t)js.lX, (int16_t)js.lY, dz, sens, gp.leftX, gp.leftY);
        NormalizeStickRadial((int16_t)js.lZ, (int16_t)js.lRz, dz, sens, gp.rightX, gp.rightY);
        gp.leftY *= diYSign;
        gp.rightY *= diYSign;
    } else {
        gp.leftX  = NormalizeStick((int16_t)js.lX, dz, sens);
        gp.leftY  = NormalizeStick((int16_t)js.lY, dz, sens) * diYSign;
        gp.rightX = NormalizeStick((int16_t)js.lZ, dz, sens);
        gp.rightY = NormalizeStick((int16_t)js.lRz, dz, sens) * diYSign;
    }
    gp.leftTrigger = SliderToUnit(js.rglSlider[kLeftSliderIndex]);
    gp.rightTrigger = SliderToUnit(js.rglSlider[kRightSliderIndex]);
    if (m_diPlaystation) {
        if (js.rgbButtons[kPlayStationLeftTriggerButton] & kButtonDownMask) gp.leftTrigger = input_detail::kAxisMax;
        if (js.rgbButtons[kPlayStationRightTriggerButton] & kButtonDownMask) gp.rightTrigger = input_detail::kAxisMax;
    }

    // Previous-state fields come from the DI history: XInput may have zeroed
    // the shared slot on its rescan frame.
    gp.prevButtons = m_diPrevButtons;
    gp.prevLeftX = m_diPrevAxes[(size_t)DiAxisIndex::LeftX];
    gp.prevLeftY = m_diPrevAxes[(size_t)DiAxisIndex::LeftY];
    gp.prevRightX = m_diPrevAxes[(size_t)DiAxisIndex::RightX];
    gp.prevRightY = m_diPrevAxes[(size_t)DiAxisIndex::RightY];
    gp.prevLeftTrigger = m_diPrevAxes[(size_t)DiAxisIndex::LeftTrigger];
    gp.prevRightTrigger = m_diPrevAxes[(size_t)DiAxisIndex::RightTrigger];

    EmitGamepadEvents(kPrimaryGamepadIndex, m_diPrevButtons, m_diPrevAxes);
    m_diPrevButtons = gp.buttons;
    m_diPrevAxes[(size_t)DiAxisIndex::LeftX] = gp.leftX;
    m_diPrevAxes[(size_t)DiAxisIndex::LeftY] = gp.leftY;
    m_diPrevAxes[(size_t)DiAxisIndex::RightX] = gp.rightX;
    m_diPrevAxes[(size_t)DiAxisIndex::RightY] = gp.rightY;
    m_diPrevAxes[(size_t)DiAxisIndex::LeftTrigger] = gp.leftTrigger;
    m_diPrevAxes[(size_t)DiAxisIndex::RightTrigger] = gp.rightTrigger;
}

// ------------------------------------------------------------
// Input: per-frame polling
// ------------------------------------------------------------
void Input::PollGamepads(float dt) {
    const auto& api = XInput();
    const float dz = m_settings.gamepadDeadZone;
    const float sens = m_settings.gamepadSensitivity;
    // XInput reports +Y when the stick is pushed UP; screen coordinates use +Y DOWN.
    const float ySign = m_settings.invertGamepadY ? input_detail::kNormalYScale
                                                  : input_detail::kInvertYScale;

    // Absent slots cost a XInput call each; rescan them twice per second.
    m_gamepadRescan -= dt;
    const bool rescan = m_gamepadRescan <= 0.0f;
    if (rescan) m_gamepadRescan = kGamepadRescanInterval;

    for (int i = 0; i < MaxGamepads; ++i) {
        const uint32_t bit = 1u << i;
        if (!rescan && !(m_connectedMask & bit)) continue;
        auto& gp = m_gamepads[i];
        const bool wasConnected = gp.connected;
        const uint16_t prevBtns = gp.buttons;
        const float prevAxes[GamepadAxisCount] = {
            gp.prevLeftX, gp.prevLeftY, gp.prevRightX, gp.prevRightY,
            gp.prevLeftTrigger, gp.prevRightTrigger
        };
        gp.prevButtons = gp.buttons;
        gp.prevLeftX = gp.leftX;
        gp.prevLeftY = gp.leftY;
        gp.prevRightX = gp.rightX;
        gp.prevRightY = gp.rightY;
        gp.prevLeftTrigger = gp.leftTrigger;
        gp.prevRightTrigger = gp.rightTrigger;

        if (!api.getState) { gp.connected = false; m_connectedMask &= ~bit; continue; }
        XPadState state;
        if (api.getState((DWORD)i, &state) != kXInputSuccess) {
            // Some drivers return an error for a frame or two while the motors
            // spin up (notably DualShock 3 wrappers). Keep the last state and
            // retry instead of dropping the pad for the whole rescan interval.
            if (wasConnected && m_gamepadFailures[i] < kGamepadFailureLimit) {
                ++m_gamepadFailures[i];
                continue;
            }
            m_gamepadFailures[i] = 0;
            gp.connected = false;
            gp.buttons = 0;
            gp.leftX = gp.leftY = gp.rightX = gp.rightY = input_detail::kAxisMin;
            gp.leftTrigger = gp.rightTrigger = input_detail::kAxisMin;
            if (wasConnected) {
                PushEvent(InputEvent::Type::GamepadDisconnected, 0, i);
            }
            m_connectedMask &= ~bit;
            continue;
        }
        m_gamepadFailures[i] = 0;
        gp.connected = true;
        m_connectedMask |= bit;
        if (!wasConnected) PushEvent(InputEvent::Type::GamepadConnected, 0, i);

        gp.buttons = MapXInputButtons(state.Gamepad.wButtons);
        if (m_settings.radialGamepadDeadZone) {
            NormalizeStickRadial(state.Gamepad.sThumbLX, state.Gamepad.sThumbLY, dz, sens, gp.leftX, gp.leftY);
            NormalizeStickRadial(state.Gamepad.sThumbRX, state.Gamepad.sThumbRY, dz, sens, gp.rightX, gp.rightY);
            gp.leftY *= ySign;
            gp.rightY *= ySign;
        } else {
            gp.leftX  = NormalizeStick(state.Gamepad.sThumbLX, dz, sens);
            gp.leftY  = NormalizeStick(state.Gamepad.sThumbLY, dz, sens) * ySign;
            gp.rightX = NormalizeStick(state.Gamepad.sThumbRX, dz, sens);
            gp.rightY = NormalizeStick(state.Gamepad.sThumbRY, dz, sens) * ySign;
        }
        gp.leftTrigger  = state.Gamepad.bLeftTrigger / kByteAxisScale;
        gp.rightTrigger = state.Gamepad.bRightTrigger / kByteAxisScale;

        EmitGamepadEvents(i, prevBtns, prevAxes);
    }

    // No XInput pad: try the DirectInput fallback (DualShock 3 over HID, etc.).
    if (m_connectedMask == 0) PollDirectInput(rescan);
}

void Input::EmitGamepadEvents(int index, uint16_t prevButtons, const float prevAxes[GamepadAxisCount]) {
    const auto& gp = m_gamepads[(size_t)index];
    const uint16_t changed = (uint16_t)(gp.buttons ^ prevButtons);
    for (const auto& map : kXInputButtons) {
        const uint16_t mask = (uint16_t)map.button;
        if (changed & mask) {
            m_lastDevice = InputDevice::Gamepad;
            PushEvent((gp.buttons & mask) ? InputEvent::Type::GamepadButtonDown
                                          : InputEvent::Type::GamepadButtonUp,
                      (uint32_t)map.button, index);
        }
    }
    const float axes[GamepadAxisCount] = {
        gp.leftX, gp.leftY, gp.rightX, gp.rightY, gp.leftTrigger, gp.rightTrigger
    };
    for (int a = 0; a < GamepadAxisCount; ++a) {
        if (std::abs(axes[a] - prevAxes[a]) > kAxisEventThreshold) {
            m_lastDevice = InputDevice::Gamepad;
            PushEvent(InputEvent::Type::GamepadAxis, (uint32_t)a, index, 0, 0, axes[a]);
        }
    }
}

} // namespace lightfeather
