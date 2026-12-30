"""Offline touch/keyboard regression tests. Run like panel_flow_test.py."""
import os
from urllib.parse import urlsplit

from panel_flow_test import BASE, UI, Panel, sync_playwright


class VolumePanel(Panel):
    def route(self, route):
        req = route.request
        if req.method == "POST" and urlsplit(req.url).path == "/api/audio/volume":
            body = req.post_data_json
            self.calls.append(("/api/audio/volume", body))
            self.status["audio"]["volumePercent"] = body["percent"]
            return route.fulfill(json=self.status["audio"])
        return super().route(route)


def swipe(page, x, y, dx, dy, *, cancel=False):
    # Use browser-generated input events. dispatchEvent on the input would miss
    # the native slider's immediate jump before the first touchmove.
    cdp = page.context.new_cdp_session(page)
    try:
        for i in range(6):
            cdp.send("Input.dispatchTouchEvent", {
                "type": "touchMove" if i else "touchStart",
                "touchPoints": [{"x": x + dx * i / 5, "y": y + dy * i / 5}],
            })
        cdp.send("Input.dispatchTouchEvent", {"type": "touchCancel" if cancel else "touchEnd", "touchPoints": []})
    finally:
        cdp.detach()
    page.wait_for_timeout(225)


def track(slider, fraction):
    box = slider.bounding_box()
    assert box, slider
    return box["x"] + box["width"] * fraction, box["y"] + box["height"] / 2


def mobile(browser):
    ui = VolumePanel(browser, 390, 780)
    p = ui.page
    p.add_script_tag(path=UI.parents[1] / "mobile/app/src/main/assets/mobile-enhancements.js")
    assert p.evaluate("window.__osmEnhancementsActive && typeof window.__osmOpenTab === 'function'")
    # All volume controls, including those in collapsed advanced settings, share
    # the guard. Track seeking must still accept direct taps.
    assert p.evaluate("""() => {
        const settings = [...document.querySelectorAll('input[type=range]:not([data-mini=seek])')];
        const required = ['dashVol','sysVol','volQuick','alarmVolume','timerVolume','assistantVolume',
                          'assistantMinVolume','uiVolumeStep','astVoiceVolStep','wooferVol','tweetersVol','hpVol'];
        return required.every(id => settings.some(el => el.id === id)) &&
               settings.every(el => getComputedStyle(el).pointerEvents === 'none');
    }""")
    assert p.locator('[data-mini="seek"]').first.evaluate("e => e.style.pointerEvents !== 'none'")
    ui.navigate("music")
    p.wait_for_timeout(250)
    alarm, timer = p.locator("#alarmVolume"), p.locator("#timerVolume")
    for slider in alarm, timer:
        p.touchscreen.tap(*track(slider, .85))
    before_y = timer.bounding_box()["y"]
    swipe(p, *track(timer, .7), 12, -95)
    assert before_y - timer.bounding_box()["y"] > 30
    alarm.evaluate("el => el.scrollIntoView({block:'center', behavior:'instant'})")
    swipe(p, *track(alarm, .045), 10, -70)
    swipe(p, *track(timer, .04), 3, 0, cancel=True)
    swipe(p, *track(timer, .75), -110, 0)
    assert alarm.input_value() == timer.input_value() == "0"
    assert not ui.writes("config") and not ui.writes("audio/volume")
    swipe(p, *track(timer, .04), 145, 1)
    assert p.locator("#tab-music.active").is_visible()
    level = int(timer.input_value())
    assert 43 <= level <= 51 and p.locator("#lblTimerVolume").inner_text() == f"{level}%"
    assert ui.writes("config")[-1]["audio"]["timerVolume"] == level
    assert ui.writes("config")[-1]["audio"]["alarmVolume"] == 0

    ui.navigate("overview")
    dash = p.locator("#dashVol")
    p.touchscreen.tap(*track(dash, .9))
    swipe(p, *track(dash, .36), 9, 7)
    swipe(p, *track(dash, .36), 35, -90)
    dash.evaluate("el => el.scrollIntoView({block:'center', behavior:'instant'})")
    p.wait_for_timeout(150)
    assert not ui.writes("audio/volume")
    swipe(p, *track(dash, .365), 100, 1)
    assert p.locator("#tab-overview.active").is_visible()
    assert 78 <= ui.writes("audio/volume")[-1]["percent"] <= 87
    p.locator("#dashPercent").click()
    quick = p.locator("#volQuick")
    box = quick.bounding_box()
    x, y, h = box["x"] + box["width"] / 2, box["y"], box["height"]
    before = len(ui.writes("audio/volume"))
    p.touchscreen.tap(x, y + h * .9)
    p.wait_for_timeout(150)
    assert len(ui.writes("audio/volume")) == before
    swipe(p, x, y + h * (1 - int(quick.input_value()) / 100), 0, h * .4)
    assert 38 <= ui.writes("audio/volume")[-1]["percent"] <= 47
    assert dash.input_value() == quick.input_value()
    quick.press("Home")
    p.wait_for_timeout(150)
    assert ui.writes("audio/volume")[-1]["percent"] == 0
    # The visible travel ends 11 px inside the rounded cap at either end.
    swipe(p, x, y + h - 11, 0, -(h - 22))
    assert ui.writes("audio/volume")[-1]["percent"] == 100
    ui.close()


def desktop(browser):
    ui = VolumePanel(browser, 1366, 800)
    p = ui.page
    dash = p.locator("#dashVol")
    p.mouse.click(*track(dash, .9))
    p.wait_for_timeout(130)
    assert not ui.writes("audio/volume")
    p.mouse.move(*track(dash, .36))
    p.mouse.down()
    p.mouse.move(*track(dash, .55), steps=6)
    p.mouse.up()
    p.wait_for_timeout(150)
    level = int(dash.input_value())
    assert 51 <= level <= 58
    dash.press("ArrowRight")
    p.wait_for_timeout(150)
    assert ui.writes("audio/volume")[-1]["percent"] == level + 1
    p.locator(".dash-fader button").first.click()
    p.wait_for_timeout(150)
    assert ui.writes("audio/volume")[-1]["percent"] == level - 4
    p.goto(BASE + "/connect.html")
    p.locator("#name").fill("Room")
    p.locator("#hostName").fill("station.invalid")
    p.locator("#code").fill("12345678")
    p.locator("#join").click()
    gain = p.locator('#rooms input[type=range]').first
    gain.scroll_into_view_if_needed()
    p.mouse.click(*track(gain, .15))
    assert gain.input_value() == "70"
    p.mouse.move(*track(gain, .69))
    p.mouse.down()
    p.mouse.move(*track(gain, .49), steps=3)
    p.mouse.up()
    assert 44 <= int(gain.input_value()) <= 51
    trim = p.locator('#rooms input[type=range]').last
    p.mouse.click(*track(trim, .9))
    assert trim.input_value() == "0"
    trim.press("ArrowRight")
    assert trim.input_value() == "1"
    ui.close()


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"))
        mobile(browser)
        desktop(browser)
        browser.close()
        print("PASS volume thumb drags, scroll, taps, app swipes, keyboard, step buttons and Connect")
