"""Check voice changes in the real panel using a simulated station response."""
import os
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright
from panel_flow_test import HOST, Panel


class VoicePanel(Panel):
    def route(self, route):
        url = urlsplit(route.request.url)
        if url.hostname == HOST and url.path == "/api/config" and route.request.method == "POST":
            ast = route.request.post_data_json.get("assistant", {})
            if ast.get("applyPersona"):
                self.status["assistant"]["profileOverride"].update(name=ast["name"], id="jarvis",
                                                                    effectiveVoiceName=self.next_voice)
                self.status["assistant"]["voiceName"] = self.next_voice
        return super().route(route)


def check(browser, mode, routing):
    ui = VoicePanel(browser, 390, 844)
    p = ui.page
    p.set_default_timeout(4000)
    oa = mode == "openai" or routing == "chatgpt_oauth"
    current, ui.next_voice = ("verse", "echo") if oa else ("Puck", "Charon")
    cfg = ui.status["config"]["assistant"]
    cfg.update(name="Макс", mode=mode, routing=routing, enabled=True, voiceName="Leda",
               openaiVoice="marin", openaiOauthVoice="marin")
    provider = "openai" if oa else "gemini"
    voices = [dict(id=v, label=v, gender="male") for v in (current,ui.next_voice)]
    ui.status["assistant"] = dict(voiceProvider=provider, provider=mode, voiceName=current,
        voices=voices, providers=[dict(id=provider, voices=voices)],
        profileOverride=dict(active=True, effectiveVoiceName=current, name="Макс", id="bro_max"))
    p.reload()
    ui.navigate("alice")
    p.locator('#tab-alice .section-links button').filter(has_text="Голос").click()
    selector = p.locator("#astVoice")
    assert selector.input_value() == current
    button = p.locator('#astNamePresets [data-aname="Джарвис"]')
    button.click()
    p.wait_for_function("v => astVoice.value === v && wizVoice.value === v", arg=ui.next_voice)
    assert ui.writes("config")[-1]["assistant"] == {"name": "Джарвис", "applyPersona": True}
    if routing == "chatgpt_oauth":
        assert p.locator("#astOauthVoice").input_value() == ui.next_voice
    # The base provider setting has not changed. Reopening must still show the preset.
    p.reload()
    p.wait_for_function("v => astVoice.value === v", arg=ui.next_voice)
    print("PASS voice selection and reload", mode, routing)
    ui.close()


if __name__ == "__main__":
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=os.getenv("PLAYWRIGHT_CHROMIUM_EXECUTABLE"), args=["--mute-audio"])
        try:
            for mode, routing in (("gemini", "live"), ("openai", "live"), ("gemini", "chatgpt_oauth")):
                check(browser, mode, routing)
        finally:
            browser.close()
