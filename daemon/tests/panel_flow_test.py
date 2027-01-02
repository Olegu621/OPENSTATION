"""Offline panel smoke tests. Run with Python 3 and playwright + Chromium.
PLAYWRIGHT_CHROMIUM_EXECUTABLE can point to an existing browser. No station needed.
"""
import json
import os
from pathlib import Path
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright

UI = Path(__file__).resolve().parents[1] / "web_ui"
HOST = "station.invalid"
BASE = "http://" + HOST


class Panel:
    def __init__(self, browser, width, height, model="max", other_build=False):
        self.calls = []
        self.errors = []
        self.offline = False
        self.fail_config = False
        self.ignore_config = False
        self.yiot = None
        self.yiot_error = None
        self.reject_device = False
        self.hdmi = {"ok": True, "current": "1080p50hz", "modes": ["480i60hz", "1080p50hz", "1080p60hz"]}
        self.status = {
            "platform": model, "version": "2.0.40", "firmwareVersion": "2.0.40",
            "ip": "192.0.2.1", "hostname": "station-test", "hasAndroid": model != "midi",
            "config": {
                "setupCompleted": True, "audio": {"outputRoute": "hdmi", "eqPreset": "custom"},
                "assistant": {"enabled": False, "agentMode": False, "name": "Пятница",
                              "wakeWordEnabled": False, "mode": "local", "routing": "local"},
                "ledRing": {"mode": "off", "color": "#239888", "autoBrightness": False},
                "input": {"actionShort": "play_pause"}, "mqtt": {}, "led": {}, "bluetooth": {}
            },
            "music": {"hasAuth": False}, "audio": {"volumePercent": 35},
            "hardware": {}, "bluetooth": {}, "assistant": {}, "mqtt": {}, "ota": {},
            "timers": [], "alarms": [], "apps": [], "plugins": [], "devices": []
        }
        if other_build:
            self.status["ota"].update(installedVersion="2.0.40", latestVersion="2.0.40",
                                      updateAvailable=True, state="available", changedComponents=["launcher"])
        ctx = browser.new_context(viewport={"width": width, "height": height},
                                  has_touch=True, is_mobile=width < 700, locale="ru",
                                  service_workers="block")
        ctx.route("**/*", self.route)
        # Simulate the HTTP fallback without attempting to open a real socket.
        ctx.add_init_script("""window.WebSocket = class {
            static OPEN=1; readyState=0; send(){} close(){}
            constructor(){ window.testSocket=this; }
        };""")
        self.page = ctx.new_page()
        self.page.set_default_timeout(5000)
        self.page.on("pageerror", lambda error: self.errors.append(str(error)))
        self.page.goto(BASE + "/")
        self.page.wait_for_function("() => document.body.classList.contains('no-track')")
        self.page.wait_for_timeout(200)
        assert not self.errors, self.errors

    def route(self, route):
        req = route.request
        url = urlsplit(req.url)
        path = url.path
        if url.hostname != HOST:
            return route.abort()
        if path.startswith("/api/"):
            post = req.method == "POST"
            body = req.post_data_json if post else {}
            if post:
                self.calls.append((path, body))
            if path == "/api/display/modes":
                return route.fulfill(json=self.hdmi)
            if path == "/api/display/mode" and post and body == {"rememberCurrent": True}:
                self.hdmi["savedMode"] = self.hdmi["current"]
                return route.fulfill(json={"ok": True, "saved": True, "appliedNow": True})
            if path == "/api/display/mode" and post and body == {"forgetMode": True}:
                self.hdmi.pop("savedMode", None)
                return route.fulfill(json={"ok": True, "saved": False})
            if path == "/api/display/mode" and post and body.get("mode") in self.hdmi["modes"]:
                self.hdmi["current"] = body["mode"]
                if "color" in body:
                    assert body["color"] in self.hdmi["colorFormats"]
                    self.hdmi["color"] = body["color"]
                return route.fulfill(json={"ok": True, "appliedNow": True, "activeMode": body["mode"]})
            if path.startswith("/api/yandex-iot/") and self.yiot is not None:
                if path.endswith("/status"):
                    assert url.query == "manage=1"
                    if self.yiot_error:
                        return route.fulfill(status=self.yiot_error, json={"ok": False, "error": "Ошибка проверки"})
                    return route.fulfill(json=self.yiot)
                if path.endswith("/config"):
                    self.yiot["enabled"] = body["enabled"]
                    return route.fulfill(json=self.yiot)
                if path.endswith("/device"):
                    if self.reject_device:
                        return route.fulfill(status=503, json={"ok": False, "error":"Ошибка записи"})
                    item = next(d for d in self.yiot["devices"] if d["id"] == body["deviceId"])
                    item["enabledForStation"] = body["enabledForStation"]
                    return route.fulfill(json={"ok": True, **body})
                if path.endswith("/action") and "deviceId" in body:
                    item = next(d for d in self.yiot["devices"] if d["id"] == body["deviceId"])
                    item[body["instance"]] = body["value"]
                    return route.fulfill(json={"ok": True})
            if path == "/api/audio/volume" and post:
                self.status["audio"]["volumePercent"] = body["percent"]
                return route.fulfill(json={"ok": True, **self.status["audio"]})
            if path == "/api/music/provider":
                names = ["yandex", "radio", "spotify", "soundcloud", "tidal"]
                return route.fulfill(json={"provider": body.get("provider", "yandex"),
                                           "services": [{"name": i.title(), "id": i} for i in names]})
            if path == "/api/setup/complete":
                self.status["config"]["setupCompleted"] = True
            if path == "/api/config" and post:
                if self.fail_config:
                    return route.fulfill(status=503, json={"ok": False})
                if self.ignore_config:
                    return route.fulfill(json=self.status)
                for group, values in body.items():
                    if isinstance(values, dict):
                        self.status["config"].setdefault(group, {}).update(values)
                    else:
                        self.status["config"][group] = values
            if path.endswith("/oauth/start"):
                if self.offline:
                    return route.fulfill(status=502, json={"reason": "network"})
                return route.fulfill(json={"device_code": "fixture", "user_code": "TEST 1234",
                                           "interval": 5, "expires_in": 120})
            if path.endswith("/oauth/poll"):
                return route.fulfill(json={"status": "pending"})
            if path.startswith("/api/remote/"):
                return route.fulfill(json={"ok": True})
            if post and path not in ["/api/config", "/api/setup/complete"]:
                return route.fulfill(status=403, json={"ok": False})
            return route.fulfill(json=self.status)

        asset = (UI / (path.strip("/") or "index.html")).resolve()
        if UI not in asset.parents or not asset.is_file():
            return route.fulfill(status=404, body="")
        mime = {".js": "application/javascript", ".css": "text/css",
                ".html": "text/html", ".svg": "image/svg+xml"}.get(asset.suffix)
        return route.fulfill(path=asset, content_type=mime)

    def close(self):
        self.page.context.close()
        assert not self.errors, self.errors

    def writes(self, suffix):
        return [body for path, body in self.calls if path == "/api/" + suffix]

    def wizard(self, step):
        p = self.page
        if not p.locator("#wizardModal").is_visible():
            p.locator("#quickMenu summary").click()
            p.locator("#btnOpenWizard").click()
        if p.locator("#wizJump").is_visible():
            p.select_option("#wizJump", str(step))
        else:
            p.locator(f'#wizStepsNav [data-step="{step}"]').click()
        p.locator(f"#wizStep{step}").wait_for()
        assert p.locator(".setup-pane:visible").count() == 1
        assert p.locator("#wizBody").evaluate("(e) => e.scrollWidth <= e.clientWidth+1")
        for selector in ("#btnWizClose", "#btnWizPrev" if step > 1 else "#btnWizSkip",
                         "#btnWizNext" if step < 7 else "#btnWizFinish"):
            assert p.locator(selector).evaluate("""e => {
                const b=e.getBoundingClientRect();
                return b.top>=0 && b.bottom<=innerHeight+1 && b.left>=0 && b.right<=innerWidth+1 &&
                  e.contains(document.elementFromPoint(b.x+b.width/2,b.y+b.height/2));
            }"""), (selector, step)
        assert not self.errors, self.errors

    def finish(self):
        self.page.locator("#btnWizFinish").click()
        self.page.locator("#wizardModal").wait_for(state="hidden")

    def navigate(self, tab):
        button = self.page.locator(f'.tab[data-tab="{tab}"]:visible').first
        if button.count():
            button.click()
        else:
            title = self.page.locator(f'#tabNav [data-tab="{tab}"]').get_attribute("data-title")
            self.page.locator("#dashMore").click()
            self.page.locator("#moreButtons button").filter(has_text=title).click()
        self.page.locator("#tab-" + tab).wait_for()


