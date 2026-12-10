# YNDX-00518: установка абсолютной температуры уставки (гайд для разработчика)

Задача: чтобы термостат можно было установить в конкретную температуру (например, «Алиса,
установи 23 градуса»), а не только шагами ±0,5°.

Готовый патч: `docs/YNDX-00518-set-temp.patch` (применяется из корня репозитория:
`git apply docs/YNDX-00518-set-temp.patch`). Ниже то же самое словами и с кодом.

## Что уже было готово (менять не нужно)

Бэкенд уже умел абсолютную уставку до этих правок:

- `ZigbeeManager::control_device` (`daemon/src/zigbee/zigbee_manager.cpp`, ветка
  `target_temp` / `setpoint` / `temperature`) принимает `value` в десятых градусах
  (50…450 = 5,0…45,0°C) или целыми градусами (числа < 50). Для YNDX-00518 режет
  диапазон в 5…30°C.
- Перед записью уставки одной командой Write Attributes (0x02) пишутся лимиты
  `0x0015 = 500` (5,00°C) и `0x0016 = 3000` (30,00°C), затем `0x0012` — иначе
  заводской потолок 22°C отвергает уставку выше 22.
- `target_temp` и `hvac_mode` не пишутся в локальное состояние, пока клапан сам не
  пришлёт отчёт атрибута (`0x0012` / `0x001C`). `ok: true` от control_device значит
  «кадр поставлен в очередь», а не «применено».

Дефект был в двух местах: LLM-инструмент Алисы не знал про команду температуры, и в
веб-панели не было поля прямого ввода (только ±0,5).

## Правка 1 — инструмент Алисы: `daemon/src/assistant/assistant_manager.cpp`

В `build_setup_json` (~строка 1865), блок объявления `zigbee_control`:

```cpp
p["device"] = make_prop("STRING", "Friendly device name or IEEE address (e.g. 'Лампа', 'Термостат', '0x00158d...')");
p["command"] = make_enum_prop("Action to perform", {"on", "off", "toggle", "brightness", "color_temp", "target_temp", "hvac_mode", "identify", "refresh"});
p["value"] = make_prop("INTEGER", "brightness 0..100; color_temp mireds 153..500; target_temp setpoint in tenths of a degree (230 = 23.0°C, valid 50..300 for YNDX-00518 thermostats; whole degrees below 50 also accepted); hvac_mode 0 = off, 4 = heat");
decls.push(make_func_decl(
    "zigbee_control",
    "Control a paired Zigbee bulb, switch, outlet, thermostat, or sensor on the built-in Station Max Zigbee coordinator. To set a thermostat to an absolute temperature (e.g. 'set it to 23 degrees'), call with command 'target_temp' and value in tenths of a degree (23 -> 230).",
    std::move(p),
    {"device", "command"},
    nb));
```

Изменения: в enum команд добавлены `target_temp` и `hvac_mode`; описаны кодировки
`value`; в описании инструмента явно сказано, что «установи 23 градуса» →
`target_temp` со значением в десятых (23 → 230). Исполнитель tool call в `main.cpp`
(~строка 4247) ничего не требует: он и так прокидывает `device/command/value` в
`zigbee.control_device`.

После этой правки Алиса по фразе «установи 23 градуса» вызовет:

```json
zigbee_control({"device": "Термостат", "command": "target_temp", "value": 230})
```

## Правка 2 — веб-панель: `daemon/web_ui/app.js`

В карточке термостата (ветка `d.category === "thermostat" || typeof st.targetTemperature === "number"`, ~строка 4142) после кнопки питания, вместо `act.append(minus, plus, tg);`:

```js
const tinput = document.createElement("input");
tinput.type = "number";
tinput.min = "5";
tinput.max = "40";
tinput.step = "0.5";
tinput.value = curT.toFixed(1);
tinput.style.width = "76px";
tinput.title = "Целевая температура, °C";
tinput.setAttribute("aria-label", "Целевая температура, °C");
const tset = document.createElement("button");
tset.type = "button";
tset.className = "btn btn-sm btn-accent";
tset.textContent = "Установить";
tset.addEventListener("click", () => {
  const t = parseFloat(tinput.value);
  if (!isFinite(t)) { showToast("Введите температуру числом от 5 до 40", true); return; }
  const nv = Math.round(Math.max(5.0, Math.min(40.0, t)) * 10);
  api("/api/zigbee/device/control", "POST", { ieee: d.ieee, command: "target_temp", value: nv })
    .then((r) => { lastZigbeeSig = ""; applyZigbeeState(r); })
    .catch((e) => showToast("Zigbee: " + e.message, true));
});
act.append(minus, plus, tg, tinput, tset);
```

