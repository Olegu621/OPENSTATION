//! Only static markup here. All device/user strings, including SSIDs, are set
//! through textContent or value and never interpreted as HTML.
use crate::model::Stage;

pub const SHELL: &str = r#"
<section id="shell" aria-labelledby="heading" role="dialog" aria-modal="true" tabindex="-1">
  <header id="head">
    <div class="brand"><img id="brand" alt="" width="42" height="42">OpenStation</div>
    <div class="steps" id="steps" aria-label="Ход настройки">
      <span></span><span></span><span></span><span></span><span></span><span></span>
    </div>
    <button id="leave" data-do="close" class="link" hidden>Закрыть</button>
  </header>
  <main>
    <div class="visual" aria-hidden="true">
      <canvas width="1" height="1" id="art"></canvas>
      <img id="mark" alt="" hidden>
    </div>
    <article>
      <div id="copy">
        <p id="kicker"></p>
        <h1 tabindex="-1" id="heading"></h1>
        <div id="content"></div>
        <div id="feedback" aria-live="polite" role="status" hidden></div>
        <div id="lost" aria-live="polite" hidden>Восстанавливаем связь со станцией…</div>
      </div>
    </article>
  </main>
</section>
"#;
pub fn title(s: Stage) -> &'static str {
    match s {
        Stage::Waiting => "Подключаемся к станции",
        Stage::Welcome => "Добро пожаловать",
        Stage::Remote => "Подключите пульт",
        Stage::Network => "Сеть Wi-Fi",
        Stage::Update => "Обновляем станцию",
        Stage::Changes => "Обновление установлено",
        Stage::Panel => "Панель открыта",
        Stage::Assistant => "Голосовой ассистент",
        Stage::Music => "Музыка",
        Stage::Ready => "Станция настроена",
        Stage::Done => "Всё готово",
    }
}
pub fn body(s: Stage) -> &'static str {
    match s {
        Stage::Waiting => r#"<p>Загружаем настройки. Это займёт несколько секунд.</p>"#,
        Stage::Welcome => r#"<p>OpenStation установлен</p>"#,
        Stage::Remote => {
            r#"
            <p>Поднесите пульт к станции. Зажмите <strong>«Домой»</strong> и <strong>«Громкость −»</strong> вместе на 5 секунд.</p>
            <div class="actions">
              <button data-do="pair" class="primary" id="pair">Найти пульт</button>
              <button data-do="phone">Продолжить с телефона</button>
            </div>"#
        }
        Stage::Network => {
            r#"
          <div id="chooser">
            <p id="wifi-instructions"></p>
            <button data-do="network" class="primary" id="online" hidden>Продолжить с этой сетью</button>
            <div class="networks" role="group" aria-label="Доступные сети" id="networks"></div>
            <div class="actions links">
              <button class="link" id="scan" data-do="scan">Обновить список</button>
              <button class="link" data-do="hidden">Скрытая сеть</button>
            </div>
          </div>
          <form id="wifi" autocomplete="off" hidden>
            <h2 id="ssid"></h2>
            <label id="hidden-name" hidden>Название сети
              <input id="ssid-input" maxlength="32" autocomplete="off" autocapitalize="off" spellcheck="false">
            </label>
            <label id="wifi-password">Пароль
              <input id="pass" type="password" maxlength="128" autocomplete="new-password" autocapitalize="off">
            </label>
            <label class="show-pass" id="wifi-show"><input type="checkbox" id="reveal">Показать пароль</label>
            <p class="note" id="hidden-tip" hidden>Для открытой сети оставьте пароль пустым.</p>
            <div class="actions">
              <button class="primary" type="submit" id="connect" data-do="connect">Подключиться</button>
              <button data-do="cancel" type="button">Другие сети</button>
            </div>
          </form>"#
        }
        Stage::Update => {
            r#"
            <h2><span id="up-phase" aria-live="polite"></span><span id="up-detail"></span></h2>
            <progress hidden max="100" value="0" id="progress" aria-label="Ход обновления"></progress>
            <p id="up-advice">Оставьте станцию включённой. После перезагрузки настройка продолжится сама.</p>
            <div class="actions">
              <button data-do="resume_boot" class="primary" id="resume-boot" hidden>Перезагрузить станцию</button>
              <button data-do="retry" class="primary" id="retry" hidden>Повторить сейчас</button>
              <button data-do="wifi" id="wifi-change" hidden>Сменить сеть</button>
              <button data-do="defer_update" id="defer-update" hidden>Обновить позже</button>
            </div>"#
        }
        Stage::Changes => {
            r#"
            <p class="release" id="notes"></p>
            <div class="actions">
              <button data-do="skip_changes" class="primary">Продолжить</button>
              <span class="time" id="counter"></span>
            </div>"#
        }
        Stage::Panel => {
            r#"<p>Синхронизируем настройку со станцией…</p>
            <div class="actions" id="join-controls" hidden>
              <button data-do="join" class="primary">Продолжить</button>
              <button data-do="wifi">Сменить сеть</button>
            </div>"#
        }
        Stage::Assistant => {
            r#"
            <div id="configured" hidden>
              <p>Модель уже подключена. Её можно сменить в любое время.</p>
              <div class="actions">
                <button data-do="assistant" class="primary">Продолжить</button>
                <button data-do="change">Сменить модель</button>
              </div>
            </div>
            <form id="assistant-form" autocomplete="off">
              <label>Модель
                <select id="provider">
                  <option value="gemini">Google Gemini</option>
                  <option value="openai">OpenAI Realtime</option>
                  <option value="pc">Модель на домашнем ПК</option>
                  <option value="other">Другой сервис по API</option>
                </select>
              </label>
              <label id="address-field" hidden><span id="address-label">Адрес сервера</span>
                <input id="address" type="text" inputmode="url" autocomplete="off" autocapitalize="off" spellcheck="false" maxlength="512">
              </label>
              <label id="model-field" hidden>Название модели
                <input id="model" type="text" autocomplete="off" autocapitalize="off" spellcheck="false" maxlength="128">
              </label>
              <label id="key-field">Ключ API
                <input id="key" type="password" maxlength="4096" autocomplete="new-password" autocapitalize="off" spellcheck="false" placeholder="Вставьте ключ">
              </label>
              <p class="note" id="tip"></p>
              <div class="actions">
                <button data-do="save" id="save" type="submit" class="primary">Сохранить</button>
                <button data-do="skip_assistant" type="button">Настроить позже</button>
              </div>
            </form>"#
        }
        Stage::Music => {
            r#"
            <p id="music-hint">Войдите в Яндекс Музыку или выберите радио без подписки. Плеер можно сменить в настройках.</p>
            <div id="music-code" hidden>
              <p>Введите код на странице <a href="https://ya.ru/device" target="_blank" rel="noopener noreferrer">ya.ru/device</a> и подтвердите вход.</p>
              <div class="code" id="pin"></div>
              <p class="note" aria-live="polite">Ждём подтверждения…</p>
            </div>
            <div class="actions">
              <button data-do="music" id="accept-music" hidden class="primary">Продолжить</button>
              <button data-do="login" id="login" class="primary">Войти в Яндекс Музыку</button>
              <button data-do="radio" id="radio">Выбрать радио</button>
            </div>"#
        }
        Stage::Ready => {
            r#"<div class="actions"><button data-do="start" class="primary">Начать</button></div>"#
        }
        Stage::Done => "",
    }
}
