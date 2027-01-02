# Поэтапный перенос OpenStation на Rust

Цель — перенести код OpenStation по модулям, сохраняя работу уже установленных станций, пультов и плагинов. Каждый этап можно собрать, проверить и откатить отдельно. В GitHub Issues отмечаем владельца модуля и связанные PR. Работу над голосовым диалогом сверяем с авторами [№61](https://github.com/Olegu621/OPENSTATION/issues/61) и [№62](https://github.com/Olegu621/OPENSTATION/issues/62) в рамках обсуждения в [№60](https://github.com/Olegu621/OPENSTATION/issues/60).

## Что работает на Rust

С четвёртого этапа новые сборки службы и лаунчера используют Rust по умолчанию. Служба обрабатывает историю микрофона, очередь отправки, момент завершения фразы, эхо и локальные команды. Лаунчер рассчитывает навигацию и движение элементов заставки. Android продолжает рисовать интерфейс. Настройки станции и протоколы клиентов сохраняются.

| Переключатель CMake | Что выполняет Rust | Сравнение с C++ |
| --- | --- | --- |
| `OPENSTATION_RUST_WIFI` | Разбор таблиц wpa_cli, iw и Android, декодирование SSID, объединение диапазонов, сигнал | `wifi_scan_parity_test` |
| `OPENSTATION_RUST_VOLUME` | Сохранённая громкость, отключённый звук, ограничение при включении, отмена нарастания и устаревшие события Android | `startup_volume_parity_test` |
| `OPENSTATION_RUST_RESAMPLER` | Преобразование PCM16 из 16 в 24 кГц, упаковка звука для Gemini Live и OpenAI Realtime, точный учёт длительности до отправки | `resampler_parity_test`, `realtime_audio_parity_test`, `openai_realtime_test` |
| `OPENSTATION_RUST_YOUTUBE` | Поиск ID ролика в URL и ответе поиска с сохранением приоритета форматов | `youtube_id_parity_test` |
| `OPENSTATION_RUST_PLAYER` | Подтверждение источника воспроизведения и выбор окна плеера после голосовой команды | `player_parity_test` |
| `OPENSTATION_RUST_AUDIO_RECOVERY` | Проверка блоков PCM, обнаружение застрявшего захвата звука, интервалы повторов и паузы воспроизведения | `audio_recovery_parity_test` |
| `OPENSTATION_RUST_WAKE` | Словарь активации, усиление, эхо, команды плеера и громкости, паузы диалога, прерывание ответа и захват речи | `wake_policy_parity_test`, `gate_policy_parity_test`, `voice_command_parity_test`, `onset_parity_test`, `live_policy_parity_test`, `listening_parity_test`, `recording_parity_test` |
| `OPENSTATION_RUST_WAKE` | История сигнала, решения о начале записи в Wyoming и очередь отправки в Home Assistant | `wake_input_parity_test`, `wyoming_capture_parity_test`, `wyoming_handshake_test`, `pulsar_wake_test` |
| `OPENSTATION_RUST_GEMINI` | Разбор ответов Gemini Live, озвучки, действий и отмен | `gemini_frame_parity_test`, `live_event_gemini_parser_test` |
| `OPENSTATION_RUST_ZIGBEE` | Каналы реле, показания датчиков и интервалы повторного поиска модуля | `zigbee_worker_test`, `zigbee_button_test`, `zigbee_color_test`, `zigbee_protocol_test`, `zigbee_mqtt_test` |

Если UART отсутствует, первые 90 секунд служба повторяет поиск через 2,5 с. Затем интервал составляет 12 с на моделях с ожидаемым модулем и 30 с на остальных. Смена канала или включение Zigbee прерывает ожидание один раз. Тест `zigbee_worker_test` подменяет обнаружение UART и проверяет смену настроек во время поиска, очередь отложенных запросов и остановку службы. Физический радиомодуль для него не требуется.

Rust владеет словарём, очередями и кольцевыми буферами речи. Служба передаёт их между потоками под блокировками и освобождает через функции той же библиотеки. Отправка в сеть происходит после освобождения блокировки микрофона. Формат аудио сохраняется на границе модулей. Для пересчёта частоты один генератор создаёт обе таблицы коэффициентов. Для чтения JSON и аудио используются `serde_json` и `base64`. Версии всех зависимостей закреплены в `daemon/rust/Cargo.lock`. Перед первой сборкой на машине без кэша нужен доступ к реестру Cargo. После `cargo fetch --locked` можно собирать и запускать тесты локально с `CARGO_NET_OFFLINE=true`. На колонке Cargo не требуется.

## Сборка и проверка

Нужны Cargo, Rust 1.98 или новее для ядра с кодеком Opus и установленная цель `aarch64-linux-android` для Max. Для проверки использовались Rust 1.101.0 и NDK 26.3.11579264. Команды рассчитаны на PowerShell в корне проекта. `$BuildDir` задаёт уже настроенный каталог сборки Android с CMake и Ninja.

В 32-битной сборке демона CMake проверяет поддержку NEON у компилятора NDK. Если она включена и установлен `thumbv7neon-linux-androideabi`, демон использует эту цель. В остальных случаях остаётся совместимая `armv7-linux-androideabi`. После установки новой цели повторите конфигурацию CMake.

```powershell
rustup target add aarch64-linux-android armv7-linux-androideabi thumbv7neon-linux-androideabi x86_64-linux-android
cargo fetch --manifest-path daemon/rust/Cargo.toml --locked
cargo fmt --manifest-path daemon/rust/Cargo.toml -- --check
cargo test --manifest-path daemon/rust/Cargo.toml --locked --offline
cargo test --manifest-path daemon/rust/Cargo.toml --locked --offline --release
cargo clippy --manifest-path daemon/rust/Cargo.toml --locked --offline --all-targets -- -D warnings
cmake -S daemon -B $BuildDir "-UOPENSTATION_RUST_*" -DOPENSTATION_RUST_CORE=ON -DOPENSTATION_BUILD_TESTS=ON
cmake --build $BuildDir --target wifi_scan_parity_test startup_volume_parity_test resampler_parity_test realtime_audio_parity_test youtube_id_parity_test player_parity_test
cmake --build $BuildDir --target audio_recovery_parity_test wake_policy_parity_test gate_policy_parity_test wake_word_tokens_test wake_interrupt_policy_test wake_recovery_test audio_recovery_policy_test playback_gap_policy_test
cmake --build $BuildDir --target onset_parity_test live_policy_parity_test listening_parity_test recording_parity_test voice_command_parity_test volume_command_test short_music_command_test
cmake --build $BuildDir --target agent_runner_test startup_volume_policy_test resampler_16_24_test openai_realtime_test chatgpt_oauth_test local_commands_test station_weather_test agent_action_test openstationd
```

Запускайте тестовые программы на целевой платформе. Сравнение звука включает тишину, предельные уровни, импульсы, шум, переменный размер блока и сброс. В конце `resampler_parity_test` печатает медианы девяти замеров по 500 блоков с чередующимся порядком реализации. Сравнивать время имеет смысл на одном устройстве при одинаковой нагрузке.

Для Midi с Zig или GCC под musl установите цель `aarch64-unknown-linux-musl`. Для GCC под glibc нужна `aarch64-unknown-linux-gnu`. Стандартный набор инструментов выбирает цель по имени компилятора. При нестандартном имени задайте `OPENSTATION_RUST_TARGET` вручную и сохраните его при повторной конфигурации. Сборка API 23 на Max проверяет совместимость кода и линковки. Микрофоны One и Midi нужно проверять на самих станциях.

### Лаунчер

Модули `dsp.rs` и `equalizer.rs` рассчитывают уровни для 6 и 16 полос, запас усиления и адаптивную коррекцию громкости. Android по-прежнему управляет эффектами и передаёт значения через повторно используемый буфер JNI. Для проверки на устройстве запускайте `DspEffectMapperTest` и `AdaptiveDspTest` с загруженной библиотекой и свойством JVM `-Dopenstation.requireNative=true`. Эти тесты проверяют расчёты и передачу параметров. Звучание динамиков нужно оценивать отдельно.

В каталоге `launcher` запустите Gradle с параметрами `testDebugUnitTest testReleaseUnitTest assembleDebug assembleRelease`. Нужны NDK и три цели Rust для Android — `aarch64-linux-android`, `armv7-linux-androideabi`, `x86_64-linux-android`. Сборку для конкретного стенда можно ограничить параметром `-PopenstationRustAbis=arm64-v8a`. Библиотека отвечает за порядок страниц, движение по доку, положение персонажа, интервал бездействия, переключение сцен и семь фаз анимации. При недоступной библиотеке работает резервный путь Kotlin. Для отдельной сборки без Rust и NDK передайте `-PopenstationRustSaver=false`.

Для проверки откройте заставку стрелкой вверх, смените фон в обе стороны и удерживайте ОК. После пробуждения длинное нажатие не должно открывать настройки. Следующее отдельное удержание ОК должно открыть их. Проверьте выход посреди перехода, фон с видео и фото, ноль и шесть избранных приложений. Замеряйте интервалы фактической презентации кадров на телевизоре отдельно от времени отрисовки и от тестов эмулятора.

Для проверки реальной таблицы сетей передайте кешированный вывод на стандартный ввод `wifi_scan_parity_test` и укажите аргумент `iw`, `wpa` или `dumpsys`. Тест выводит только число сетей. Пустая выборка даёт код 2. Сравнение не требует смены подключения.

Для сборки без Rust передайте `-DOPENSTATION_RUST_CORE=OFF`. Для отключения отдельного модуля укажите его флаг со значением `OFF`. CMake запоминает выбор между сборками. В старом каталоге параметр `-UOPENSTATION_RUST_*` сбрасывает сохранённые значения и позволяет применить новые значения по умолчанию. Сценарии упаковки прошивки делают это автоматически.

Для сверки распознавания с настоящим словарём передайте `assets/alice/models/ru-vosk-small/tokens.txt` в `wake_policy_parity_test`. На устройстве передайте путь к копии файла. При отсутствии указанного файла тест завершается с ошибкой. Без аргумента используется маленький встроенный словарь для проверки краевых случаев.

## Порядок переноса

1. **Сборка и первый модуль.** Подключить Rust как статическую библиотеку к CMake. Закрепить версию компилятора и зависимости. Начать с функции без ввода-вывода. Сравнить C++ и Rust на общих примерах, границах диапазонов и ошибочных данных. Сохранить выбор реализации при сборке.
2. **Правила и форматы данных.** Переносить разбор команд и адресов, расчёт расписаний, управление громкостью. Затем вынести чтение и запись настроек из `config.cpp`. Проверять загрузку старых файлов, сохранение неизвестных полей и обратное чтение после отката.
3. **Службы станции.** Выделять обработчики из `daemon/src/main.cpp`. Сначала маршрутизация музыки, таймеры, сценарии и плагины, затем сетевые клиенты умного дома, обнаружение устройств, HTTP и WebSocket. Зафиксировать ответы API и события. Тестировать отмену, потерю сети и повторное подключение. В сравнительном режиме исполнять реальные команды только один раз.
4. **Аудио и ассистент.** Переносить по отдельности обработку PCM, определение активации, состояние диалога, Wyoming, Pulsar и агентов. Сравнивать одни и те же фрагменты речи и шума. На станции замерять потерю начала фразы, ложные команды, задержку ответа и пропуски звука при воспроизведении. Проверять физическое отключение микрофона.
5. **Приложения и веб.** Вынести общую логику `launcher`, `mobile` и `ime` в Rust через JNI. Сохранить идентификаторы APK, подпись, настройки и управление с пульта. Для веба проверить общую логику в WebAssembly на поддерживаемых WebView. Сверять ресурсы `daemon/web_ui`, встроенные через `embed_web.py` и упакованные в Mobile. Проверять офлайн-запуск, прокрутку и доступность управления с клавиатуры.
6. **Загрузка и обслуживание.** После проверки службы перенести запуск процессов, аппаратные адаптеры, `bootlogod` и OTA. Отдельно проверить утилиты установки Home Assistant, Windows-прошивальщик, сервисные скрипты, плагины и агент ПК. Перед переключением проверить прерывание установки, повреждённый архив, неуспешный запуск и автоматический возврат предыдущей версии.

## Платформы и условия выпуска

| Платформа | Как проверяем |
|---|---|
| Linux на стенде | `cargo test`, Clippy, CTest с ASan/UBSan для C++, Python, Node и браузерные тесты |
| Max | Android arm64, API 28, `scripts/build_firmware.ps1`, канал `firmware/manifest.json` |
| One | Android arm64, API 23, `scripts/build_one.ps1`, канал `firmware/one/manifest.json` |
| Midi | Linux aarch64, статическая сборка `scripts/build_midi.ps1`, отдельный помощник armhf, канал `firmware/midi/manifest.json` |

Для каждой модели сравнить запуск, память, загрузку процессора и звук с исходной версией. Для Android дополнительно проверить Gradle, кадры лаунчера и управление приложениями. Проверку на стенде и на физическом устройстве отмечать раздельно. Удалять прежнюю реализацию только после проверки перехода и возврата на поддерживаемых моделях.

## Временные границы

На переходе C++ вызывает Rust через узкий C ABI. На границе явно задаём размер и владельца буфера, коды ошибок и время жизни данных. Исключения и паника не должны пересекать ABI. Kotlin и Java пока отвечают за Android UI, жизненный цикл и системные API, JavaScript — за DOM и WebView. Сторонние аудиобиблиотеки, модели, драйверы и средства подписи подключаем через адаптеры. Изменения HDMI в этот план не входят.
