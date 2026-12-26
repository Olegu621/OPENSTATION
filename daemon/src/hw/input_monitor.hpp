#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "hw/remote_keys.hpp"
#include "hw/tulip_hw.hpp"

namespace openstation {

enum class HwEventType {
    RotaryUp,
    RotaryDown,
    MuteToggle,
    MuteOn,
    MuteOff,
    MuteSyncOn,
    MuteSyncOff,
    ActionShort,
    ActionLong,
    JackPlugged,
    JackUnplugged,
    BluetoothToggle,
    HomePress,
    RemoteAssistantDown,
    RemoteAssistant,
    RemoteAssistantDouble,
    RemoteAssistantLong,
    RemoteAssistantRelease,
    RemoteLeftLong,
    RemoteRightLong,
    RemoteBackLong,
    RemotePlaySingle,
    RemotePlayDouble,
    RemotePower,
    RemoteCecPower,
    RemoteVolumeUp,
    RemoteVolumeDown,
    RemoteVolumeMute
};

// Physical switch transitions and startup sync must reach the mic even
// while a timer is ringing. Sync notifications are never user gestures.
inline constexpr bool is_mute_switch(HwEventType ev) {
    return ev == HwEventType::MuteOn || ev == HwEventType::MuteOff ||
           ev == HwEventType::MuteSyncOn || ev == HwEventType::MuteSyncOff;
}

class InputMonitor {
public:
    using Callback = std::function<void(HwEventType)>;

    InputMonitor() = default;
    ~InputMonitor();

    bool start(Callback cb);
    void stop();

    void set_remote_assistant_double_enabled(bool en) { remote_assistant_double_.store(en); }
    bool headphone_plugged() const { return hp_plugged_.load(); }
    bool mic_hardware_muted() const { return mute_latched_.load(); }
    void seed_headphone_state(bool plugged) { hp_plugged_.store(plugged); }

private:
    enum class DevRole { Keypad, Rotary, HeadphoneJack, RemoteControl, MuteSwitch };
    struct WatchedFd {
        int fd = -1;
        DevRole role = DevRole::RemoteControl;
        std::string name;
        std::string path;
        bool sync_lost = false;
        RemoteAssistantPress assistant_press{};
        RemoteKeyGestureTracker assistant_gesture{};
        RemoteKeyGestureTracker left_gesture{};
        RemoteKeyGestureTracker right_gesture{};
        RemoteKeyGestureTracker back_gesture{};
        RemoteKeyGestureTracker play_gesture{};
    };

    void scan_devices();
    void sync_switches(int fd, DevRole role);
    void poll_loop();

    Callback cb_;
    std::vector<WatchedFd> fds_;
    std::atomic<bool> running_{false};
    std::atomic<bool> hp_plugged_{false};
    std::atomic<bool> mute_latched_{false};
    MuteButtonTracker mute_tracker_;
    hw::TulipGpioInput tulip_gpio_;
    std::atomic<bool> remote_assistant_double_{true};
    std::thread worker_;
};

} // namespace openstation
