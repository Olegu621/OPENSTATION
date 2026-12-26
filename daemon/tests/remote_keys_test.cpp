#include "hw/input_monitor.hpp"
#include <cassert>

int main() {
    using openstation::allow_remote_track_shortcut;
    using openstation::reserved_remote_arrows;
    assert(reserved_remote_arrows("mCurrentFocus=Window{123 u0 com.openstation.launcher/.ZigbeeActivity}"));
    assert(reserved_remote_arrows("mCurrentFocus=Window{123 u0 com.openstation.launcher/com.openstation.launcher.SetupWizardActivity}"));
    assert(!reserved_remote_arrows("mCurrentFocus=Window{123 u0 com.openstation.launcher/.MainActivity}"));
    assert(!reserved_remote_arrows("mCurrentFocus=Window{123 u0 org.browser/.ZigbeeActivity}"));
    assert(allow_remote_track_shortcut("  mCurrentFocus=Window{ad6d322 u0 com.openstation.launcher/.MainActivity}"));
    assert(allow_remote_track_shortcut("mCurrentFocus=null"));
    assert(!allow_remote_track_shortcut("mCurrentFocus=Window{123 u0 org.browser/.Browser}"));
    assert(!allow_remote_track_shortcut("mCurrentFocus=Window{123 u0 org.com.openstation.launcher/.Helper}"));
    assert(!allow_remote_track_shortcut(""));
    assert(openstation::is_remote_assistant_key("Yandex Remote", KEY_SEARCH));
    assert(openstation::is_remote_assistant_key("Yandex Remote 2", KEY_SEARCH));
    assert(openstation::is_remote_assistant_key("Yandex Remote 4", 194));
    assert(openstation::is_remote_assistant_key("YNDX-0006", KEY_VOICECOMMAND));
    assert(!openstation::is_remote_assistant_key("Generic Remote", KEY_SEARCH));
    assert(!openstation::is_remote_assistant_key("Yandex Remote", KEY_RIGHT));
    using namespace std::chrono;
    using openstation::RemoteAssistantGesture;
    openstation::RemoteAssistantPress press;
    const auto t = openstation::RemoteAssistantPress::Clock::now();
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.pressed());
    assert(press.event(1, t + milliseconds(100)) == RemoteAssistantGesture::None);
    assert(press.event(2, t + milliseconds(200)) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(300)) == RemoteAssistantGesture::Short);
    assert(!press.pressed());
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.event(1, t + milliseconds(710)) == RemoteAssistantGesture::None);
    assert(press.tick(t + milliseconds(799)) == RemoteAssistantGesture::None);
    assert(press.tick(t + milliseconds(800)) == RemoteAssistantGesture::Long);
    assert(press.long_active());
    assert(press.event(1, t + milliseconds(810)) == RemoteAssistantGesture::None);
    assert(press.event(2, t + milliseconds(820)) == RemoteAssistantGesture::None);
    assert(press.tick(t + milliseconds(900)) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(1000)) == RemoteAssistantGesture::None);
    assert(!press.long_active());
    assert(press.event(1, t) == RemoteAssistantGesture::None);
    assert(press.event(0, t + milliseconds(900)) == RemoteAssistantGesture::Long);
    assert(press.event(0, t + milliseconds(1000)) == RemoteAssistantGesture::None);

    // Multi-tap & long press tracker for blind remote bindings
    using openstation::RemoteGesture;
    openstation::RemoteKeyGestureTracker gk;
    // Single tap with double-click detection waits 340ms before emitting Short
    assert(gk.event(1, t, true) == RemoteGesture::None);
    assert(gk.event(0, t + milliseconds(90), true) == RemoteGesture::None);
    assert(gk.tick(t + milliseconds(250)) == RemoteGesture::None);
    assert(gk.tick(t + milliseconds(440)) == RemoteGesture::Short);

    // Double tap emits Double right on 2nd release
    assert(gk.event(1, t + seconds(1), true) == RemoteGesture::None);
    assert(gk.event(0, t + seconds(1) + milliseconds(80), true) == RemoteGesture::None);
    assert(gk.event(1, t + seconds(1) + milliseconds(200), true) == RemoteGesture::None);
    assert(gk.event(0, t + seconds(1) + milliseconds(280), true) == RemoteGesture::Double);
    assert(gk.tick(t + seconds(2)) == RemoteGesture::None);

    // Long press fires via tick at 650ms and suppresses release
    assert(gk.event(1, t + seconds(3), true) == RemoteGesture::None);
    assert(gk.event(2, t + seconds(3) + milliseconds(400), true) == RemoteGesture::None);
    assert(gk.tick(t + seconds(3) + milliseconds(650)) == RemoteGesture::Long);
    assert(gk.event(0, t + seconds(3) + milliseconds(900), true) == RemoteGesture::None);

    // Holding Alice with double tap enabled must neither start the wizard twice
    // nor wake the assistant when the button is released.
    const auto held = t + seconds(5);
    assert(gk.event(1, held, true, 800) == RemoteGesture::None);
    assert(gk.tick(held + milliseconds(799), 800) == RemoteGesture::None);
    assert(gk.tick(held + milliseconds(800), 800) == RemoteGesture::Long);
    assert(gk.event(2, held + milliseconds(900), true, 800) == RemoteGesture::None);
    assert(gk.event(0, held + seconds(2), true, 800) == RemoteGesture::None);
    assert(gk.tick(held + seconds(3), 800) == RemoteGesture::None);

    // Physical Mute latching switch: value=1 (latched IN) -> MuteOn, value=0 (popped OUT) -> MuteOff;
    // 5 rapid clicks (alternating 1/0 within 900ms, e.g. ~600ms hardware clicks) -> BluetoothToggle
    using openstation::MuteButtonTracker;
    using openstation::HwEventType;
    static_assert(openstation::is_mute_switch(HwEventType::MuteSyncOn));
    static_assert(openstation::is_mute_switch(HwEventType::MuteSyncOff));
    static_assert(openstation::is_mute_switch(HwEventType::MuteOn));
    static_assert(openstation::is_mute_switch(HwEventType::MuteOff));
    static_assert(!openstation::is_mute_switch(HwEventType::ActionShort));
    static_assert(MuteButtonTracker::effective_muted(false, true));
    static_assert(!MuteButtonTracker::effective_muted(false, false));
    for (auto v : {"ON", "true", "1"})
        assert(MuteButtonTracker::mqtt_action(v) == MuteButtonTracker::Action::MuteOn);
    for (auto v : {"OFF", "false", "0"})
        assert(MuteButtonTracker::mqtt_action(v) == MuteButtonTracker::Action::MuteOff);
    for (auto v : {"", " ", "OFFLINE", "no", "2"})
        assert(MuteButtonTracker::mqtt_action(v) == MuteButtonTracker::Action::None);
    static_assert(MuteButtonTracker::initial_muted(true, false));
    static_assert(MuteButtonTracker::initial_muted(true, true));
    static_assert(MuteButtonTracker::initial_muted(false, true));
    static_assert(!MuteButtonTracker::initial_muted(false, false));
    MuteButtonTracker mute;
    assert(mute.on_switch_event(0, t).mute == MuteButtonTracker::Action::None);
    mute.seed_state(false);
    assert(mute.on_switch_event(0, t).mute == MuteButtonTracker::Action::None);
    // Repeated same-state contact bounce within 40ms is ignored
    auto r1 = mute.on_switch_event(1, t);
    assert(r1.mute == MuteButtonTracker::Action::MuteOn && !r1.bluetooth_toggle);
    auto rb = mute.on_switch_event(1, t + milliseconds(15));
    assert(rb.mute == MuteButtonTracker::Action::None && !rb.bluetooth_toggle);
    for (int ms : {65, 145, 300, 450}) {
        auto duplicate = mute.on_switch_event(1, t + milliseconds(ms));
        assert(duplicate.mute == MuteButtonTracker::Action::None && !duplicate.bluetooth_toggle);
    }
    // EV_KEY repeat (value=2) is ignored
    auto rr = mute.on_switch_event(2, t + milliseconds(100));
    assert(rr.mute == MuteButtonTracker::Action::None && !rr.bluetooth_toggle);
    // Popping switch OUT ~610ms later -> immediate MuteOff (2nd click of 5-tap sequence)
    auto r2 = mute.on_switch_event(0, t + milliseconds(610));
    assert(r2.mute == MuteButtonTracker::Action::MuteOff && !r2.bluetooth_toggle);
    // 3rd, 4th, 5th clicks at ~620ms intervals complete BluetoothToggle on tap 5 while syncing state
    auto r3 = mute.on_switch_event(1, t + milliseconds(1230));
    assert(r3.mute == MuteButtonTracker::Action::MuteOn && !r3.bluetooth_toggle);
    auto r4 = mute.on_switch_event(0, t + milliseconds(1850));
    assert(r4.mute == MuteButtonTracker::Action::MuteOff && !r4.bluetooth_toggle);
    auto r5 = mute.on_switch_event(1, t + milliseconds(2470));
    assert(r5.mute == MuteButtonTracker::Action::MuteOn && r5.bluetooth_toggle);
    // Slow press after >900ms restarts tap count
    auto r6 = mute.on_switch_event(0, t + seconds(4));
    assert(r6.mute == MuteButtonTracker::Action::MuteOff && !r6.bluetooth_toggle);

    // Power / sleep button state tracker (handles normal toggle, Android race on wake, bounce, and CEC echo)
    assert(openstation::is_remote_power_key(KEY_POWER));
    assert(openstation::is_remote_power_key(KEY_SLEEP));
    assert(openstation::is_remote_power_key(152));
    assert(!openstation::is_remote_power_key(KEY_HOMEPAGE));
    // Power-only input nodes must also get opened when their names are unfamiliar.
    for (int code : {KEY_POWER, KEY_SLEEP, KEY_POWER2, KEY_SUSPEND, 152}) {
        assert(openstation::is_remote_power_key(code));
        assert(openstation::has_remote_keys([code](int key) { return key == code; }));
    }
    assert(!openstation::has_remote_keys([](int key) { return key == KEY_A || key == 152; }));
    // Split BLE HID Consumer-Control sub-devices exposing only Vol+/Vol- (e.g. remote volume nodes)
    // must be watched, while full keyboards with KEY_A are still excluded.
    assert(openstation::has_remote_keys([](int key) { return key == KEY_VOLUMEUP || key == KEY_VOLUMEDOWN; }));
    assert(!openstation::has_remote_keys([](int key) {
        return key == KEY_A || key == KEY_VOLUMEUP || key == KEY_VOLUMEDOWN;
    }));
    assert(openstation::is_remote_volume_key(KEY_VOLUMEUP));
    assert(openstation::is_remote_volume_key(KEY_VOLUMEDOWN));
    assert(openstation::is_remote_volume_key(KEY_MUTE));
    assert(!openstation::is_remote_volume_key(KEY_HOMEPAGE));
    assert(openstation::is_cec_input("HDMI-CEC"));
    assert(openstation::is_cec_input("aml_cec"));
    assert(!openstation::is_cec_input("Yandex Remote"));

    using PowerTracker = openstation::RemotePowerStateTracker;
    PowerTracker pwr(true);
    assert(pwr.is_awake());
    // 1. Awake -> press Power -> EnterSleep
    assert(pwr.on_remote_power_press(false, 5000) == PowerTracker::Decision::EnterSleep);
    assert(!pwr.is_awake());
    // Bounce within 850ms is ignored
    assert(pwr.on_remote_power_press(false, 5400) == PowerTracker::Decision::Ignore);
    // Broadcast ACTION_SCREEN_OFF arrives at 5080
    pwr.on_screen_state_reported(false, 5080);
    assert(!pwr.is_awake());
    // 2. While asleep, Android wakes up from hardware KEY_POWER and fires ACTION_SCREEN_ON 40ms before InputMonitor
    pwr.on_screen_state_reported(true, 10000);
    assert(pwr.on_remote_power_press(false, 10040) == PowerTracker::Decision::CompleteWake);
    assert(pwr.is_awake());
    // Next Power press >850ms later sleeps cleanly again
    assert(pwr.on_remote_power_press(false, 12000) == PowerTracker::Decision::EnterSleep);
    // 3. Direct wake when screen_state still reports asleep
    assert(pwr.on_remote_power_press(false, 13000) == PowerTracker::Decision::CompleteWake);
    // 4. CEC echo suppression within 4500ms of daemon CEC standby/wake
    pwr.note_cec_power_tx(15000);
    assert(pwr.on_remote_power_press(true, 15500) == PowerTracker::Decision::Ignore);
    assert(pwr.on_remote_power_press(true, 18500) == PowerTracker::Decision::Ignore);
    assert(pwr.on_remote_power_press(true, 19600) == PowerTracker::Decision::EnterSleep);
    // 5. While awake, if Android handles hardware KEY_POWER first and fires ACTION_SCREEN_OFF 40ms
    // before InputMonitor sees KEY_POWER, complete sleep instead of immediately waking HDMI back up.
    pwr.on_screen_state_reported(true, 22000);
    assert(pwr.is_awake());
    pwr.on_screen_state_reported(false, 24000);
    assert(pwr.on_remote_power_press(false, 24040) == PowerTracker::Decision::EnterSleep);
    assert(!pwr.is_awake());
    // Subsequent genuine press >850ms later wakes normally
    assert(pwr.on_remote_power_press(false, 25500) == PowerTracker::Decision::CompleteWake);
    // 6. Voice/web turned off only the TV via HDMI-CEC standby while station stays awake:
    //    the very next physical/mobile remote Power press MUST wake the TV instead of sleeping!
    pwr.note_tv_standby(30000);
    assert(pwr.is_awake());
    assert(pwr.is_tv_standby_only());
    // Immediate CEC echo is still suppressed within 4.5s
    assert(pwr.on_remote_power_press(true, 30500) == PowerTracker::Decision::Ignore);
    // Physical Yandex remote / mobile Power press immediately wakes the TV (no 4.5s wait)
    assert(pwr.on_remote_power_press(false, 31000) == PowerTracker::Decision::CompleteWake);
    assert(pwr.is_awake());
    assert(!pwr.is_tv_standby_only());
    // And after TV wakes back up via its own IR remote, clear_tv_standby() restores normal sleep toggle
    pwr.note_tv_standby(40000);
    pwr.clear_tv_standby();
    assert(pwr.on_remote_power_press(false, 42000) == PowerTracker::Decision::EnterSleep);
    // If Android subsequently sleeps while tv_standby_only is set, screen-off clears the TV-only flag
    pwr.set_explicit_awake(true, 50000);
    pwr.note_tv_standby(51000);
    pwr.on_screen_state_reported(false, 52000);
    assert(!pwr.is_tv_standby_only());
    return 0;
}