Поле подставляется с последней присланной клапаном уставки (`curT`, дефолт 22,0 —
значение по умолчанию `target_temp_c` в `zigbee_manager.hpp`, не потолок). Значение
умножается на 10 и уходит как десятые. Цифра в панели изменится только после отчёта
атрибута `0x0012` от клапана. Файл вшивается в бинарь при сборке
(`web_assets.hpp`), отдельной деплойки UI не нужно.

## Кодировка (кратко)

| Уровень | Формат | Пример 23,0°C |
|---|---|---|
| HTTP `POST /api/zigbee/device/control`, tool `zigbee_control` | десятые, 50…450 (вне диапазона — целые градусы) | `value: 230` |
| MQTT `.../set_temp` | целые градусы (main.cpp умножает на 10) | `23` |
| ZCL на воздухе, кластер 0x0201, атрибут 0x0012 | int16 в сантиградусах, тип 0x29 | `2300` |

## Сборка и выкатка (только демон)

```powershell
cmake --build C:\OpenStation\daemon\build --target openstationd
llvm-strip --strip-unneeded C:\OpenStation\daemon\build\openstationd   # 61.8 MB -> 5.5 MB
adb -s 192.168.0.195:5555 push C:\OpenStation\daemon\build\openstationd /data/local/tmp/openstationd.new
adb -s 192.168.0.195:5555 push C:\OpenStation\daemon\build\swap-osd.sh /data/local/tmp/swap-osd.sh
adb -s 192.168.0.195:5555 shell "sh /data/local/tmp/swap-osd.sh"
```

`swap-osd.sh` делает всё сам: rm старого бинаря (иначе Text file busy), cp из
`openstationd.new`, `chmod 755`, `chcon u:object_r:system_data_file:s0`, kill старого
процесса и перезапуск через `runcon u:r:kernel:s0 /system/bin/sh -c '... exec
/data/local/openstation/openstationd --daemon'`. Важно:

- запускать только через runcon на `/system/bin/sh`: runcon прямо на бинарь даёт
  Permission denied, а запуск из adb shell без runcon поднимает демон в домене `su` и
  Алиса перестаёт слышать (микрофон из этого домена не открывается);
- копия swap-osd.sh на станции может быть старой — пушить локальную;
- сборка из текущего дерева включает также незакоммиченные правки watchdog v2
  (`station_helpers.cpp`) и zigbee-фиксы (`zigbee_manager.*`) — это ожидаемо.

## Проверка

1. После перезапуска: `pidof openstationd`; `/proc/<pid>/attr/current` = `u:r:kernel:s0`;
   в `openstationd.log` строка `AudioEngine: Capture started`.
2. `GET http://192.168.0.195:8080/api/zigbee/status` — устройство online,
   `state.targetTemperature` = последняя присланная клапаном уставка.
3. Тест уставки без Алисы:
   `POST /api/zigbee/device/control {"ieee":"0x603d61fffed4dd2e","command":"target_temp","value":230}`
   → `ok: true`. Клапан sleepy: кадр лежит в indirect-очереди (TTL 600000 мс) и уйдёт
   на ближайшем poll (раз в минуты; разбудить — короткое нажатие кнопки на крышке,
   удержание запускает поиск сети, его не нажимать). Перезапуск координатора на минуту
   усыпляет клапан — сопряжение из-за этого не повторять.
4. Успех: в отчёте атрибута `0x0012` приходит 2300 (не 2200), панель показывает 23,0.
   Чтение `0x0016` должно вернуть 3000.
5. Голосом: «Алиса, установи в термостате 23 градуса» → tool call
   `zigbee_control({"command":"target_temp","value":230})`.

Статус на момент правок: демон 1.6.75 + эти изменения запущен на станции (pid 25341,
домен kernel, Capture started), клапан online (LQI 10, RSSI −54), контрольный вызов
`target_temp` вернул `ok: true`; подтверждение 23,0 в отчёте `0x0012` остаётся за
ближайшим poll клапана.

