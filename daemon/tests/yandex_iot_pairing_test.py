"""Offline QR-pairing checks using the panel fixture and a muted Chromium."""
import os
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright
import panel_flow_test as fixture


class PairingPanel(fixture.Panel):
    def __init__(self, browser, host, width):
        fixture.HOST = host
        fixture.BASE = "http://" + host
        self.started = self.polls = 0
        self.cancelled = []
        self.manual = []
        self.connected = False
        self.hold_start = None
        super().__init__(browser, width, 820)
        self.navigate("home")
        self.page.locator('[aria-controls="yandexIotCard"]').first.click()
        self.page.locator("#yiotPair > summary").click()

    def route(self, route):
        path = urlsplit(route.request.url).path
        if path == "/api/yandex-iot/status":
            return route.fulfill(json={"ok": True, "enabled": self.connected, "tokenSet": self.connected,
                                       "devices": [], "rooms": [], "scenarios": []})
        if not path.startswith("/api/yandex-iot/auth/"):
            return super().route(route)
        body = route.request.post_data_json
        if path.endswith("/token"):
            self.manual.append(body)
            if body == {"token": "expired-token"}:
                return route.fulfill(status=401, json={"error": "Яндекс отклонил токен"})
            assert body == {"token": "manual-token"}
            self.connected = True
            return route.fulfill(json={"ok": True, "enabled": True, "tokenSet": True})
        if path.endswith("/start"):
            assert body == {"clientId": "a" * 32, "secret": "fixture-only-secret"}
            self.started += 1
            start = {"session": str(self.started), "userCode": "CODE-123", "expiresIn": 60,
                     "pending": True, "interval": 5,
                     "qrSvg": '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1 1"></svg>'}
            if self.started == 1:
                self.hold_start = lambda: route.fulfill(json=start)
                return
            if self.started == 3:
                start["expiresIn"] = 6
                start["verificationUrl"] = "https://ya.ru/device"
            if self.started == 4:
                start["verificationUrl"] = "https://unexpected.invalid/"
            return route.fulfill(json=start)
        assert set(body) == {"session"}
        if path.endswith("/cancel"):
            self.cancelled.append(body["session"])
            return route.fulfill(json={"ok": True})
        assert path.endswith("/poll")
        self.polls += 1
        if body["session"] == "4":
            return route.fulfill(status=400, json={"error": "Яндекс отменил вход"})
        if self.polls == 1:
            return route.fulfill(json={"pending": True, "interval": 10})
        self.connected = True
        return route.fulfill(json={"ok": True})

    def start(self):
        p = self.page
        p.locator("#yiotClientId").fill("a" * 32)
        p.locator("#yiotSecret").fill("fixture-only-secret")
        p.locator("#btnYiotStart").click()
        assert not p.locator("#yiotSecret").input_value()
        assert "fixture-only-secret" not in p.evaluate("JSON.stringify([localStorage,sessionStorage])")


