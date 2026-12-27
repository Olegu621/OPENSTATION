# OpenStation One — БЕТА (`YNDX-0001` / `tulip-d1`)

> **Статус:** открытый **бета-тест** (на базе комьюнити-порта `OpenStation-YST1-v2.0.32-r2`, переработанного и интегрированного в основное дерево `2.0.36`). Полноценно и без проблем сейчас поддерживается только **OpenStation Max**.
> **Бренд:** `OpenStation One` · **Адрес в сети:** `http://station-one.local:8080` · **Канал OTA:** `one` (`firmware/one/manifest.json`, тег `v2.0.45`).

## Характеристики и отличия

| Параметр | Станция Макс (`yandexstation_2`) | Станция 1 (`tulip-d1`, `YNDX-0001`) |
|---|---|---|
| **ОС** | Android 9 TV (SDK 28) | **Android 6.0.1** (SDK 23) |
| **SoC / ABI** | Amlogic S905X2 (`arm64-v8a`) | **Allwinner R18 (`sun50iw1p1`, `arm64-v8a`)** |
| **Экран / UI** | HDMI TV + матрица `25×16` | HDMI TV + `OpenStationLauncher.apk` (без матрицы) |
| **Звук** | `TAS5825M` / `SY6045S` | **TAS5751M** (`yst1_ampd` + `libyst1route.so` + `OpenSL ES`) |
| **Подсветка и управление** | `fb4` 24 RGB + энкодер | **SN3236** 24-LED кольцо (`/dev/led_SPI`) + энкодер громкости + GPIO-кнопки |
| **Zigbee** | Встроенный | **Нет** |
| **Данные / бинарник** | `/data/local/openstation/openstationd` | `/data/local/openstation/bin/openstationd` |
| **OTA device id** | `"yandexstation_2"` (`firmware/manifest.json`) | `"tulip-d1"` (`firmware/one/manifest.json`) |

## Что улучшено в `OpenStation One 2.0.36 (BETA)`

- **Полная совместимость с Android 6.0.1 (SDK 23):**
  - Единые `OpenStationLauncher.apk` и `OpenStationIME.apk` переведены на `minSdk = 23` с подписями **v1 + v2** (работают на Android 6..9 без дублирования).
  - Написан [`ifaddrs_compat.hpp`](../daemon/src/net/ifaddrs_compat.hpp) (`SIOCGIFCONF`) — на Станции 1 теперь нативно работают **mDNS (`station-one.local`)**, **Интерком** и **Стереопара**.
  - Реализован fallback для `<dirent.h>` вместо `<glob.h>`, обход отсутствующих `mallopt`/`getrandom` на API 23 и `FocusHelper.dex` под SDK 23.
- **Железо `tulip-d1`:** `TulipLedBackend`, `TulipGpioInput`, `OpenSlEsOutput`, `Yst1DspShmWriter`, `yst1_ampd`, `libyst1route.so` и `libfortify_compat.so`.
- **Компактный пакет в установщике:** 4-байтовый `LIBC_N` ELF-патч `libonnxruntime.so` (`0x18C6`, `0x18EA`, `0x1A22`, `0x1A5C`) применяется на лету прямо во время установки (экономит ~22 МБ в APK), а `silence.wav` (2 с, 48 кГц стерео) генерируется локально.
- **Изолированный OTA:** проверяет `device == "tulip-d1"` / `"yandexstation"` и `channel == "one"`, обновляет `one-openstationd`, `one-bootlogod`, `yst1_ampd`, `libyst1route.so`, `OpenStationLauncher.apk` и `OpenStationIME.apk` из `firmware/one/manifest.json`.

## Установка через единый установщик `OpenStationInstaller-2.0.45.apk`

1. **С нуля без ПК и без «Дома с Алисой» (по умолчанию):** нужен телефон с root (Android 11+) или Shizuku (Android 13+ arm64) и мобильный интернет. Скачайте [**`OpenStationInstaller-2.0.45.apk`**](https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.45/OpenStationInstaller-2.0.45.apk), выберите вкладку **«Станция 1 · БЕТА»** → **«С нуля (без ПК)»**.
2. Установщик сам поднимет точку доступа «OpenStation» (DNS/NTP/Quasar, `offerOta=false`). Переведите Станцию 1 в режим настройки и нажмите **«Передать Wi-Fi звуком (4.5 с)»** (громкость телефона ~50%, расстояние 0.3–1 м) — «Дом с Алисой» и аккаунт Яндекса не нужны! *(Запасной вариант: подключить через «Дом с Алисой» по видимому паролю.)*
3. Установщик автоматически откроет ADB, заморозит `alicebridge-agent` и работающий `openstationd`, сделает бэкап `mmcblk0p6` на телефон (с проверкой SHA-256), прошьёт проверенный `boot-root.img` (read-back SHA-256 + автооткат при расхождении), перезагрузит колонку (проверяет полный root-telnet `:2323` по `CapEff` и реальную перезагрузку по `boot_id`), установит OpenStation One `2.0.45` и сохранит ваш домашний Wi-Fi.
4. **Если ADB уже открыт (`:5555` или root-telnet `:2323` / свой порт):** переключите режим на **«Уже есть ADB»** — root/Shizuku на телефоне не требуются. При установленном `boot-root.img` нужен полный root (`root-telnet :2323` с полным `CapEff` либо полный `adbd` root — на урезанный `su 0` с `CapEff=0xc0` установщик молча не переходит). Для возврата стоковой оболочки нажмите кнопку **отката** в установщике (`apply.sh rollback`).
5. Для управления с телефона установите [**`OpenStationMobile-1.1.3.apk`**](https://github.com/Olegu621/OPENSTATION/releases/download/v2.0.42/OpenStationMobile-1.1.3.apk) — пульт автоматически адаптирует кнопки под Станцию 1 и покажет бейдж `БЕТА`.

## Сборка

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\build_one.ps1
```

Скрипт собирает нативные бинарники под `arm64-v8a / android-23` и формирует `firmware/one/manifest.json` с SHA-256.
