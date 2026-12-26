#pragma once

#include "utils/json_min.hpp"

#include <cstdint>
#include <limits>
#include <map>
#include <string>

namespace openstation {

// Invalid input must not silently become relay 1 or a write of numeric zero.
// The client rejects negative channels and non-finite numeric command values.
inline int tuya_command_channel(const json::Value& args) {
    const auto* field = args.get("channel");
    if (!field) return 0;
    const auto number = field->as_double(-1);
    const int channel = field->as_int(-1);
    return channel >= 1 && channel <= 8 && number == channel ? channel : -1;
}

inline double tuya_command_number(const json::Value& args) {
    const auto* field = args.get("value");
    constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    return field ? field->as_double(missing) : missing;
}

// Protected by the same mutex as TuyaConfig. Network I/O is outside the lock.
// A response may finish after a new QR, a device edit, or a full account reset.
class TuyaRuntime {
public:
    using Keys = std::map<std::string, std::string>;

    uint64_t begin_login() {
        qr_token_.clear();
        return ++login_epoch_;
    }

    bool finish_start(uint64_t ticket, const std::string& token) {
        if (ticket != login_epoch_) return false;
        qr_token_ = token;
        return true;
    }

    bool active(const std::string& token) const {
        return !token.empty() && token == qr_token_;
    }

    bool cancel(const std::string& token) {
        if (!active(token)) return false;
        begin_login();
        return true;
    }

    uint64_t login_epoch() const { return login_epoch_; }
    uint64_t begin_fetch() { return ++fetch_epoch_; }

    bool publish(uint64_t ticket, const json::Value* devices, const Keys& keys) {
        if (ticket != fetch_epoch_) return false;
        if (!devices || !devices->is_arr()) return false;
        devices_ = *devices;
        keys_.clear();
        for (const auto& kv : keys) {
            if (kv.second.size() == 16) keys_[kv.first] = kv.second;
        }
        return true;
    }

    const json::Value& devices() const { return devices_; }
    const Keys& keys() const { return keys_; }

    void invalidate_devices() {
        ++fetch_epoch_;
        devices_ = json::Value::make_arr();
    }

    void reset() {
        begin_login();
        invalidate_devices();
        keys_.clear();
    }

private:
    uint64_t login_epoch_ = 0;
    uint64_t fetch_epoch_ = 0;
    std::string qr_token_;
    json::Value devices_ = json::Value::make_arr();
    Keys keys_;
};

} // namespace openstation