def desktop_navigation(browser):
    ui = Panel(browser, 1280, 720)
    p = ui.page
    ui.navigate("overview")
    p.locator('#dashGrid [data-target="tmKind"]').click()
    p.locator("#tab-timers.active #tmMin").wait_for()
    assert "Пятница, поставь таймер" in p.locator("#tmVoiceHint").inner_text()
    p.locator("#tmKind [data-kind=alarm]").click()
    assert "Пятница, разбуди меня" in p.locator("#tmVoiceHint").inner_text()
    p.locator("#alLabel").fill("На работу")
    # The same form follows the layout. Resizing should not duplicate it,
    # drop a draft, start a timer or navigate back to the dashboard.
    for width, height, tab in [(390, 844, "music"), (1440, 900, "timers")]:
        p.set_viewport_size(dict(width=width, height=height))
        field = p.locator(f"#tab-{tab}.active #alLabel")
        field.wait_for()
        assert field.input_value() == "На работу"
        assert p.locator("#timersCard").count() == 1
        assert p.locator("#showTimers").is_visible() == (tab == "music")
        field.focus()
    p.reload()
    p.locator("#tab-timers.active").wait_for()
    ui.navigate("overview")
    p.keyboard.press("Control+K")
    p.locator("#settingsQuery").fill("будильник")
    p.locator("#settingsResults").get_by_role("button", name="Будильник Таймеры и будильники", exact=True).click()
    p.locator("#tab-timers.active #alLabel").wait_for()
    p.locator("#alLabel").press("Control+K")
    assert not p.locator("#settingsFinder").is_visible()
    for width, height in [(1920, 1080), (1280, 720), (768, 720)]:
        p.set_viewport_size(dict(width=width, height=height))
        for tab, controls in [
            ("system", ("sysAutoDns", "settingsBackup")),
            ("alice", ("captureMode", "newMemoryNote")),
            ("home", ("haLocalCard", "tuyaCard")),
            ("sound", ("eqPreset",))
        ]:
            ui.navigate(tab)
            assert p.evaluate("document.documentElement.scrollWidth <= innerWidth+1"), (tab, width)
            for control in controls:
                p.locator(f'.panel.active .section-links button[aria-controls="{control}"]').click()
                # Include the target's visible label, even when navigation wraps.
                p.wait_for_function("""id => {
                    const target = document.getElementById(id);
                    const row = target.closest('.form-row') || target;
                    const nav = target.closest('.panel').querySelector('.section-links');
                    const box = row.getBoundingClientRect();
                    return target.getClientRects().length && box.top >= nav.getBoundingClientRect().bottom
                        && box.top < innerHeight;
                }""", arg=control)
    assert not ui.writes("config") and not ui.writes("config/reset") and not ui.writes("ota/install"), ui.calls
    p.emulate_media(reduced_motion="reduce")
    ui.navigate("overview")
    assert p.locator("#tab-overview").evaluate("e => getComputedStyle(e).animationName === 'none'")
    ui.close()

    ui = Panel(browser, 1280, 720, "midi")
    for tab, target in [("system", "sysAutoDns"), ("alice", "captureMode"), ("home", "haLocalCard")]:
        ui.navigate(tab)
        assert not ui.page.locator(f'.panel.active button[aria-controls="{target}"]').is_visible()
    ui.close()
    print("OK desktop sections, keyboard navigation and timer drafts")


def phone_entry(browser):
    for model in ("one", "max"):
        ui = Panel(browser, 390, 844, model)
        p = ui.page
        # Older status payloads need not describe the LED ring. Other cards
        # still have to reflect the saved settings, including a non-default pause.
        del ui.status["config"]["ledRing"]
        ui.status["config"]["assistant"]["followUpSec"] = 20
        if model == "max":
            ui.status["ota"] = {"state": "checking", "busy": True}
        p.goto(BASE + "/?from=tv#wizard/2")
        p.locator("#wizStep2").wait_for()
        assert p.locator("#wizJump").input_value() == "2"
        ui.wizard(7)
        assert p.locator("#wizReview3").inner_text() == (
            "Проверка обновлений" if model == "max" else "Версия 2.0.40")
        p.locator("#wizReview1").click()
        p.locator("#wizStep1").wait_for()
        p.locator("#btnWizUsePhone").click()
        p.locator("#tab-remote").wait_for()
        assert p.locator("#wizardModal").is_hidden() and "#" not in p.url
        ui.navigate("alice")
        assert p.locator("#astFollowUp").input_value() == "20"
        assert p.locator('#followUpChoices [aria-pressed=true]').get_attribute("data-seconds") == "20"
        assert not ui.writes("config") and not ui.writes("setup/complete")
        ui.close()
        print("OK phone entry, partial configuration", model)


def connected_remote(browser):
    ui = Panel(browser, 390, 844)
    p = ui.page
    ui.status["bluetooth"] = {"remoteConnected":True, "remoteBonded":True, "remoteBattery":64}
    p.reload()
    ui.wizard(1)
    assert "64%" in p.locator("#wizHeading1").inner_text()
    assert p.locator("#btnWizPairBle").is_hidden()
    p.locator("#btnWizReview").click()
    p.locator("#wizStep7").wait_for()
    assert p.locator("#wizReview1").inner_text() == "Подключён"
    p.locator("#btnWizPrev").click()
    p.locator("#wizStep1").wait_for()
    p.locator("#wizStep1 summary").click()
    p.locator("#btnWizReplaceRemote").click()
    assert p.locator("#btnWizPairBle").is_visible()
    assert not ui.calls, ui.calls
    ui.close()
    print("OK remote connected, review, back and manual pairing")


def wizard_flow(browser):
    for w, h, model in [(320, 568, "one"), (390, 844, "max"), (740, 330, "max"), (1280, 800, "max")]:
        ui = Panel(browser, w, h, model)
        p = ui.page
        for step in range(1, 8):
            ui.wizard(step)
            if step == 1:
                assert p.locator("#btnWizPairBle").is_visible() == (model == "max")
            if step == 5:
                assert p.locator('#wizAudioRoute [value=headphones]').count() == (model == "max")
                assert p.locator("#wizAudioRoute").input_value() == "hdmi"
        p.locator("#wizReview4").click()
        p.locator("#wizStep4").wait_for()
        assert not p.locator("#wizAgentStep2").is_checked()
        ui.wizard(7)
        ui.finish()
        assert not ui.writes("config"), ui.calls
        assert not ui.writes("remote/pair")
        assert ui.writes("setup/complete") == [{}]
        ui.close()
        print("OK wizard", w, h, model)


