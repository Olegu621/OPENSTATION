"use strict";

(() => {
  const $ = id => document.getElementById(id);
  const el = (tag, cls, text) => {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text) node.textContent = text;
    return node;
  };
  const basics = () => document.body.classList.contains("simple-panel");
  const row = id => $(id).closest(".form-row");
  const menu = $("quickMenu");

  // This is the same page in the browser and in the native Android shell.
  const themeSwitch = $("themeSwitch");
  function theme(value, save) {
    const light = value === "light";
    const name = light ? "light" : "dark";
    document.documentElement.dataset.osmTheme = name;
    window.OpenStationNative?.setTheme?.(name);
    themeSwitch.setAttribute("aria-pressed", String(light));
    themeSwitch.title = light ? "Перейти на тёмную тему" : "Перейти на светлую тему";
    themeSwitch.querySelector("span").textContent = light ? "Тёмная тема" : "Светлая тема";
    if (save) {
      try { localStorage.setItem("osm_theme", name); } catch {}
    }
    return name;
  }
  window.__osmSetTheme = name => theme(name, true);
  window.__osmToggleTheme = () => theme(document.documentElement.dataset.osmTheme === "light" ? "dark" : "light", true);
  themeSwitch.addEventListener("click", window.__osmToggleTheme);
  theme(document.documentElement.dataset.osmTheme, false);
  const native = window.OpenStationNative;
  if (native?.openWifiSetup) {
    document.querySelector(".station-actions").hidden = false;
    $("osmWifiSetupCard").hidden = false;
    for (const id of ["panelWifi", "dashboardWifi", "osmOpenWifiBtn", "wizWifiSetup"]) {
      const btn = $(id);
      if (btn) {
        btn.onclick = () => native.openWifiSetup();
        if (id === "wizWifiSetup") btn.hidden = false;
      }
    }
    $("panelStation").onclick = () => native.openStationPicker();
    $("panelStation").hidden = !native.openStationPicker;
  }


  // Keep the original controls, including their input values and event listeners.
  // The headings collapse secondary controls only in the basic view.
  // Move controls once so drafts and event handlers survive layout changes.
  function group(parent, cls, ...nodes) {
    const box = el("div", cls);
    parent.append(box);
    box.append(...nodes);
    return box;
  }
  function fold(title, ...nodes) {
    const group = el("details", "settings-fold");
    nodes[0].before(group);
    group.append(el("summary", "", title), ...nodes);
    return group;
  }

  const music = $("tab-music");
  const services = music.querySelector(".tv-tools");
  music.append(services, $("mediaReceivers"));
  fold("Музыка по сети и AirPlay", services, $("mediaReceivers"));

  // The directional pad is the first control in the phone layout, including
  // keyboard navigation. Applications and TV layout live together below it.
  const remote = $("tab-remote");
  const remoteGrid = remote.querySelector(".grid-2");
  remote.querySelector('[data-open="tvLayout"]').id = "settingsTVLayout";
  remote.querySelector('[data-open="tvMarket"]').id = "settingsTVMarket";
  remoteGrid.prepend($("remoteInputMode").closest(".card"));
  remoteGrid.querySelector(".stack").prepend(remote.querySelector(".tv-tools"));
  const pair = $("btnPairBleRemote").parentElement;
  const tv = remote.querySelector("[data-cec]").parentElement;
  for (const [label, actions] of [["Поиск пульта и Bluetooth", pair], ["Управление ТВ по HDMI", tv]]) {
    const heading = actions.previousElementSibling;
    heading.classList.add("settings-secondary");
    fold(label, heading, actions);
  }

  const alice = $("tab-alice");
  const voice = $("astName").closest(".card");
  const route = $("assistantRoute");
  route.before(voice);
  const chat = $("aliceCardTitle").closest(".card");
  // Chat and voice remain first in both layouts.
  fold("Проверить микрофон", alice.querySelector(".mic-diag-box"));
  const [serviceHeading, familyHeading] = route.querySelectorAll("h2");
  const controls = Array.from(route.children);
  const separator = controls.indexOf(familyHeading);
  fold("Семейные профили", ...controls.slice(separator));
  row("astMode").after(row("astApiKey"), $("astRouteStatus"));
  familyHeading.classList.add("settings-secondary");

  const response = fold("Отклик и команды без имени", $("astWakeEn").closest(".grid-2-tight"),
    row("astVoiceBargeIn"), row("astQuickMusic"), row("astAnnounceMusic"), $("instantVoiceMount"), row("astWakeGuard"), row("astQuietWhisper"));
  row("micSensitivity").after($("followUpControl"), response);
  fold("Шумоподавление и эхо", row("captureMode"),
    $("nsEnable").closest(".grid-2-tight"), $("pdmGain").closest(".grid-2-tight"));
  fold("Город и погода", row("locCity"));
  fold("Память и заметки", row("newMemoryNote"));
  row("astAgentMode").classList.add("advanced-only");

  const startup = fold("Громкость при включении", row("startupVolume"), row("startupMaxVolume"));
  group(startup, "startup-fields", row("startupVolume"), row("startupMaxVolume"));
  fold("Проверить экран", $("fb5StatusBanner").parentElement);
  const faceEditor = fold("Персонаж и реакции", $("faceStudio"));
  const preview = el("div", "matrix-preview");
  preview.append($("previewPause").parentElement, $("faceMatrix"), $("previewScene").parentElement, $("previewHint"));
  fold("Часы, музыка и таймер", $("clockStyle").closest(".grid-2-tight"),
    row("autoMusicVisualizer"), row("scrSleepClock"), row("scrTimerCountdown"));
  if ($("nightScheduleBox")) fold("Ночной режим (не беспокоить)", $("nightScheduleBox"));
  fold("Бегущая строка", row("scrText"), row("scrDisableReplyMarquee"));
  const scrRows = [$("scrBri").closest(".form-row"), $("scrAutoBri").closest(".form-row")];
  if ($("scrAutoBriSens")) scrRows.push($("scrAutoBriSens").closest(".form-row"));
  $("scrMode").closest(".form-row").after(...scrRows);
  const zigbee = fold("Устройства Zigbee", $("zigbeeCard"));
  zigbee.classList.add("one-hide");
  $("houseXiaomi").before(zigbee);
  const network = $("stationNetwork");
  const ota = $("otaCard");
  const health = $("healthCard");
  const backup = $("settingsDownload").closest(".settings-copy");
  backup.id = "settingsBackup";
  fold("Резервная копия", backup);
  const time = fold("Время и часовой пояс", $("stationTimeCard"));
  const dns = fold("Настройки DNS", row("sysDnsChoice"));
  const deviceName = fold("Имя станции в сети", row("devHost"));
  const extra = $("btnActivateIme").parentElement;
  deviceName.append($("btnSaveAll"));
  // Move whole nodes to preserve their native bindings and form state.
  const hdmi = $("hdmiDisplayCard");
  hdmi.before(ota, health);
  $("osmWifiSetupCard").after(network, hdmi);
  $("sysAutoInfo").after($("btnSmartOpenWizard"), time, deviceName, dns);
  const serviceActions = fold("Клавиатура, заставка и перезапуск", extra);
  health.append(serviceActions);
  const reset = el("details", "reset-fold");
  health.after(reset);
  reset.append(el("summary", "", "Сброс настроек"), $("resetCard"));
  const display = $("scrMode").closest(".card");
  // Show examples only when the conversation is empty. Selecting a phrase
  // fills the input for editing; it must never submit a command by itself.
  const examples = el("div", "message-examples");
  const prompt = $("aliceTextPrompt");
  for (const phrase of ["Какая погода завтра?", "Что ты умеешь?", "Таймер на 10 минут"]) {
    const b = el("button", "", phrase);
    b.type = "button";
    b.addEventListener("click", () => {
      if (!prompt.value.trim() || Array.from(examples.children).some(ex => ex.textContent === prompt.value)) prompt.value = phrase;
      prompt.focus();
      prompt.select();
    });
    examples.append(b);
  }
  function syncExamples() {
    examples.hidden = !!prompt.value.trim() && !Array.from(examples.children).some(ex => ex.textContent === prompt.value);
  }
  prompt.addEventListener("input", syncExamples);
  prompt.addEventListener("focus", syncExamples);
  $("aliceHistory").after(examples);
  const voiceGrid = alice.querySelector(".grid-2");
  const save = $("btnSaveAlice").parentElement;
  const engineering = voice.querySelector(":scope > details.adv-details");
  const family = familyHeading.parentElement;
  const tuning = group(voiceGrid, "assistant-options");
  const speech = group(tuning, "option-set", response, $("captureMode").closest("details"));
  const personal = group(tuning, "option-set", $("locCity").closest("details"), $("newMemoryNote").closest("details"), family);
  speech.prepend(el("h3", "", "Речь и микрофоны"));
  personal.prepend(el("h3", "", "Личные настройки"));
  const helpers = group(voiceGrid, "assistant-agents advanced-only", row("astAgentMode"), $("agentOrchestratorBox"));
  helpers.prepend(el("h2", "", "Помощники"));
  voiceGrid.append(route);
  const provider = group(route, "provider-fields", row("astMode"), $("astKeyRow"));
  $("astRouteStatus").before(provider);
  const serviceTitle = group(route, "row-between service-title", serviceHeading, row("astEnabled"));
  route.prepend(serviceTitle);
  route.append(engineering, save, $("aliceTestResult"));
  chat.classList.add("dialog-card");
  voice.classList.add("voice-card");
  const sound = $("tab-sound");
  const soundGrid = sound.querySelector(".grid-2");
  const output = $("eqPreset").closest(".card");
  const ring = $("ringModes").closest(".card");
  const ringStack = ring.parentElement;
  output.classList.add("output-card");
  ring.classList.add("ring-card");
  display.classList.add("matrix-card");
  soundGrid.append(ring, display);
  ringStack.remove();
  // Split the large display editor into related groups instead of putting
  // the entire surface underneath one of the two unrelated columns.
  const displayGroups = group(display, "matrix-fields");
  group(displayGroups, "matrix-brightness", row("scrMode"), ...scrRows,
    $("fb5StatusBanner").closest("details"));
  const content = group(displayGroups, "matrix-content", preview, faceEditor);
  const extras = group(content, "matrix-extras");
  group(extras, "matrix-clock", $("clockStyle").closest("details"), $("scrText").closest("details"));
  const nightOptions = group(extras, "matrix-night", $("nightScheduleBox").closest("details"));
  nightOptions.append(...Array.from(display.children).filter(n => n !== displayGroups && n.tagName !== "H2"));
  // The multichannel controls apply to all inputs. Keep their wider editors
  // below both core cards, including on stations without a front panel.
  const tools = group(soundGrid, "sound-tools advanced-only",
    ...output.querySelectorAll(":scope > details.adv-details"), ...ring.querySelectorAll(":scope > details.adv-details"));
  tools.prepend(el("h2", "", "Точная настройка звука и подсветки"));
  const soundPlugins = group(sound, "sound-plugins", $("soundExtrasMount"), $("screenExtrasMount"));
  soundPlugins.after($("dspStudioFold"));

  // On a large screen the console stays within reach while the list of
  // installed apps grows. Extra controls belong with the device settings.
  const remoteOptions = group(remoteGrid.querySelector(".stack"), "remote-options",
    ...remoteGrid.querySelectorAll(".remote-console > .settings-fold"));
  remoteOptions.prepend(el("h2", "", "Пульт и телевизор"));

  // Keep the dynamic plugin mount itself intact. A refresh replaces its
  // children. Navigation and search both open the surrounding disclosure.
  function moduleGroup(mount, title) {
    const group = el("details", "module-group");
    mount.before(group);
    group.append(el("summary", "", title), mount);
    const sync = () => { group.hidden = !mount.querySelector(".pl-card, .card"); };
    const observer = new MutationObserver(sync);
    for (const host of mount === soundPlugins ? mount.children : [mount]) {
      observer.observe(host, {childList:true});
    }
    sync();
    return group;
  }
  moduleGroup($("aliceExtrasMount"), "Персонажи и манера общения");
  moduleGroup($("systemExtrasMount"), "Диктор экрана");
  moduleGroup(soundPlugins, "Стереопара, громкость и оформление");
  function keepAvailableOptions() {
    const noDisplay = document.body.matches(".platform-one, .platform-midi");
    // Night mode also controls sound and light on devices without a matrix.
    if (noDisplay) {
      const night = $("nightScheduleBox")?.closest(".settings-fold");
      if (night) $("ringModes").closest(".card").append(night);
    }
    if (document.body.classList.contains("platform-midi")) {
      dns.classList.add("midi-hide");
      serviceActions.querySelector("summary").textContent = "Перезапуск станции";
    }
  }
  window.addEventListener("openstation:platform", keepAvailableOptions);
  keepAvailableOptions();

  // These are links to the existing forms, not duplicate settings. Reaching a
  // section never activates an action such as reboot, reset or update.
  const sectionTargets = new Map();
  function addSections(panel, items) {
    const nav = el("nav", "section-links");
    nav.setAttribute("aria-label", "Перейти к разделу");
    for (const [label, target, exclude] of items) {
      if (!target) continue;
      const link = el("button", exclude || "", label);
      link.type = "button";
      if (target.id) link.setAttribute("aria-controls", target.id);
      link.addEventListener("click", () => {
        link.scrollIntoView({block:"nearest", inline:"nearest"});
        revealSetting(target, "section");
      });
      sectionTargets.set(target, link);
      nav.append(link);
    }
    panel.prepend(nav);
  }
  addSections($("tab-system"), [
    ["Сеть", network], ["DNS", $("sysAutoDns"), "desktop-link midi-hide"],
    ["HDMI", hdmi, "one-hide midi-hide"], ["Время", $("stationTimeCard")],
    ["Обновления", ota], ["Сервис", health], ["Резервная копия", backup, "desktop-link"],
  ]);
  addSections($("tab-sound"), [
    ["Звук", $("eqPreset").closest(".card")], ["Эквалайзер", $("eqPreset"), "desktop-link"],
    ["Подсветка", $("ringModes").closest(".card")],
    ["Экран", display, "one-hide midi-hide"], ["Ночь", $("nightScheduleBox")],
  ]);
  addSections(alice, [
    ["Диалог", chat], ["Голос", voice], ["Отклик", response], ["Микрофон", $("captureMode"), "desktop-link midi-hide"],
    ["Память", $("newMemoryNote"), "desktop-link"], ["Сервис", route],
  ]);
  addSections($("tab-home"), [
    ["Правила", $("rulesList").closest(".card")], ["Датчики", $("houseReadings")],
    ["Устройства", $("houseDevices")], ["Яндекс", $("yandexIotCard"), "midi-hide"],
    ["Home Assistant", $("haLocalCard"), "desktop-link midi-hide"], ["Tuya", $("tuyaCard"), "desktop-link"],
    ["Интерком", $("intercomCard")],
  ]);

  $("tabNav").addEventListener("click", () => {
    for (const link of document.querySelectorAll(".section-links [aria-current]")) link.removeAttribute("aria-current");
  });

  // Presets only fill the form. Starting the timer is a separate action.
  const durations = el("div", "timer-durations");
  durations.setAttribute("role", "group");
  durations.setAttribute("aria-label", "Выбрать длительность таймера");
  $("tmTimerFields").after(durations);
  function reflectDuration() {
    for (const b of durations.children) {
      const match = Number($("tmMin").value) === Number(b.value) && Number($("tmSec").value) === 0;
      b.setAttribute("aria-pressed", String(match));
    }
  }
  for (const n of [5, 10, 15, 30, 60]) {
    const b = el("button", "", n + " мин");
    b.type = "button";
    b.value = String(n);
    b.addEventListener("click", () => {
      $("tmMin").value = b.value;
      $("tmSec").value = "0";
      reflectDuration();
    });
    durations.append(b);
  }
  for (const id of ["tmMin", "tmSec"]) $(id).addEventListener("input", reflectDuration);
  reflectDuration();

  let lastLevel;
  function applyLevel() {
    const simple = basics();
    if (lastLevel === simple) return;
    lastLevel = simple;
    document.querySelectorAll(".settings-fold").forEach(group => { group.open = !simple; });
  }
  applyLevel();
  document.querySelectorAll("[data-level]").forEach(b => b.addEventListener("click", applyLevel));

  function closeMenu() {
    if (!menu?.open) return;
    const restore = menu.contains(document.activeElement);
    menu.open = false;
    if (restore) menu.querySelector("summary").focus({preventScroll: true});
  }
  document.addEventListener("click", event => {
    if (!menu?.contains(event.target) || event.target.closest("button,a")) closeMenu();
  });
  document.addEventListener("focusin", event => {
    if (!menu?.contains(event.target)) closeMenu();
  });
  document.addEventListener("keydown", event => {
    if (event.key === "Escape" && menu?.open) {
      event.preventDefault();
      closeMenu();
    }
  });

  // Search entries refer only to controls, never to the values of text fields,
  // history, tokens, service descriptions or uploaded files.
  const entries = [
    ["sysVol", "Громкость", "звук сделать громче тише прибавить убавить динамик"],
    ["btnQuickMute", "Включить или выключить микрофон", "микрофоны отключить включить заглушить микрофон mute"],
    ["osmOpenWifiBtn", "Подключить станцию к Wi-Fi", "сеть роутер интернет вайфай вай фай wifi сменить пароль"],
    ["btnQuickBt", "Подключить телефон по Bluetooth", "телефон колонка блютуз блютус bluetooth bt сопряжение айфон смартфон подключение"],
    ["tmKind", "Таймер", "поставить создать запустить добавить время отсчет"],
    ["tmKind", "Будильник", "поставить завести добавить создать пробуждение разбуди утро расписание", "alarm"],
    ["astName", "Имя ассистента", "алиса имя поменять изменить сменить переименовать слово активации джарвис пятница макс"],
    ["btnOtaCheck", "Обновление прошивки", "проверить обновления проверка обновлений обновить скачать версию ota установить переустановка"],
    ["logDownload", "Скачать лог · 1 МБ", "лог логи загрузить выгрузить журнал событий сохранить файл log поддержка"],
    ["healthDownload", "Скачать отчёт о станции", "диагностика проверить состояние поддержка отчет"],
    ["settingsDownload", "Копия настроек", "резервная копия восстановить перенос сохранить файл бэкап backup"],
    ["stationTimeCard", "Время и часовой пояс", "часы настроить изменить время синхронизация дата ntp часовой пояс timezone"],
    ["devHost", "Адрес и имя станции в сети", "wi-fi wifi вай фай вайфай адрес ip телефон подключение ethernet интернет локальная сеть имя станции сетью"],
    ["serviceProxyMount", "Прокси для сервисов", "сеть система подключение прокси vpn vless xray socks5 http connect gemini telegram openai"],
    ["sysAutoDns", "Автоподбор DNS", "настройки dns днс сеть интернет подобрать автоматически"],
    ["sysDnsChoice", "Защищённый DNS", "настройки днс выбрать сервер вручную ручной выбор провайдер"],
    ["btnSmartOpenWizard", "Мастер настройки", "первая настройка начать сначала как настроить колонку пошагово"],
    ["btnRebootStation", "Перезагрузить станцию", "рестарт перезагрузка перезапуск"],
    ["wifiAdbEnabled", "Отладка по сети", "wifi adb вайфай команды"],
    ["actShort", "Кнопки на станции и пульте", "назначение управление колесо поворот нажатие переназначить"],
    ["actLong", "Удержание Алисы на станции", "мастер установки долгое нажатие зажатие кнопки сверху алиса"],
    ["remoteLong", "Удержание Алисы на пульте", "мастер установки долгое нажатие зажатие кнопки пульта алиса рация"],
    ["bootanimCard", "Заставка при включении", "загрузка анимация логотип bootanimation"],
    ["btnStartupShow", "Стартовое шоу", "включение приветствие заставка"],
    ["dashEdit", "Настроить главную", "виджеты порядок плитки экран"],
    ["musicProvider", "Выбрать единый плеер станции", "музыка радио spotify спотифай яндекс музыка soundcloud qobuz tidal кобуз тайдал flac hi-res lossless моя волна плеер подключить вход трек песня слушать"],
    ["mediaReceivers", "AirPlay и музыка по сети", "айфон iphone apple air play телефон передать музыку прием"],
    ["settingsTVLayout", "Главный экран телевизора", "настройка тв обои виджеты"],
    ["settingsTVMarket", "Магазин приложений", "установить приложение программы скачать"],
    ["remoteInputMode", "Пульт для телевизора", "управление смарт тв тачпад джойстик кнопки tv мышь"],
    ["btnPairBleRemote", "Подключить пульт", "сопряжение bluetooth ble пульта настроить пульт"],
    ["btnFindBleRemote", "Найти пульт", "зуммер потерял поиск сигнал"],
    ["remoteTextInput", "Ввести текст на ТВ", "написать строка поиск отправить клавиатура телевизор"],
    ["btnActivateIme", "Клавиатура ТВ", "настроить ввод телевизор"],
    ["btnChooseApk", "Установить приложение из APK", "apk апк загрузить скачать установить приложение файл айфон ios андроид"],
    ["btnRefreshApps", "Установленные приложения", "список открыть удалить приложение софт программы"],
    ["astVoice", "Голос ассистента", "алиса изменить сменить женский мужской голос ответа"],
    ["aliceTextPrompt", "Написать ассистенту", "текстом спросить алиса сообщение вопрос"],
    ["aliceHistory", "История общения", "разговор переписка ответы диалог алиса"],
    ["micSensitivity", "Чувствительность микрофонов", "голос плохо слышит меня речь микрофон микрофоны дальность чувствительность настройка микрофонов"],
    ["astWakeEn", "Отклик на имя", "голос пробуждение вызов алиса активация"],
    ["astVoiceBargeIn", "Как прервать ответ голосом", "перебивание перебивать прерывание отключить не прерывать стоп голос речь ассистента"],
    ["instantVoiceMount", "Быстрые фразы", "команды без имени ассистента свои добавить настроить музыка офлайн без интернета"],
    ["astQuickMusic", "Команды без имени", "быстрые стоп следующая следующее музыка алиса bluetooth блютуз офлайн без интернета тише громче пауза"],
    ["astAnnounceMusic", "Называть музыку при запуске", "озвучка объявления голос яндекс музыка треки плейлист что включаешь артист исполнитель"],
    ["astWakeGuard", "Защита от ложных срабатываний", "ложное пробуждение включается сама kws защита"],
    ["astQuietWhisper", "Тихий ответ на шёпот", "шепотом тихо алиса"],
    ["astFollowUp", "Пауза после ответа", "продолжение диалога слушать сколько секунд ждать ожидание следующей фразы тишина не приглушать звук алиса"],
    ["astMaxSess", "Общий лимит диалога", "макс длина длительность сессии ассистента секунды"],
    ["badgeMicDsp", "Проверить микрофон", "диагностика захват rms уровень сигнала vad"],
    ["nsEnable", "Шумоподавление", "шум фильтр фон помехи webrtc подавление шума"],
    ["aecEnable", "Подавление эха", "эхоподавление эхо слышит себя aec"],
    ["locCity", "Город и погода", "местоположение город прогноз погоды"],
    ["newMemoryNote", "Память и заметки", "личные факты запомнить алиса память"],
    ["listenerPick", "Семейные профили", "пользователь профиль семья создать собеседник"],
    ["astMode", "Голосовой сервис и способ входа", "искусственный интеллект ии модель провайдер сервер локальный пк облако gemini openai chatgpt deepseek дипсик qwen подписка oauth распознавание речи"],
    ["astApiKey", "Ключ API ассистента", "gemini openai api key ключ токен резервный квота лимит бесплатный free tier google ротация"],
    ["astPrompt", "Характер ассистента", "промпт инструкция стиль ответа общение"],
    ["astAgentMode", "Режим агента", "управление adb агент система"],
    ["astAgentOrchestrator", "Оркестратор агентов (Gemini 3.6 Flash)", "оркестратор субагенты агенты 3.6 flash gemini 4 live яндекс музыка сказки новости экран adb web home media"],
    ["audioRoutes", "Куда выводить звук", "hdmi телевизор проектор наушники динамики выход звука"],
    ["eqPreset", "Эквалайзер", "профиль звук музыка баланс ночной режим"],
    ["bassBoost", "Усиление баса", "бас низкие частоты басы"],
    ["startupVolume", "Громкость при включении", "ограничение громкости старт максимум"],
    ["detailsEq10", "10-полосный эквалайзер", "полосы частоты эквалайзер ручной"],
    ["detailsSpeakerTest", "Проверка динамиков", "тест звук тоны диагностика"],
    ["detailsSoundMic", "Микрофоны и чувствительность (Звук)", "микрофоны микрофон чувствительность шумоподавление эхоподавление звук"],
    ["ringModes", "Подсветка кольца", "режим подсветки подсветку лампочки свет включить выключить радуга цветомузыка"],
    ["ringBrightness", "Яркость подсветки", "кольцо светодиоды индикатор свет яркость подсветка отключить"],
    ["ringColor", "Цвет кольца", "индикатор подсветка цвет поменять радуга"],
    ["scrMode", "Экран станции", "индикатор дисплей матрица часы экранчик погасить"],
    ["nightScheduleBox", "Ночной режим (не беспокоить)", "ночной ночь не беспокоить выключить часы расписание экран тихие часы"],
    ["scrBri", "Яркость экрана", "дисплей матрица индикатор яркость часов"],
    ["scrAutoBriSens", "Чувствительность автояркости", "датчик света автояркость темно экран"],
    ["assistantVolume", "Громкость голоса ассистента", "громкость алисы голоса ответов ассистент chatgpt"],
    ["assistantMinVolume", "Минимальная громкость голоса ассистента", "адаптивная громкость алисы порог тихо музыка"],
    ["assistantVolumeOffset", "Баланс громкости ассистента к музыке", "относительная громкость алисы баланс плюс децибел тише музыка"],
    ["uiVolumeStep", "Шаг кнопок громкости", "шаг громкости проценты кнопки тише громче"],
    ["clockStyle", "Стиль часов", "цифры время формат часы матрица"],
    ["visualizerStyle", "Анимация под музыку", "спектр визуализация визуализатор музыка экран"],
    ["faceStudio", "Лицо на экране", "персонаж аватар предпросмотр эмоции матрица"],
    ["scrText", "Бегущая строка", "текст надпись экран показать"],
    ["scrDisableReplyMarquee", "Отключить бегущую строку при ответах", "бегущая строка ответы ассистент алиса экран матрица отключить выключить текст"],
    ["housePresets", "Сценарии дома", "кино спокойной ночи я дома запустить сценарий избранное"],
    ["houseXiaomi", "Xiaomi и Aqara", "сяоми аккара акара ксяоми"],
    ["houseDevices", "Устройства дома", "подключить устройство умный дом розетки лампы датчики"],
    ["ruleNew", "Автоматизация дома", "умный дом правило расписание сценарий"],
    ["houseReadings", "Датчики", "показания история график умный дом"],
    ["houseHA", "Устройства Home Assistant", "умный дом home assistant подключить автоматизации ха"],
    ["yandexIotCard", "Дом с Алисой", "яндекс умный дом устройства приборы управление голосом доступ токен"],
    ["haResponses", "Ответы сервисов Home Assistant", "esphome сервис скрипт датчик статистика разрешения return_response"],
    ["haLocalCard", "Home Assistant на колонке", "установить переустановить обновить удалить home assistant ха ha"],
    ["zigbeeCard", "Устройства Zigbee", "подключить zigbee зигби датчик лампа лента rgb цвет подсветка розетка умный дом"],
    ["btnPluginImportOpen", "Добавить плагин", "установить расширения плагины модули"],
    ["themeSwitch", "Оформление панели", "тема светлая темная цвет"],
    ["tvCompanion", "Персонажи на телевизоре", "алиса анимация агенты скрыть отключить"],
    ["agentProfilesDetails", "Помощники и статистика", "агенты список роли"],
    ["astWakePhrasePresets", "Слово активации", "отклик алиса яндекс"],
    ["astFreeLive", "Модель Gemini Live", "голос сервис бесплатная"],
    ["astFreeAgent", "Модель агента Gemini", "агенты сервис бесплатная"],
    ["captureMode", "Режим захвата микрофона", "звук запись голос"],
    ["touchSensitivity", "Чувствительность курсора", "пульт тачпад скорость указатель"],
    ["remoteLeftLong", "Удержание кнопки «Влево»", "пульт назначение"],
    ["remoteRightLong", "Удержание кнопки «Вправо»", "пульт назначение"],
    ["musicSource", "Основной плеер", "музыка закрепить по умолчанию"],
    ["chkAlwaysShuffle", "Перемешивать треки", "плеер музыка случайный порядок"],
    ["chkMusicAdaptiveVol", "Выравнивать громкость треков", "плеер музыка уровень"],
    ["musicNavidrome", "Navidrome", "плеер subsonic сервер музыка"],
    ["fkPanel", "Замена недоступных треков", "музыка восстановить"],
    ["alarmVolume", "Громкость будильника", "звук утром"],
    ["timerVolume", "Громкость таймера", "звук сигнала"],
    ["otaTrackChoices", "Канал обновлений", "прошивка стабильный бета beta ota"],
    ["sysDnsHost", "Адрес своего DNS-сервера", "сеть защищенный dns"],
    ["customBgCard", "Обои телевизора", "заставка свой фон"],
    ["dspStudioFold", "Студия звука", "dsp обработка"],
    ["houseAssistant", "Подключить Home Assistant", "умный дом сервер адрес токен"],
    ["tuyaCard", "Tuya и Smart Life", "умный дом устройства локальное управление"],
    ["intercomCard", "Интерком", "связь комнаты объявление станции"],
    ["hdmiDisplayCard", "Экран ТВ · разрешение HDMI", "hdmi разрешение частота 30fps 60fps 30hz 60hz fps экран тв 4k 4к 2160p 1080p uhd"],
    ["resetCard", "Сброс настроек", "сброс сбросить настройки по умолчанию заводские ассистент звук подсветка экран музыка пульт умный дом плагины"]
  ];

  // Navigate without firing the destination button or changing device state.
  function revealSetting(target, kind) {
    const node = typeof target === "string" ? $(target) : target;
    if (!node) return;
    if (basics() && node.closest(".adv-details, .advanced-only")) {
      document.querySelector('[data-level="full"]').click();
      window.showToast?.("Открыты все настройки. Вернуться к основным можно через «Управление».");
    }
    const panel = node.closest(".panel");
    if (panel && !panel.classList.contains("active")) {
      document.querySelector('#tabNav [data-tab="' + panel.id.slice(4) + '"]').click();
    }
    const current = sectionTargets.get(node);
    if (panel) {
      for (const link of panel.querySelectorAll(".section-links [aria-current]")) link.removeAttribute("aria-current");
      current?.setAttribute("aria-current", "location");
    }
    // Select the right form, including when returning from a different one.
    if (node.id === "tmKind") node.querySelector(kind === "alarm" ? '[data-kind="alarm"]' : '[data-kind="timer"]').click();
    const reveal = () => {
      for (let parent = node; parent; parent = parent.parentElement) {
        if (parent.tagName === "DETAILS") parent.open = true;
      }
    };
    reveal();
    requestAnimationFrame(() => {
      reveal();
      const visible = n => n && n.getClientRects().length && !n.disabled;
      // An OTA check or a radio source may temporarily disable an input.
      const dest = node.matches("details.settings-fold") && !basics()
        ? Array.from(node.children).find(child => !child.matches("summary") && visible(child)) || node : node;
      const focus = visible(dest) ? dest : dest.closest(".card") || panel;
      if (!visible(focus)) {
        window.showToast?.("Настройка сейчас недоступна", true);
        return;
      }
      const anchor = focus.matches("details") ? focus.querySelector("summary") : focus;
      if (!anchor.matches("input,select,textarea,button,summary,a[href],[tabindex]")) {
        anchor.tabIndex = -1;
        anchor.addEventListener("blur", () => anchor.removeAttribute("tabindex"), {once: true});
      }
      anchor.focus({preventScroll: true});
      const box = anchor.closest(".form-row") || anchor;
      const section = kind === "section";
      const effect = section ? "section-match" : "setting-match";
      box.classList.add(effect);
      box.scrollIntoView({block: section || box.offsetHeight > window.innerHeight * .55 ? "start" : "center"});
      setTimeout(() => box.classList.remove(effect), 1800);
    });
  }
  window.revealSetting = revealSetting;

  $("goToVoiceKey").addEventListener("click", () => revealSetting($("goToVoiceKey").dataset.target || "astApiKey"));
  const launcher = $("findSettings");
  const dialog = el("dialog");
  dialog.id = "settingsFinder";
  dialog.setAttribute("aria-labelledby", "settingsTitle");
  launcher.setAttribute("aria-controls", dialog.id);
  // Capture static field captions once. Do not index live inputs, option text,
  // messages, plugin contents, file names or values shown next to a range.
  const known = new Set(entries.map(entry => entry[0]));
  for (const field of document.querySelectorAll(".panel input[id], .panel select[id], .panel textarea[id]")) {
    if (known.has(field.id) || field.readOnly || field.matches('[type="hidden"],[type="file"],[type="search"]') ||
        field.closest("#timersCard, #ruleEditor, .plugin-card") ||
        /^(dashVol|musicVol|soundMicSensitivity|soundNsEnable|soundAecEnable|hdmiDisplayMode|radioAdd|radioSearch|musicSearch|intercomMsg|rule)/.test(field.id)) continue;
    const label = field.labels?.[0] || field.closest(".form-row")?.querySelector("label");
    const caption = label && Array.from(label.childNodes).filter(node => node.nodeType === Node.TEXT_NODE)
      .map(node => node.textContent).join(" ").replace(/\s+/g, " ").trim().replace(/:$/, "");
    if (!caption) continue;
    const context = /^(mqtt|tuya|intercom|yiot|wyo)/i.exec(field.id)?.[1];
    const prefix = {mqtt:"MQTT", tuya:"Tuya", intercom:"Интерком", yiot:"Яндекс", wyo:"Wyoming"}[context];
    const text = prefix && !caption.toLowerCase().includes(prefix.toLowerCase()) ? prefix + " · " + caption : caption;
    entries.push([field.id, text, "", undefined, true]);
  }
  const title = el("h2", "", "Все настройки");
  title.id = "settingsTitle";
  title.tabIndex = -1;
  const close = el("button", "", "×");
  close.type = "button";
  close.setAttribute("aria-label", "Закрыть");
  const head = el("header");
  const back = el("button", "settings-back", "‹");
  back.type = "button";
  back.setAttribute("aria-label", "Все разделы");
  back.hidden = true;
  head.append(back, title, close);
  const query = el("input");
  query.id = "settingsQuery";
  query.type = "search";
  query.placeholder = "Поиск по всем настройкам";
  query.autocomplete = "off";
  query.spellcheck = false;
  query.setAttribute("aria-label", "Что хотите настроить?");
  const results = el("div");
  results.id = "settingsResults";
  const status = el("p", "hint");
  status.setAttribute("role", "status");
  dialog.append(head, query, status, results);
  document.body.append(dialog);

  const categories = [
    ["alice", "Ассистент и микрофоны"], ["remote", "Пульт и ТВ"],
    ["sound", "Звук и экран"], ["music", "Музыка"],
    ["timers", "Таймеры и будильники"], ["home", "Умный дом"],
    ["network", "Сеть и подключения"], ["system", "Система"],
    ["overview", "Станция и панель"], ["plugins", "Дополнения"]
  ];
  let category = "";

  function normalize(value) {
    return value.toLowerCase().replace(/ё/g, "е").replace(/wi[\s-]*fi/g, "wifi")
      .replace(/[^a-zа-я0-9]+/g, " ").trim();
  }
  function matches(terms, title, words, section) {
    let score = 0;
    for (const word of terms) {
      if (title.startsWith(word)) score += 4;
      else if (title.includes(word)) score += 3;
      else if (words.includes(word)) score += 2;
      else if (section.includes(word)) score += 1;
      else return 0;
    }
    return score;
  }
  function findSettings(q, all = false) {
    const terms = q.split(" ").filter(word => !["как", "у", "на", "и", "для", "с", "в", "где", "по"].includes(word));
    const hits = [];
    for (const [id, label, aliases, kind, fromForm] of entries) {
      const target = $(id);
      if (!target || target.closest(".platform-midi .midi-hide") || target.closest(".platform-one .one-hide") || (id !== "haLocalCard" && target.closest("[hidden]"))) continue;
      if (target.closest('[style*="display: none"], [style*="display:none"]')) continue;
      const panel = target.closest(".panel");
      const section = panel ? document.querySelector('#tabNav [data-tab="' + panel.id.slice(4) + '"]')?.dataset.title : "Управление";
      const group = target.closest("#timersCard") ? "timers" : id.startsWith("remote") ? "remote" :
        /^(mqtt|wyo|wifiAdb|sysDns|sysAutoDns|serviceProxyMount|devHost|osmOpenWifiBtn|btnQuickBt)/.test(id) ? "network" :
        panel?.id?.slice(4) || "overview";
      const rank = q ? matches(terms, normalize(label), normalize(aliases), normalize(section || "")) : 1;
      if (rank) hits.push({id, label, kind, section, group, rank:rank - (fromForm ? .25 : 0)});
    }
    if (!q && !all) hits.splice(8);
    if (q) hits.sort((a, b) => b.rank - a.rank);
    return hits;
  }
  function render() {
    const q = normalize(query.value);
    const group = !q && categories.find(([key]) => key === category);
    const all = findSettings(q, true);
    const hits = group ? all.filter(hit => hit.group === category) : all;
    const root = !q && !group;
    back.hidden = !group;
    title.textContent = group ? group[1] : "Все настройки";
    status.textContent = root ? "Разделы" : hits.length ? (group ? "Параметров " : "Найдено ") + hits.length :
      "Ничего не найдено. Попробуйте другое слово, например «звук».";
    results.textContent = "";
    results.classList.toggle("settings-groups", root);
    results.scrollTop = 0;
    if (root) {
      for (const [key,label] of categories) {
        const n = hits.filter(hit => hit.group === key).length;
        if (!n) continue;
        const button = el("button");
        button.type = "button";
        button.dataset.group = key;
        const icon = document.querySelector(key === "network" ? "#panelWifi svg" :
          '#tabNav [data-tab="' + key + '"] svg')?.cloneNode(true);
        if (icon) button.append(icon);
        button.append(el("span", "", label), el("small", "", String(n)));
        button.addEventListener("click", () => {
          category = key;
          render();
          back.focus({preventScroll:true});
        });
        results.append(button);
      }
      return;
    }
    for (const {id, label, kind, section} of hits) {
      const item = el("button");
      item.type = "button";
      item.dataset.setting = id;
      const caption = el("span", "", label);
      if (!group) caption.append(el("small", "", section));
      item.append(caption);
      item.addEventListener("click", () => {
        closeCatalog();
        requestAnimationFrame(() => revealSetting(id, kind));
      });
      results.append(item);
    }
  }
  function fitKeyboard() {
    if (!window.visualViewport) return;
    dialog.style.setProperty("--finder-space", Math.max(200, window.visualViewport.height - 24) + "px");
  }
  function afterClose() {
    window.visualViewport?.removeEventListener("resize", fitKeyboard);
    if (location.hash === "#settings") {
      try { history.replaceState(history.state, "", location.pathname + location.search); } catch {}
    }
  }
  function closeCatalog() {
    if (typeof dialog.close === "function" && dialog.open) dialog.close();
    else {
      dialog.removeAttribute("open");
      afterClose();
      launcher.focus();
    }
  }
  dialog.addEventListener("close", afterClose);
  function openCatalog(fromLink = false) {
    if (dialog.hasAttribute("open")) return;
    fitKeyboard();
    window.visualViewport?.addEventListener("resize", fitKeyboard);
    closeMenu();
    category = "";
    query.value = "";
    render();
    if (typeof dialog.showModal === "function") dialog.showModal();
    else {
      dialog.setAttribute("role", "dialog");
      dialog.classList.add("settings-fallback");
      dialog.setAttribute("open", "");
      close.focus();
    }
    if (!fromLink && window.matchMedia("(pointer:fine)").matches) query.focus();
    else title.focus({preventScroll:true});
  }
  window.openStationSettings = () => openCatalog(true);
  window.addEventListener("hashchange", () => {
    if (location.hash === "#settings") openCatalog(true);
    else if (dialog.hasAttribute("open")) closeCatalog();
  });
  if (window.settingsLinkPending && location.hash === "#settings") openCatalog(true);
  launcher.addEventListener("click", () => openCatalog());
  $("openSettingsCatalog")?.addEventListener("click", () => openCatalog());
  back.addEventListener("click", () => {
    const key = category;
    category = "";
    render();
    results.querySelector('[data-group="' + key + '"]')?.focus();
  });
  query.addEventListener("input", render);
  close.addEventListener("click", closeCatalog);
  dialog.addEventListener("click", event => {
    if (event.target !== dialog) return;
    const rect = dialog.getBoundingClientRect();
    if (event.clientX < rect.left || event.clientX > rect.right ||
        event.clientY < rect.top || event.clientY > rect.bottom) closeCatalog();
  });
  dialog.addEventListener("keydown", event => {
    if (event.isComposing) return;
    const current = event.target;
    if (event.key === "Escape") {
      event.preventDefault();
      if (!back.hidden) back.click();
      else closeCatalog();
    } else if (event.key === "Enter" && current === query) {
      event.preventDefault();
      results.firstElementChild?.click();
    } else if (event.key === "ArrowDown" || event.key === "ArrowUp") {
      event.preventDefault();
      const down = event.key === "ArrowDown";
      const next = !results.contains(current) ? (down ? results.firstElementChild : results.lastElementChild) :
        (down ? current.nextElementSibling : current.previousElementSibling);
      (next || query).focus();
    }
  });
})();
