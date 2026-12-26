#include "lightfeather_input.h"
#include <windows.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>
#include <vector>

using namespace lightfeather;
using Clock = std::chrono::steady_clock;

static double Ms(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

enum : Input::ActionId { MoveLeft = 1, MoveRight, MoveUp, MoveDown, Fire, Confirm, Cancel, ToggleMouse };

int main() {
    // --- Correctness: ring events, context cache, action cache, captures ---
    Input in;
    auto& menu = in.AddContext("menu");
    auto& play = in.AddContext("gameplay");
    menu.Bind(Confirm, VK_RETURN);
    play.Bind(MoveLeft, 'A');
    play.Bind(MoveRight, 'D');
    play.Bind(Fire, VK_SPACE);
    play.BindAxis(Fire, GamepadAxis::RightTrigger, 0.35f, 1.0f);
    play.BindChord(ToggleMouse, { VK_CONTROL, 'M' });
    in.PushContext("menu");
    assert(in.ActiveContextName() == "menu");
    in.PushContext("gameplay");
    assert(in.ActiveContextName() == "gameplay");

    in.BeginFrame();
    in.OnKeyDown('A');
    assert(in.IsActionDown(MoveLeft));
    assert(in.ActionPressed(MoveLeft));
    in.BeginFrame();
    assert(!in.ActionPressed(MoveLeft)); // edge lasts one frame
    in.OnKeyUp('A');
    assert(in.ActionReleased(MoveLeft));
    in.PopContext();
    assert(in.ActiveContextName() == "menu");

    // Event ring: overflow keeps the newest events, never allocates.
    in.ClearEvents();
    for (int i = 0; i < (int)Input::EventCapacity + 300; ++i) {
        in.OnKeyDown('K');
        in.OnKeyUp('K');
    }
    assert(in.EventCount() == Input::EventCapacity);
    std::vector<InputEvent> events;
    in.PollEventsInto(events);
    assert(events.size() == Input::EventCapacity);
    const size_t cap = events.capacity();
    in.PollEventsInto(events); // reuses capacity
    assert(events.capacity() == cap);

    // CaptureBinding works on the ring and preserves the tail.
    in.ClearEvents();
    in.OnKeyDown(VK_F5);
    in.OnKeyDown(VK_F6);
    Input::Binding b;
    assert(in.CaptureBinding(b));
    assert(b.source == Input::Binding::Source::Key && b.code == VK_F5);
    assert(in.CaptureBinding(b));
    assert(b.code == VK_F6);
    assert(!in.CaptureBinding(b));

    // v0.7: analog values, key sequences, raw mouse, editable text
    Input t;
    auto& tctx = t.AddContext("play");
    tctx.Bind(1, 'A');
    tctx.BindAxis(2, GamepadAxis::LeftY, 0.5f, -1.0f);
    t.PushContext("play");
    t.BeginFrame();
    t.OnKeyDown('A');
    assert(t.ActionValue(1) == 1.0f);
    assert(t.ActionValue(2) == 0.0f); // no stick deflection
    assert(t.ActionValue(2, 1) == 1.0f);

    t.BindSequence(3, { 'Q', 'Q' }, 0.5f);
    t.BeginFrame();
    t.OnKeyDown('Q');
    t.OnKeyUp('Q');
    t.BeginFrame();
    t.OnKeyDown('Q');
    assert(t.ActionPressed(3));
    t.BeginFrame();
    assert(!t.ActionPressed(3));
    t.OnKeyUp('Q');

    t.UseRawMouse(true);
    t.BeginFrame();
    t.OnRawMouseMove(10, -5);
    assert(t.MouseDX() == 10 && t.MouseDY() == -5);

    // Sequence times out when the gap is too large
    t.BindSequence(4, { 'R', 'R' }, 0.20f);
    t.BeginFrame();
    t.OnKeyDown('R');
    t.OnKeyUp('R');
    t.Tick(0.30f);
    t.BeginFrame();
    t.OnKeyDown('R');
    assert(!t.ActionPressed(4));
    t.OnKeyUp('R');

    // Top context wins: a lower context is not consulted for the same action
    Input u;
    u.AddContext("menu").Bind(7, 'X');
    u.AddContext("gameplay").Bind(7, 'Y');
    u.PushContext("menu");
    u.PushContext("gameplay");
    u.BeginFrame();
    u.OnKeyDown('X');
    assert(!u.IsActionDown(7));
    u.OnKeyDown('Y');
    assert(u.IsActionDown(7));

    // Reset clears held state and text
    t.OnKeyDown('A');
    t.SetText(L"hello");
    t.Reset();
    t.BeginFrame();
    assert(!t.IsDown('A'));
    assert(t.Text().empty());

    t.SetText(L"ac");
    t.MoveTextCursor(-1);
    t.OnChar(L'b');
    assert(t.Text() == L"abc");
    t.OnChar(L'\b');
    assert(t.Text() == L"ac");
    t.DeleteTextAtCursor();
    assert(t.Text() == L"a");
    t.InsertText(L"xy");
    assert(t.Text() == L"axy");

    // First press is never a double press
    Input d;
    d.AddContext("c").Bind(5, 'Z');
    d.PushContext("c");
    d.BeginFrame();
    d.OnKeyDown('Z');
    assert(!d.WasDoublePressed('Z'));
    d.OnKeyUp('Z');
    d.Tick(0.10f);
    d.BeginFrame();
    d.OnKeyDown('Z');
    assert(d.WasDoublePressed('Z'));

    // Hold time is measured from the actual press edge
    Input h;
    h.AddContext("c").Bind(5, 'H');
    h.PushContext("c");
    h.BeginFrame();
    h.OnKeyDown('H');
    assert(h.ActionHoldTime(5) == 0.0f);
    h.Tick(0.25f);
    h.BeginFrame();
    assert(std::abs(h.ActionHoldTime(5) - 0.25f) < 0.001f);

    // Settings are sanitized
    InputSettings bad;
    bad.mouseSensitivity = -5.0f;
    bad.gamepadDeadZone = 2.0f;
    h.SetSettings(bad);
    assert(h.GetSettings().mouseSensitivity > 0.0f);
    assert(h.GetSettings().gamepadDeadZone <= 0.9f);

    // Serialization is deterministic regardless of insertion order
    Input o1, o2;
    o1.AddContext("b").Bind(2, 'B');
    o1.AddContext("a").Bind(1, 'A');
    o2.AddContext("a").Bind(1, 'A');
    o2.AddContext("b").Bind(2, 'B');
    assert(o1.SerializeBindings() == o2.SerializeBindings());

    // Concurrent access through the thread-safe facade
    {
        ThreadSafeInput ts;
        ts.WithLock([](Input& i) {
            auto& c = i.AddContext("t");
            c.Bind(1, 'A');
            i.PushContext("t");
        });
        std::atomic<int> reads{ 0 };
        std::thread producer([&] {
            for (int i = 0; i < 20000; ++i) {
                ts.OnKeyDown('A');
                ts.OnKeyUp('A');
            }
        });
        std::thread consumer([&] {
            for (int i = 0; i < 20000; ++i) {
                if (ts.IsActionDown(1)) ++reads;
                ts.PollEvents();
            }
        });
        std::thread serializer([&] {
            for (int i = 0; i < 200; ++i) (void)ts.SerializeBindings();
        });
        producer.join();
        consumer.join();
        serializer.join();
        assert(reads.load() >= 0);
        const std::string cfg = ts.SerializeBindings();
        assert(cfg.find("t 1 key 65") != std::string::npos);
        ts.Reset();
    }

    // --- v1.2.0: event timestamps, global key queries, context management ---
    assert(std::string(kInputVersion) == "1.5.6");
    {
        Input e;
        e.BeginFrame(0.25f);
        e.OnKeyDown('A');
        assert(e.AnyKeyDown() && e.AnyKeyPressed() && e.HeldKeyCount() == 1);
        std::vector<InputEvent> evs;
        e.PeekEventsInto(evs);
        assert(evs.size() == 1 && evs[0].type == InputEvent::Type::KeyDown &&
               std::abs(evs[0].time - 0.25f) < 0.001f);
        e.PeekEventsInto(evs); // non-destructive: appends the same event again
        assert(evs.size() == 2);
        assert(e.EventCount() == 1);
        e.BeginFrame(0.10f);
        assert(e.AnyKeyDown() && !e.AnyKeyPressed());
        e.OnKeyUp('A');
        assert(!e.AnyKeyDown() && e.HeldKeyCount() == 0);
    }

    // --- v1.1.0: text limit ---
    {
        Input tx;
        InputSettings s;
        s.maxTextLength = 4;
        tx.SetSettings(s);
        tx.SetText(L"abcdef");
        assert(tx.Text() == L"abcd" && tx.TextCursor() == 4);
        tx.ClearText();
        tx.OnChar(L'a'); tx.OnChar(L'b'); tx.OnChar(L'c'); tx.OnChar(L'd'); tx.OnChar(L'e');
        assert(tx.Text() == L"abcd");
        tx.MoveTextCursor(-4);
        tx.InsertText(L"XYZ");
        assert(tx.Text() == L"abcd"); // no room
        tx.MoveTextCursor(1);
        tx.OnChar(L'\b');
        assert(tx.Text() == L"bcd");
        tx.MoveTextCursor(-1);
        tx.InsertText(L"XY"); // only 1 character fits
        assert(tx.Text() == L"Xbcd");
        tx.SetTextLimit(0);
        tx.SetText(L"unlimited");
        assert(tx.Text() == L"unlimited");
    }

    // --- v1.1.0: contexts, chords, sequences, action double press ---
    {
        Input c;
        c.AddContext("menu").Bind(1, VK_RETURN);
        c.AddContext("gameplay").Bind(1, 'E');
        c.BindChord(2, { VK_SHIFT, 'S' });
        c.BindSequence(3, { 'Q', 'Q' }, 0.5f);
        c.PushContext("menu");
        c.PushContext("gameplay");
        assert(c.IsContextActive("gameplay") && c.IsContextActive("menu") &&
               !c.IsContextActive("missing") && c.ContextStackDepth() == 3);
        const Input& cc = c;
        assert(cc.GetContext("gameplay") != nullptr && cc.GetContext("missing") == nullptr);
        assert(cc.GetContext("menu")->GetChords(2).empty() &&
               cc.GetContext("default")->GetChords(2).size() == 1);

        c.BeginFrame();
        c.OnKeyDown(VK_SHIFT);
        c.OnKeyDown('S');
        assert(c.IsActionDown(2) && c.ActionPressed(2));
        c.OnKeyUp('S'); c.OnKeyUp(VK_SHIFT);

        c.BeginFrame();
        c.OnKeyDown('E');
        assert(c.ActionPressed(1) && !c.WasActionDoublePressed(1));
        c.OnKeyUp('E');
        c.Tick(0.10f);
        c.BeginFrame();
        c.OnKeyDown('E');
        assert(c.ActionPressed(1) && c.WasActionDoublePressed(1));
        c.OnKeyUp('E');

        c.ClearSequence(3);
        c.BindSequence(4, { 'R', 'R' }, 0.4f);
        c.ClearSequences();
        assert(!c.RemoveContext("default") && !c.RemoveContext("missing"));
        assert(c.RemoveContext("gameplay"));
        assert(!c.IsContextActive("gameplay") && c.ContextStackDepth() == 2);
        assert(c.ActiveContextName() == "menu");
    }

    // --- v1.1.0: binding conflicts ---
    {
        Input cf;
        cf.AddContext("a").Bind(1, 'W');
        cf.AddContext("b").Bind(2, 'W');
        cf.AddContext("b").BindChord(3, { VK_CONTROL, 'K' });
        cf.AddContext("a").BindChord(4, { 'K', VK_CONTROL }); // same chord, different order
        cf.AddContext("b").BindAxis(5, GamepadAxis::LeftY, 0.5f, 1.0f);
        cf.AddContext("a").BindAxis(6, GamepadAxis::LeftY, 0.5f, -1.0f); // opposite direction: OK
        const auto conflicts = cf.FindBindingConflicts();
        assert(conflicts.size() == 2);
        assert(conflicts[0].action == 2 && conflicts[0].context == "b" &&
               conflicts[0].binding.source == Input::Binding::Source::Key);
        assert(conflicts[1].action == 3 && conflicts[1].context == "b" &&
               conflicts[1].chord.size() == 2);
    }

    // --- v1.1.0: names and gamepad helpers ---
    assert(std::string(KeyName(VK_SPACE)) == "Space");
    assert(std::string(KeyName('A')) == "A");
    assert(std::string(KeyName('B')) == "B"); // stable distinct pointers/values
    assert(std::string(KeyName('0')) == "0");
    assert(KeyName(0) != nullptr);
    assert(std::string(MouseButtonName(MouseButton::Middle)) == "MMB");
    assert(std::string(GamepadButtonName(GamepadButton::A)) == "A");
    assert(std::string(GamepadAxisName(GamepadAxis::RightTrigger)) == "RightTrigger");
    {
        GamepadState gp;
        gp.buttons = (uint16_t)GamepadButton::A;
        gp.leftX = 0.6f; gp.leftY = 0.8f;
        assert(gp.AnyButtonDown());
        assert(std::abs(gp.LeftStickMagnitude() - 1.0f) < 0.0001f);
        assert(gp.RightStickMagnitude() == 0.0f);
    }

    // --- v1.2.0: mouse queries, context helpers, wheel/raw event values ---
    {
        Input m;
        m.BeginFrame();
        m.OnMouseDown((int)MouseButton::Left);
        m.OnMouseDown((int)MouseButton::Right);
        assert(m.AnyMouseButtonDown() && m.HeldMouseButtonCount() == 2);
        m.OnMouseUp((int)MouseButton::Left);
        assert(m.AnyMouseButtonDown() && m.HeldMouseButtonCount() == 1);
        m.OnMouseUp((int)MouseButton::Right);
        assert(!m.AnyMouseButtonDown() && m.HeldMouseButtonCount() == 0);

        m.ClearEvents();
        m.OnMouseWheel(120.0f);
        m.UseRawMouse(true);
        InputSettings ms; ms.mouseSensitivity = 2.0f; ms.invertMouseY = true;
        m.SetSettings(ms);
        m.OnRawMouseMove(3, 4);
        std::vector<InputEvent> me;
        m.PollEventsInto(me);
        assert(me.size() == 2);
        assert(me[0].type == InputEvent::Type::MouseWheel && me[0].delta == 120 && me[0].value == 120.0f);
        assert(me[1].type == InputEvent::Type::MouseMove && me[1].x == 6 && me[1].y == -8);

        m.AddContext("game").Bind(1, 'G');
        m.AddContext("menu").Bind(2, 'M');
        assert(m.SetActiveContext("menu"));
        assert(m.ActiveContextName() == "menu" && m.IsContextActive("default") && m.ContextStackDepth() == 2);
        m.PushContextUnique("menu");
        assert(m.ContextStackDepth() == 2);
        m.PushContext("game");
        m.PushContext("menu");
        assert(m.PopContext("game")); // pops "game" and everything above it
        assert(m.ActiveContextName() == "menu" && m.ContextStackDepth() == 2);
        assert(m.PopContext("menu"));
        assert(m.ActiveContextName() == "default" && m.ContextStackDepth() == 1);
        assert(!m.SetActiveContext("missing"));
        assert(!m.PopContext("missing"));
    }

    // --- stability: action IDs that collide in direct-mapped cache/timing slots ---
    {
        Input col;
        const Input::ActionId a = 1;
        const Input::ActionId b = 1 + 256; // same 8-bit slot
        col.Bind(a, 'A');
        col.Bind(b, 'B');
        col.BeginFrame();
        col.OnKeyDown('A');
        col.OnKeyDown('B');
        assert(col.IsActionDown(a) && col.IsActionDown(b));
        assert(col.ActionPressed(a) && col.ActionPressed(b));
        col.BeginFrame();
        assert(col.IsActionDown(a) && col.IsActionDown(b));
        assert(!col.ActionPressed(a) && !col.ActionPressed(b));
        col.OnKeyUp('A');
        assert(!col.IsActionDown(a) && col.IsActionDown(b));
        assert(col.ActionReleased(a) && !col.ActionReleased(b));
    }

    // --- v1.5.0: sequence serialization roundtrip ---
    {
        Input s;
        s.Bind(1, 'W');
        s.BindSequence(7, { 'Q', 'Q' }, 0.4f);
        const std::string cfg = s.SerializeBindings();
        assert(cfg.find("seq 7") != std::string::npos);
        Input r;
        assert(r.DeserializeBindings(cfg));
        r.BeginFrame(); r.OnKeyDown('Q'); r.OnKeyUp('Q');
        r.BeginFrame(); r.OnKeyDown('Q');
        assert(r.ActionPressed(7));
    }

    // --- v1.5.1: clear all bindings/sequences across contexts ---
    {
        Input c;
        c.AddContext("menu").Bind(1, VK_RETURN);
        c.Bind(2, 'W');
        c.BindSequence(3, { 'A', 'A' }, 0.3f);
        c.ClearAllBindings();
        c.BeginFrame();
        c.OnKeyDown(VK_RETURN);
        c.OnKeyDown('W');
        assert(!c.IsActionDown(1) && !c.IsActionDown(2));
    }

    // --- v1.5.6: ClearAction clears stale action timing/buffer state ---
    {
        Input c;
        c.Bind(10, 'Q');
        c.BeginFrame(); c.OnKeyDown('Q');
        assert(c.ActionPressed(10));
        c.BeginFrame(); // move to held state
        c.Tick(1.0f);
        assert(c.IsActionDown(10)); // evaluates flags, updates timing
        assert(c.ActionHoldTime(10) >= 0.9f);
        c.BufferAction(10, 1.0f);
        assert(c.WasActionBuffered(10));
        c.ClearAction(10);
        assert(c.ActionHoldTime(10) == 0.0f);
        assert(!c.WasActionBuffered(10));
    }

    // --- v1.5.2: mouse delta clear / gamepad any-button-pressed helper ---
    {
        Input m;
        m.BeginFrame();
        m.OnMouseWheel(2.0f);
        m.OnRawMouseMove(5, 6); // raw mode off => ignored, so test state-only clear path
        m.SetMousePosition(10, 20);
        m.ClearMouseDelta();
        assert(m.MouseDX() == 0 && m.MouseDY() == 0 && m.WheelDelta() == 0.0f);
        assert(m.MouseX() == 10 && m.MouseY() == 20);

        GamepadState gp;
        gp.buttons = (uint16_t)GamepadButton::A;
        gp.prevButtons = 0;
        assert(gp.AnyButtonPressed());
        gp.prevButtons = gp.buttons;
        assert(!gp.AnyButtonPressed());
    }

    // --- v1.5.3: consume wheel / any-gamepad-connected ---
    {
        Input m;
        m.BeginFrame();
        m.OnMouseWheel(3.0f);
        assert(m.ConsumeWheel() == 3.0f);
        assert(m.WheelDelta() == 0.0f);
        assert(!m.IsAnyGamepadConnected());
    }

    // --- v1.4.0: binding helpers, action vector, any-input/mouse state helpers ---
    {
        using B = Input::Binding;
        B k{ B::Source::Key, 'A', 0.0f, 1.0f };
        B k2{ B::Source::Key, 'A', 0.0f, 1.0f };
        B m{ B::Source::Mouse, (uint32_t)MouseButton::Left, 0.0f, 1.0f };
        assert(k == k2 && k != m);
        assert(std::string(BindingName(k)) == "A");
        assert(std::string(BindingName(m)) == "LMB");
        assert(BindingName({ B::Source::Axis, (uint32_t)GamepadAxis::LeftX, 0.5f, 1.0f }) == "LeftX+");
        assert(BindingName({ B::Source::Axis, (uint32_t)GamepadAxis::LeftY, 0.5f, -1.0f }) == "LeftY-");

        Input in4;
        in4.Bind(1, k);
        in4.Bind(1, B{ B::Source::Key, 'D', 0.0f, 1.0f });
        assert(in4.GetBindings(1).size() == 2);
        in4.BeginFrame();
        in4.OnKeyDown('D');
        assert(in4.IsActionDown(1));

        in4.Reset();
        in4.Bind(10, 'A'); in4.Bind(11, 'D'); in4.Bind(12, 'W'); in4.Bind(13, 'S');
        in4.BeginFrame();
        in4.OnKeyDown('D'); in4.OnKeyDown('S');
        const Axis2 v = in4.ActionVector(10, 11, 12, 13);
        assert(std::abs(v.x - 1.0f) < 0.001f && std::abs(v.y - 1.0f) < 0.001f);

        Input s;
        s.SetMousePosition(100, 200);
        assert(s.MouseX() == 100 && s.MouseY() == 200);
        s.BeginFrame();
        s.OnMouseWheel(1.0f);
        assert(s.WheelMoved() && !s.MouseMoved());
        s.BeginFrame();
        s.OnMouseDown((int)MouseButton::Left);
        assert(s.AnyInputDown() && s.AnyInputPressed());
        s.BeginFrame();
        assert(s.AnyInputDown() && !s.AnyInputPressed());
        s.OnMouseUp((int)MouseButton::Left);
        s.BeginFrame();
        assert(!s.AnyInputDown());
    }

    // --- v1.3.0: last device, time, gamepad/query helpers, default-context action API ---
    {
        Input d;
        assert(d.LastInputDevice() == InputDevice::None);
        assert(d.Time() == 0.0f);
        d.BeginFrame(0.5f);
        assert(d.Time() == 0.5f);
        d.OnKeyDown('A');
        assert(d.LastInputDevice() == InputDevice::KeyboardMouse);
        d.Reset();
        assert(d.LastInputDevice() == InputDevice::None);
        d.OnMouseDown((int)MouseButton::Left);
        assert(d.LastInputDevice() == InputDevice::KeyboardMouse);
    }
    {
        Input d;
        d.BeginFrame();
        d.OnMouseDown((int)MouseButton::Left);
        assert(d.AnyMouseButtonPressed());
        d.BeginFrame();
        assert(!d.AnyMouseButtonPressed());
        assert(d.AnyMouseButtonDown());
    }
    {
        Input g;
        assert(!g.IsGamepadConnected(0));
        assert(g.ConnectedGamepadCount() == 0);
        assert(g.FirstConnectedGamepadIndex() == -1);
        assert(!g.AnyGamepadButtonDown(0));
    }
    {
        Input a;
        a.Bind(1, 'W');
        a.Bind(1, 'E');
        auto bs = a.GetBindings(1);
        assert(bs.size() == 2);
        a.ClearAction(1);
        assert(a.GetBindings(1).empty());
        a.SetBindings(2, { { Input::Binding::Source::Key, 'Q', 0.0f, 1.0f } });
        assert(a.GetBindings(2).size() == 1);
        a.BeginFrame();
        a.OnKeyDown('Q');
        assert(a.IsActionDown(2));
    }

    // --- v1.2.0: flat action buffer / vibration state / radial setting ---
    {
        Input b;
        b.BufferAction(1, 0.5f);
        b.BufferAction(2, 0.1f);
        assert(b.WasActionBuffered(1) && b.WasActionBuffered(2));
        b.Tick(0.2f);
        assert(b.WasActionBuffered(1) && !b.WasActionBuffered(2));
        assert(b.ConsumeAction(1) && !b.ConsumeAction(1));
        b.BufferAction(3, 1.0f);
        b.ClearActionBuffers();
        assert(!b.WasActionBuffered(3));

        // Vibration calls are safe without a device; timed setter degrades to no-op/false.
        assert(!b.IsVibrating(0));
        b.StopAllVibration();

        InputSettings gs;
        gs.radialGamepadDeadZone = true;
        gs.gamepadSensitivity = 99.0f;
        b.SetSettings(gs);
        assert(b.GetSettings().radialGamepadDeadZone == true);
        assert(b.GetSettings().gamepadSensitivity <= input_detail::kMaxGamepadSensitivity);
    }

    // --- v1.1.0: ThreadSafeInput new forwarders ---
    {
        ThreadSafeInput ts;
        ts.WithLock([](Input& i) {
            i.AddContext("extra").Bind(9, 'F');
            i.PushContext("extra");
        });
        assert(ts.IsContextActive("extra") && ts.ContextStackDepth() == 2);
        ts.BindChord(10, { VK_CONTROL, 'P' });
        ts.BindSequence(11, { 'Z', 'Z' }, 0.3f);
        ts.ClearSequence(11);
        ts.ClearSequences();
        ts.SetTextLimit(3);
        assert(ts.TextLimit() == 3);
        ts.OnChar(L'a');
        assert(ts.Text() == L"a" && ts.TextCursor() == 1);
        ts.MoveTextCursor(-1);
        ts.InsertText(L"xy");
        assert(ts.Text() == L"xya");
        ts.DeleteTextAtCursor();
        assert(ts.Text() == L"xy");
        ts.BeginFrame();
        ts.OnKeyDown('F');
        assert(ts.AnyKeyDown() && ts.AnyKeyPressed() && ts.HeldKeyCount() == 1 &&
               ts.ActionPressed(9));
        assert(ts.FindBindingConflicts().empty());
        ts.BufferAction(9, 0.5f);
        assert(ts.WasActionBuffered(9) && ts.BufferedActionRemaining(9) > 0.0f);
        ts.ClearActionBuffers();
        assert(!ts.WasActionBuffered(9));
        std::vector<InputEvent> peek;
        ts.PeekEventsInto(peek);
        assert(!peek.empty() && ts.EventCount() == peek.size());
        assert(ts.RemoveContext("extra"));
    }

    // --- Benchmark: 8 actions, mixed bindings ---
    Input bench;
    auto& ctx = bench.AddContext("gameplay");
    ctx.Bind(MoveLeft, 'A');
    ctx.Bind(MoveRight, 'D');
    ctx.Bind(MoveUp, 'W');
    ctx.Bind(MoveDown, 'S');
    ctx.Bind(Fire, VK_SPACE);
    ctx.Bind(Confirm, VK_RETURN);
    ctx.Bind(Cancel, VK_ESCAPE);
    ctx.BindAxis(ToggleMouse, GamepadAxis::LeftY, 0.55f, -1.0f);
    bench.PushContext("gameplay");
    bench.OnKeyDown('A');
    bench.OnKeyDown(VK_SPACE);

    constexpr int N = 2000000;
    bench.BeginFrame();
    auto t0 = Clock::now();
    int hits = 0;
    for (int i = 0; i < N; ++i) {
        const auto a = (Input::ActionId)(1 + (i & 7));
        hits += bench.IsActionDown(a) ? 1 : 0;
        hits += bench.ActionPressed(a) ? 1 : 0;
        hits += bench.ActionReleased(a) ? 1 : 0;
    }
    auto t1 = Clock::now();

    // Uncached baseline: same binding walk done by hand per query.
    long long rawHits = 0;
    auto t2 = Clock::now();
    for (int i = 0; i < N; ++i) {
        const auto a = (Input::ActionId)(1 + (i & 7));
        const auto* c = bench.GetContext("gameplay");
        rawHits += c->IsActionDown(bench, a) ? 1 : 0;
    }
    auto t3 = Clock::now();

    // Event throughput
    bench.ClearEvents();
    auto t4 = Clock::now();
    for (int i = 0; i < N; ++i) bench.OnKeyDown('Q'), bench.OnKeyUp('Q');
    auto t5 = Clock::now();
    std::vector<InputEvent> drain;
    bench.PollEventsInto(drain);

    (void)hits;
    (void)rawHits;
    std::cout << "lightfeather-input self-test OK\n";
    std::cout << "  cached queries (" << N << " x 3): " << Ms(t0, t1) << " ms ("
              << (3.0 * N / Ms(t0, t1)) << " K ops/s)\n";
    std::cout << "  raw binding walk (" << N << "): " << Ms(t2, t3) << " ms ("
              << (N / Ms(t2, t3)) << " K ops/s)\n";
    std::cout << "  speedup: " << (Ms(t2, t3) * 3.0 / Ms(t0, t1)) << "x\n";
    std::cout << "  event push (" << 2 * N << "): " << Ms(t4, t5) << " ms ("
              << (2.0 * N / Ms(t4, t5)) << " K ops/s), queued " << drain.size() << "\n";
    return 0;
}
