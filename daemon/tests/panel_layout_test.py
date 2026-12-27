"""Offline responsive checks for the station panel. Uses the panel_flow_test fixture."""
import os

from panel_flow_test import Panel, sync_playwright


SIZES = (320, 390, 760, 761, 930, 990, 1024, 1101, 1280, 1440, 1920)
TABS = ("overview", "remote", "music", "timers", "alice", "home", "sound", "system", "plugins")


def inspect_size(ui, width):
    p = ui.page
    p.set_viewport_size(dict(width=width, height=800))
    for mode in ("simple", "full"):
        p.locator(f'#quickMenu [data-level="{mode}"]').evaluate("e => e.click()")
        p.evaluate("value => window.__osmSetTheme(value)", "light" if mode == "full" else "dark")
        # Switch via the real handlers, without activating any device controls.
        result = p.evaluate("""(tabs) => {
            const issues = [];
            for (const tab of tabs) {
                document.querySelector('#tabNav [data-tab="'+tab+'"]').click();
                const panel = document.querySelector('.panel.active');
                if (!panel || panel.id !== 'tab-'+tab || panel.offsetHeight < 46)
                    issues.push([tab, 'missing']);
                if (document.documentElement.scrollWidth > innerWidth+1)
                    issues.push([tab, 'viewport',document.documentElement.scrollWidth]);
                for (const el of panel.querySelectorAll('button, input, select, summary, .card, .form-row, .pl-card')) {
                    const box = el.getBoundingClientRect();
                    if (box.width < 1 || !el.getClientRects().length || el.closest('.section-links,[hidden]')) continue;
                    if (el.closest('details:not([open])') && !el.closest('summary')) continue;
                    const col = el.closest('.card, .pl-card');
                    if ((box.right > innerWidth+2 || box.left < -2) && !el.closest('.seg-group, .apps-grid'))
                        issues.push([tab,el.id||el.className,Math.round(box.left),Math.round(box.right)]);
                    if (col && el.tagName === 'SELECT' && box.width > col.offsetWidth+1)
                        issues.push([tab,el.id,'wide select']);
                }
            }
            return issues;
        }""", [t for t in TABS if t != "timers" or width > 760])
        assert not result, (width, mode, result[:8])
    print("OK responsive", width)


def layout(browser):
    ui = Panel(browser, 1440, 900)
    p = ui.page
    p.emulate_media(reduced_motion="reduce")
    for width in SIZES:
        inspect_size(ui, width)
    ui.navigate("sound")
    for item in (".matrix-card", ".sound-tools"):
        assert p.locator(item).evaluate("e => e.offsetWidth === e.parentElement.clientWidth")
    assert p.locator("#faceMatrix").is_visible()
    ui.navigate("alice")
    p.locator(".message-examples button").first.click()
    field = p.locator("#aliceTextPrompt")
    assert field.input_value() and not ui.writes("assistant/text")
    field.fill("Черновик")
    assert not p.locator(".message-examples").is_visible()
    p.set_viewport_size(dict(width=390, height=844))
    assert field.input_value() == "Черновик"
    p.set_viewport_size(dict(width=1024, height=800))
    ui.navigate("timers")
    p.locator(".timer-durations button[value='15']").click()
    assert p.locator("#tmMin").input_value() == "15" and p.locator("#tmSec").input_value() == "0"
    p.locator("#tmKind [data-kind=alarm]").click()
    assert not p.locator(".timer-durations").is_visible()
    p.locator("#tmKind [data-kind=timer]").click()
    assert p.locator(".timer-durations [aria-pressed=true]").get_attribute("value") == "15"
    ui.navigate("overview")
    p.locator("#dashEdit").click()
    for box in p.locator("#widgetList input").all():
        box.uncheck()
    p.keyboard.press("Escape")
    assert p.locator(".dash-empty").is_visible()
    p.locator(".dash-empty button").last.click()
    assert p.locator("#dashGrid [data-widget]:visible").count() == 5
    p.evaluate("""() => localStorage.setItem('panel.widgets',JSON.stringify(
      ['screen','music','volume','tv','quick'].map(id=>({id,hidden:false}))))""")
    p.reload()
    p.locator(".dash-screen").wait_for()
    assert p.locator(".dash-screen").evaluate("e=>e.offsetWidth===e.parentElement.clientWidth")
    assert not ui.writes("config") and not ui.writes("assistant/text")
    ui.close()
    print("OK timer presets, empty dashboard, widget order, assistant drafts and full-width editors")


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"), args=["--mute-audio"])
        try:
            layout(browser)
        finally:
            browser.close()
