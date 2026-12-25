# Changelog

All notable changes to this project are documented in this file.
Format based on [Keep a Changelog](https://keepachangelog.com/ru/1.1.0/),
versioning follows [Semantic Versioning](https://semver.org/lang/ru/).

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
