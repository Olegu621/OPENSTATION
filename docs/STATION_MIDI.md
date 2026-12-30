# OpenStation Midi — БЕТА (`YNDX-00054` / `cucumber`)

> **Статус:** открытый **бета-тест**. Полноценно и без проблем сейчас поддерживается только **OpenStation Max**.
> **Бренд:** `OpenStation Midi` · **Адрес в сети:** `http://station-midi.local:8080` · **Канал OTA:** `midi` (`firmware/midi/manifest.json`, тег `v2.0.49-midi`).

## Архитектурные отличия от Станции Макс (`yandexstation_2`)

| Параметр | Станция Макс (`yandexstation_2`) | Станция Миди (`cucumber`, `YNDX-00054`) |
|---|---|---|
| **ОС** | Android 9 TV (Linux `4.9.113`) | **Buildroot 2023.11.1 Linux** (Linux `5.4.180`, без Android) |
| **SoC / ABI** | Amlogic S905X2 (`g12a`, Cortex-A53) | **Amlogic A5** (quad Cortex-A55, `aarch64`) + HiFi4 DSP |
| **Экран / UI** | HDMI TV + `OpenStationLauncher.apk` + матрица | **Нет HDMI / Android** — 24 RGB кольца + 6 RGB лого + 7-сегментные часы + веб-панель |
| **Звук** | Android Audio / tinyalsa | **ALSA** (`2× FS2105` smart-PA, 4-mic PDM массив) |
| **Zigbee** | EFR32 Spinel или Telink ZBHCI | **Telink ZBHCI** (`TLSR8258`, `/dev/ttyS2`, `prefer_zigbee_zbhci`) |
| **Данные / конфиг** | `/data/local/openstation` | `/data/openstation` |
| **Автозапуск** | `/odm/etc/init/*.rc` | SysV BusyBox init: `/etc/init.d/S99openstation` |
| **OTA device id** | `"yandexstation_2"` (`firmware/manifest.json`) | `"cucumber"` (`firmware/midi/manifest.json`) |

> **Важно:** в старых device-tree Яндекса строка `yandex,station-midi` принадлежит **Станции 2** (Amlogic AXG), а не розничной Станции Миди. Детектор в [`device_profile.hpp`](../daemon/src/platform/device_profile.hpp) проверяет `cucumber`, `amlogic,a5`, `a5_` и `YNDX-00054`.

## Что входит в OpenStation Midi 2.0.49 (BETA)

- Статическая служба `openstationd` для aarch64 Linux с двумя вариантами голосового помощника на Rust под glibc (armhf и aarch64).
- **Звук и wake-word:** прямой ALSA-захват/вывод, `midi_alice_wake` с автоперезапуском, cooldown и ротацией логов, реальный `try_per` в `play_alsa_fallback()`.
- **Подсветка, часы и кнопки:** 24 RGB кольца, 6 RGB логотипа, 7-сегментные часы с независимой яркостью и ночным режимом, автояркость по датчику освещённости (ALS), сенсорные кнопки.
- **Zigbee Telink ZBHCI (`0x8102` / `0x8100`):** сохранение `reported`-атрибутов, поддержка многоклавишных реле (`TS0013` и др.), кнопочных событий и `BRT-100-TRV`.
- **Wi-Fi и установка:** сохранение домашней сети в `/bkupgrade/data/wpa_supplicant.conf` (включая скрытые SSID `scan_ssid=1`), атомарная установка/удаление через `install_midi.sh` и `uninstall_midi.sh` без модификации `misc`/bootloader.
- **Изолированный OTA:** проверяет `device == "cucumber"` и `channel == "midi"`, обновляет `openstationd` и `midi_alice_wake` из `firmware/midi/manifest.json` (`v2.0.49-midi`).

## Установка через единый установщик `OpenStationInstaller-2.0.46.apk`

1. Скачайте [**`OpenStationInstaller-2.0.46.apk`**](https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.46/OpenStationInstaller-2.0.46.apk) и выберите сверху вкладку **«Миди · БЕТА»**.
2. Сбросьте Станцию Миди к заводским настройкам (или укажите IP вручную в блоке *«Прямое подключение по IP (ADB 5555)»*, если ADB уже открыт).
3. Установщик поднимет точку доступа и DNS/Quasar-перехват (либо подключится напрямую), настроит домашний Wi-Fi, установит `openstationd`, `midi_alice_wake` и `/etc/init.d/S99openstation`, вернёт телефон в домашнюю сеть и откроет `http://station-midi.local:8080`.
4. Для управления с телефона установите [**`OpenStationMobile-1.1.4.apk`**](https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.49/OpenStationMobile-1.1.4.apk) — пульт сам скроет ТВ/HDMI-кнопки и покажет бейдж `БЕТА`.

## Голосовой запуск на Миди

На Миди встречаются две версии штатных библиотек распознавания. Начиная с 2.0.49 служба выбирает подходящий вариант по библиотеке и системному загрузчику. Если доступны оба варианта, сначала используется aarch64. На системах с armhf остаётся рабочим прежний путь запуска.

Для обычного обновления откройте «Система» → «Обновления прошивки». Достаточно одного обновления. Служба 2.0.47 принимает в поле `midi_alice_wake` только 32-битный ELF. Поэтому этот файл остаётся 32-битным, а версия для aarch64 входит в `openstationd`. При первом запуске она автоматически сохраняется рядом под именем `midi_alice_wake_aarch64`. При повреждении файла служба восстановит его при следующем запуске. Не заменяйте `midi_alice_wake` вручную и не копируйте системные библиотеки с других моделей.

Обе программы используют локальные модели и штатную библиотеку `libyandex_evil.so`. Если станция не откликается на имя, посмотрите строки `MidiWake` в журнале службы. При отсутствии совместимого загрузчика или библиотеки там будет указана причина. Кнопка запуска диалога в веб-панели остаётся доступной.

Для сборки нужны Zig 0.13.0 и стабильный Rust с поддержкой edition 2024 и let chains (1.88 или новее). Обе версии помощника собираются из `daemon/rust/midi-wake`.

```powershell
rustup target add aarch64-unknown-linux-musl aarch64-unknown-linux-gnu armv7-unknown-linux-gnueabihf
```

## Сборка и ручная установка

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_midi.ps1
```

Ручная установка по открытому ADB (`5555`): скопируйте `firmware/midi/*` на станцию и выполните `sh install_midi.sh`. Для диагностики используйте `diag_midi.sh`, для удаления — `uninstall_midi.sh`.
