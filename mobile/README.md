# OpenStation Mobile

Android-компаньон для управления станцией **OpenStation Max** (Яндекс Станция Макс с прошивкой OpenStation 2.0.x). Приложение не меняет прошивку и `openstationd`: интерфейс станции открывается в WebView, а нативная оболочка добавляет zero-config подключение, уведомление плеера, быструю панель и виджет.

Версия: **1.1.0** (`versionCode 13`).

## Возможности

### Подключение и транспорт

- **Zero-config подключение**: параллельный поиск станции по сохранённому Bluetooth-адресу, BLE GATT, Classic Bluetooth (insecure RFCOMM), сохранённому IP и mDNS (`_http._tcp.`).
- **Bluetooth без Wi-Fi**: первичная настройка и управление станцией по Bluetooth (BLE GATT с MTU 512/GZIP-чанками или RFCOMM, JSON-RPC, без PIN), если станция ещё не в сети. Требуется прошивка станции 2.0.22+.
- **LAN HTTP/WebSocket** используется как быстрый путь, Bluetooth остаётся резервом и для настройки Wi-Fi; при обрыве LAN приложение автоматически возвращается на Bluetooth и наоборот.
- **Настройка Wi-Fi станции**: нативное окно со сканированием сетей 2.4/5 ГГц, уровнем сигнала, WPA2/WPA3/открытыми сетями, паролем, скрытой сетью и забыванием сети (`/api/wifi/status|scan|connect|forget`). Открывается из верхней панели, раздела «Система» и автоматически при подключении по Bluetooth без Wi-Fi.
- Ручной ввод IP/имени станции и порта (`8080` по умолчанию), список сохранённых станций, переключение станции.

### Веб-интерфейс станции

- Виртуальный origin `http://openstation.local/` и JS-мост `OpenStationNative`: `fetch("/api/...")`, `WebSocket("/ws")`, загрузка файлов и выбор файлов работают через `StationTransportManager` — по LAN или Bluetooth.
- При наличии LAN веб-интерфейс берётся с живой станции (обновляется вместе с прошивкой); если LAN недоступен или станция ещё не настроена, используется встроенный снимок `web_ui` версии 2.0.27 (96 файлов) из `app/src/main/assets/web_ui/`.
- Нативная верхняя панель подключения (точка статуса, имя станции/транспорт, Wi-Fi, выбор станции) видна на стартовом/поисковом экране и в режиме только Bluetooth; после подключения по Wi-Fi она скрывается, освобождая место интерфейсу.
- Закрытие открытых диалогов/меню станции кнопкой «Назад» до выхода из приложения; предупреждение при старом WebView (Chrome < 105).

### Дизайн и эргономика (внедряется в WebView на лету)

- **Тёмная и светлая темы** с переключателем; тема синхронизируется с системными барами Android через `OpenStationNative.setTheme`.
- **Нижний выпуклый кольцевой док**: все 8 разделов в одной горизонтально перетаскиваемой ленте с плавным снапом и подсветкой активной вкладки; свайпы по разделам.
- **Верхняя лента быстрых действий** (громкость, микрофон, Алиса, «Моя волна», поиск и др.) скрыта по умолчанию: раскрывается перетаскиванием нижнего дока наверху страницы, автоматически прячется через 3 секунды; таймер сбрасывается/приостанавливается при взаимодействии с лентой.
- **Шапка страницы скрывается и возвращается со скоростью прокрутки**: смещение привязано к `scrollY` покадрово.
- **Плагины**: карточки на всю ширину контента в одну колонку; выключенные плагины свёрнуты до заголовка, описания и переключателя, включённые — разворачиваются.
- **Marquee** для длинных названий треков и исполнителей в плеере, мини-плеере и карточке «Главная».
- Адаптивная вёрстка для телефонов 320–480 dp, портрета и ландшафта.

### Музыка и нативы

- **Провайдерно-зависимый роутер команд** (`MusicActionRouter`): Яндекс Музыка, радио, SoundCloud, Spotify и плагины, внешний плеер — с учётом активного источника/предпочтения.
- **Медиа-карточка в шторке Android**: обложка, название, исполнитель, прогресс, prev/play-pause/next, лайк и «Алиса» (в компактном виде — prev/play-pause/next); работает на lock screen и с Bluetooth-гарнитурой, локальное аудио не воспроизводится.
- **Быстрая панель «OpenStation Quick»** (`QuickPanelActivity`): обложка, трек/исполнитель/источник, прогресс и перемотка, громкость, микрофон, лайк, управление, Алиса, «Моя волна», переходы в пульт/поиск/станцию.
- **Виджет на домашний экран** (`StationWidgetProvider`) на общей шине состояния `StationStateBus`.
- Получение телеметрии и команд через единый транспорт (LAN/BT/failover) в `PlaybackService`.