def check(browser, width):
    ui = PairingPanel(browser, "openstation.local", width)
    p = ui.page
    p.locator("#btnYiotStart").click()
    assert ui.started == 0 and "ClientID" in p.locator("#yiotPairStatus").inner_text()
    ui.start()
    p.locator("#btnYiotCancel").click()
    assert ui.hold_start is not None
    ui.hold_start()
    with p.expect_response("**/api/yandex-iot/auth/start"):
        ui.start()
    p.locator("#yiotQrBox").wait_for()
    assert ui.cancelled == ["1"], ui.cancelled
    assert p.locator("#yiotQr").get_attribute("src").startswith("data:image/svg+xml")
    assert p.locator("#yiotQrBox a").get_attribute("href") == "https://oauth.yandex.ru/device"
    assert p.locator("#yiotUserCode").inner_text() == "CODE-123"
    assert p.locator("#yiotQrBox").evaluate("el => el.scrollWidth <= el.clientWidth + 1")
    with p.expect_response("**/api/yandex-iot/auth/cancel"):
        p.locator("#btnYiotCancel").click()
    assert ui.cancelled == ["1", "2"] and p.locator("#yiotQrBox").is_hidden()
    assert p.locator("#btnYiotSave").is_enabled()
    p.clock.install()
    ui.start()
    p.locator("#yiotQrBox").wait_for()
    assert p.locator("#yiotVerification").get_attribute("href") == "https://ya.ru/device"
    with p.expect_response("**/api/yandex-iot/auth/cancel"):
        p.clock.fast_forward(6100)
    assert "истёк" in p.locator("#yiotPairStatus").inner_text()
    assert ui.polls == 0
    ui.start()
    p.locator("#yiotQrBox").wait_for()
    assert p.locator("#yiotVerification").get_attribute("href") == "https://oauth.yandex.ru/device"
    p.clock.fast_forward(5100)
    p.wait_for_function("() => yiotPairStatus.textContent === 'Яндекс отменил вход'")
    assert p.locator("#btnYiotStart").is_enabled()
    ui.polls = 0
    ui.start()
    p.locator("#yiotQrBox").wait_for()
    with p.expect_response("**/api/yandex-iot/auth/poll"):
        p.clock.fast_forward(5100)
    p.wait_for_timeout(100)
    p.clock.fast_forward(6000)
    assert ui.polls == 1
    p.clock.fast_forward(4300)
    p.wait_for_function("() => yiotState.textContent === 'Подключено'")
    assert ui.polls == 2 and p.locator("#yiotSettings").is_hidden()
    assert p.locator("#yiotQrBox").is_hidden()
    p.locator("#btnYiotSettings").click()
    p.locator("#yiotConnection").wait_for()
    assert p.locator("#yiotEnabled").is_checked() and p.locator("#yiotToken").is_hidden()
    ui.close()
    print("PASS", width, "validation, stale start, cancel, expiry, denial, slow_down, success")


def manual(browser, width):
    ui = PairingPanel(browser, "openstation.local", width)
    p = ui.page
    app_id = "1" * 32
    p.locator("#yiotClientId").fill(app_id)
    p.locator("#yiotSecret").fill("never-in-link")
    p.locator("#yiotGuide > summary").click()
    link = p.locator("#yiotAuthorize")
    p.wait_for_function("() => yiotAuthorize.hasAttribute('href')")
    href = link.get_attribute("href")
    assert href.startswith("https://oauth.yandex.ru/authorize?response_type=token&client_id=" + app_id)
    assert "never-in-link" not in href and "verification_code" in href
    assert p.locator("#yiotGuide").evaluate("el => el.scrollWidth <= el.clientWidth + 1")
    p.locator("#yiotGuideId").fill(app_id + "&extra=1")
    assert not link.get_attribute("href")
    field, save = p.locator("#yiotToken"), p.locator("#btnYiotSave")
    for bad in ["bad token", "https://invalid.local/verification_code#access_token=other",
                "https://oauth.yandex.ru/verification_code#access_token=one&access_token=two"]:
        field.fill(bad)
        save.click()
        assert not ui.manual
    field.fill("OAuth expired-token")
    save.click()
    p.wait_for_function("() => yiotStatusMsg.textContent.includes('отклонил токен')")
    assert not field.input_value() and not ui.connected
    field.fill("https://oauth.yandex.ru/verification_code#access_token=manual-token&expires_in=123")
    save.click()
    p.wait_for_function("() => yiotState.textContent === 'Подключено'")
    assert p.locator("#yiotSettings").is_hidden()
    p.locator("#btnYiotSettings").click()
    p.locator("#yiotConnection").wait_for()
    assert ui.connected and p.locator("#yiotEnabled").is_checked()
    assert p.locator("#yiotCredentials").is_visible() and field.is_hidden()
    assert not p.locator("#yiotGuideId").input_value() and not p.locator("#yiotAuthorize").get_attribute("href")
    assert not field.input_value() and not p.locator("#yiotSecret").input_value()
    assert ui.manual == [{"token": "expired-token"}, {"token": "manual-token"}]
    assert "manual-token" not in p.content() and not ui.errors
    ui.close()
    print("PASS", width, "manual guide, input filtering, errors, token-only request, clearing secrets")


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        unsafe = PairingPanel(browser, "station.invalid", 390)
        assert unsafe.page.locator("#yiotUnsafe").is_visible()
        assert unsafe.page.locator("#yiotSecret").is_hidden()
        assert unsafe.page.locator("#yiotToken").is_visible()
        unsafe.close()
        print("PASS no client secret on external HTTP")
        for width in (360, 1280):
            check(browser, width)
            manual(browser, width)
        browser.close()
