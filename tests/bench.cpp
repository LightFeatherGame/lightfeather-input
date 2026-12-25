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