def changes_and_login(browser):
    ui = Panel(browser, 390, 844)
    p = ui.page
    ui.wizard(5)
    ui.fail_config = True
    p.select_option("#wizEqPreset", "rock")
    p.locator("#wizSaveStatus[data-phase=failed]").wait_for()
    ui.wizard(7)
    p.locator("#btnWizFinish").click()
    p.locator("#wizSaveStatus[data-phase=failed]").wait_for()
    assert p.locator("#wizardModal").is_visible() and not ui.writes("setup/complete")
    ui.fail_config = False
    ui.finish()
    assert ui.writes("config") == [{"audio": {"eqPreset": "rock"}}] * 3
    assert ui.writes("setup/complete") == [{}]
    ui.wizard(6)
    p.locator('#wizColorSwatches [data-color="#8b5cf6"]').click()
    p.locator("#wizSaveStatus[data-phase=saved]").wait_for()
    assert ui.writes("config")[-1] == {"ledRing": {"color": "#8b5cf6"}}
    p.keyboard.press("Escape")
    p.locator("#wizardModal").wait_for(state="hidden")
    ui.wizard(5)
    ui.offline = True
    p.locator("#btnWizYmCode").click()
    p.locator('#wizMusicCodeBox[data-state=error]').wait_for()
    ui.offline = False
    p.locator("#btnWizYmCode").click()
    p.locator("#wizMusicCodeBox .login-code").wait_for()
    assert p.locator("#wizMusicCodeBox .login-code").text_content() == "TEST 1234"
    p.locator("#btnWizClose").click()
    assert p.locator("#wizMusicCodeBox").is_hidden()
    assert not p.locator(".app").evaluate("(e) => e.inert")
    ui.navigate("music")
    p.locator("#btnMusicWebLogin").click()
    p.locator("#musicWebOAuthBox .login-code").wait_for()
    p.locator("#musicWebOAuthBox").get_by_text("Отменить").click()
    assert len(ui.writes("music/yandex/oauth/start")) == 3
    p.select_option("#musicSource", "radio")
    p.locator("#musicRadio").wait_for()
    p.select_option("#musicSource", "yandex")
    p.locator("#musicLoginCard").wait_for()
    ui.close()
    print("OK changes, retry, login and source picker")


def remote(browser):
    for w, h in ((320, 568), (390, 844), (760, 380), (1280, 800)):
        ui = Panel(browser, w, h)
        p = ui.page
        ui.navigate("remote")
        pad = p.locator(".dpad")
        pad.scroll_into_view_if_needed()
        box = pad.bounding_box()
        points = {"up": (.5, .15), "left": (.15, .5), "center": (.5, .5),
                  "right": (.85, .5), "down": (.5, .85)}
        for key, (x, y) in points.items():
            xx, yy = box["x"] + box["width"] * x, box["y"] + box["height"] * y
            hit = p.evaluate("([x,y])=>document.elementFromPoint(x,y)?.closest('[data-key]')?.dataset.key",
                             [xx, yy])
            assert hit == key, (w, key, hit, box)
            p.touchscreen.tap(xx, yy)
        p.wait_for_timeout(160)
        assert [x["action"] for x in ui.writes("remote/key")] == list(points), ui.calls
        if w == 390:
            p.mouse.move(xx, yy)
            p.mouse.down()
            p.wait_for_timeout(660)
            p.mouse.up()
            p.wait_for_timeout(200)
            held = ui.writes("remote/key")[5:]
            assert 2 <= len(held) <= 3 and all(c["action"] == "down" for c in held), held
            p.mouse.down()
            pad.locator("[data-key=down]").dispatch_event("pointercancel")
            p.mouse.move(2, 2)
            p.mouse.up()
            p.wait_for_timeout(500)
            assert ui.writes("remote/key")[5:] == held
            p.locator("[data-rmode=touchpad]").click()
            p.locator("#touchpadSurface").tap()
            p.wait_for_timeout(160)
            assert ui.writes("remote/mouse")[-1]["click"]
        ui.close()
        print("OK remote", w, h)


def settings_flow(browser):
    for w, h, model in [(320, 568, "one"), (390, 844, "max"), (1280, 800, "midi")]:
        ui = Panel(browser, w, h, model, other_build=True)
        p = ui.page
        ui.navigate("alice")
        p.locator('#tab-alice .section-links button').filter(has_text="Голос").click()
        pause = p.locator("#astFollowUp")
        assert pause.is_visible() and p.locator("#followUpControl").evaluate("e=>e.scrollWidth<=e.clientWidth+1")
        for value in (0, 20, 1, 30):
            with p.expect_response(lambda r: r.url.endswith("/api/config") and r.request.method == "POST"):
                if value in (0, 20):
                    p.locator(f'#followUpChoices [data-seconds="{value}"]').click()
                else:
                    pause.fill(str(value))
                    pause.press("Tab")
            p.locator("#followUpStatus").filter(has_text="Пауза сохранена").wait_for()
            assert ui.writes("config")[-1] == {"assistant": {"followUpSec": value}}, ui.calls
            assert pause.input_value() == str(value)
        pause.fill("65")
        pause.press("Tab")
        assert pause.input_value() == "30"
        assert len(ui.writes("config")) == 4
        ui.navigate("sound")
        assert p.locator("#tab-sound .section-links button").filter(has_text="Экран").is_visible() == (model == "max")
        p.locator("#tab-sound .section-links button").filter(has_text="Ночь").click()
        p.locator("#nightEnabled").wait_for()
        ui.navigate("system")
        for title, target in [("Время", "#sysTimezone"), ("Обновления", "#btnOtaCheck"), ("Сервис", "#healthRefresh")]:
            p.locator('#tab-system .section-links button').filter(has_text=title).click()
            p.locator(target).wait_for()
        assert not p.locator("#btnResetFactory").is_visible()
        assert "другая сборка" in p.locator("#otaStatusBanner").inner_text().lower()
        assert p.locator("#sysDnsChoice").evaluate("e=>e.closest('details').getBoundingClientRect().height>0") == (model != "midi")
        if model != "midi":
            p.locator("#sysAutoDns").evaluate("e=>e.closest('details').open=true")
            assert p.locator("#sysAutoDns").is_visible()
            assert p.locator("#btnTestDns").is_visible()
            assert p.locator("#sysDnsChoice").is_visible() == (model == "max")
            assert p.locator("#btnApplyDns").is_visible() == (model == "max")
            if model == "one":
                assert "Станция 1" in p.locator("#dnsCurrent").inner_text()
            p.locator("#sysAutoDns").evaluate("e=>e.closest('details').open=false")
        def decline(dialog):
            assert "Заменить сборку" in dialog.message, dialog.message
            dialog.dismiss()
        p.on("dialog", decline)
        p.locator("#btnOtaInstall").click()
        assert not ui.writes("ota/install")
        p.locator("#devHost").evaluate("e=>e.closest('details').open=true")
        p.locator("#devHost").fill("station-test-2")
        with p.expect_response(lambda r: r.url.endswith("/api/config") and r.request.method == "POST"):
            p.locator("#btnSaveAll").click()
        assert ui.writes("config")[-1] == {"deviceHostname": "station-test-2"}
        ui.navigate("home")
        assert p.locator("#sensorDisplay").evaluate("e=>!e.matches('.one-hide,.midi-hide')") == (model == "max")
        if model != "midi":
            ui.wizard(3)
            p.locator("#btnWizOtaInstall").click()
            assert not ui.writes("ota/install")
        assert not ui.writes("config/reset")
        ui.close()
        print("OK settings and follow-up", w, h, model)


def voice_barge_in(browser):
    for w, h, model in [(320, 568, "one"), (390, 844, "max"), (1280, 800, "midi"), (1366, 768, "max")]:
        ui = Panel(browser, w, h, model)
        p = ui.page
        mode = p.locator("#astVoiceBargeIn")
        hint = p.locator("#astVoiceBargeInHint")
        for level, value in [("simple", "full"), ("full", "commands"), ("simple", "off")]:
            p.locator("#quickMenu summary").click()
            p.locator(f'#quickMenu button[data-level="{level}"]').click()
            if p.locator("#quickMenu[open]").count():
                p.locator("#quickMenu summary").click()
            ui.navigate("alice")
            p.locator('#tab-alice .section-links button').filter(has_text="Отклик").click()
            mode.wait_for()
            assert mode.count() == 1 and mode.evaluate("e=> e.getBoundingClientRect().right <= innerWidth+1")
            with p.expect_response(lambda r: r.url.endswith("/api/config") and r.request.method == "POST"):
                mode.select_option(value)
            assert ui.writes("config")[-1] == {"assistant": {"voiceBargeInMode": value}}
            assert mode.input_value() == value
        p.reload()
        p.wait_for_function("() => document.body.classList.contains('no-track')")
        p.locator("#findSettings").click()
        p.locator("#settingsQuery").fill("перебивание")
        p.locator("#settingsResults button").filter(has_text="Как прервать ответ голосом").click()
        mode.wait_for()
        assert mode.input_value() == "off" and "не реагирует" in hint.inner_text()
        # A stale status with HTTP 200 must not leave the wrong choice visible.
        ui.ignore_config = True
        mode.select_option("full")
        hint.filter(has_text="не сохранено").wait_for()
        assert mode.input_value() == "off"
        assert len(ui.writes("config")) == 4
        ui.close()
        print("OK voice interruption", w, h, model)


