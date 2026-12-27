"""Offline Chrome tests for the Max display, companion and holiday controls."""
import os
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
                url.path not in ("/api/assistant/tv_companion", "/api/assistant/new_year")):
            return super().route(route)
        payload = req.post_data_json
        self.calls.append((url.path, payload))
        if self.reject:
            return route.fulfill(status=503, json={"error": "Ошибка записи"})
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
    for mode, failed in [("off", True), ("off", False), ("always", False)]:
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


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        try:
            for width in (360, 1280):
                check(browser, width)
        finally:
            browser.close()
