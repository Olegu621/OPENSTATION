# OpenStation Mobile (`v1.1.0`)

Мобильное Android-приложение (пульт и конфигуратор) для всех трёх поддерживаемых станций экосистемы **OpenStation**:
- **OpenStation Max** (`yandexstation_2` — **СТАБИЛЬНО**)
- **OpenStation Midi** (`YNDX-00054` / `cucumber` — **БЕТА**)
- **OpenStation One** (`YNDX-0001` / `tulip-d1`, Android 6.0.1 — **БЕТА**)

## Ключевые возможности `1.1.0`

- **Адаптация под каждую станцию:**
  - Автопоиск всех трёх моделей в локальной сети (`station-max.local`, `station-midi.local`, `station-one.local` + скан подсети `/24`) с определением модели, бренда и статуса `БЕТА`.
  - **OpenStation Max:** полный ТВ-пульт (D-Pad, Home/Back, экран/часы, YouTube/браузер, Zigbee, громкость, микрофон, Bluetooth zero-config и настройка Wi-Fi).
  - **OpenStation Midi (`БЕТА`):** интерфейс без ТВ/HDMI-кнопок — музыка/радио, громкость, микрофон, голосовой помощник, LED-кольцо / часы и Zigbee.
  - **OpenStation One (`БЕТА`):** аудио- и HDMI-пульт (плеер, радио, громкость, микрофон, голосовой помощник, LED-кольцо) без Zigbee.
- **Обновление прямо из приложения:** проверка новых версий в GitHub Releases, скачивание с проверкой SHA-256 и установка поверх через системный установщик Android (`ContentProvider`).
- **Автоматическое подключение по Bluetooth без настроек (Zero-Config, для Max):**
  - Работает **даже сразу после чистой прошивки**, когда у колонки ещё нет Wi-Fi, интернета, экрана ТВ или пульта.
  - Станция поднимает **BLE GATT сервер** (`f057a710-0001-4000-8000-00805f9b34fb`) и **парный безпин-сервер Insecure RFCOMM** при загрузке.
- **Настройка Wi-Fi станции со смартфона по Bluetooth (Max):**
  - Сканирует сети **2.4 ГГц и 5 ГГц**, показывает уровень сигнала и защиту (`WPA2`, `WPA3`, открытые), поддерживает скрытые сети и бесшовное переключение на быстрый Wi-Fi/WebSocket с горячим резервом Bluetooth.
- **100% функциональность веб-панели станции:**
  - В APK встроен актуальный интерфейс `daemon/web_ui/` (автоматически синхронизируется задачей Gradle `syncStationWebUi`), прозрачно проксирующий `fetch("/api/...")` и `WebSocket("/ws")` через `StationTransportManager`.
- **Медиа-карточка в шторке и на экране блокировки Android:** нативная `MediaSession` с обложкой, `Prev / Play-Pause / Next`, лайком и вызовом ассистента.
- **Универсальный APK без NDK:** `arm64-v8a`, `armeabi-v7a`, `x86`, `x86_64`, Android 6.0 — Android 15 (`minSdk 23`, `targetSdk 34`).

## Сборка

```powershell
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
$env:JAVA_HOME = "C:\Users\admin\AppData\Local\Programs\jdk-17-openstation"
.\gradlew.bat testDebugUnitTest assembleRelease
```

Готовый релизный APK: `app/build/outputs/apk/release/app-release.apk` (актуальный релиз GitHub: `OpenStationMobile-1.1.0.apk`).