def music_volume(browser):
    for w, h, model in ((320, 568, "one"), (390, 844, "max"), (1280, 800, "midi"), (1440, 900, "max")):
        ui = Panel(browser, w, h, model)
        p = ui.page
        dash = p.locator("#dashVol")
        dash.scroll_into_view_if_needed()
        rect = dash.bounding_box()
        p.touchscreen.tap(rect["x"] + rect["width"] - 3, rect["y"] + rect["height"] / 2)
        p.wait_for_timeout(140)
        assert not ui.writes("audio/volume") and dash.input_value() == "35"
        ui.navigate("music")
        if model != "midi":
            ui.status["music"].update(sourceType="yandex", title="Трек", artist="Артист",
                                      playing=True, hasAuth=True, positionMs=15000, durationMs=60000)
            p.evaluate("""data => testSocket.onmessage({data:JSON.stringify({type:"telemetry",data})})""", ui.status)
            p.locator("#musicMain .player #musicVol").wait_for()
        else:
            p.locator("#musicRadio #musicVol").wait_for()
        slider = p.locator("#musicVol")
        slider.scroll_into_view_if_needed()
        box = slider.bounding_box()
        row = p.locator("#musicVolumeBar")
        assert row.count() == 1 and row.evaluate("e => e.scrollWidth <= e.clientWidth+1")
        assert box["width"] >= 56 and 0 <= box["x"] < w, (w, box)
        assert slider.input_value() == "35"
        # A tap on the far end of the track must not send a volume change.
        p.touchscreen.tap(box["x"] + box["width"] - 3, box["y"] + box["height"] / 2)
        p.wait_for_timeout(140)
        assert not ui.writes("audio/volume")
        assert slider.input_value() == "35"
        # A vertical swipe starting on the thumb scrolls. A horizontal drag
        # starting there changes the volume without jumping to the first tap.
        touch = p.context.new_cdp_session(p)
        def swipe(dx, dy):
            slider.scroll_into_view_if_needed()
            bounds = slider.bounding_box()
            x = bounds["x"] + 10.5 + (bounds["width"] - 21) * 0.35
            y = bounds["y"] + bounds["height"] / 2
            for kind, step in (("touchStart", 0), ("touchMove", .55), ("touchMove", 1), ("touchEnd", 1)):
                points = [] if kind == "touchEnd" else [{"x":x+dx*step,"y":y+dy*step}]
                # Model a drag ending at rest. Back-to-back CDP events simulate
                # a fling and Chrome can consume the next tap to cancel it.
                if kind == "touchEnd":
                    p.wait_for_timeout(120)
                elif kind == "touchMove":
                    p.wait_for_timeout(55)
                touch.send("Input.dispatchTouchEvent", {"type":kind, "touchPoints":points})
            p.wait_for_timeout(200)
        swipe(3, -62)
        assert not ui.writes("audio/volume") and slider.input_value() == "35"
        swipe(29, -2)
        dragged = int(slider.input_value())
        assert 35 < dragged < 90 and ui.writes("audio/volume")[-1] == {"percent": dragged}
        assert p.locator("#dashVol").input_value() == str(dragged)
        with p.expect_response("**/api/audio/volume"):
            slider.evaluate("""e=>{ e.value='35'; e.dispatchEvent(new Event('input',{bubbles:true})); }""")
        touch.detach()
        for control, expected in (("musicLouder", 40), ("musicQuieter", 35),
                                  ("musicMute", 0), ("musicMute", 35)):
            with p.expect_response("**/api/audio/volume"):
                p.locator("#" + control).tap()
            assert ui.writes("audio/volume")[-1] == {"percent": expected}
            for other in ("musicVol", "sysVol", "dashVol", "volQuick"):
                assert p.locator("#" + other).input_value() == str(expected)
            assert p.locator("#musicPercent").text_content() == str(expected) + "%"
        with p.expect_response("**/api/audio/volume"):
            slider.press("ArrowRight")
        assert ui.writes("audio/volume")[-1] == {"percent": 36}
        p.locator("#musicPercent").click()
        p.locator("#volumeDialog").wait_for()
        p.keyboard.press("Escape")
        if model != "midi":
            if w < 700:
                p.select_option("#musicSource", "radio")
            else:
                p.locator('#musicProvider [data-provider="radio"]').click()
            p.locator("#musicRadio #musicVol").wait_for()
            assert slider.input_value() == "36"
            assert row.count() == 1
        ui.close()
        print("OK music volume, touch guard, steps, mute and sync", w, model)


def dashboard_playback(browser):
    for width, height in ((390, 844), (1440, 900)):
        ui = Panel(browser, width, height)
        p = ui.page
        def telemetry(**patch):
            ui.status["music"].update(patch)
            p.evaluate("""data => testSocket.onmessage({data:JSON.stringify({type:"telemetry",data})})""", ui.status)

        telemetry(sourceType="yandex", title="Трек", artist="Артист", hasAuth=True,
                  playing=True, positionMs=15000, durationMs=60000)
        track = p.locator(".dash-track input")
        track.wait_for()
        assert track.evaluate('e => getComputedStyle(e).backgroundImage.includes("25%")')
        track.focus()
        telemetry(positionMs=30000)
        assert track.input_value() == "500"
        track.evaluate("""e => {
            e.dispatchEvent(new PointerEvent("pointerdown"));
            e.value="750";
            e.dispatchEvent(new Event("input"));
        }""")
        telemetry(positionMs=31000)
        assert track.input_value() == "750"
        assert track.evaluate('e => getComputedStyle(e).backgroundImage.includes("75%")')
        track.dispatch_event("pointercancel")
        track.evaluate("e => delete e.dataset.seekHoldUntil")
        telemetry(positionMs=36000)
        assert track.input_value() == "600"
        assert p.locator("#musicMain [data-mini=seek]").input_value() == "600"
        telemetry(sourceType="external", externalPackage="org.test.player")
        assert track.is_disabled() and track.input_value() == "600"
        p.route("**/api/music/external/command", lambda r: r.fulfill(json={"ok": False, "code":"no_active_player"}))
        p.locator(".dash-controls [data-mini=play]").click()
        error = p.locator("#toast.err.show")
        error.wait_for()
        assert "Запустите трек" in error.inner_text()
        assert error.evaluate("e => e.getBoundingClientRect().left >= 0 && e.scrollWidth <= e.clientWidth+1")
        ui.close()
        print("OK dashboard playback", width)


def track_wave_from_search(browser):
    ui = Panel(browser, 390, 844)
    p = ui.page
    ui.status["music"]["hasAuth"] = True
    p.reload()
    ui.navigate("music")
    records = {"tracks":[dict(id="1",title="Song"),dict(id="2",title="Episode",metaType="podcast_episode")],
               "albums":[dict(id="3",title="Album")], "playlists":[dict(id="4",title="List",uid="u")]}
    p.route("**/api/music/ym_search", lambda r: r.fulfill(json=records))
    requests = []
    def listen(route):
        requests.append(route.request.post_data_json)
        route.fulfill(json={"ok":True})
    p.route("**/api/music/ym_play_exact", listen)
    for i, title in enumerate(["Song","Episode","Album","List"], start=1):
        p.evaluate("() => { musicSearchInput.value='test'; btnMusicFindList.click() }")
        row = p.locator("#ymSearchResults .ym-search-item").filter(has_text=title)
        row.wait_for(state="attached")
        with p.expect_response("**/api/music/ym_play_exact"):
            row.evaluate("el => el.click()")
        assert requests[-1]["id"] == str(i)
        assert requests[-1].get("trackWave",False) == (i == 1)
        assert "trackIds" not in requests[-1]
    assert len(requests)==4
    ui.close()
    print("OK search continuation for songs only")