## Структура проекта

```
OpenStationMobile/
├── app/src/main/java/com/openstation/mobile/
│   ├── MainActivity.kt              # WebView, виртуальный origin, JS-мост, загрузки, file chooser
│   ├── SetupActivity.kt             # стартовый экран, ручной ввод, сохранённые станции, поиск BT
│   ├── StationTransportManager.kt   # zero-config LAN/BT/BLE, failover, mDNS, телеметрия/API
│   ├── BluetoothStationClient.kt    # BLE GATT / RFCOMM, JSON-RPC
│   ├── BluetoothRpcFraming.kt       # GZIP-чанки и кадрирование RPC
│   ├── WifiSetupDialog.kt           # нативная настройка Wi-Fi станции
│   ├── WebBridgeJs.kt               # JS-прослойка fetch/WebSocket
│   ├── PlaybackService.kt           # MediaSession, уведомление, телеметрия, шина состояния
│   ├── MusicActionRouter.kt         # маршрутизация музыкальных команд по провайдерам
│   ├── StationState.kt              # StationStateBus для панели/виджета
│   ├── QuickPanelActivity.kt        # быстрая панель
│   ├── StationWidgetProvider.kt     # виджет домашнего экрана
│   ├── StationAddress.kt / StationStore.kt / StationProbe.kt / MdnsDiscovery.kt
│   └── ...
├── app/src/main/assets/
│   ├── web_ui/                      # встроенный снимок веб-интерфейса станции 2.0.27
│   └── mobile-enhancements.js       # инъекция темы, дока, ленты, шапки, плагинов
├── app/src/main/res/                # разметка, строки ru/en, иконки, стили
├── app/src/test/                    # unit-тесты (31)
├── docs/                            # архитектура, API станции, совместимость
├── build.gradle.kts
└── README.md
```

## Сборка

Требования: JDK 17+ (проверено на JDK 21), Android SDK Platform 34, Build-Tools 34.0.0.

```powershell
.\gradlew.bat --offline testDebugUnitTest lintDebug assembleRelease --console=plain
```

APK: `app/build/outputs/apk/release/app-release.apk`.

Подпись release берётся из `keystore.properties` (не коммитится) или переменных окружения `OPENSTATION_MOBILE_KEYSTORE_PATH`, `OPENSTATION_MOBILE_KEYSTORE_PASS`, `OPENSTATION_MOBILE_KEY_ALIAS`, `OPENSTATION_MOBILE_KEY_PASS`. Если ключ не задан, release подписывается debug-ключом.

> В пути с кириллицей Gradle-тесты на Windows могут падать с `ClassNotFoundException`; запускайте сборку из ASCII-пути (например, через `subst`).

Проверено для 1.1.0:

- `testDebugUnitTest` — **31/31** (StationAddress 11, StationMedia 9, MusicActionRouter 9, BluetoothRpcFraming 2);
- `lintDebug` — **0 errors**, 51 warnings;
- `assembleRelease` — подписанный release-APK, `versionCode 13`, `versionName 1.1.0`.

## Совместимость и ограничения

- Android 6.0+ (minSdk 23), targetSdk 34, universal APK без native-библиотек.
- Станция: OpenStation 2.0.x; Bluetooth-транспорт и `/api/wifi/*` требуют прошивку 2.0.22+ (проверено на живой 2.0.27). На старых 1.6.x остаётся LAN-режим.
- Скачивание файлов через кнопки веб-панели при чистом Bluetooth без LAN не поддерживается (как в upstream); по LAN работает.
- Веб-интерфейс по LAN берётся с живой станции; встроенный `web_ui` — снимок 2.0.27, обновляется вручную (Gradle-синхронизация с `daemon/web_ui` в этом репозитории не подключена, так как `mobile/` живёт отдельной папкой).
- Панель станции не имеет пароля: используйте приложение в доверенной домашней сети или через VPN. HTTP cleartext разрешён; самоподписанные HTTPS-сертификаты не обходятся.
- В лаунчере одна иконка «OpenStation Mobile»; быстрая панель открывается нажатием на виджет «OpenStation».

Подробнее: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md), [`docs/STATION_API.md`](docs/STATION_API.md), [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md).
