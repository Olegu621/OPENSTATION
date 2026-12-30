"""Assistant availability and delivery receipts in the real mobile panel."""
import os
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright
from panel_flow_test import HOST, Panel


class DialogPanel(Panel):
    response = None

    def route(self, route):
        req = route.request
        url = urlsplit(req.url)
        if url.hostname == HOST and req.method == "POST" and url.path == "/api/assistant/text":
            self.calls.append((url.path, req.post_data_json))
            if self.response is None:
                return route.abort()
            return route.fulfill(json=self.response)
        return super().route(route)


def setup(browser, width):
    ui = DialogPanel(browser, width, 640)
    ui.status["config"]["assistant"].update(name="Макс", mode="gemini", routing="live",
                                            enabled=True, wakeWordEnabled=True, geminiApiKeySet=True)
    ui.status["assistant"].update(state="idle", micMuted=True, wakeWord=dict(ready=True, paused=True))
    ui.page.reload()
    ui.navigate("alice")
    return ui


def muted(browser, width):
    ui = setup(browser, width)
    p = ui.page
    badge, banner = p.locator("#badgeWakeWord"), p.locator("#aliceStatusBanner")
    assert "Микрофон" in badge.inner_text(), badge.inner_text()
    assert "Скажите" not in banner.inner_text() and "текст" in banner.inner_text()
    assert p.locator("#btnAliceTrigger").is_disabled()
    assert not p.locator("#btnAliceSendText").is_disabled()
    assert p.locator("#aliceTextPrompt").evaluate("""e => {
        const c = document.createElement('canvas').getContext('2d');
        const s = getComputedStyle(e);
        c.font = s.font;
        return c.measureText(e.placeholder).width <= e.clientWidth - parseFloat(s.paddingLeft) - parseFloat(s.paddingRight);
    }""")
    ui.wizard(7)
    assert "Микрофон выключен" in p.locator("#wizReview4").text_content()
    ui.finish()
    ui.status["assistant"].update(micMuted=False, wakeWord=dict(ready=True, paused=False))
    ui.status["config"]["assistant"]["wakeWordEnabled"] = False
    p.reload()
    ui.navigate("alice")
    assert "выключен" in badge.inner_text() and "Скажите" not in banner.inner_text()
    assert "Макс" in badge.get_attribute("title")
    assert p.locator("#btnAliceTrigger").is_enabled()
    ui.status["config"]["assistant"]["wakeWordEnabled"] = True
    p.reload()
    ui.navigate("alice")
    assert "включён" in badge.inner_text() and "Скажите «Макс»" in banner.inner_text()
    ui.close()
    print("PASS muted microphone, disabled wake and normal wake", width)


def delivery(browser, width):
    ui = setup(browser, width)
    p = ui.page
    field, send = p.locator("#aliceTextPrompt"), p.locator("#btnAliceSendText")
    for i, response in enumerate((None, {"ok": False}, {}), 1):
        ui.response = response
        field.fill("Первый вопрос")
        send.click()
        p.wait_for_function("() => !btnAliceSendText.disabled")
        assert len(ui.writes("assistant/text")) == i
        assert field.input_value() == "Первый вопрос", (response, field.input_value())
    ui.response = {"ok": True}
    p.evaluate("""() => {
        const request = window.fetch;
        window.fetch = (...args) => {
            if (args[0] !== '/api/assistant/text') return request(...args);
            window.fetch = request;
            return new Promise(resolve => { window.completeSend = () => resolve(request(...args)); });
        };
    }""")
    field.press("Enter")
    assert send.is_disabled()
    field.press("Enter")
    field.fill("Второй вопрос")
    p.evaluate("window.completeSend()")
    p.wait_for_function("() => !btnAliceSendText.disabled")
    assert field.input_value() == "Второй вопрос"
    assert len(ui.writes("assistant/text")) == 4
    send.click()
    p.wait_for_function("() => !aliceTextPrompt.value && !btnAliceSendText.disabled")
    assert ui.writes("assistant/text")[-1] == {"text": "Второй вопрос"}
    ui.close()
    print("PASS failed delivery preserves draft, duplicate suppressed, new draft kept", width)


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        try:
            for width in (320, 390, 1280):
                muted(browser, width)
                delivery(browser, width)
        finally:
            browser.close()