def gemini_connection_status(browser):
    for w, h in [(320, 568), (390, 844), (1280, 800)]:
        ui = Panel(browser, w, h)
        ui.status["config"]["assistant"].update(
            mode="gemini", routing="live", enabled=True, geminiApiKeySet=True)
        ast = ui.status["assistant"]
        ast.update(lastRoute="live", diag=dict(provider="gemini", attempts=2, expiredSessions=1,
                                              readyMs=400, responses=1))
        p = ui.page
        p.reload()
        ui.navigate("alice")
        line = p.locator("#astRouteStatus")
        p.wait_for_function("() => document.querySelector('#astRouteStatus').textContent.includes('Сеанс восстановлен')")
        assert "Gemini Live" in line.text_content()
        ast["diag"].update(attempts=1, readyMs=2895, expiredSessions=0)
        p.evaluate("""data => testSocket.onmessage({data:JSON.stringify({type:"telemetry",data})})""", ui.status)
        p.wait_for_function("() => document.querySelector('#astRouteStatus').textContent.includes('2,9 с')")
        assert "Сеанс восстановлен" not in line.text_content()
        assert line.evaluate("el => el.scrollWidth <= el.clientWidth + 1")
        ast["diag"]["readyMs"] = 0
        p.evaluate("""data => testSocket.onmessage({data:JSON.stringify({type:"telemetry",data})})""", ui.status)
        p.wait_for_function("() => !document.querySelector('#astRouteStatus').textContent.includes('2,9 с')")
        assert line.text_content().endswith("Gemini Live")
        assert not ui.errors and not ui.writes("config")
        ui.close()
        print("OK Gemini retry, recovery and latency", w, h)


def gemini_free_tier(browser):
    for w,h in [(320,568),(390,844),(1280,800)]:
        ui = Panel(browser, w, h)
        ui.status["config"]["assistant"].update(mode="gemini", routing="live", enabled=True,
            geminiApiKeySet=True, geminiFallbackKeyCount=4, googleSearch=True,
            geminiModel="models/gemini-4-live", agentModel="unlisted")
        p = ui.page
        p.reload()
        ui.navigate("alice")
        calls = []
        response = dict(ok=False, code=1008, error="The Gemini API free tier is not available for this project.")
        def probe(route):
            calls.append(route.request.post_data_json)
            route.fulfill(json=response)
        p.route("**/api/assistant/test", probe)
        assert not p.locator("#astSearch,#astGeminiFallbackKeys").count()
        assert p.locator("#astFreeAgent").input_value() == "gemini-3.6-flash"
        assert p.locator("#astFreeLive").input_value() == "gemini-4-live"
        assert "отключены" in p.locator("#geminiKeyPoolHint").text_content()
        for kind,expected in [("", "бесплатный доступ"), ("free_tier_verification","Подтвердите проект")]:
            response["kind"] = kind
            p.locator("#btnTestAlice").click()
            p.wait_for_function("(s) => aliceTestResult.innerText.includes(s)", arg=expected)
            assert "billing" not in p.locator("#aliceTestResult").inner_text()
            assert p.evaluate("document.documentElement.scrollWidth <= window.innerWidth+1")
            assert calls[-1]["geminiModel"] == "gemini-4-live" and "geminiApiKey" not in calls[-1]
        assert len(calls)==2 and not ui.writes("config")
        response.update(ok=True,kind="",latencyMs=90)
        p.locator("#btnTestAlice").click()
        p.wait_for_function("() => aliceTestResult.innerText.includes('Связь работает')")
        ui.close()
        print("OK Gemini free-tier refusal, verification, explicit retry",w,h)


def assistant_connection(browser):
    for w, h, start in [(390, 844, "live"), (1280, 800, "chatgpt_oauth")]:
        ui = Panel(browser, w, h)
        ui.status["assistant"]["providers"] = [{"id": "gemini"}, {"id": "openai"}]
        cfg = ui.status["config"]["assistant"]
        cfg.update(mode="gemini", routing=start, enabled=True, listener="Test", openaiApiKeySet=True, openaiDelivery='natural')
        p = ui.page
        p.reload()
        ui.navigate("alice")
        choice = p.locator("#astMode")
        receipt = p.locator("#astSaveStatus")
        assert choice.input_value() == ("gemini" if start == "live" else start)
        assert not p.locator("#astRouting").count()
        if start == "live":
            assert p.locator("#astDeliveryRow").is_hidden()
        ui.ignore_config = True
        choice.select_option("openai")
        p.locator("#btnRetryAssistant").wait_for()
        assert "не подтвердила" in receipt.inner_text() and choice.input_value() == "openai"
        ui.ignore_config, ui.fail_config = False, True
        with p.expect_response(lambda r: r.url.endswith("/api/config") and r.status == 503):
            p.locator("#btnRetryAssistant").click()
        p.wait_for_function("() => astSaveStatus.dataset.phase === 'failed'")
        assert choice.input_value() == "openai"
        ui.fail_config = False
        p.locator("#btnRetryAssistant").click()
        p.wait_for_function("() => astSaveStatus.dataset.phase === 'saved'")
        assert "ChatGPT" in receipt.inner_text()
        assert ui.writes("config") == [{"assistant":{"mode":"openai","routing":"live"}}] * 3
        assert cfg["listener"] == "Test"
        p.locator("#astApiKey").fill("demo")
        p.locator("#btnSaveAssistantKey").click()
        p.wait_for_function("() => !astApiKey.value && astSaveStatus.dataset.phase === 'saved'")
        assert ui.writes("config")[-1] == {"assistant":{"mode":"openai","routing":"live","openaiApiKey":"demo"}}
        assert "Ключ сохранён" in receipt.inner_text()
        p.reload()
        ui.navigate("alice")
        assert choice.input_value() == "openai" and p.locator("#wizProvider").input_value() == "openai"
        assert p.locator("#astDeliveryRow").is_visible()
        p.select_option("#astDelivery", "expressive")
        p.wait_for_function("() => astDeliveryStatus.textContent.startsWith('Сохранено')")
        assert ui.writes("config")[-1] == {"assistant":{"openaiDelivery":"expressive"}}
        assert cfg["openaiDelivery"] == "expressive"
        p.locator("#astApiKey").fill("discard_on_change")
        choice.select_option("chatgpt_oauth")
        p.wait_for_function("() => astSaveStatus.dataset.phase === 'saved'")
        assert p.locator("#astKeyRow").is_hidden() and not p.locator("#astApiKey").input_value()
        assert ui.writes("config")[-1] == {"assistant":{"mode":"gemini","routing":"chatgpt_oauth"}}
        ui.wizard(4)
        provider = p.locator("#wizProvider")
        provider.evaluate("el => el.closest('details').open = true")
        assert provider.input_value() == "chatgpt_oauth"
        assert p.locator("#astDelivery").input_value() == "expressive"
        ui.fail_config = True
        provider.select_option("openai")
        p.wait_for_function("() => wizSaveStatus.dataset.phase === 'failed'")
        assert provider.input_value() == "openai" and choice.input_value() == "openai"
        ui.fail_config = False
        ui.wizard(7)
        ui.finish()
        assert ui.writes("config")[-1] == {"assistant":{"mode":"openai","enabled":True,"routing":"live"}}
        p.reload()
        ui.navigate("alice")
        assert choice.input_value() == "openai"
        ui.close()
        print("OK assistant retry, key, subscription, wizard and reload", w, h)