Не трогать: MQTT-интеграцию и пылесос; реестр HA discovery (unique_id climate с
суффиксом `_climate_`) — пока пользователь про HA не просит. Manufacturer-атрибуты
(0x132F / 0x140A) для уставки не нужны.

## Home Assistant: проброс устройств и поиск сопряжения (плагин `zigbee_bridge`)

Нативный плагин `daemon/src/plugins/zigbee_bridge_plugin.{hpp,cpp}` (id `zigbee_bridge`,
включён по умолчанию, виден в «Плагинах» веб-пульта станции):

- Публикует MQTT discovery для каждого сопряжённого устройства (`climate`, `light`,
  `switch`, `binary_sensor`, `sensor`; unique_id `openstation_zb_<ieee>`), поэтому
  устройства появляются в HA автоматически, в том числе сопряжённые при выключенном MQTT.
- Переключатель поиска сопряжения: `switch.poisk_zigbee_ustroistv` («Поиск
  Zigbee-устройств», uniq `openstation_zb_permit_join`). Включение в HA шлёт команду
  в `openstation/station_max/zigbee/permit_join/set` (payload `ON`/`OFF` или секунды);
  станция открывает окно permit join, по истечении окна плагин сам возвращает состояние
  в `OFF` (по тику плагина, 1 Гц).
- Зеркало состояния в стиле zigbee2mqtt: `zigbee2mqtt/<имя>` (retained JSON:
  temperature, target_temperature, hvac_mode, state, brightness, humidity, battery,
  linkquality). Команды принимаются из `zigbee2mqtt/<имя>/set` (JSON или plain-значение).
- Автообновление: на каждый отчёт устройства демон вызывает `on_device_updated` →
  плагин перепубликует discovery + state; раз в 15 с reconcile убирает discovery-сущности
  устройств, которых больше нет на координаторе (retained null в `<config>`-топик).
- Настройки: `baseTopic` (по умолчанию `openstation/station_max`), `permitJoinSec`
  (длительность окна поиска, 10..254). Действия: `publish_state`, `permit_join`.

Топики MQTT (брокер HA `192.168.0.200:1883`, токен в конфиге станции):

| Топик | Назначение |
|---|---|
| `openstation/station_max/zigbee/<ieee>/state` | состояние устройства (snake_case) |
| `openstation/station_max/zigbee/<ieee>/set` | on/off/toggle/brightness JSON |
| `openstation/station_max/zigbee/<ieee>/set_temp` | уставка, целые градусы |
| `openstation/station_max/zigbee/<ieee>/set_mode` | hvac mode: off/auto/cool/heat |
| `openstation/station_max/zigbee/permit_join/set` / `.../state` | поиск сопряжения |
| `zigbee2mqtt/<имя>` / `zigbee2mqtt/<имя>/set` | зеркало состояния / команды |

Что пришлось починить по дороге (вошли в патч):

1. `mqtt_client.cpp`: демон подписан только на `<base>/+/set` и `<base>/zigbee/+/set` —
   добавлены `<base>/zigbee/+/set_temp`, `<base>/zigbee/+/set_mode` и `zigbee2mqtt/+/set`;
   диспетчер раннее отдавал колбэку только топики с базовым префиксом — теперь и `zigbee2mqtt/*`.
2. `main.cpp`: `cfg_mu` стал `recursive_mutex` — MQTT-колбэк держал его через
   `zigbee.control_device`, а `publish_zigbee_ha` брал повторно (дедлок: HTTP висел,
   CLOSE_WAIT-куча). Все `lock_guard<std::mutex>` под `cfg_mu` переведены на recursive.
3. Плагин: собственный `mu_` тоже `recursive_mutex` (`publish_device` → `publish()`
   перелокировали); `publish_all` ретраится, пока MQTT не подключён.

Проверено на станции (демон 1.6.75 + патч): `switch.turn_on` из HA → permit join
открылся, после окна состояние `off`; `zigbee2mqtt/Термостат/set {"temperature":26}` →
`/api/zigbee/status` показывает `targetTemperature: 26`; изменения клапана
(комнатная температура, уставка) приходят в HA на следующем poll (раз в ~минуту;
разбудить клапан — короткое нажатие кнопки).
