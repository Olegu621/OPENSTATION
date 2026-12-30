"""Offline Chrome tests for the Max display, companion and holiday controls."""
import json
import os
from pathlib import Path
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright
from panel_flow_test import HOST, Panel


class DisplayPanel(Panel):
    reject = False

    def holiday(self, enabled, garland=True):
        state = {"enabled": enabled, "webTheme": True, "garland": garland}
        self.status.update(newYear=state, newYearMode=enabled,
                           plugins=[{"id": "new_year", "name": "Новый год",
                                     "enabled": enabled, "settings": state}])

    def route(self, route):
        req = route.request
        url = urlsplit(req.url)
        if (url.hostname != HOST or req.method != "POST" or
                url.path not in ("/api/assistant/tv_companion", "/api/assistant/new_year",
                                 "/api/audio/volume", "/api/plugins/settings")):
            return super().route(route)
        payload = req.post_data_json
        self.calls.append((url.path, payload))
        if self.reject:
            return route.fulfill(status=503, json={"error": "Ошибка записи"})
        if url.path == "/api/audio/volume":
            self.status["audio"]["volumePercent"] = payload["percent"]
            return route.fulfill(json=self.status["audio"])
        if url.path == "/api/plugins/settings":
            assert payload["id"] == "new_year"
            self.status["newYear"].update(payload["settings"])
            self.status["plugins"][0]["settings"].update(payload["settings"])
            return route.fulfill(json={"ok": True})
        if url.path.endswith("tv_companion"):
            self.status["config"]["ledScreen"]["tvCompanion"] = payload["mode"]
            return route.fulfill(json={"ok": True, "mode": payload["mode"]})
        self.holiday(payload["enabled"])
        route.fulfill(json={"ok": True, "newYearMode": self.status["newYearMode"],
                            "newYear": self.status["newYear"]})


def check(browser, width):
    ui = DisplayPanel(browser, width, 800)
    ui.holiday(True)
    ui.status["config"]["ledScreen"] = {"mode": "spectrum", "tvCompanion": "active",
                                         "visualizerStyle": "pulse_bars"}
    p = ui.page
    p.reload()
    ui.navigate("alice")
    p.locator('#tab-alice .section-links button').filter(has_text="Голос").click()
    select = p.locator("#tvCompanion")
    assert select.is_visible() and select.input_value() == "active"
    assert select.evaluate("e => e.offsetWidth <= e.parentElement.clientWidth")
    for mode, failed in [("off", True), ("off", False), ("alice", False),
                         ("alice_active", False), ("always", False)]:
        ui.reject = failed
        select.select_option(mode)
        p.wait_for_function("() => !tvCompanion.disabled")
        assert select.input_value() == ("active" if failed else mode)
        assert ui.writes("assistant/tv_companion")[-1] == {"mode": mode}
    assert not ui.writes("config")

    p.evaluate("""() => {
        window.themeWrites = 0;
        const save = Storage.prototype.setItem;
        Storage.prototype.setItem = function(k, v) {
            if (k.startsWith('os_new_year_')) window.themeWrites++;
            return save.call(this, k, v);
        };
    }""")

    def notify(count=1):
        p.evaluate("""([data,n]) => {
            for(let i=0;i<n;i++) testSocket.onmessage({data:JSON.stringify({type:"telemetry",data})});
        }""", [ui.status, count])

    notify(5)
    assert p.evaluate("themeWrites") == 0
    assert p.locator("html.os-new-year-garland body.os-new-year").count()
    ui.holiday(True, False)
    notify()
    assert not p.locator("html.os-new-year-garland").count()
    assert p.evaluate("themeWrites") == 1
    p.locator("#quickMenu summary").click()
    p.locator("#btnQuickNewYear").click()
    p.wait_for_function("() => !btnQuickNewYear.disabled && localStorage.os_new_year_web === '0'")
    assert ui.writes("assistant/new_year") == [{"enabled": False}]
    assert not p.locator("html.os-new-year,body.os-new-year,html.os-new-year-garland").count()
    for button in ("#btnQuickNewYear", "#btnNewYearMood"):
        assert p.locator(button).get_attribute("aria-pressed") == "false"
    p.evaluate("() => quickMenu.open = false")

    ui.navigate("sound")
    p.locator("#tab-sound .section-links button").filter(has_text="Экран").click()
    p.locator("details:has(> div #visualizerStyle) > summary").last.click()
    visualizer = p.locator("#visualizerStyle")
    assert visualizer.is_visible()
    with p.expect_response(lambda r: r.url.endswith("/api/config") and r.request.method == "POST"):
        visualizer.select_option(label="Столбики Макс")
    assert ui.writes("config")[-1]["ledScreen"]["visualizerStyle"] == "stock_bars"
    assert ui.status["config"]["ledScreen"]["tvCompanion"] == "always"
    ui.close()
    print("PASS companion, holiday and stock bars", width)


