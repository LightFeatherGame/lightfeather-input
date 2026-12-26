# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/ru/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/lang/ru/).

## [1.5.7] - 2026-12-26

### Changed
- Рефакторинг: убран хардкод токена sequence (`seq`) в сериализации/парсинге биндингов, добавлен `ValidPadIndex()` для проверок индекса геймпада.
- Версия API/CMake обновлена до 1.5.7.

## [1.5.6] - 2026-12-26

### Fixed
- `ClearAction()` теперь очищает stale timing/buffer состояние действия (hold/repeat/double-press/buffer).
- `ClearAllBindings()` сбрасывает action-state (timings/buffers/cache), чтобы не оставлять устаревшие состояния.

### Changed
- Версия API/CMake обновлена до 1.5.6.

## [1.5.5] - 2026-12-26

### Changed
- Рефакторинг внутреннего состояния: `Reset()` разнесён на `ResetKeyboardState/ResetMouseState/ResetActionState/ResetGamepadState()` (без изменения поведения API).
- Версия API/CMake обновлена до 1.5.5.

## [1.5.4] - 2026-12-26

### Changed
- Рефакторинг input: общая нормализация `Binding` (axis threshold/direction) для `Bind/SetBindings/Deserialize`; `InputContext::ActionFlags()` вычисляет down/pressed/released за один проход по биндингам; `Input::ActionFlags()` использует его вместо трёх отдельных сканов.
- Версия API/CMake обновлена до 1.5.4.

## [1.5.3] - 2026-12-26

### Added
- `ConsumeWheel()` (возвращает и сбрасывает delta колеса).
- `IsAnyGamepadConnected()` на `Input`/`ThreadSafeInput`.

### Changed
- Версия API/CMake обновлена до 1.5.3.

## [1.5.2] - 2026-12-26

### Added
- `GamepadState::AnyButtonPressed()`, `Input::AnyGamepadButtonPressed()`, `ThreadSafeInput::AnyGamepadButtonPressed()`.
- `Input::ClearMouseDelta()` / `ThreadSafeInput::ClearMouseDelta()` (сбрасывает DX/DY/wheel, позицию не трогает).

### Changed
- `AnyInputPressed()` использует единый gamepad-pressed helper.
- Версия API/CMake обновлена до 1.5.2.

## [1.5.1] - 2026-12-26

### Added
- `ClearAllBindings()` (включая sequences/биндинги всех контекстов) + forwarder в `ThreadSafeInput`.

### Changed
- Версия API/CMake обновлена до 1.5.1.

## [1.5.0] - 2026-12-26

### Added
- Сериализация/десериализация `BindSequence` (`seq ...`) в `SerializeBindings`/`DeserializeBindings`/`SaveBindings`/`LoadBindings`.

### Fixed
- Коллизии action-ID в таймерах действий (hold/repeat/double-press): тайминг-слоты переведены на линейное пробирование, поэтому разные ID с одинаковым `& 255` больше не затирают состояние друг друга.

### Changed
- Версия API/CMake обновлена до 1.5.0; тесты дополнены кейсом коллизии ID и round-trip sequence.

## [1.4.0] - 2026-12-26

### Добавлено
- `Axis2` и `Input::ActionVector(left,right,up,down)` для 2D-направления из действий.
- `Binding::operator==/!=`, `InputContext::Bind(action, Binding)`, `Input::Bind(action, Binding)`.
- `BindingName(const Binding&)` для человекочитаемых подписей биндингов (включая оси с направлением).
- `AnyInputDown()`, `AnyInputPressed()`, `MouseMoved()`, `WheelMoved()`, `SetMousePosition()`.
- Forwarders в `ThreadSafeInput` для новых методов.

### Изменено
- Версия API/CMake обновлена до 1.4.0; тесты расширены.

## [1.3.0] - 2026-12-26

### Добавлено
- `InputDevice` + `LastInputDevice()` и `Time()` (часы ввода).
- `AnyMouseButtonPressed()`.
- Удобные обёртки default-context на `Input`: `ClearAction`, `SetBindings`, `GetBindings`.
- Хелперы геймпадов: `IsGamepadConnected`, `ConnectedGamepadCount`, `FirstConnectedGamepadIndex`, `AnyGamepadButtonDown`.
- Forwarders в `ThreadSafeInput` для новых методов.

### Исправлено
- `KeyName()` для `A-Z`/`0-9` больше не возвращает общий thread-local буфер (исправлено затирание имени при повторных вызовах).

### Изменено
- Версия API/CMake обновлена до 1.3.0; тесты расширены.

## [1.2.0] - 2026-12-26

