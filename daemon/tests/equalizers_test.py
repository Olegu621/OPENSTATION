"""Exercise the actual sound tab with delayed EQ acknowledgements and a fake DSP."""
import os
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright

from panel_flow_test import Panel
from volume_sliders_test import swipe, track


class SoundPanel(Panel):
    def __init__(self, browser, width):
        self.rock = None
        self.dsp = {"id": "dsp", "uiMode": "dsp", "enabled": True,
                    "settings": {"preset": "custom", "eq16Enabled": False, "eq16Bands": [0] * 16}}
        super().__init__(browser, width, 880)
        self.navigate("sound")
        self.page.locator('#quickMenu [data-level="full"]').evaluate("e => e.click()")

    def route(self, route):
        path = urlsplit(route.request.url).path
        if path == "/api/plugins":
            return route.fulfill(json={"plugins": [self.dsp]})
        if path == "/api/plugins/settings":
            data = route.request.post_data_json
            self.calls.append((path, data))
            self.dsp["settings"].update(data["settings"])
            return route.fulfill(json={"ok": True, "plugin": self.dsp})
        if path == "/api/audio/eq":
            data = route.request.post_data_json
            self.calls.append((path, data))
            if data["preset"] == "rock":
                self.rock = route
                return
            return route.fulfill(json={"ok": True, "eqBands": data.get("bands", [0] * 10),
                                       "bassBoost": 0 if data["preset"] == "flat" else 80})
        return super().route(route)


def check_scroll(ui, slider, endpoint):
    p = ui.page
    before = len(ui.writes(endpoint))
    value = slider.input_value()
    slider.evaluate("e => e.scrollIntoView({block:'center', behavior:'instant'})")
    x, y = track(slider, .5)
    p.touchscreen.tap(x, y - 34)
    swipe(p, x, y + 34, 1, -105)
    assert y - track(slider, .5)[1] > 30
    p.wait_for_timeout(220)
    assert slider.input_value() == value and len(ui.writes(endpoint)) == before


def eq10(ui):
    p = ui.page
    p.locator("#detailsEq10 > summary").click()
    first = p.locator("#eqSlider_0")
    first.wait_for()
    with p.expect_request("**/api/audio/eq"):
        p.select_option("#eqPreset", "rock")
    # Apply the user's edit before the previous preset response returns.
    with p.expect_response(lambda r: r.url.endswith("/api/audio/eq") and
                           r.request.post_data_json["preset"] == "custom"):
        first.evaluate("""e => {
            e.value = '-5';
            e.dispatchEvent(new Event('input', { bubbles: true }));
        }""")
        assert ui.rock is not None
        ui.rock.fulfill(json={"ok": True, "eqBands": [3.5] * 10, "bassBoost": 80})
    preset, edit = ui.writes("audio/eq")
    assert preset == {"preset": "rock"}
    assert edit["preset"] == "custom" and len(edit["bands"]) == 10 and edit["bands"][0] == -5, edit
    assert "bassBoost" not in edit
    p.wait_for_function("() => bassBoost.value === '80'")
    assert first.input_value() == "-5" and p.locator("#eqPreset").input_value() == "custom"
    with p.expect_response("**/api/audio/eq"):
        p.locator("#btnResetEq").click()
    assert ui.writes("audio/eq")[-1] == {"preset": "flat"}
    p.wait_for_function("() => bassBoost.value === '0' && lblBassBoost.textContent === '0%'")
    assert p.locator("#eqSlidersRow input").evaluate_all("els => els.length === 10 && els.every(e => e.value === '0')")
    check_scroll(ui, first, "audio/eq")
    first.evaluate("el => el.scrollIntoView({block:'center', behavior:'instant'})")
    with p.expect_response("**/api/audio/eq"):
        swipe(p, *track(first, .5), 1, -24)
    assert 6 <= ui.writes("audio/eq")[-1]["bands"][0] <= 8


def eq16(ui):
    p = ui.page
    p.locator("#dspStudioFold > summary").click()
    slider = p.locator('[data-dsp-eq16-idx="0"]')
    slider.wait_for()
    assert p.locator("[data-dsp-eq16-idx]").count() == 16
    assert not p.locator('[data-dsp-key="eq16Enabled"]').is_checked()
    check_scroll(ui, slider, "plugins/settings")
    assert not p.locator('[data-dsp-key="eq16Enabled"]').is_checked()
    slider.evaluate("e => e.scrollIntoView({block:'center', behavior:'instant'})")
    rect = slider.bounding_box()
    assert rect["height"] >= 100, rect
    x, y = rect["x"] + rect["width"] / 2, rect["y"] + rect["height"] / 2
    with p.expect_response("**/api/plugins/settings"):
        if p.viewport_size["width"] < 700:
            swipe(p, x, y, 0, -20)
        else:
            p.mouse.move(x, y)
            p.mouse.down()
            p.mouse.move(x, y - 20, steps=3)
            p.mouse.up()
    request = ui.writes("plugins/settings")[-1]
    eq = request["settings"]
    assert request["id"] == "dsp" and eq.get("eq16Enabled") is True, request
    assert 4 <= eq["eq16Bands"][0] <= 7 and eq["eq16Bands"][1:] == [0] * 15, eq
    assert p.locator('[data-dsp-key="eq16Enabled"]').is_checked()
    with p.expect_response("**/api/plugins/settings"):
        p.locator(".js-eq16-reset").click()
    assert ui.writes("plugins/settings")[-1]["settings"]["eq16Bands"] == [0] * 16
    return rect["height"], eq["eq16Bands"][0]


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"),
                                     args=["--mute-audio"])
        try:
            for width in (390, 1280):
                ui = SoundPanel(browser, width)
                eq10(ui)
                height, gain = eq16(ui)
                ui.close()
                print(f"PASS {width}px EQ10 delayed preset and bass reset, EQ16 {height:g}px drag +{gain:g} dB and reset")
        finally:
            browser.close()