def controls(browser, width):
    ui = DisplayPanel(browser, width, 700)
    ui.status["config"]["audio"]["uiVolumeStep"] = 7
    ui.status["audio"]["volumePercent"] = 3
    ui.holiday(True)
    source = (Path(__file__).resolve().parents[1] / "src/plugins/new_year_plugin.cpp").read_text("utf8")
    manifest = json.loads(source.split('R"JSON(')[1].split(')JSON"')[0])
    ui.status["plugins"][0].update(manifest)
    ui.status["newYear"].update(webTheme="True", garland="false", ledMood="false", tvOverlay=True)
    p = ui.page
    p.reload()
    ui.navigate("overview")
    p.locator("#dashPercent").click()
    p.wait_for_function("() => volQuick.value === '3'")
    assert p.locator("#volumeDialog").evaluate("e => e.scrollWidth <= e.clientWidth")
    for name in ("volLess", "volMore"):
        assert p.locator("#" + name).bounding_box()["width"] >= 44
    for name, result in [("volLess", 0), ("volMore", 7), ("volMore", 14)]:
        p.locator("#" + name).click()
        p.wait_for_function("v => Number(volQuick.value) === v", arg=result)
        assert ui.writes("audio/volume")[-1] == {"percent": result}
        assert p.locator("#volLess").is_disabled() == (result == 0)
    p.locator("#volQuick").press("End")
    p.wait_for_function("() => volMore.disabled")
    p.wait_for_timeout(150)
    assert ui.writes("audio/volume")[-1] == {"percent": 100}
    p.locator("#volClose").click()
    assert not p.locator("html.os-new-year-garland").count()
    ui.navigate("plugins")
    p.locator('#plModuleLinks [data-module="new_year"]').click()
    p.locator('[data-plugin-id="new_year"] .js-pl-open').click()
    box = p.locator("#plModalSettingsBox")
    assert box.locator('[role="switch"]').count() == 4
    assert box.evaluate("e => e.scrollWidth <= e.clientWidth")
    assert box.evaluate("e => e.parentNode.scrollHeight <= e.parentNode.clientHeight + 1")
    save = p.locator("#btnPlSaveSettings")
    save.hover()
    assert save.evaluate("e => getComputedStyle(e).backgroundImage !== 'none'")
    count = box.locator('[data-pl-setting-key="snowCount"]')
    for bad in ("15", "145", "", "22"):
        count.fill(bad)
        p.locator("#btnPlSaveSettings").click()
        assert not ui.writes("plugins/settings")
    count.fill("140")
    assert not box.locator('[data-pl-setting-key="ledMood"]').is_checked()
    assert not box.locator('[data-pl-setting-key="garland"]').is_checked()
    box.locator('label[for]').filter(has_text="Новогодняя тема").click()
    p.locator("#btnPlSaveSettings").click()
    p.wait_for_function("() => !document.body.classList.contains('os-new-year')")
    assert ui.writes("plugins/settings")[-1]["settings"] == {
        "webTheme": False, "tvOverlay": True, "garland": False, "ledMood": False, "snowCount": 140}
    ui.close()
    print("PASS volume step, boundaries and holiday switches", width)


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        try:
            for width in (360, 1280):
                check(browser, width)
            for width in (320, 1280):
                controls(browser, width)
        finally:
            browser.close()