### Добавлено
- `InputSettings::radialGamepadDeadZone` — радиальная мёртвая зона стиков (по величине вектора) с clamp до единичной длины.
- `SetVibrationTimed(index, left, right, duration)` и `IsVibrating(index)`; таймер вибрации тикает в `Tick()` с линейным затуханием.
- Запросы мыши: `AnyMouseButtonDown()`, `HeldMouseButtonCount()`.
- Управление стеком контекстов: `PushContextUnique`, `SetActiveContext`, `PopContext(name)`.
- `ThreadSafeInput` forwarders для новых методов.

### Изменено
- Горячий путь действий стал allocation-free: таймеры/двойные нажатия/повтор переведены на direct-mapped flat-слоты (256), буфер действий — на фиксированный массив (64).
- `CaptureBinding` сканирует ring-buffer без heap-аллокаций.
- Относительная мышь рецентрирует курсор только при заметном дрейфе (меньше syscalls).
- События `MouseWheel`/raw `MouseMove` несут фактические дельты в `delta/value`/`x/y`.
- `SetSettings` клампит `gamepadSensitivity` сверху; `RemoveContext` гарантирует наличие `default` в стеке.
- Биндинги/clear на `Input` инвалидируют кэш действий; версия API/CMake — 1.2.0.

## [1.1.0] - 2026-12-26

### Добавлено
- `InputEvent::time` — метка времени на часах `Input` в момент генерации события.
- Глобальные запросы клавиатуры: `AnyKeyDown`, `AnyKeyPressed`, `HeldKeyCount`.
- Лимит длины текста `InputSettings::maxTextLength` / `SetTextLimit` / `TextLimit` (применяется в `SetText`, `OnChar`, `InsertText`, `SetSettings`).
- Управление контекстами: `GetContext` (const), `RemoveContext`, `IsContextActive`, `ContextStackDepth`, `ClearContexts`.
- `BindChord` на `Input` (ранее был только на `InputContext`), `InputContext::GetChords`, `ClearSequence`, `ClearSequences`, `WasActionDoublePressed`, `ClearActionBuffers`, `PeekEventsInto`.
- `FindBindingConflicts()` — поиск дублирующих physical trigger / chords между контекстами и действиями (детерминированный вывод).
- Имена для UI: `KeyName`, `MouseButtonName`, `GamepadButtonName`, `GamepadAxisName`.
- `GamepadState::AnyButtonDown`, `StickMagnitude`, `LeftStickMagnitude`, `RightStickMagnitude`.
- Расширен `ThreadSafeInput`: forwarders для всех новых и ранее недостававших методов.
- Опция CMake `LIGHTFEATHER_INPUT_BUILD_TESTS` для сборки `tests/bench.cpp`.

### Изменено
- Кэш действий заменён на direct-mapped O(1) (`action & 63`): ускорение смешанных запросов с ~3.4x до ~6.1x против обхода биндингов.
- Версия API и CMake обновлена до 1.1.0; `tests/bench.cpp` дополнен проверками новых API.

## [1.0.0] - 2026-12-24

### Добавлено
- Клавиатура, мышь (5 кнопок, колесо, Raw Input), текстовый буфер с курсором, очередь событий.
- Action bindings: клавиши, кнопки мыши, кнопки/оси/триггеры геймпада, `BindAxis`, `BindChord`, `BindSequence`, контексты со стеком, аналоговые значения, удержание/повтор, буфер ввода.
- Захват и детерминированная сериализация биндингов (`CaptureBinding`, `SaveBindings`, `LoadBindings`), настройки чувствительности и инверсии, относительная мышь (pointer lock).
- Геймпад: XInput (динамическая загрузка `xinput1_4.dll`) и DirectInput-fallback с таблицами раскладок (DualShock 3 / Xbox-подобные), отслеживание активной вибрации, `StopAllVibration`.
- `ThreadSafeInput` — потокобезопасный фасад с `WithLock` и многопоточным self-test.

### Исправлено
- Первое нажатие не считается двойным (sentinel `-1`); `ShowCursor` вызывается только при смене pointer lock; `ActionHoldTime` отсчитывается от фронта нажатия; `Reset()` очищает вибрацию; временные ошибки XInput не прерывают вибрацию.

### Изменено
- Все оси в экранных координатах (`+Y` вниз); Y стиков XInput инвертируется по умолчанию, нативный порядок включается `invertGamepadY`.
- Производительность: кольцевой буфер событий без аллокаций, кэш контекстов, per-frame memo действий, пропуск опроса пустых слотов геймпада.
- Пороги, тайминги и карты кнопок вынесены в именованные константы и таблицы данных; единая версия `1.0.0` в коде, CMake и документации.
