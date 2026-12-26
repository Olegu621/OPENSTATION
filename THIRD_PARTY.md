# Происхождение компонентов OpenStation Max

Здесь перечислены опубликованные исходники, встроенные материалы и компоненты, которые пользователь может получить отдельно. Ссылка на проект помогает найти автора. Для каждой конкретной версии и способа поставки действуют свои условия. Публикация этого перечня не заменяет тексты лицензий и обязательные уведомления в поставляемых пакетах.

## Звук, распознавание речи и системная служба

| Компонент | Источник и условия |
|---|---|
| Обработка звука | [WebRTC](https://webrtc.org/), версия Audio Processing 1.3 по [описанию сборки](daemon/third_party/webrtc_apm/CMakeLists.txt). Сохранены [COPYING](daemon/third_party/webrtc_apm/COPYING), [LICENSE](daemon/third_party/webrtc_apm/webrtc/LICENSE) и [PATENTS](daemon/third_party/webrtc_apm/webrtc/PATENTS). Вложенные библиотеки имеют свои условия для [Ooura](daemon/third_party/webrtc_apm/webrtc/common_audio/third_party/ooura/LICENSE), [SPL](daemon/third_party/webrtc_apm/webrtc/common_audio/third_party/spl_sqrt_floor/LICENSE), [FFT](daemon/third_party/webrtc_apm/webrtc/modules/third_party/fft/LICENSE), [PFFFT](daemon/third_party/webrtc_apm/webrtc/third_party/pffft/LICENSE) и [RNNoise](daemon/third_party/webrtc_apm/webrtc/third_party/rnnoise/COPYING). |
| Библиотеки C++ | [Abseil](https://github.com/abseil/abseil-cpp), версия 20230125 по CMake, [Apache 2.0](daemon/third_party/abseil-cpp/LICENSE). [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 3.6.7, [Apache 2.0 или GPL 2.0 и новее](daemon/third_party/mbedtls/LICENSE). При комплектовании учитывайте также условия отдельных вложенных файлов. |
| Звуковые фильтры | В [модуле DSP](daemon/src/plugins/dsp_plugin.cpp) указан источник калибровок YAPANEL и штатные акустические измерения. [Уведомление MIT, © 2026 dimap](daemon/src/hw/YAPANEL-LICENSE.txt). |
| Распознавание речи | [sherpa-onnx 2.0.2](https://github.com/k2-fsa/sherpa-onnx/releases/tag/v2.0.2), [описание поставляемой библиотеки](assets/alice/lib/arm64-v8a/sherpa-runtime.json) и [заголовок C API](daemon/third_party/sherpa_onnx/c-api.h). [ONNX Runtime](https://github.com/microsoft/onnxruntime) имеет собственную версию. В описании sherpa указана контрольная сумма уже имеющейся библиотеки ONNX Runtime. Для библиотек нужна сверка всех включённых уведомлений. |
| Модели | В [каталоге моделей](assets/alice/models/) лежат файлы с обозначениями Vosk и Silero VAD. Для сопоставления доступны [каталог Vosk](https://alphacephei.com/vosk/models) и [Silero VAD](https://github.com/snakers4/silero-vad). Точные исходные выпуски и условия распространения этих конкретных весов требуют проверки. |

## Приложения и ресурсы

- [Лаунчер](launcher/app/build.gradle.kts), [клавиатура](ime/app/build.gradle.kts) и [мобильный пульт](mobile/app/build.gradle.kts) используют Android и [Kotlin](https://github.com/JetBrains/kotlin). В сборках указаны Android Gradle Plugin 8.2.2 и Kotlin 1.9.22. Мобильный пульт подключает `com.squareup.okhttp3:okhttp:4.12.0`. Его [Gradle Wrapper](mobile/gradle/wrapper/gradle-wrapper.properties) указывает [Gradle](https://github.com/gradle/gradle) 8.2.1. JUnit и библиотека JSON для локальных проверок указаны в тестовых зависимостях.
- [Веб-панель](daemon/web_ui/) встраивается в службу с помощью [скрипта сборки](daemon/tools/embed_web.py). Для текста таблица стилей использует системные шрифты. Происхождение каждого графического и звукового ресурса в [веб-панели](daemon/web_ui/sprites/), [ТВ-интерфейсе](launcher/app/src/main/res/drawable-nodpi/) и [каталоге звуков](launcher/app/src/main/res/raw/) следует подтвердить отдельно.
- Для видео с Землёй указан [Kel Elkins, NASA Scientific Visualization Studio](https://svs.gsfc.nasa.gov/5570/). [Описание обработки и источник](docs/SCREENSAVER_CREDITS.md).
- [Сборщик загрузочной графики](scripts/build_boot_assets.py) заменяет кадр `bootup`, три [экрана восстановления и подпись сброса](assets/recovery/README.md). Для остальных ресурсов исходного контейнера, в том числе изображений процесса обновления, требуется отдельная проверка прав.
- [Каталог приложений](launcher/app/src/main/assets/market_catalog.json) содержит записи о сторонних приложениях. Условия их распространения и использования устанавливают соответствующие правообладатели.

## Отдельно получаемые службы и интеграции

- [Установщик Home Assistant](daemon/tools/home_assistant/main.go) использует [go-containerregistry](https://github.com/google/go-containerregistry) 0.20.3 и [xz](https://github.com/ulikunitz/xz) 0.5.15. Прямые и косвенные зависимости перечислены в [go.mod](daemon/tools/home_assistant/go.mod) и [go.sum](daemon/tools/home_assistant/go.sum). При установке загружаются образ [Home Assistant](https://github.com/home-assistant/core) и пакеты [Termux](https://github.com/termux/termux-packages) для PRoot, libtalloc и libandroid-shmem.
- Для дополнительных приёмников AirPlay и Spotify Connect в [сценарии получения файлов](scripts/manage_media_receivers.py) указан проект [qprots/station-max](https://github.com/qprots/station-max), ревизия `2104537b81f23808570b75bafe93cc1b56e253a6`. Для [моста громкости](scripts/airplay-volume-bridge/README.md) сохранена [лицензия MIT](scripts/airplay-volume-bridge/LICENSE). Условия поставки остальных файлов, включая [librespot](https://github.com/librespot-org/librespot), проверяются отдельно.
- В [системе плагинов](plugins/SCHEMA.md) есть как встроенные модули, так и отдельно устанавливаемые расширения. Доступ к внешним музыкальным и голосовым сервисам регулируется условиями этих сервисов.

## Windows и сервисные материалы

- [Сборка установщика](scripts/build_installer.ps1) использует Python, PyInstaller и .NET Framework. В [PyUSB](https://github.com/pyusb/pyusb) 1.3.1 сохранены [уведомления авторов](service_flash/usb/core.py). Для pyamlboot есть [описание происхождения](service_flash/pyamlboot_local/README.md) и [Apache 2.0](service_flash/pyamlboot_local/LICENSE). Для [libusb](https://github.com/libusb/libusb) включён [текст LGPL 2.1](service_flash/Drivers/LIBUSB-LICENSE.txt).
- Для [Android Platform Tools](https://developer.android.com/tools/releases/platform-tools), пакетов драйверов, DPInst, утилит и библиотек Amlogic, CheckPass, отдельных файлов загрузки, набора доверенных сертификатов и образов разделов необходима отдельная сверка происхождения и условий поставки. Лицензия на одну составляющую не распространяется автоматически на весь комплект.

## Сервисная база 1.99

«Сервисная база 1.99» — сокращённое название набора системных образов. Источник, указанный в [манифесте](rom/rom_manifest.json), — YAOSX 1.99. Для совместимости с выпущенными версиями сохранены идентификатор базы и названия архивов.

В комплекте Windows встречаются образы `boot`, `dtbo`, `odm` и `product`. Сервисная сборка также использует системную основу для формирования `vbmeta`, `vendor` и `system`. Это отдельные материалы, в составе которых могут быть драйверы и программы нескольких правообладателей. Открытая публикация кода оболочки не даёт разрешения на распространение этих образов. До подтверждения происхождения каждого файла и прав на его модификацию и передачу не включайте эти материалы в новые публичные комплекты.

## Установщик для Android

`OpenStationInstaller` (закрытый репозиторий `Olegu621/OpenStationInstaller`) — отдельное приложение для настройки станции с телефона. Оно отличается от [мобильного пульта](mobile/). В качестве одного из первоисточников его авторы указали AliceBridge 1.0.21. Оттуда взяты отдельные двоичные компоненты и библиотека HEV, а также изучена организация сетевой части. В файле `SOURCES.md` репозитория установщика перечислены и другие источники. Отметка об авторстве сама по себе не даёт права на переиздание.

## Музыка, шрифты и графика

- [F_ckCensor, S4YN3X, ревизия 35b9fbd](https://github.com/S4YN3X/F_ckCensor/blob/35b9fbda6dfd10b1f15e42d6dfd8bfe5e5431deb/assets/inject.js) — логика разбора списка замен и приоритета источников адаптирована на Kotlin с ограничением адресов хранилищ. [Уведомление MIT](launcher/app/src/main/assets/licenses/F_ckCensor-MIT.txt) входит в APK. Внешний каталог [FkCensorData](https://github.com/fcensor-data/FkCensorData) и аудиозаписи не включены в поставку. Лицензия на код не регулирует использование аудиозаписей.

- За интеграцию с Яндекс Музыкой в лаунчере отвечает [клиент на Kotlin](launcher/app/src/main/java/com/openstation/launcher/YandexMusicApi.kt). Это сторонняя интеграция. Доступность функций зависит от сервиса и учётной записи. Применяются [условия сервиса](https://yandex.ru/legal/music_termsofuse/ru/) и [правила использования](https://yandex.ru/legal/rules/ru/).
- Ранее отдельно поставлялась копия веб-интерфейса из YandexMusicMod-XLam с изменениями для Android WebView. Она исключена из текущей цепочки упаковки. Это не меняет ранее выложенные файлы и не удаляет данные на уже настроенных устройствах.
- В прежних сборках экрана заставки использовались YS Display и YS Text. В метаданных TTF указаны Commercial Type, Inc., © 2017, версия 1.1. Текущий код использует системные начертания Android.
- Иллюстрации пульта, нот и голосовой сферы в [лаунчере](launcher/app/src/main/res/drawable-nodpi/) и [веб-панели](daemon/web_ui/sprites/) подготовлены для OpenStation с помощью ImageGen.
- В веб-панели и на экранах восстановления используется [прежнее изображение Станции Макс из ТВ-лаунчера](launcher/app/src/main/res/drawable-nodpi/sprite_station_hero.webp). Первоначальный автор и условия распространения этой иллюстрации требуют подтверждения.

## Проверка прав перед распространением

Различайте свои исходники, сторонние библиотеки, изображения, модели, служебные программы и готовые разделы памяти. Для каждого внешнего файла зафиксируйте автора, исходную публикацию, версию, разрешённые действия, условия передачи и требуемые уведомления. Когда основание для передачи отсутствует или неизвестно, исключите файл из открытой поставки до выяснения прав. Проверьте вложения в APK, EXE, ROM, Git и архивах предыдущих выпусков.

Для заводских компонентов учитывайте [лицензию ПО станции](https://yandex.ru/legal/station_license/ru/) и [условия YaOS](https://yandex.ru/legal/tv_mobile_agreement_smarttv/ru/), если они применимы к конкретному устройству и версии. Разрешение пользователя установить программу на своё оборудование и право распространять чужую программу проверяются отдельно.

Для исправления атрибуции укажите имя файла, версию, автора и ссылку на исходную публикацию. Не прикладывайте к открытому обсуждению личные данные, закрытые материалы или полные диагностические журналы.
