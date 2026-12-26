# lightfeather-input
> **Версия 1.5.5** · [CHANGELOG](CHANGELOG.md) · [Лицензия MIT](LICENSE) · [Релизы](https://github.com/LightFeatherGame/lightfeather-input/releases)

[![Build](https://github.com/LightFeatherGame/lightfeather-input/actions/workflows/build.yml/badge.svg)](https://github.com/LightFeatherGame/lightfeather-input/actions/workflows/build.yml)

Подсистема ввода для LightFeather Engine (C++17, Windows).

## Структура
- `include/lightfeather_input.h` — публичный API (`GamepadState`, `InputContext`, `Input`, `InputSettings`)
- `src/lightfeather_input.cpp` — ядро: клавиатура, мышь, текст, контексты, действия, последовательности, события, сериализация
- `src/lightfeather_input_gamepad.cpp` — бэкенды геймпада: XInput (динамическая загрузка), DirectInput fallback, раскладки устройств
- `tests/bench.cpp` — self-test и бенчмарк

## Потокобезопасность
- `Input` остаётся быстрым однопоточным классом (без блокировок) для игрового цикла.
- `ThreadSafeInput` — фасад с одним `std::mutex`: все вызовы сериализуются, а `WithLock(fn)` выполняет целую последовательность (опрос → запрос → сброс) под одной блокировкой. `WithLock` не даёт вернуть ссылку/указатель на внутреннее состояние, чтобы оно не «утекло» из критической секции.
- Есть forwarders для типовых операций (события, действия, буфер, конфиг, геймпад, текст, настройки).
- Тест в `tests/bench.cpp` гоняет три потока одновременно (поставка событий, чтение действий, сериализация биндингов).

## Надёжность
- первое нажатие клавиши не считается «двойным» (sentinel `-1` вместо нулевого таймстампа)
- `ShowCursor` вызывается только при переходе в/из pointer lock, поэтому счётчик видимости курсора не уезжает при `WM_SIZE`
- сериализация биндингов детерминирована (контексты и действия сортируются)
- `ActionHoldTime` отсчитывается от реального фронта нажатия, а не от первого запроса
- настройки ввода клампятся, пороги и направления осей нормализуются при привязке и загрузке
- `Reset()` полностью очищает состояние, включая вибрацию

Раскладки кнопок заданы таблицами данных (`kXInputButtons`, `kGenericPadButtons`, `kPlayStationPadButtons`), все пороги и тайминги вынесены в именованные `constexpr`-константы, поэтому новое устройство добавляется строкой в таблицу, а не правкой логики. `Input` не потокобезопасен: один экземпляр на поток (обычно игровой).

## Производительность
- **Очередь событий без аллокаций**: кольцевой буфер фиксированной ёмкости (1024), при переполнении вытесняется самое старое событие; `PollEventsInto(out)` переиспользует capacity вызывающего вектора
- **Кэш стека контекстов**: `PushContext`/`PopContext` резолвят имена в указатели один раз, запрос действия не хеширует строки
- **Per-frame memo действий и таймеров**: direct-mapped кэш (256 слотов, `action & 255`) и flat-таймеры/буфер действий без `unordered_map`/аллокций в горячем пути; результат `IsActionDown`/`ActionPressed`/`ActionReleased` считается один раз за кадр (сброс на `BeginFrame`/`Tick`/события)
- **Опрос геймпадов**: подключённые слоты опрашиваются каждый тик, пустые — только раз в 2 с (не 4 XInput-вызова на кадр)

Бенчмарк (`tests/bench.cpp`, g++ -O2): ~219M смешанных запросов действия/с, ускорение ~6.1x против обхода биндингов вручную, ~210M событий/с на push.

## Возможности
- **Клавиатура**: `IsDown`, `WasPressed`, `WasReleased`, `HoldTime`, `WasDoublePressed`, `WasRepeated`, `AnyKeyDown`, `AnyKeyPressed`, `HeldKeyCount`
- **Мышь**: 5 кнопок (в т.ч. `X1`/`X2`), позиция и перемещение за кадр (`MouseX/Y`, `MouseDX/DY`, `SetMousePosition`), колесо, `MouseMoved`, `WheelMoved`, `AnyMouseButtonDown`, `AnyMouseButtonPressed`, `HeldMouseButtonCount`
- **Raw Input**: `OnRawMouseMove(dx, dy)` / `UseRawMouse(true)` — точные дельты из `WM_INPUT`, не зависят от клиппинга курсора и pointer lock (движок регистрирует raw mouse и передаёт события); в событиях mouse-move/wheel сохраняются реальные дельты/значения
- **Текст**: `OnChar` / `ConsumeText` с курсором: `SetText`, `Text`, `TextCursor`, `MoveTextCursor`, `DeleteTextAtCursor`, `InsertText` (backspace/delete работают в позиции курсора), лимит длины `InputSettings::maxTextLength` / `SetTextLimit`
- **Actions / Bindings**: привязка клавиш, кнопок мыши, кнопок/осей/триггеров геймпада к логическим действиям (`Bind`, `BindAxis`, `BindChord`, `Bind(action, Binding)`, `ClearAction`, `SetBindings`, `GetBindings`, `GetChords`, `IsActionDown`, `ActionPressed`, `ActionReleased`, `ActionAxis`, `ActionValue`, `ActionVector`, `ActionHoldTime`, `ActionRepeated`, `WasActionDoublePressed`); удобные обёртки на `Input` для default-context (`ClearAction/SetBindings/GetBindings`)
- **Контексты**: `InputContext`, стек контекстов (`AddContext`, `GetContext`, `RemoveContext`, `PushContext`, `PushContextUnique`, `SetActiveContext`, `PopContext`, `PopContext(name)`, `ClearContexts`, `ActiveContextName`, `ActiveContext`, `IsContextActive`, `ContextStackDepth`) — отдельные биндинги для меню, геймплея, диалогов; приоритет у верхнего контекста
- **Комбинации клавиш (chords)**: `BindChord(action, {VK_CONTROL, 'M'})` (и на `Input`, и на `InputContext`) — срабатывает, когда все клавиши удержаны
- **Аналоговые привязки**: `BindAxis(action, GamepadAxis::LeftY, 0.5f, -1.0f)`, `Bind(action, GamepadTrigger::Right, 0.35f)` — превращают стик/триггер в цифровое действие с порогом
- **Аналоговая сила действия**: `ActionValue(action)`, `ActionValue(negative, positive)` — 0..1 от наклона стика/триггера, 1 для цифровых, плавное движение и скорость огня
- **Последовательности (комбо)**: `BindSequence(action, {VK_LEFT, VK_LEFT}, maxGap)`, `ClearSequence`, `ClearSequences` — двойной тап и другие комбинации, срабатывает как `ActionPressed`
- **Удержание и повтор**: `ActionHoldTime(action)`, `ActionRepeated(action, initialDelay, repeatInterval)`, `WasActionDoublePressed` — плавная прокрутка меню и двойные нажатия действий
- **Буфер ввода**: `BufferAction`, `WasActionBuffered`, `ConsumeAction`, `BufferedActionRemaining`, `ClearActionBuffers` — нажатие не теряется при кулдауне/переходе между состояниями (flat-буфер без аллокаций)
- **Переназначение и сохранение**: `CaptureBinding(out)` захватывает следующее нажатие клавиши/мыши/геймпада (без аллокаций); `FindBindingConflicts()` находит дубликаты биндингов/chords; `BindingName`/`KeyName`/`MouseButtonName`/`GamepadButtonName`/`GamepadAxisName` для UI; `SerializeBindings` / `DeserializeBindings` / `SaveBindings` / `LoadBindings` сохраняют контексты, chords и sequences в текстовый файл
- **Настройки**: `InputSettings` / `SetSettings` — чувствительность и инверсия мыши, мёртвая зона/чувствительность геймпада, `invertGamepadY`, `radialGamepadDeadZone`, `maxTextLength`
- **Относительная мышь (pointer lock)**: `EnableRelativeMouse(hwnd, true)` — курсор скрыт и центрирован, `MouseDX/DY` отдают дельту (для FPS-камеры); курсор рецентрируется только при заметном дрейфе
- **Очередь событий**: `PollEvents()` / `PollEventsInto()` / `PeekEventsInto()` (`KeyDown/Up`, `MouseDown/Up/Move/Wheel`, `Char`, `GamepadConnected/Disconnected`, `GamepadButtonDown/Up`, `GamepadAxis`; каждое событие несёт `time`), ограничена 1024 событиями
- **Состояние источника**: `Time()`, `LastInputDevice()` (`KeyboardMouse` / `Gamepad` / `None`), `AnyInputDown()`, `AnyInputPressed()` — удобно для переключения подсказок UI и «нажмите любую клавишу»
- **Геймпад**: XInput (до 4 устройств, стики с мёртвой зоной, триггеры, кнопки, вибрация `SetVibration`/`SetVibrationTimed`/`IsVibrating`), `GamepadState::AnyButtonDown`, `StickMagnitude`/`LeftStickMagnitude`/`RightStickMagnitude`, `IsGamepadConnected`, `ConnectedGamepadCount`, `FirstConnectedGamepadIndex`, `AnyGamepadButtonDown`, опциональная радиальная мёртвая зона (`radialGamepadDeadZone`), загрузка `xinput1_4.dll` без import-библиотеки
- **DirectInput fallback** (v0.8): если XInput-геймпада нет, `SetWindowHandle(hwnd)` + автоматическое перечисление первого подключённого DirectInput-устройства (`PollDirectInput`). Понимает оси/слайдеры/POV и раскладку DualShock 3 (Cross→A, Circle→B, Square→X, Triangle→Y, L1/R1, L2/R2, Select/Start, D-Pad), для остальных устройств — общий Xbox-подобный порядок кнопок. Позволяет использовать DS3 через HID-режим (DsHidMini и т.п.) без эмуляции XInput; кнопки всё равно можно переназначить через контексты.

## Система координат
Все оси заданы в **экранных координатах: `+Y` — вниз**, как `MouseDX/DY` и координаты окна. XInput возвращает `+Y` при наклоне стика вверх, поэтому `lightfeather-input` по умолчанию инвертирует Y стиков (`invertGamepadY = false`). Если нужна «нативная» инверсия, установите `settings.invertGamepadY = true`.

## Жизненный цикл кадра
```cpp
input.BeginFrame();     // снимок прошлого состояния, сброс дельт
// ... обработка WM_KEYDOWN / WM_CHAR / WM_MOUSEMOVE ...
input.Tick(dt);         // таймеры удержания, опрос геймпадов
game.Update(dt, input);
```

## Пример контекстов и chords
```cpp
auto& menu = input.AddContext("menu");
menu.Bind(Confirm, VK_RETURN);
menu.Bind(Confirm, GamepadButton::A);

auto& play = input.AddContext("gameplay");
play.Bind(MoveLeft, 'A');
play.Bind(MoveLeft, GamepadButton::DPadLeft);
play.BindChord(UnlockMouse, { VK_CONTROL, 'M' });

input.PushContext("menu");       // активен "menu"
input.PushContext("gameplay");   // теперь "gameplay", "menu" ниже в стеке
input.PopContext();              // снова "menu"
```

## CMake
```cmake
add_subdirectory(deps/lightfeather-input)
target_link_libraries(your_target PRIVATE lightfeather_input)
```
