#include "hw/midi_alsa_backend.hpp"
#include "hw/midi_leds.hpp"
#include "hw/tulip_hw.hpp"
#include "hw/yst1_dsp_shm.hpp"
#include "platform/device_profile.hpp"
#include "test_directory.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

int main() {
    using namespace openstation::platform;
    using namespace openstation::hw;

    // 1. Device profile detection — must distinguish real Station Midi (cucumber / Amlogic A5)
    //    from Station 2 (which uses legacy "yandex,station-midi" on AXG) and Station Max (S905X2).
    assert(detect_device_kind_from_strings("yandex,cucumber-dvt2\0amlogic,a5", "a5_a113x2") == DeviceKind::Midi);
    assert(detect_device_kind_from_strings("yandex,cucumber", "") == DeviceKind::Midi);
    assert(detect_device_kind_from_strings("", "", "YNDX-00054") == DeviceKind::Midi);
    assert(detect_device_kind_from_strings("amlogic,a5", "a5_skt") == DeviceKind::Midi);

    assert(detect_device_kind_from_strings("yandex,station-2", "g12a_s905x2_rev376f") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("yandex,station-midi", "axg_s400") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("", "", "") == DeviceKind::Max);

    // Station 1 (YNDX-0001 / tulip-d1 / Allwinner R18 sun50iw1p1):
    // Notice exact match for "yandexstation" vs "yandexstation_2"!
    assert(detect_device_kind_from_strings("allwinner,sun50i-a64", "sun50iw1p1") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", "YNDX-0001") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", "tulip-d1") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", "yandexstation") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", " YandexStation\r\n") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", "yandexstation", "yandexstation_2") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("", "", "yandexstation", "cucumber") == DeviceKind::Midi);
    assert(detect_device_kind_from_strings("yandex,station-2", "g12a_s905x2_rev376f", "yandexstation", "", "g12a") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("yandex,station-midi", "axg_s400", "yandexstation") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("", "", "yandexstation", "", "g12a") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("", "", "", "yandexstation") == DeviceKind::One);
    assert(detect_device_kind_from_strings("", "", "", "yandexstation_2") == DeviceKind::Max);
    assert(detect_device_kind_from_strings("", "", "yandexstation_2") == DeviceKind::Max);

    const auto midi = make_profile(DeviceKind::Midi);
    const auto maxp = make_profile(DeviceKind::Max);
    const auto onep = make_profile(DeviceKind::One);
    assert(!midi.has_android && !midi.has_hdmi && midi.prefer_zigbee_zbhci && midi.use_alsa_playback);
    assert(std::string(midi.zigbee_uart_path) == "/dev/ttyS2");
    assert(std::string(midi.edition_name) == "OpenStation Midi" && std::string(midi.ota_channel) == "midi" && midi.is_beta);
    assert(maxp.has_android && maxp.has_hdmi && !maxp.prefer_zigbee_zbhci && !maxp.is_beta);
    assert(std::string(maxp.edition_name) == "OpenStation Max" && std::string(maxp.ota_channel) == "max");
    assert(onep.has_android && onep.has_hdmi && !onep.has_zigbee && onep.has_rotary_volume && onep.is_beta);
    assert(std::string(onep.edition_name) == "OpenStation One" && std::string(onep.ota_channel) == "one");
    assert(onep.ring_led_count == 24 && !onep.has_led_matrix && onep.default_android_sdk == 23);
    assert(midi.ring_led_count == 24 && midi.logo_led_count == 6 && midi.has_clock_segments);

    // 2. OTA cross-flash & per-device channel protection
    assert(is_manifest_device_allowed("cucumber", midi));
    assert(!is_manifest_device_allowed("yandexstation_2", midi));
    assert(!is_manifest_device_allowed("tulip-d1", midi));
    assert(!is_manifest_device_allowed("", midi));
    assert(is_manifest_device_allowed("yandexstation_2", maxp));
    assert(!is_manifest_device_allowed("cucumber", maxp));
    assert(!is_manifest_device_allowed("yandexstation", maxp));
    assert(is_manifest_device_allowed("tulip-d1", onep));
    assert(is_manifest_device_allowed("yandexstation", onep));
    assert(!is_manifest_device_allowed("yandexstation_2", onep));
    assert(!is_manifest_device_allowed("cucumber", onep));

    assert(is_manifest_channel_allowed("", maxp));
    assert(is_manifest_channel_allowed("max", maxp));
    assert(!is_manifest_channel_allowed("midi", maxp));
    assert(!is_manifest_channel_allowed("one", maxp));
    assert(is_manifest_channel_allowed("midi", midi));
    assert(!is_manifest_channel_allowed("max", midi));
    assert(is_manifest_channel_allowed("one", onep));
    assert(!is_manifest_channel_allowed("max", onep));
    assert(!is_manifest_channel_allowed("midi", onep));

    // 3. ALSA PCM discovery for Station Midi (FS2105 smart-PA + PDM mic array + loopback ref)
    const std::string sample_pcm =
        "00-00: dummy-playback : dummy : playback 1\n"
        "00-01: fs2105-tdm-speaker : fs2105 : playback 1\n"
        "00-02: aml-pdm-dmic-mic : pdm : capture 1\n"
        "00-03: aec-loopback-ref : loop : playback 1 : capture 1\n";
    const auto eps = parse_proc_asound_pcm(sample_pcm);
    assert(eps.size() == 4);
    const auto sel = select_midi_audio_endpoints(eps);
    assert(sel.playback && sel.playback->card == 0 && sel.playback->device == 1);
    assert(sel.playback->dev_path(false) == "/dev/snd/pcmC0D1p");
    assert(sel.capture && sel.capture->card == 0 && sel.capture->device == 2);
    assert(sel.capture->dev_path(true) == "/dev/snd/pcmC0D2c");
    assert(sel.loopback && sel.loopback->card == 0 && sel.loopback->device == 3);

    // 4. LED discovery & writes using a temporary synthetic sysfs directory
    namespace fs = std::filesystem;
    TestDirectory files("midi_leds");
    const fs::path tmp = files.path();
    fs::create_directories(tmp / "led_ring_0");
    fs::create_directories(tmp / "led_logo_0");
    fs::create_directories(tmp / "clock_seg_0");
    {
        std::ofstream(tmp / "led_ring_0" / "multi_intensity") << "0 0 0";
        std::ofstream(tmp / "led_ring_0" / "brightness") << "0";
        std::ofstream(tmp / "led_logo_0" / "brightness") << "0";
        std::ofstream(tmp / "clock_seg_0" / "brightness") << "0";
    }
    const auto leds = discover_midi_leds(tmp.string());
    assert(leds.has_any());
    assert(leds.ring_nodes.size() == 1);
    assert(leds.logo_nodes.size() == 1);
    assert(leds.clock_nodes.size() == 1);
    assert(apply_midi_ring_color(leds, RgbColor{10, 200, 100}) == 1);
    assert(apply_midi_logo_color(leds, RgbColor{0, 255, 0}) == 1);
    assert(apply_midi_clock_brightness(leds, 128) == 1);
    {
        std::string mi;
        std::getline(std::ifstream(tmp / "led_ring_0" / "multi_intensity"), mi);
        assert(mi == "10 200 100");
        std::string br;
        std::getline(std::ifstream(tmp / "led_ring_0" / "brightness"), br);
        assert(br == "200");
        std::string cb;
        std::getline(std::ifstream(tmp / "clock_seg_0" / "brightness"), cb);
        assert(cb == "128");
    }
    const auto logo = tmp / "led_logo_0";
    assert(!fs::exists(logo / "multi_intensity"));
    const auto logo_brightness = [&]() {
        std::string value;
        std::ifstream input(logo / "brightness");
        assert(std::getline(input, value));
        return value;
    };
    assert(logo_brightness() == "182"); // Monochrome fallback uses luma, not the green peak (255).
    assert(apply_midi_logo_color(leds, RgbColor{255, 255, 255}) == 1);
    assert(logo_brightness() == "255");

    // Missing attributes must not be manufactured. A broken RGB node is not a
    // monochrome device and must not be reported as successfully updated.
    fs::create_directory(logo / "multi_intensity");
    assert(apply_midi_logo_color(leds, RgbColor{255, 0, 0}) == 0);
    assert(logo_brightness() == "255");
    fs::remove(tmp / "clock_seg_0" / "brightness");
    assert(apply_midi_clock_brightness(leds, 60) == 0);
    assert(!fs::exists(tmp / "clock_seg_0" / "brightness"));
    fs::remove(tmp / "led_ring_0" / "brightness");
    assert(apply_midi_ring_color(leds, RgbColor{5, 6, 7}) == 0);
    assert(!fs::exists(tmp / "led_ring_0" / "brightness"));

    // 5. Station 1 (tulip-d1 / YNDX-0001) Yst1DspShm binary ABI & SeqLock verification
    static_assert(sizeof(Yst1DspShm) == 156, "Yst1DspShm must match libyst1route.so 156-byte layout");
    {
        Yst1DspShm sample {};
        sample.magic = kYst1DspMagic;
        sample.version = kYst1DspVersion;
        sample.seq = 2;
        sample.current_volume_pct = 73;
        sample.bass_boost_pct = 35;
        sample.eq_bands_db[0] = 2.5f;
        sample.eq_bands_db[8] = 3.0f;
        assert(sample.magic == 0x59535431u && sample.version == 1u);
#if !defined(_WIN32)
        const fs::path shm_path = tmp / "yst1_dsp.shm";
        Yst1DspShmWriter writer;
        assert(writer.open(shm_path.string()));
        writer.update([](Yst1DspShm& s) {
            s.current_volume_pct = 73;
            s.bass_boost_pct = 35;
            s.eq_bands_db[0] = 2.5f;
            s.eq_bands_db[8] = 3.0f;
        });
        writer.close();
        Yst1DspShm read_back {};
        std::ifstream in(shm_path, std::ios::binary);
        in.read(reinterpret_cast<char*>(&read_back), sizeof(read_back));
        assert(in.gcount() == static_cast<std::streamsize>(sizeof(Yst1DspShm)));
        assert(read_back.magic == kYst1DspMagic && read_back.version == kYst1DspVersion);
        assert((read_back.seq & 1u) == 0u && read_back.seq >= 2u);
        assert(read_back.current_volume_pct == 73 && read_back.bass_boost_pct == 35);
        assert(read_back.eq_bands_db[0] == 2.5f && read_back.eq_bands_db[8] == 3.0f);
#endif
    }

    std::puts("midi_platform_test: PASS");
    return 0;
}
