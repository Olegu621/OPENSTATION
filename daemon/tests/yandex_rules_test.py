"""Exercise the actual rule editor without an IoT account or physical devices."""
import os
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright
from panel_flow_test import HOST, Panel


class RulesPanel(Panel):
    def __init__(self, browser, width):
        self.fail_list = True
        self.home = dict(rev=7, rules=[], log=[], sensors=[], ha=True, haStatus="ok",
                         haDevices=[{"id": "ha:light.desk", "name": "Стол"}])
        super().__init__(browser, width, 780)

    def route(self, route):
        req = route.request
        url = urlsplit(req.url)
        if url.hostname == HOST and url.path == "/api/home":
            if req.method == "POST":
                data = req.post_data_json
                self.calls.append((url.path, data))
                assert data["op"] == "save"
                self.home.update(rev=8, rules=[dict(data["rule"], id="night")])
            return route.fulfill(json=self.home)
        if url.hostname == HOST and url.path == "/api/yandex-iot/status" and not url.query:
            if self.fail_list:
                return route.fulfill(status=503, json={"error": "Нет связи"})
            return route.fulfill(json=dict(ok=True, enabled=True, tokenSet=True, devices=[
                dict(id="plug", name="Розетка", room="Зал", supportsOnOff=True),
                dict(id="lamp", name="Свет", room="Зал", supportsOnOff=True, supportsBrightness=True),
                dict(id="sensor", name="Датчик"),
                dict(id="hidden", name="Отключено", supportsOnOff=True, enabledForStation=False),
            ]))
        return super().route(route)


def check(browser, width):
    ui = RulesPanel(browser, width)
    p = ui.page
    p.set_default_timeout(5000)
    ui.navigate("home")
    if not p.locator("#ruleNew").is_visible():
        p.locator('[aria-controls="houseRules"]').first.click()
    p.locator("#ruleNew").click()
    p.locator("#ruleName").fill("Спокойной ночи")
    action = p.locator('#ruleSteps select[aria-label="Действие"]')
    target = p.locator('#ruleSteps [name="target"]')
    action.first.select_option("off")
    target.first.select_option("ha:light.desk")
    ui.fail_list = False
    p.locator("#ruleDialog").get_by_role("button", name="Повторить").click()
    p.locator('#ruleSteps option[value="yiot:plug"]').wait_for(state="attached")
    assert target.first.input_value() == "ha:light.desk"
    assert target.first.evaluate("s => Array.from(s.options, o => o.value)") == [
        "ha:light.desk", "yiot:plug", "yiot:lamp"]
    target.first.select_option("yiot:plug")
    p.locator("#stepAdd").click()
    action.last.select_option("brightness")
    assert target.last.evaluate("s => Array.from(s.options, o => o.value)") == [
        "ha:light.desk", "yiot:lamp"]
    target.last.select_option("yiot:lamp")
    level = p.locator('#ruleSteps [name="value"]')
    level.fill("0")
    assert not level.evaluate("e => e.checkValidity()")
    level.fill("25")
    p.locator("#ruleSave").click()
    p.locator("#ruleDialog").wait_for(state="hidden")
    assert ui.writes("home")[-1]["rule"]["actions"] == [
        {"op": "off", "target": "yiot:plug"},
        {"op": "brightness", "target": "yiot:lamp", "value": 25}]
    p.locator("#rulesList").get_by_role("button", name="Изменить").click()
    target.first.locator('option[value="yiot:lamp"]').wait_for(state="attached")
    assert target.first.input_value() == "yiot:plug" and target.last.input_value() == "yiot:lamp"
    assert not ui.errors and not ui.writes("yandex-iot/action")
    ui.close()
    print("PASS Yandex rule targets, retry, save and reopen", width)


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        try:
            for width in (360, 1280):
                check(browser, width)
        finally:
            browser.close()