def quick_phrase_fallback(browser):
    ui = Panel(browser, 390, 844)
    p = ui.page
    rule = {"id": "pause", "action": "media_pause", "phrase": "поставь на паузу",
            "playingOnly": True, "enabled": True, "arg": ""}
    revision = "a1234567890abcde"
    plugin = {"id": "instant-commands", "enabled": True, "builtin": True, "name": "Быстрые фразы",
              "settingsSchema": [], "runtime": {"revision": revision, "enabled": True,
                                                "rules": [rule], "ruleLabels": ["Пауза"]}}
    ui.status["plugins"] = [plugin]
    writes = []
    def save(route):
        writes.append(route.request.post_data_json)
        route.fulfill(status=409, json={"error": "Список уже изменён"})
    p.route("**/plugin-panel.js*", lambda r: r.abort())
    p.route("**/api/plugins/settings", save)
    p.reload()
    p.locator("#instantVoiceMount .js-pl-open").evaluate("e => e.click()")
    form = p.locator("#plModalSettingsBox")
    phrase = form.locator("input[type=text]")
    assert phrase.input_value() == rule["phrase"]
    assert form.evaluate("e => e.scrollWidth <= e.clientWidth+1")
    phrase.fill("останови музыку")
    form.locator("input[type=checkbox]").evaluate("e => e.click()")
    button = p.locator("#btnPlSaveSettings")
    button.click()
    p.wait_for_function("() => !document.querySelector('#btnPlSaveSettings').disabled")
    assert writes == [{"id": plugin["id"], "settings": {"baseRevision": revision,
                       "rules": [dict(rule, phrase="останови музыку", enabled=False)]}}]
    assert phrase.input_value() == "останови музыку"
    assert phrase.is_editable()
    ui.close()
    print("OK mobile quick phrases without Wasm, revision conflict and draft")


def external_mcp(browser):
    for w, h in ((320, 640), (1280, 900)):
        ui = Panel(browser, w, h)
        p = ui.page
        servers, writes = [], []

        def endpoint(route):
            if route.request.method == "POST":
                body = route.request.post_data_json
                writes.append(body)
                if body["op"] == "add":
                    servers.append({"id": body["id"], "url": body["url"], "status": "checking",
                                    "allowed": [], "tools": []})
                elif body["op"] == "select":
                    servers[0]["allowed"] = body["allowed"]
                elif body["op"] == "remove":
                    servers.clear()
            elif servers:
                servers[0].update(status="ready", tools=["printer_status", "spoolman_inventory"])
            route.fulfill(json={"revision": str(len(writes)), "servers": servers})

        p.route("**/api/mcp", endpoint)
        ui.navigate("home")
        p.locator("#mcpCard > summary").click()
        p.fill("#mcpId", "qidi")
        p.fill("#mcpUrl", "http://192.0.2.10:8765/mcp")
        p.fill("#mcpKey", "test-bearer")
        p.click("#mcpSubmit")
        check = p.locator("#mcpList input").first
        check.wait_for()
        assert not check.is_checked() and not p.input_value("#mcpKey")
        assert writes == [{"op": "add", "revision": "0", "id": "qidi",
                           "url": "http://192.0.2.10:8765/mcp", "token": "test-bearer"}]
        check.check()
        p.locator("#mcpList button").first.click()
        p.locator("#mcpMessage").filter(has_text="Сохранено").wait_for()
        assert writes[-1] == {"op": "select", "id": "qidi", "revision": "1", "allowed": ["printer_status"]}
        assert check.is_checked() and not p.locator("#mcpList input").last.is_checked()
        assert p.evaluate("document.documentElement.scrollWidth <= innerWidth+1")
        p.once("dialog", lambda dialog: dialog.accept())
        p.locator("#mcpList .btn-danger").click()
        check.wait_for(state="detached")
        assert writes[-1] == {"op": "remove", "id": "qidi", "revision": "2"}
        assert not ui.writes("config")
        ui.close()
        print("OK external MCP", w)


def response_services(browser):
    for w, h, model in ((320, 568, "one"), (390, 844, "max"), (1280, 800, "max")):
        ui = Panel(browser, w, h, model)
        p = ui.page
        endpoint = "http://ha.local:8123"
        cfg = {"url": endpoint, "tokenSet": True, "responseServices": []}
        ui.status["config"]["homeAssistant"] = cfg
        service = "esphome.eso_p1_voltage_statistics"
        reads = []
        def catalog(route):
            reads.append(route.request.method)
            route.fulfill(json={"ok": True, "services": [
                {"id": service, "name": "Показания", "fields": {"phase": {"required": True}},
                 "description": "<img src=bad onerror=alert(1)>", "advertised": True},
                {"id": "bad.*", "name": "Запрещено"}]})
        p.route("**/api/ha/services", catalog)
        p.route("**/api/ha/states", lambda route: route.fulfill(json={"ok": True, "entities": []}))
        p.reload()
        ui.navigate("home")
        if not p.locator("#houseAssistant").evaluate("e => e.open"):
            p.locator("#houseAssistant > summary").click()
        p.locator("#haResponses > summary").click()
        entry = p.locator("#haResponseId")
        add = p.locator("#haResponseAdd")
        status = p.locator("#haResponseStatus")
        assert not reads
        entry.fill("esphome.*")
        add.click()
        status.filter(has_text="Введите точное имя").wait_for()
        assert not ui.writes("config")
        p.locator("#haResponseFind").click()
        pick = p.locator("#haResponsePick")
        pick.wait_for()
        assert pick.locator("option").count() == 2 and reads == ["GET"]
        pick.select_option(service)
        assert entry.input_value() == service
        assert "phase" in p.locator("#haResponseDetail").inner_text()
        assert not p.locator("#haResponseDetail img").count()
        add.click()
        status.filter(has_text="Сервис разрешён").wait_for()
        assert ui.writes("config") == [{"homeAssistant": {
            "responseServices": [service], "expectedUrl": endpoint, "expectedResponseServices": []
        }}]
        p.reload()
        ui.navigate("home")
        if not p.locator("#houseAssistant").evaluate("e => e.open"):
            p.locator("#houseAssistant > summary").click()
        p.locator("#haResponses > summary").click()
        remove = p.locator("#haResponseList button")
        remove.wait_for()
        help_option = p.locator("#haResponseList input[type=checkbox]")
        assert not help_option.is_checked()
        help_option.click()
        status.filter(has_text="Настройка справки сохранена").wait_for()
        assert help_option.is_checked()
        assert ui.writes("config")[-1]["homeAssistant"]["helpServices"] == [service]
        assert ui.writes("config")[-1]["homeAssistant"]["expectedHelpServices"] == []
        assert reads == ["GET"]
        assert p.evaluate("document.documentElement.scrollWidth <= innerWidth+1")
        ui.ignore_config = True
        remove.click()
        status.filter(has_text="не подтвердила").wait_for()
        assert remove.is_visible()
        ui.ignore_config = False
        remove.click()
        status.filter(has_text="отозвано").wait_for()
        assert remove.count() == 0
        assert ui.writes("config")[-1]["homeAssistant"]["responseServices"] == []
        assert ui.writes("config")[-1]["homeAssistant"]["helpServices"] == []
        assert not ui.writes("ha/service")
        ui.close()
        print("OK HA permission, discovery, retry, revoke", w, h, model)


def yandex_devices(browser):
    for w, h in [(320, 568), (390, 844), (1280, 800)]:
        ui = Panel(browser, w, h)
        ui.yiot = {
            "ok": True, "enabled": True, "tokenSet": True,
            "devices": [
                {"id":"lamp", "name":"Торшер у кресла", "room":"Гостиная", "type":"devices.types.light", "on":True,
                 "supportsOnOff":True, "supportsBrightness":True, "brightness":49, "enabledForStation":True},
                {"id":"fan", "name":"Вентилятор", "room":"Спальня", "on":False,
                 "supportsOnOff":True, "enabledForStation":True},
                {"id":"temp", "name":"Датчик температуры", "enabledForStation":False},
                {"id":"ac", "name":"Кондиционер", "room":"Спальня", "type":"devices.types.thermostat.ac",
                 "supportsTemp":True, "targetTemp":22, "enabledForStation":False}
            ],
            "scenarios":[{"id":"evening", "name":"Вечер"}]
        }
        p = ui.page
        p.reload()
        ui.navigate("home")
        p.locator('[aria-controls="yandexIotCard"]').first.click()
        rows = p.locator(".yiot-device")
        rows.first.wait_for()
        assert rows.count() == 4 and p.locator("#yiotScenesGroup").is_visible()
        assert p.locator("#yiotState").inner_text() == "Подключено"
        assert p.locator("#yiotCredentials").is_hidden() and p.locator("#yiotToken").is_hidden()
        assert p.locator(".yiot-room > summary").all_text_contents() == ["Гостиная", "Спальня", "Без комнаты"]
        assert p.locator(".yiot-room").nth(1).locator("h3").all_text_contents() == ["Вентилятор", "Кондиционер"]
        assert rows.first.locator(".yiot-power").get_attribute("aria-pressed") == "true"
        assert rows.last.locator(".yiot-power").count() == 0
        assert rows.first.locator('input[type="range"]').is_visible()
        assert p.locator("#yiotBadge").inner_text() == "Доступно 2 из 4"
        lamp = rows.first.locator('input[type="checkbox"]')
        assert lamp.is_hidden()
        p.locator("#btnYiotSettings").click()
        assert lamp.is_visible() and p.locator("#yiotToken").is_hidden()
        ui.reject_device = True
        lamp.click()
        p.wait_for_function("() => yiotStatusMsg.textContent.includes('Ошибка записи')")
        assert lamp.is_checked() and rows.first.locator("button").is_visible()
        ui.reject_device = False
        lamp.click()
        rows.first.locator("button").wait_for(state="hidden")
        assert not lamp.is_checked() and rows.first.locator("input[type=range]").is_hidden()
        assert rows.nth(1).locator("button").is_visible()
        assert p.locator("#yiotBadge").inner_text() == "Доступно 1 из 4"
        assert p.locator("#yiotState").inner_text() == "Подключено"
        assert not ui.writes("yandex-iot/action") and not ui.writes("yandex-iot/config")
        assert ui.writes("yandex-iot/device") == [{"deviceId":"lamp","enabledForStation":False}] * 2
        p.locator("#yiotEnabled").click()
        rows.first.wait_for(state="hidden")
        assert p.locator("#yiotState").inner_text() == "Отключено"
        assert "сохранён" in p.locator("#yiotDetail").inner_text()
        p.locator("#yiotEnabled").click()
        rows.first.wait_for()
        assert not lamp.is_checked()
        lamp.click()
        rows.first.locator("button").wait_for()
        assert ui.writes("yandex-iot/device")[-1] == {"deviceId":"lamp","enabledForStation":True}
        assert not ui.writes("yandex-iot/action")
        p.locator("#btnYiotSettings").click()
        p.locator(".yiot-room > summary").nth(1).click()
        rows.first.locator(".yiot-power").evaluate("el => { el.click(); el.click(); }")
        p.wait_for_function("() => document.querySelector('.yiot-power')?.getAttribute('aria-pressed') === 'false'")
        assert ui.writes("yandex-iot/action") == [{"deviceId":"lamp", "type":"devices.capabilities.on_off", "instance":"on", "value":False}]
        assert not p.locator(".yiot-room").nth(1).evaluate("el => el.open")
        # A partial response is not evidence that an account has zero devices.
        original = ui.yiot.pop("devices")
        p.locator("#btnYiotRefresh").click()
        p.wait_for_function("() => yiotState.textContent === 'Нет связи'")
        assert not rows.count()
        ui.yiot["devices"] = []
        p.locator("#btnYiotRefresh").click()
        p.wait_for_function("() => yiotState.textContent === 'Подключено'")
        assert "нет устройств" in p.locator("#yiotStatusMsg").inner_text()
        ui.yiot["devices"] = original
        for code, text in [(502, "Нет связи"), (401, "Нужен вход")]:
            ui.yiot_error = code
            p.locator("#btnYiotRefresh").click()
            p.wait_for_function("s => yiotState.textContent === s", arg=text)
            assert p.locator("#yiotError").is_visible() and not rows.count()
            assert p.locator("#btnYiotRefresh span").is_visible()
            assert p.locator("#yiotToken").is_visible() == (code == 401)
        ui.yiot_error = None
        ui.yiot["devices"] = []
        p.locator("#btnYiotRefresh").click()
        p.wait_for_function("() => yiotState.textContent === 'Подключено'")
        assert p.locator("#yiotToken").is_hidden() and p.locator("#yiotError").is_hidden()
        assert "нет устройств" in p.locator("#yiotStatusMsg").inner_text()
        assert p.locator("#yandexIotCard").evaluate("el => el.scrollWidth <= el.clientWidth + 1")
        ui.close()
        print("OK Yandex device access, retry and restore", w, h)


def ring_and_volume(browser):
    ui = Panel(browser, 390, 844)
    p = ui.page
    ui.navigate("sound")
    ring = p.locator("#ringSleepOff")
    with p.expect_response(lambda r: r.url.endswith("/api/config") and r.request.method == "POST"):
        ring.check()
    assert ui.writes("config") == [{"ledRing": {"sleepOff": True}}]
    p.reload()
    ui.navigate("sound")
    assert ring.is_checked()
    assert ui.status["config"]["ledRing"]["mode"] == "off"
    ui.navigate("remote")
    icon = p.locator('.remote-console [data-key="mute"]')
    assert icon.locator(".sound-waves").is_visible() and icon.locator(".sound-off").is_hidden()
    ui.status["audio"]["volumePercent"] = 0
    p.reload()
    ui.navigate("remote")
    assert icon.locator(".sound-waves").is_hidden() and icon.locator(".sound-off").is_visible()
    ui.close()
    print("OK sleep setting survives refresh, speaker icon matches volume")


def hdmi_modes(browser):
    for width in (320, 390, 1280):
        ui = Panel(browser, width, 800)
        p = ui.page
        ui.navigate("system")
        p.locator('[aria-controls="hdmiDisplayCard"]').first.click()
        sel, apply = p.locator("#hdmiDisplayMode"), p.locator("#btnHdmiModeApply")
        hint = p.locator("#hdmiDisplayHint")
        p.wait_for_function("() => document.querySelector('#hdmiDisplayMode').value === '1080p50hz'")
        assert apply.is_disabled() and "нет 4K" in hint.inner_text()
        ui.navigate("remote")
        ui.hdmi.update(modes=["1080p50hz", "2160p30hz", "2160p60hz420", "smpte24hz", "3840x2160p50hz"],
                       colorFormats=["420,12bit", "rgb,8bit"])
        ui.navigate("system")
        p.wait_for_function("() => document.querySelector('#hdmiDisplayHint').textContent.includes('до 60 Гц')")
        assert sel.locator("option").first.inner_text() == "4K UHD · 60 Гц · 4:2:0"
        assert not ui.writes("display/mode")
        color = p.locator("#hdmiColorFormat")
        assert color.input_value() == "" and apply.is_disabled()
        sel.select_option("2160p60hz420")
        assert apply.is_enabled()
        with p.expect_response(lambda r: r.url.endswith("/api/display/modes")):
            apply.click()
        p.wait_for_function("() => document.querySelector('#hdmiDisplayBadge').textContent.includes('4K UHD')")
        assert apply.is_disabled() and ui.writes("display/mode") == [{"mode": "2160p60hz420"}]
        color.select_option("rgb,8bit")
        with p.expect_response(lambda r: r.url.endswith("/api/display/modes")):
            apply.click()
        p.wait_for_function("() => !document.querySelector('#hdmiColorFormat').disabled")
        assert ui.writes("display/mode")[-1] == {"mode":"2160p60hz420", "color":"rgb,8bit"}
        assert color.input_value() == "rgb,8bit" and apply.is_disabled()
        pin = p.locator("#btnHdmiRemember")
        assert pin.is_hidden()
        ui.hdmi.update(current="1080i50hz", modes=["1080i50hz", "1080p60hz"], canRememberMode=True)
        p.locator("#btnHdmiModeRefresh").click()
        pin.wait_for(state="visible")
        assert pin.inner_text() == "Запомнить текущий"
        sel.select_option("1080p60hz")
        assert pin.is_disabled()
        sel.select_option("1080i50hz")
        pin.click()
        p.wait_for_function("() => document.querySelector('#btnHdmiRemember').dataset.action === 'forget'")
        assert ui.writes("display/mode")[-1] == {"rememberCurrent": True}
        assert "1080i50hz" in p.locator("#hdmiRememberHint").inner_text()
        assert p.evaluate("document.documentElement.scrollWidth <= innerWidth")
        pin.click()
        p.wait_for_function("() => document.querySelector('#btnHdmiRemember').dataset.action === 'save'")
        assert ui.writes("display/mode")[-1] == {"forgetMode": True}
        for update, expected in [({"modes": ["1080p60hz"], "edid4k": True}, "драйвер"),
                                 ({"connected": False}, "Подключите телевизор")]:
            ui.hdmi.update(update)
            p.locator("#btnHdmiModeRefresh").click()
            p.wait_for_function("s => document.querySelector('#hdmiDisplayHint').textContent.includes(s)", arg=expected)
            assert apply.is_disabled()
        assert sel.is_disabled()
        assert p.evaluate("document.documentElement.scrollWidth <= innerWidth")
        ui.close()
    print("OK HDMI reconnect, refresh, explicit mode, exact 4:2:0, fallback and unplug")


def dsp_output(browser):
    for width in (320, 390, 1280):
        ui = Panel(browser, width, 820)
        p = ui.page
        dsp = {
            "id": "dsp", "uiMode": "dsp", "enabled": True, "name": "DSP Audio Studio",
            "settings": {"preset": "stock", "eq16Enabled": True, "eq16Bands": [0] * 16},
            "runtime": {"ti": True, "stages": 2, "dspStatus": "applied", "dspRevision": 30,
                        "androidBackend": "DynamicsProcessing · 16 полос", "postEqBands": 16,
                        "eq16Backend": "Android · 16 полос"}
        }
        rt = dsp["runtime"]
        reads, writes = [], []

        def response(route):
            path = urlsplit(route.request.url).path
            if path == "/api/plugins":
                return route.fulfill(json={"plugins": [dsp]})
            if path == "/api/plugins/settings":
                edits = route.request.post_data_json["settings"]
                writes.append(edits)
                dsp["settings"].update(edits)
                rt.update(dspRevision=rt["dspRevision"] + 1, dspStatus="pending",
                          androidBackend="Применяем профиль", eq16Backend="Нет подтверждения")
                return route.fulfill(json={"ok": True, "plugin": dsp})
            if path == "/api/plugins/dsp/status":
                assert route.request.method == "GET"
                reads.append(rt["dspRevision"])
                # A stale receipt must not overwrite the edit still in focus.
                version = rt["dspRevision"]
                return route.fulfill(json={
                    "enabled": True, "preset": "custom", "dspStatus": "applied",
                    "dspRevision": version - 1 if version <= 31 else version,
                    "stages": 2, "postEqBands": 6, "eq16Backend": "Android · сведено в 6 полос",
                    "androidBackend": "DynamicsProcessing · 6 полос"})
            return route.fallback()

        p.route(BASE + "/api/plugins**", response)
        p.locator("#quickMenu summary").click()
        p.locator('#quickMenu button[data-level="full"]').click()
        if p.locator("#quickMenu[open]").count():
            p.locator("#quickMenu summary").click()
        ui.navigate("sound")
        p.evaluate("window.osPlugins.refresh()")
        fold = p.locator("#dspStudioFold")
        if not fold.evaluate("el => el.open"):
            fold.locator("summary").click()
        card = fold.locator(".dsp-studio-card")
        tag = card.locator(".js-dsp-sw-tag")
        eq = card.locator(".js-f64-eq16")
        note = card.locator(".js-dsp-output-note")
        tag.wait_for()
        assert "Исходный" in tag.inner_text() and "ok" not in tag.get_attribute("class").split()
        assert eq.text_content() == "выкл"
        dsp["settings"]["preset"] = "custom"
        p.evaluate("window.osPlugins.refresh()")
        assert card.locator('[data-dsp-preset="custom"][aria-pressed=true]').count() == 1
        assert "16 полос" in eq.text_content() and "ok" in tag.get_attribute("class").split()
        assert note.is_hidden()
        assert card.locator(".dsp-curve-panel").is_hidden()
        dsp["settings"]["hwDsp"] = True
        rt.update(ti=False, hwSupported=True, hwVerified=True, wooferDrc=False, tweetersDrc=True,
                  stages=1, postEqBands=0, eq16Backend="Служба · 16 полос",
                  androidBackend="Только PreEQ и лимитер")
        p.evaluate("window.osPlugins.refresh()")
        assert "Служба" in eq.text_content() and "другие приложения" in note.inner_text()
        assert "warn" in tag.get_attribute("class").split()
        assert "ok" in card.locator(".js-dsp-hw-tag").get_attribute("class").split()
        assert "err" in card.locator(".js-dsp-drc-tag").get_attribute("class").split()
        rt.update(wooferDrc=True, hwVerified=False, pendingHw=True,
                  stages=2, dspStatus="failed", eq16Backend="Нет подтверждения",
                  androidBackend="Профиль не подтверждён")
        p.evaluate("window.osPlugins.refresh()")
        assert "на паузе" in card.locator(".js-dsp-hw-tag").inner_text()
        assert "ok" in card.locator(".js-dsp-drc-tag").get_attribute("class").split()
        assert "не подтвердил" in note.inner_text() and "warn" in tag.get_attribute("class").split()
        assert card.evaluate("e => e.scrollWidth <= e.clientWidth+1"), width
        assert p.evaluate("document.documentElement.scrollWidth <= innerWidth+1"), width
        slider = card.locator('[data-dsp-eq16-idx="0"]')
        slider.scroll_into_view_if_needed()
        box = slider.bounding_box()
        p.touchscreen.tap(box["x"] + box["width"] / 2, box["y"] + 12)
        p.wait_for_timeout(270)
        assert not writes and slider.input_value() == "0"
        x, y = box["x"] + box["width"] / 2, box["y"] + box["height"] / 2
        p.mouse.move(x, y)
        p.mouse.down()
        assert slider.get_attribute("data-eq16-dragging") == "1"
        p.mouse.move(x, y - 7)
        p.mouse.up()
        assert slider.get_attribute("data-eq16-dragging") is None
        p.wait_for_function("() => document.querySelector('.js-dsp-sw-tag').textContent.includes('Применяем')")
        with p.expect_response("**/api/plugins/dsp/status"):
            slider.evaluate("e => {e.focus(); e.value='3'; e.dataset.eq16Dragging='1';}")
        p.wait_for_timeout(60)
        assert "Применяем" in tag.text_content() and slider.input_value() == "3"
        slider.evaluate("e => e.dispatchEvent(new Event('change',{bubbles:true}))")
        p.wait_for_function("() => document.querySelector('.js-dsp-sw-tag').textContent.includes('6 полос')")
        assert slider.get_attribute("aria-valuetext") == "+3.0 дБ"
        assert "6 полос" in note.text_content() and "6 полос" in eq.text_content()
        assert slider.evaluate("e => document.activeElement===e && e.value==='3'")
        assert [x["eq16Bands"][0] for x in writes] == [2, 3], writes
        assert reads[-2:] == [31, 32], reads
        ui.close()
        print("OK DSP output", width)


def main():
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"), args=["--mute-audio"])
        try:
            desktop_navigation(browser)
            phone_entry(browser)
            wizard_flow(browser)
            connected_remote(browser)
            changes_and_login(browser)
            remote(browser)
            settings_flow(browser)
            dsp_output(browser)
            voice_barge_in(browser)
            assistant_connection(browser)
            gemini_free_tier(browser)
            gemini_connection_status(browser)
            dashboard_playback(browser)
            music_volume(browser)
            track_wave_from_search(browser)
            external_mcp(browser)
            response_services(browser)
            quick_phrase_fallback(browser)
            yandex_devices(browser)
            ring_and_volume(browser)
            hdmi_modes(browser)
        finally:
            browser.close()


if __name__ == "__main__":
    main()
