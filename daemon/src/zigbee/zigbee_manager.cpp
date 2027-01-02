#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_probe_policy.hpp"
#include "platform/device_profile.hpp"
#include "utils/logger.hpp"
#include "utils/text.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <tuple>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace openstation {

#ifdef OPENSTATION_RUST_ZIGBEE
extern "C" uint32_t os_zigbee_probe_delay_ms(uint64_t missing_ms, bool expected);
#else
static uint32_t os_zigbee_probe_delay_ms(uint64_t missing_ms, bool expected) {
    return missing_ms < 90000 ? 2500 : (expected ? 12000 : 30000);
}
#endif

#ifdef OPENSTATION_RUST_ZIGBEE
struct RelayLane { bool known, on, pending; };
struct RelayBank { RelayLane lanes[4]; uint8_t primary; };
struct RelayRequest {
    unsigned count, endpoint, event;
    uint16_t short_addr;
    bool zbhci, value;
    RelayBank state;
};
static_assert(sizeof(RelayRequest) == 32 && offsetof(RelayRequest, state) == 16);
using RelaySend = bool(*)(void*, uint16_t, uint16_t, uint8_t, uint8_t, uint8_t, const uint8_t*, size_t);
extern "C" int os_relay_process(RelayRequest*, const char*, size_t, void*, RelaySend);
extern "C" unsigned os_relay_resolve(uint64_t, const void*, unsigned(*)(const void*, uint64_t));

unsigned ZigbeeManager::relay_route_locked(uint64_t id) const {
    return os_relay_resolve(id, this, [](const void* ctx, uint64_t key) {
        const auto& nodes = static_cast<const ZigbeeManager*>(ctx)->devices_;
        const auto it = nodes.find(key);
        return it == nodes.end() ? 0u : it->second.gang_count();
    });
}

int ZigbeeManager::relay_locked(ZigbeeDevice& d, unsigned ep, RelayEvent event, bool value, const std::string& cmd) {
    // The Rust handler borrows a snapshot, never a pointer into the device map.
    RelayRequest req{d.gang_count(), ep, static_cast<unsigned>(event), d.short_addr,
        transport_.load() == TransportMode::Zbhci, value,
        {{{d.has_on, d.on_state, d.on_reporting_pending}, {}, {}, {}}, d.on_ep}};
    auto& lanes = req.state.lanes;
    for (size_t i = 1; i < std::size(lanes); ++i)
        lanes[i] = {d.gangs[i + 1].known, d.gangs[i + 1].on, d.gangs[i + 1].pending};
    struct Link { ZigbeeManager* manager; ZigbeeDevice* device; } link{this, &d};
    int result = os_relay_process(&req, cmd.data(), cmd.size(), &link,
        [](void* ctx, uint16_t mux, uint16_t cluster, uint8_t dst, uint8_t fc, uint8_t op,
           const uint8_t* bytes, size_t size) {
            auto& out = *static_cast<Link*>(ctx);
            std::vector<uint8_t> data;
            if (size) data.assign(bytes, bytes + size);
            if (mux) return out.manager->send_zbhci_raw(zigbee::zbhci::encode(mux, data));
            out.manager->send_zcl_frame(*out.device, dst, cluster, fc, op, data);
            return true;
        });
    d.on_ep = req.state.primary;
    std::tie(d.has_on, d.on_state, d.on_reporting_pending) = std::tie(lanes[0].known, lanes[0].on, lanes[0].pending);
    for (size_t i = 1; i < std::size(lanes); ++i) {
        auto& g = d.gangs[i + 1];
        std::tie(g.known, g.on, g.pending) = std::tie(lanes[i].known, lanes[i].on, lanes[i].pending);
    }
    return result;
}
#endif

namespace {

constexpr const char* kZigbeeUartPath = "/dev/zigbee_uart";
constexpr const char* kZigbeePowerGpio = "/sys/devices/platform/zigbee/zb-power/value";
constexpr const char* kZigbeeBootGpio = "/sys/devices/platform/zigbee/zb-boot/value";
constexpr const char* kZigbeeResetGpio = "/sys/devices/platform/zigbee/zb-reset/value";

constexpr uint32_t kPropNcpVersion = 0x0002;
constexpr uint32_t kPropHwAddr = 0x0008;
constexpr uint32_t kPropPhyEnabled = 0x0020;
constexpr uint32_t kPropPhyChan = 0x0021;
constexpr uint32_t kPropPhyTxPower = 0x0025;
constexpr uint32_t kPropMacLaddr = 0x0034;
constexpr uint32_t kPropMacSaddr = 0x0035;
constexpr uint32_t kPropMacPanId = 0x0036;
constexpr uint32_t kPropMacRawEn = 0x0037;
constexpr uint32_t kPropStreamRaw = 0x0071;
constexpr uint32_t kPropSrcMatchEn = 0x1303;
constexpr uint32_t kPropSrcMatchShort = 0x1304;
constexpr uint32_t kPropSrcMatchExt = 0x1305;

constexpr int64_t kZigbeeEpochOffsetSec = 946684800LL; // 2000-01-01T00:00:00Z - 1970-01-01T00:00:00Z

bool read_urandom(uint8_t* out, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, out + got, n - got);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
    }
    close(fd);
    return got == n;
}

std::string bytes_to_hex(const uint8_t* data, size_t len) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

bool hex_to_bytes(const std::string& hex, uint8_t* out, size_t expected_len) {
    if (hex.size() != expected_len * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (size_t i = 0; i < expected_len; ++i) {
        int hi = nib(hex[i * 2]);
        int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string sanitize_device_text(const std::string& raw, size_t max_len = 64) {
    std::string out;
    out.reserve(std::min(raw.size(), max_len));
    for (size_t i = 0; i < raw.size() && out.size() < max_len;) {
        const auto n = utf8_valid_seq_len(raw, i);
        const auto c = static_cast<unsigned char>(raw[i]);
        if (!n || c < 0x20 || c == 0x7F) { ++i; continue; }
        if (out.size() + n > max_len) break;
        out.append(raw, i, n);
        i += n;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

} // namespace

ZigbeeManager::~ZigbeeManager() {
    stop();
}

int64_t ZigbeeManager::steady_ms_now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t ZigbeeManager::epoch_sec_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string ZigbeeManager::normalize_ascii_lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool ZigbeeManager::write_sysfs_gpio(const char* path, const char* val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t w = write(fd, val, strlen(val));
    close(fd);
    return w > 0;
}

static zigbee::ZigbeeProbeResult probe_station_uart(bool* insmod_tried) {
    zigbee::ZigbeeProbePaths paths;
    paths.prefer_tty_s2 = platform::current_profile().prefer_zigbee_zbhci;
    return zigbee::probe_zigbee_hardware(paths, insmod_tried);
}

void ZigbeeManager::start(const ZigbeeConfig& cfg, ZigbeeCallbacks cb) {
    if (running_.load()) return;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        cfg_ = cfg;
    }
    cb_ = std::move(cb);

    if (platform::current_profile().prefer_zigbee_zbhci) {
        transport_.store(TransportMode::Zbhci);
    }

    const auto probe = probe_station_uart(&insmod_tried_);
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        dt_present_ = probe.dt_present;
        pcba_has_zigbee_ = probe.pcba_has_zigbee;
        diag_error_ = probe.diagnostic_error;
        if (!probe.uart_path.empty()) uart_path_ = probe.uart_path;
    }
    expected_by_hw_.store(probe.expected_by_hw);
    if (probe.hardware_present) {
        hw_present_.store(true);
        db_loaded_ = load_network_db();
        LOGI("Zigbee", "Hardware detected at %s (dt=%d, pcba53=%d)",
             probe.uart_path.c_str(), probe.dt_present ? 1 : 0, probe.pcba_has_zigbee ? 1 : 0);
    } else {
        db_loaded_ = false;
        hw_present_.store(false);
        ready_.store(false);
        LOGI("Zigbee", "Zigbee UART not ready yet at startup (expected=%d, dt=%d, pcba53=%d)%s%s",
             probe.expected_by_hw ? 1 : 0, probe.dt_present ? 1 : 0, probe.pcba_has_zigbee ? 1 : 0,
             probe.diagnostic_error.empty() ? "" : ": ", probe.diagnostic_error.c_str());
    }

    // Always run the background worker so late init/hotplug, zb-power sequencing, and diagnostics work.
    running_.store(true);
    worker_ = std::thread(&ZigbeeManager::worker_loop, this, probe_station_uart);
}

void ZigbeeManager::stop() {
    bool was_running;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        was_running = running_.exchange(false);
    }
    if (!was_running) {
        close_uart();
        return;
    }
    cfg_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lk(pending_mu_);
        pending_cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        tx_cv_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
    // No UART may have appeared since boot. Never replace an unread network
    // with an empty coordinator snapshot when shutting down or updating.
    if (db_loaded_) save_network_db(true);
    close_uart();
    ready_.store(false);
}

void ZigbeeManager::update_config(const ZigbeeConfig& cfg) {
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        const bool changed = cfg_.channel != cfg.channel || cfg_.enabled != cfg.enabled;
        cfg_ = cfg;
        if (!changed) return;
        cfg_dirty_.store(true);
    }
    cfg_cv_.notify_one();
}

void ZigbeeManager::close_uart() {
    std::lock_guard<std::mutex> lk(uart_write_mu_);
    if (uart_fd_ >= 0) {
        close(uart_fd_);
        uart_fd_ = -1;
    }
}

uint8_t ZigbeeManager::alloc_tid() {
    uint8_t t = static_cast<uint8_t>((next_tid_.fetch_add(1) % 15u) + 1u);
    return t;
}

bool ZigbeeManager::send_mux_spinel_wait(const std::vector<uint8_t>& spinel,
                                         std::vector<uint8_t>& reply_out,
                                         int timeout_ms) {
    if (spinel.empty()) return false;
    // Serialize request+response waiters across threads since pending_ is single-slot.
    std::lock_guard<std::mutex> tx_lk(spinel_tx_mu_);
    const uint8_t tid = static_cast<uint8_t>(spinel[0] & 0x0F);
    const bool is_reset_cmd = (tid == 0 && spinel.size() >= 2 && spinel[1] == 0x01);

    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) return false;
    }

    {
        std::lock_guard<std::mutex> plk(pending_mu_);
        pending_.tid = tid;
        pending_.wait_reset = is_reset_cmd;
        pending_.done = false;
        pending_.resp.clear();
    }

    const auto mux = zigbee::encode_mux_spinel(zigbee::hdlc_encode(spinel));
    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) {
            std::lock_guard<std::mutex> plk(pending_mu_);
            pending_.tid = 0;
            pending_.wait_reset = false;
            return false;
        }
        size_t off = 0;
        const auto tx_deadline = std::chrono::steady_clock::now() +
                                 std::chrono::milliseconds(std::max(timeout_ms, 500));
        while (off < mux.size()) {
            if (!running_.load() || std::chrono::steady_clock::now() >= tx_deadline) {
                std::lock_guard<std::mutex> plk(pending_mu_);
                pending_.tid = 0;
                pending_.wait_reset = false;
                return false;
            }
            ssize_t w = write(uart_fd_, mux.data() + off, mux.size() - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    usleep(1000);
                    continue;
                }
                std::lock_guard<std::mutex> plk(pending_mu_);
                pending_.tid = 0;
                pending_.wait_reset = false;
                return false;
            }
            if (w == 0) {
                usleep(1000);
                continue;
            }
            off += static_cast<size_t>(w);
        }
    }

    std::unique_lock<std::mutex> plk(pending_mu_);
    pending_cv_.wait_for(plk, std::chrono::milliseconds(timeout_ms), [&]() {
        return pending_.done || !running_.load();
    });
    if (!pending_.done) {
        pending_.tid = 0;
        pending_.wait_reset = false;
        return false;
    }
    reply_out = std::move(pending_.resp);
    pending_.tid = 0;
    pending_.wait_reset = false;
    return true;
}

bool ZigbeeManager::send_raw_mac_frame(const std::vector<uint8_t>& psdu,
                                         bool csma,
                                         uint8_t retries,
                                         int delay_before_ms,
                                         bool urgent,
                                         uint8_t max_csma_backoffs) {
    if (!ready_.load() || psdu.empty()) return false;
    {
        std::lock_guard<std::mutex> wlk(uart_write_mu_);
        if (uart_fd_ < 0) return false;
    }
    {
        std::lock_guard<std::mutex> lk(tx_mu_);
        if (tx_queue_.size() > 64) tx_queue_.pop_front();
        QueuedTx item;
        item.psdu = psdu;
        item.csma_enabled = csma;
        item.retries = retries;
        item.max_csma_backoffs = max_csma_backoffs;
        item.delay_before_ms = delay_before_ms;
        item.not_before_ms = (delay_before_ms > 0) ? (steady_ms_now() + delay_before_ms) : 0;
        item.urgent = urgent;
        if (urgent) tx_queue_.push_front(std::move(item));
        else tx_queue_.push_back(std::move(item));
    }
    tx_cv_.notify_one();
    return true;
}

void ZigbeeManager::wait_for_config(int timeout_ms) {
    std::unique_lock<std::mutex> lk(cfg_mu_);
    const auto interrupted = [this] { return !running_.load() || cfg_dirty_.load(); };
    if (timeout_ms > 0) cfg_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), interrupted);
    else cfg_cv_.wait(lk, interrupted);
}

bool ZigbeeManager::take_tx(QueuedTx& item) {
    std::unique_lock<std::mutex> lk(tx_mu_);
    while (running_.load()) {
        const int64_t now = steady_ms_now();
        int64_t earliest = 0;
        for (auto it = tx_queue_.begin(); it != tx_queue_.end(); ++it) {
            if (it->not_before_ms <= now) {
                item = std::move(*it);
                tx_queue_.erase(it);
                return true;
            }
            if (!earliest || it->not_before_ms < earliest) earliest = it->not_before_ms;
        }
        // A newly queued request can bring the deadline forward.
        if (earliest) tx_cv_.wait_for(lk, std::chrono::milliseconds(earliest - now));
        else tx_cv_.wait(lk);
    }
    return false;
}

void ZigbeeManager::worker_loop(zigbee::ZigbeeProbeResult (*probe_uart)(bool*)) {
    LOGI("Zigbee", "Starting Zigbee coordinator worker");

    std::thread tx_thread;
    auto start_tx_thread = [&]() {
        if (tx_thread.joinable()) return;
        tx_thread = std::thread([this]() {
            QueuedTx item;
            while (take_tx(item)) {
                if (!running_.load() || !ready_.load()) continue;
                std::vector<uint8_t> reply;
                if (!item.raw_spinel.empty()) {
                    send_mux_spinel_wait(item.raw_spinel, reply, 250);
                    continue;
                }
                int ch = 15;
                {
                    std::lock_guard<std::mutex> slk(state_mu_);
                    ch = channel_;
                }
                auto sp = zigbee::build_spinel_raw_tx(
                    alloc_tid(), item.psdu, static_cast<uint8_t>(ch),
                    item.max_csma_backoffs, item.retries, item.csma_enabled);
                send_mux_spinel_wait(sp, reply, 350);
            }
        });
    };

    int64_t missing_since_ms = -1;
    int spinel_timeouts = 0;
    int reset_attempt = 0;

    while (running_.load()) {
        if (!hw_present_.load()) {
            // Consume only the change that led here. A change during detection
            // still wakes the next wait. On success we read the latest cfg_ below.
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                cfg_dirty_.store(false);
            }
            if (missing_since_ms < 0) missing_since_ms = steady_ms_now();
            const auto probe = probe_uart(&insmod_tried_);
            if (!running_.load()) break;
            bool should_emit = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                dt_present_ = probe.dt_present;
                pcba_has_zigbee_ = probe.pcba_has_zigbee;
                if (probe.diagnostic_error != diag_error_) {
                    diag_error_ = probe.diagnostic_error;
                    should_emit = true;
                }
                if (!probe.uart_path.empty()) uart_path_ = probe.uart_path;
            }
            expected_by_hw_.store(probe.expected_by_hw);
            if (probe.hardware_present) {
                missing_since_ms = -1;
                if (platform::current_profile().prefer_zigbee_zbhci)
                    transport_.store(TransportMode::Zbhci);
                if (!db_loaded_) db_loaded_ = load_network_db();
                hw_present_.store(true);
                LOGI("Zigbee", "Hotplug detected Zigbee UART at %s", probe.uart_path.c_str());
                emit_zigbee_event("hardware_detected");
            } else {
                ready_.store(false);
                if (should_emit) emit_zigbee_event("status_changed");
                wait_for_config(os_zigbee_probe_delay_ms(steady_ms_now() - missing_since_ms,
                                                         probe.expected_by_hw));
                continue;
            }
        }

        ZigbeeConfig cfg_snap;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            cfg_snap = cfg_;
            cfg_dirty_.store(false);
        }

        if (!cfg_snap.enabled) {
            ready_.store(false);
            close_uart();
            wait_for_config();
            continue;
        }

        // Open UART cleanly and sequence EFR32 power + reset GPIOs
        close_uart();
        mux_parser_.reset();
        hdlc_parser_.reset();

        std::string active_uart;
        bool known_hw = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            active_uart = uart_path_.empty() ? std::string(kZigbeeUartPath) : uart_path_;
            known_hw = dt_present_ || pcba_has_zigbee_;
        }

        int fd = open(active_uart.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            const int err_no = errno;
            LOGW("Zigbee", "open %s failed: %s; re-probing in 2.5s", active_uart.c_str(), strerror(err_no));
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_ = std::string("Ошибка открытия ") + active_uart + ": " + strerror(err_no);
            }
            if (err_no == ENOENT || err_no == ENODEV) {
                hw_present_.store(false);
            }
            wait_for_config(2500);
            continue;
        }
        start_tx_thread();
        struct ZigbeeBaudCandidate {
            speed_t speed;
            int rate;
        };
        static constexpr ZigbeeBaudCandidate kZigbeeBauds[] = {
            {B115200, 115200},
            {B460800, 460800},
            {B230400, 230400},
            {B57600, 57600},
        };
        // Try both reset polarities at 115200 first (attempts 0..1), then cycle bauds cleanly.
        const size_t baud_idx = (reset_attempt < 2)
            ? 0
            : (static_cast<size_t>((reset_attempt - 2) / 2) % 4);
        const int reset_mode = reset_attempt % 3;
        const auto& active_baud = kZigbeeBauds[baud_idx];

        struct termios tio{};
        if (tcgetattr(fd, &tio) == 0) {
            cfmakeraw(&tio);
            cfsetispeed(&tio, active_baud.speed);
            cfsetospeed(&tio, active_baud.speed);
            tio.c_cflag |= (CLOCAL | CREAD);
            tio.c_cflag &= ~CRTSCTS;
            tcsetattr(fd, TCSANOW, &tio);
        }
        {
            std::lock_guard<std::mutex> wlk(uart_write_mu_);
            uart_fd_ = fd;
        }

        // Ensure radio power rail is enabled (some revisions gate VCC behind zb-power).
        write_sysfs_gpio(kZigbeePowerGpio, "1\n");
        write_sysfs_gpio(kZigbeeBootGpio, "0\n");
        usleep(45000);
        if (reset_mode == 0) {
            // Active-high reset pulse -> release at 0
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
            usleep(60000);
            write_sysfs_gpio(kZigbeeResetGpio, "0\n");
        } else if (reset_mode == 1) {
            // Active-low reset pulse -> release at 1 (do NOT leave held at 0!)
            write_sysfs_gpio(kZigbeeResetGpio, "0\n");
            usleep(60000);
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
        } else {
            // Soft/idle-high without toggling polarity first
            write_sysfs_gpio(kZigbeeResetGpio, "1\n");
        }
        tcflush(fd, TCIOFLUSH);

        // Spawn reader loop locally in this function? Wait: send_mux_spinel_wait needs reader running!
        // Launch temporary reader or read directly via a dedicated rx thread so init commands use send_mux_spinel_wait cleanly!
        std::atomic<bool> session_alive{true};
        std::atomic<size_t> rx_total{0};
        std::atomic<bool> detected_zbhci{transport_.load() == TransportMode::Zbhci};
        std::thread rx_thread([&]() {
            struct pollfd pfd{fd, POLLIN, 0};
            uint8_t buf[1024];
            while (running_.load() && session_alive.load()) {
                int pr = poll(&pfd, 1, 50);
                if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    LOGW("Zigbee", "UART poll error/hangup (revents=0x%x)", pfd.revents);
                    session_alive.store(false);
                    break;
                }
                if (pr > 0 && (pfd.revents & POLLIN)) {
                    ssize_t n = read(fd, buf, sizeof(buf));
                    if (n > 0) {
                        rx_total.fetch_add(static_cast<size_t>(n));
                        std::vector<zigbee::MuxFrame> mframes;
                        mux_parser_.feed(buf, static_cast<size_t>(n), mframes);
                        for (const auto& mf : mframes) {
                            if (mf.cmd == 0x90) {
                                std::vector<std::vector<uint8_t>> spinels;
                                hdlc_parser_.feed(mf.payload.data(), mf.payload.size(), spinels);
                                for (const auto& sp : spinels) {
                                    handle_spinel_frame(sp);
                                }
                                continue;
                            }
                            if (zigbee::zbhci::is_spinel_rejected_by_zbhci(mf)) {
                                if (!detected_zbhci.exchange(true)) {
                                    const auto ack = zigbee::zbhci::parse_ack(mf);
                                    LOGI("Zigbee", "Detected Telink ZBHCI coprocessor (ACK 0x8000 status=0x02 for 0x%04X)",
                                         ack ? ack->orig_cmd : 0);
                                }
                                continue;
                            }
                            handle_zbhci_frame(mf);
                        }
                    } else if (n == 0) {
                        LOGW("Zigbee", "UART EOF");
                        session_alive.store(false);
                        break;
                    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        LOGW("Zigbee", "UART read error: %s", strerror(errno));
                        session_alive.store(false);
                        break;
                    }
                } else if (pr < 0 && errno != EINTR) {
                    session_alive.store(false);
                    break;
                }
            }
        });

        usleep(350000); // Wait for boot Spinel frame

        bool init_ok = true;
        bool using_zbhci = (transport_.load() == TransportMode::Zbhci);
        std::vector<uint8_t> reply;
        bool ncp_ok = false;
        if (!using_zbhci) {
            ncp_ok = send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropNcpVersion), reply, 800);
            if (!ncp_ok && !detected_zbhci.load() && session_alive.load()) {
                // Soft Spinel CMD_RESET (0x01) for adapters that ignored GPIO reset or were already running.
                send_mux_spinel_wait(std::vector<uint8_t>{0x80, 0x01}, reply, 350);
                usleep(180000);
                if (!detected_zbhci.load()) {
                    ncp_ok = send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropNcpVersion), reply, 900);
                }
            }
            if (!ncp_ok && detected_zbhci.load()) {
                transport_.store(TransportMode::Zbhci);
                using_zbhci = true;
            }
        }
        if (using_zbhci && session_alive.load()) {
            zigbee::zbhci::LocalInfo info;
            if (query_zbhci_local_info(info, 800)) {
                spinel_timeouts = 0;
                const int cfg_ch = std::clamp(cfg_snap.channel, 11, 26);
                if (info.pan_id == 0xFFFF || info.channel == 0) {
                    LOGI("Zigbee", "ZBHCI coordinator not formed yet (pan=0x%04X ch=%u); forming on ch=%d",
                         info.pan_id, static_cast<unsigned>(info.channel), cfg_ch);
                    send_zbhci_raw(zigbee::zbhci::build_channel_set(static_cast<uint8_t>(cfg_ch)));
                    usleep(60000);
                    send_zbhci_raw(zigbee::zbhci::build_dongle_mode_set(1));
                    usleep(60000);
                    send_zbhci_raw(zigbee::zbhci::encode(zigbee::zbhci::kCmdBdbCommissionFormation));
                    usleep(400000);
                    zigbee::zbhci::LocalInfo updated;
                    if (query_zbhci_local_info(updated, 800)) info = updated;
                }
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    diag_error_.clear();
                    ncp_version_ = "Telink ZBHCI";
                    if (info.ieee != 0) coord_ieee_ = info.ieee;
                    if (info.pan_id != 0 && info.pan_id != 0xFFFF) {
                        pan_id_ = info.pan_id;
                    } else if (coord_ieee_ != 0 && (pan_id_ == 0 || pan_id_ == 0xFFFF)) {
                        pan_id_ = static_cast<uint16_t>(0x1000u | (coord_ieee_ & 0x6FFFu));
                    }
                    if (info.ext_pan_id != 0) {
                        ext_pan_id_ = info.ext_pan_id;
                    } else if (ext_pan_id_ == 0 && coord_ieee_ != 0) {
                        ext_pan_id_ = coord_ieee_;
                    }
                    channel_ = (info.channel >= 11 && info.channel <= 26) ? static_cast<int>(info.channel) : cfg_ch;
                }
                LOGI("Zigbee", "Telink ZBHCI synced on %s (%d baud, reset_mode=%d, IEEE=%s)",
                     active_uart.c_str(), active_baud.rate, reset_mode,
                     zigbee::ieee_to_hex(info.ieee).c_str());
                init_ok = true;
            } else {
                ++spinel_timeouts;
                ++reset_attempt;
                LOGW("Zigbee", "ZBHCI local info query timed out on %s (baud=%d, reset_mode=%d, rx_bytes=%zu, attempt=%d)",
                     active_uart.c_str(), active_baud.rate, reset_mode, rx_total.load(), spinel_timeouts);
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    diag_error_ = std::string("Нет ответа ZBHCI от ") + active_uart +
                                  " (" + std::to_string(active_baud.rate) + " бод, попытка " +
                                  std::to_string(spinel_timeouts) + ")";
                }
                init_ok = false;
            }
        } else if (!ncp_ok) {
            ++spinel_timeouts;
            ++reset_attempt;
            LOGW("Zigbee", "Spinel NCP_VERSION query timed out on %s (baud=%d, reset_mode=%d, rx_bytes=%zu, attempt=%d)",
                 active_uart.c_str(), active_baud.rate, reset_mode, rx_total.load(), spinel_timeouts);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_ = std::string("Нет ответа Spinel от ") + active_uart +
                              " (" + std::to_string(active_baud.rate) + " бод, попытка " +
                              std::to_string(spinel_timeouts) + ")";
            }
            if (!known_hw && active_uart == "/dev/ttyS4" && spinel_timeouts >= 6) {
                hw_present_.store(false);
            }
            init_ok = false;
        } else {
            spinel_timeouts = 0;
            LOGI("Zigbee", "Spinel NCP synced on %s (%d baud, reset_mode=%d)",
                 active_uart.c_str(), active_baud.rate, reset_mode);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                diag_error_.clear();
            }
            if (reply.size() > 3 && reply[1] == 0x06 && reply[2] == 0x02) {
                std::string ver(reinterpret_cast<const char*>(reply.data() + 3), reply.size() - 3);
                while (!ver.empty() && ver.back() == '\0') ver.pop_back();
                std::lock_guard<std::mutex> lk(state_mu_);
                ncp_version_ = ver;
            }
            if (send_mux_spinel_wait(zigbee::build_spinel_prop_get(alloc_tid(), kPropHwAddr), reply, 600) &&
                reply.size() >= 11 && reply[1] == 0x06 && reply[2] == 0x08) {
                const uint64_t eui_be = zigbee::read_be64(reply.data() + 3);
                std::lock_guard<std::mutex> lk(state_mu_);
                coord_ieee_ = eui_be;
                if (ext_pan_id_ == 0 || (devices_.empty() && ext_pan_id_ == zigbee::byte_swap64(coord_ieee_))) {
                    ext_pan_id_ = coord_ieee_;
                }
                if (pan_id_ == 0 || pan_id_ == 0xFFFF ||
                    (devices_.empty() && pan_id_ == static_cast<uint16_t>(0x1000u | (zigbee::byte_swap64(coord_ieee_) & 0x6FFFu)))) {
                    pan_id_ = static_cast<uint16_t>(0x1000u | (coord_ieee_ & 0x6FFFu));
                }
            }
        }

        if (init_ok && !using_zbhci) {
            uint64_t cie = 0;
            uint16_t pid = 0x1A62;
            int ch = std::clamp(cfg_snap.channel, 11, 26);
            int pwr = std::clamp(cfg_snap.tx_power_dbm, -20, 20);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                cie = coord_ieee_;
                pid = pan_id_;
                channel_ = ch;
                src_matched_exts_.clear();
                src_matched_shorts_.clear();
            }

            std::vector<uint8_t> laddr_bytes;
            zigbee::write_be64(laddr_bytes, cie);
            std::vector<uint8_t> saddr_bytes{0x00, 0x00};
            std::vector<uint8_t> pan_bytes;
            zigbee::write_le16(pan_bytes, pid);

            bool setup_ok = true;
            auto set_prop_checked = [&](uint32_t prop, const std::vector<uint8_t>& val, int timeout_ms, bool required) {
                if (!send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), prop, val), reply, timeout_ms)) {
                    LOGW("Zigbee", "Spinel prop_set 0x%04X failed (required=%d)", prop, required ? 1 : 0);
                    if (required) setup_ok = false;
                }
            };
            set_prop_checked(kPropPhyEnabled, {1}, 400, true);
            set_prop_checked(kPropMacRawEn, {1}, 400, true);
            set_prop_checked(kPropMacLaddr, laddr_bytes, 400, true);
            set_prop_checked(kPropMacSaddr, saddr_bytes, 400, true);
            set_prop_checked(kPropMacPanId, pan_bytes, 400, true);
            set_prop_checked(kPropPhyTxPower, {static_cast<uint8_t>(static_cast<int8_t>(pwr))}, 400, false);
            set_prop_checked(kPropPhyChan, {static_cast<uint8_t>(ch)}, 400, true);
            set_prop_checked(kPropSrcMatchEn, {1}, 400, false);
            set_prop_checked(kPropSrcMatchShort, {}, 300, false);
            set_prop_checked(kPropSrcMatchExt, {}, 300, false);

            if (!setup_ok) {
                LOGW("Zigbee", "Spinel radio init incomplete; retrying link");
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    diag_error_ = "Ошибка настройки радиомодуля Spinel; повтор инициализации";
                }
                init_ok = false;
            }
        }

        if (init_ok) {
            // First successful start may have created a network from scratch.
            db_loaded_ = true;
            ready_.store(true);
            save_network_db(true);
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                LOGI("Zigbee", "Coordinator ready: NCP='%s' IEEE=%s PAN=0x%04X Ch=%d Devices=%zu",
                     ncp_version_.c_str(), zigbee::ieee_to_hex(coord_ieee_).c_str(),
                     pan_id_, channel_, devices_.size());
            }
            emit_zigbee_event("ready");

            {
                std::lock_guard<std::mutex> lk(state_mu_);
                for (auto& kv : devices_) {
                    if (!using_zbhci
#ifdef OPENSTATION_RUST_ZIGBEE
                        || kv.second.multi_gang()
#endif
                    ) restore_reporting_locked(kv.second);
                }
            }

            // Periodic maintenance loop (DB flush, permit join expiry, offline detection)
            while (running_.load() && session_alive.load() && !cfg_dirty_.load()) {
                usleep(500000);
                const int64_t now_ms = steady_ms_now();
                const int64_t now_ep = epoch_sec_now();
                bool need_save = false;
                bool pj_expired = false;
                {
                    std::lock_guard<std::mutex> lk(state_mu_);
                    if (permit_join_until_ms_ > 0 && now_ms >= permit_join_until_ms_) {
                        permit_join_until_ms_ = 0;
                        pj_expired = true;
                    }
                    if (!using_zbhci) {
                        maintain_mesh_locked(now_ms);
                        maintain_joins_locked(now_ms);
                    }
                    // Expire stale indirect frames anywhere in queue & clear hardware SrcMatch when empty
                    for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
                        if (qit->expires_steady_ms < now_ms) {
                            const uint64_t ex_ieee = qit->dst_ieee;
                            const uint16_t ex_short = qit->dst_short;
                            qit = indirect_queue_.erase(qit);
                            sync_src_match_locked(ex_ieee, ex_short);
                        } else {
                            ++qit;
                        }
                    }
                    for (auto& kv : devices_) {
                        auto& relay = kv.second;
                        // Refresh the OnOff attribute only, never actuate a relay.
                        if (!using_zbhci && relay.model == "TS0001" && relay.manufacturer == "_TZ3000_tqlv4ug4"
                            && relay.rx_on_when_idle && relay.has_cluster(6) && now_ms >= relay.next_health_read_ms) {
                            relay.next_health_read_ms = now_ms + 120000;
                            read_light_locked(relay, 6, false);
                        }
                        // Reporting maxInterval is up to 900-1800s; allow 3900s before marking mains
                        // routers (e.g. TS0505B) offline so idle bulbs don't flap to "Офлайн".
                        const int64_t timeout_s = kv.second.rx_on_when_idle ? 3900 : 14400;
                        if (kv.second.online && kv.second.last_seen_epoch > 0 &&
                            (now_ep - kv.second.last_seen_epoch) > timeout_s) {
                            kv.second.online = false;
                        }
                    }
                    if (db_dirty_ && (now_ms - last_db_save_ms_) > 15000) {
                        need_save = true;
                    }
                }
                if (pj_expired) emit_zigbee_event("permit_join_changed");
                if (need_save) save_network_db(false);
            }
        }

        ready_.store(false);
        session_alive.store(false);
        if (rx_thread.joinable()) rx_thread.join();
        close_uart();
        {
            std::lock_guard<std::mutex> tlk(tx_mu_);
            tx_queue_.clear();
        }
        if (running_.load() && !cfg_dirty_.load()) {
            LOGW("Zigbee", "Restarting Zigbee radio link in 2s...");
            wait_for_config(2000);
        }
    }

    if (tx_thread.joinable()) tx_thread.join();
}

void ZigbeeManager::handle_uart_bytes(const uint8_t* data, size_t len) {
    std::vector<zigbee::MuxFrame> mframes;
    mux_parser_.feed(data, len, mframes);
    for (const auto& mf : mframes) {
        if (mf.cmd == 0x90) {
            std::vector<std::vector<uint8_t>> spinels;
            hdlc_parser_.feed(mf.payload.data(), mf.payload.size(), spinels);
            for (const auto& sp : spinels) {
                handle_spinel_frame(sp);
            }
        } else {
            handle_zbhci_frame(mf);
        }
    }
}

bool ZigbeeManager::send_zbhci_raw(const std::vector<uint8_t>& frame) {
    if (frame.empty()) return false;
    std::lock_guard<std::mutex> wlk(uart_write_mu_);
    if (uart_fd_ < 0) return false;
    size_t off = 0;
    while (off < frame.size()) {
        ssize_t w = write(uart_fd_, frame.data() + off, frame.size() - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            return false;
        }
        if (w == 0) {
            usleep(1000);
            continue;
        }
        off += static_cast<size_t>(w);
    }
    return true;
}

bool ZigbeeManager::query_zbhci_local_info(zigbee::zbhci::LocalInfo& out, int timeout_ms) {
    {
        std::lock_guard<std::mutex> lk(zbhci_mu_);
        zbhci_local_info_.reset();
        zbhci_local_info_ready_ = false;
    }
    if (!send_zbhci_raw(zigbee::zbhci::encode(zigbee::zbhci::kCmdLocalInfoReq))) {
        return false;
    }
    std::unique_lock<std::mutex> lk(zbhci_mu_);
    if (!zbhci_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&]() {
            return zbhci_local_info_ready_ || !running_.load();
        })) {
        return false;
    }
    if (!zbhci_local_info_ready_ || !zbhci_local_info_) return false;
    out = *zbhci_local_info_;
    return true;
}

void ZigbeeManager::handle_zbhci_frame(const zigbee::MuxFrame& mf) {
    const uint16_t cmd = zigbee::zbhci::cmd_id(mf);
    if (cmd == zigbee::zbhci::kRspLocalInfo) {
        if (auto info = zigbee::zbhci::parse_local_info(mf)) {
            std::lock_guard<std::mutex> lk(zbhci_mu_);
            zbhci_local_info_ = *info;
            zbhci_local_info_ready_ = true;
            zbhci_cv_.notify_all();
        }
        return;
    }
    if (cmd == zigbee::zbhci::kIndDevAnnce) {
        if (auto ann = zigbee::zbhci::parse_dev_annce(mf); ann && ann->ieee != 0) {
            bool is_new = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                auto it = devices_.find(ann->ieee);
                if (it == devices_.end()) {
                    ZigbeeDevice d;
                    d.ieee = ann->ieee;
                    d.short_addr = ann->short_addr;
                    d.name = "Zigbee " + zigbee::ieee_to_hex(d.ieee).substr(12);
                    d.rx_on_when_idle = (ann->capability & 0x08) != 0;
                    d.is_ffd = (ann->capability & 0x02) != 0;
                    d.online = true;
                    d.last_seen_epoch = epoch_sec_now();
                    d.endpoints = {1};
                    devices_.emplace(d.ieee, std::move(d));
                    is_new = true;
                } else {
                    it->second.short_addr = ann->short_addr;
                    it->second.rx_on_when_idle = (ann->capability & 0x08) != 0;
                    it->second.is_ffd = (ann->capability & 0x02) != 0;
                    it->second.online = true;
                    it->second.last_seen_epoch = epoch_sec_now();
                }
                db_dirty_ = true;
            }
            if (is_new) {
                LOGI("Zigbee", "ZBHCI device joined: %s (short=0x%04X)",
                     zigbee::ieee_to_hex(ann->ieee).c_str(), ann->short_addr);
                emit_zigbee_event("device_joined");
            }
            // Query Basic ManufacturerName (0x0004) + ModelIdentifier (0x0005) on ZBHCI announce
            send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(ann->short_addr, 1, 0x0000, {0x0004, 0x0005}));
        }
        return;
    }
    if (cmd == zigbee::zbhci::kIndZclReport || cmd == zigbee::zbhci::kRspZclAttrRead) {
        if (auto msg = zigbee::zbhci::parse_zcl_attr_msg(mf)) {
            ZigbeeDevice dev_copy;
            bool updated = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                if (ZigbeeDevice* d = find_device_by_short_locked(msg->short_addr)) {
                    d->online = true;
                    d->last_seen_epoch = epoch_sec_now();
                    handle_zcl_message(*d, msg->cluster_id, msg->src_ep, msg->zcl_frame);
                    const unsigned ep = d->report_channel(msg->cluster_id, msg->src_ep);

                    if (!ep || (ep != 1 && d->multi_gang() && !unique_gang_locked(d->logical_id(ep)))) {
                        d->reported.clear();
                        return;
                    }
                    dev_copy = d->view(ep);
                    d->reported.clear();
                    db_dirty_ = true;
                    updated = true;
                }
            }
            if (updated) {
                if (cb_.on_device_updated) {
                    cb_.on_device_updated(zigbee::ieee_to_hex(dev_copy.ieee), dev_copy);
                }
                emit_zigbee_event("device_updated", &dev_copy);
            }
        }
        return;
    }
    if (cmd == zigbee::zbhci::kIndNodeLeave && mf.payload.size() >= 10) {
        const uint64_t ieee = zigbee::read_be64(mf.payload.data() + 2);
        bool removed = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if (devices_.erase(ieee) > 0) {
                db_dirty_ = true;
                removed = true;
            }
        }
        if (removed) emit_zigbee_event("device_removed");
        return;
    }
}

void ZigbeeManager::handle_spinel_frame(const std::vector<uint8_t>& sp) {
    if (sp.size() < 3) return;
    const uint8_t tid = static_cast<uint8_t>(sp[0] & 0x0F);

    if (sp[1] == 0x06 && sp[2] == kPropStreamRaw) {
        std::vector<uint8_t> psdu;
        int8_t rssi = -60;
        uint8_t lqi = 128;
        if (zigbee::parse_spinel_raw_rx(sp.data(), sp.size(), psdu, rssi, lqi)) {
            zigbee::MacFrame mac;
            if (zigbee::parse_mac_frame(psdu, mac)) {
                handle_mac_frame(mac, rssi, lqi);
            }
        }
        return;
    }

    if (tid != 0) {
        std::lock_guard<std::mutex> lk(pending_mu_);
        if (pending_.tid == tid && !pending_.done) {
            pending_.resp = sp;
            pending_.done = true;
            pending_cv_.notify_all();
        }
    } else if (sp[1] == 0x06 && sp[2] == 0x00) {
        // Asynchronous LAST_STATUS (e.g. STATUS_RESET_*) completes pending CMD_RESET wait.
        std::lock_guard<std::mutex> lk(pending_mu_);
        if (pending_.wait_reset && !pending_.done) {
            pending_.resp = sp;
            pending_.done = true;
            pending_cv_.notify_all();
        }
    }
}

void ZigbeeManager::handle_mac_frame(const zigbee::MacFrame& mac, int8_t rssi, uint8_t lqi) {
    if (mac.frame_type == 3 && !mac.payload.empty()) { // MAC Command
        const uint8_t cmd_id = mac.payload[0];
        if (cmd_id == 0x07) { // Beacon Request
            uint16_t pid = 0x1A62;
            uint64_t epid = 0;
            uint8_t seq = 1;
            bool pj = false;
            bool log_beacon = false;
            const int64_t now_ms = steady_ms_now();
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                pid = pan_id_;
                epid = ext_pan_id_;
                seq = mac_seq_++;
                pj = (permit_join_until_ms_ > now_ms);
                if (pj && (now_ms - last_beacon_log_ms_) > 2500) {
                    last_beacon_log_ms_ = now_ms;
                    log_beacon = true;
                }
            }
            if (log_beacon) {
                LOGI("Zigbee", "BeaconReq rssi=%d -> sending Beacon PAN=0x%04X PJ=1", rssi, pid);
            }
            auto beacon = zigbee::build_mac_zigbee_beacon(seq, pid, epid, pj, 0);
            send_raw_mac_frame(beacon, true, 0, 0, true, 2);
            return;
        }

        if (cmd_id == 0x01 && mac.src_mode == 3 && mac.payload.size() >= 2) { // Association Request
            const uint8_t cap = mac.payload[1];
            const bool is_ffd = (cap & 0x02) != 0;
            const bool rx_on = (cap & 0x08) != 0;
            const int64_t now_ms = steady_ms_now();
            uint16_t pid = 0x1A62;
            uint64_t cie = 0;
            uint8_t seq = 1;
            uint16_t assigned = 0xFFFF;
            uint8_t status = 0x02; // PAN Access Denied
            bool allowed = false;
            std::vector<uint8_t> rsp;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                pid = pan_id_;
                cie = coord_ieee_;
                seq = mac_seq_++;
                allowed = (permit_join_until_ms_ > now_ms);
                if (allowed && mac.src_ext != 0) {
                    auto it = devices_.find(mac.src_ext);
                    if (it == devices_.end()) {
                        ZigbeeDevice d;
                        d.ieee = mac.src_ext;
                        d.short_addr = allocate_short_addr_locked();
                        d.name = "Zigbee " + zigbee::ieee_to_hex(d.ieee).substr(12);
                        d.rx_on_when_idle = rx_on;
                        d.is_ffd = is_ffd;
                        d.online = true;
                        d.lqi = lqi;
                        d.rssi = rssi;
                        d.last_seen_epoch = epoch_sec_now();
                        it = devices_.emplace(d.ieee, std::move(d)).first;
                    } else {
                        if (it->second.short_addr == 0 || it->second.short_addr >= 0xFFF8) {
                            it->second.short_addr = allocate_short_addr_locked();
                        }
                        it->second.rx_on_when_idle = rx_on;
                        it->second.is_ffd = is_ffd;
                        it->second.online = true;
                        it->second.lqi = lqi;
                        it->second.rssi = rssi;
                        it->second.last_seen_epoch = epoch_sec_now();
                        it->second.last_nwk_fc = 0;
                        it->second.has_pending_link_key = false;
                    }
                    it->second.via = it->second.parent = 0;
                    assigned = it->second.short_addr;
                    status = 0x00;
                    pending_transport_key_[mac.src_ext] = true;
                    tclk_pending_.erase(mac.src_ext);
                    forget_broadcasts_locked(assigned);
                    forget_exchange_locked(mac.src_ext);
                    last_interview_ms_.erase(mac.src_ext);
                    // Drop any stale queued AssocRsp/frames for this re-associating device
                    purge_indirect_for_locked(mac.src_ext, false);
                    rsp = zigbee::build_mac_assoc_response(seq, pid, mac.src_ext, cie, assigned, status);
                    if (indirect_queue_.size() > 64) indirect_queue_.pop_front();
                    indirect_queue_.push_back(IndirectTxEntry{
                        mac.src_ext, assigned, std::move(rsp), false, now_ms + 15000, true, now_ms});
                    // Program hardware SrcMatch for BOTH extended (AssocPoll) & short (DataPoll) immediately
                    sync_src_match_locked(mac.src_ext, assigned, true);
                    db_dirty_ = true;
                }
            }
            if (allowed) {
                LOGI("Zigbee", "Assoc Req from %s -> short 0x%04X (rx_on=%d ffd=%d rssi=%d)",
                     zigbee::ieee_to_hex(mac.src_ext).c_str(), assigned, rx_on ? 1 : 0, is_ffd ? 1 : 0, rssi);
                emit_zigbee_event("device_joined");
            }
            return;
        }

        if (cmd_id == 0x04) { // MAC Data Request (Poll)
            flush_indirect_for(mac.src_mode == 3 ? mac.src_ext : 0,
                               mac.src_mode == 2 ? mac.src_short : 0xFFFF);
            return;
        }
        return;
    }

    if (mac.frame_type == 1 && !mac.payload.empty()) { // MAC Data -> Zigbee NWK
        handle_nwk_frame(mac, lqi, rssi);
    }
}

void ZigbeeManager::handle_nwk_frame(const zigbee::MacFrame& mac, uint8_t lqi, int8_t rssi) {
    uint64_t fallback_ieee = (mac.src_mode == 3) ? mac.src_ext : 0;
    std::array<uint8_t, 16> key_snap{};
    uint64_t dev_ieee_for_update = 0;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        key_snap = nwk_key_;
        if (fallback_ieee == 0 && mac.src_mode == 2) {
            if (auto* d = find_device_by_short_locked(mac.src_short)) {
                fallback_ieee = d->ieee;
            }
        }
        if (mac.payload.size() >= 6) {
            const uint16_t nwk_src = zigbee::read_le16(mac.payload.data() + 4);
            if (fallback_ieee == 0) {
                if (auto* d = find_device_by_short_locked(nwk_src)) fallback_ieee = d->ieee;
            }
        }
    }

    zigbee::NwkFrame nwk;
    if (!zigbee::parse_nwk_frame(mac.payload, key_snap, fallback_ieee, nwk)) {
        const int64_t now_ms = steady_ms_now();
        bool should_log = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            if ((now_ms - last_decrypt_err_log_ms_) > 2000 && !devices_.empty()) {
                last_decrypt_err_log_ms_ = now_ms;
                should_log = true;
            }
        }
        if (should_log) {
            LOGW("Zigbee", "NWK parse/decrypt miss (len=%zu src_mode=%u short=0x%04X ext=%s rssi=%d)",
                 mac.payload.size(), mac.src_mode, mac.src_short,
                 fallback_ieee ? zigbee::ieee_to_hex(fallback_ieee).c_str() : "none", rssi);
        }
        return;
    }

    // Handle unencrypted/encrypted NWK Rejoin Request (cmd=0x06)
    if (nwk.frame_type == 1 && !nwk.payload.empty() && nwk.payload[0] == 0x06) {
        uint64_t src_ieee = nwk.has_src_ext ? nwk.src_ext : (nwk.sec_src_ext ? nwk.sec_src_ext : fallback_ieee);
        if (src_ieee != 0) {
            uint16_t saddr = 0xFFFF;
            uint16_t pid = 0x1A62;
            uint64_t cie = 0;
            uint8_t mseq = 1, nseq = 1;
            uint32_t fc = 1;
            bool ok = false, secured_button = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                auto it = devices_.find(src_ieee);
                if (it != devices_.end() || permit_join_until_ms_ > steady_ms_now()) {
                    if (it == devices_.end()) {
                        ZigbeeDevice d;
                        d.ieee = src_ieee;
                        d.short_addr = allocate_short_addr_locked();
                        d.name = "Zigbee " + zigbee::ieee_to_hex(d.ieee).substr(12);
                        it = devices_.emplace(src_ieee, std::move(d)).first;
                    }
                    it->second.online = true;
                    it->second.lqi = lqi;
                    it->second.rssi = rssi;
                    it->second.last_seen_epoch = epoch_sec_now();
                    it->second.last_nwk_fc = 0;
                    it->second.via = it->second.parent = 0;
                    if (nwk.payload.size() >= 2) {
                        it->second.rx_on_when_idle = (nwk.payload[1] & 0x08) != 0;
                    }
                    saddr = it->second.short_addr;
                    forget_broadcasts_locked(saddr);
                    secured_button = nwk.security && zigbee::is_aqara_t1_button(it->second.model);
                    pid = pan_id_;
                    cie = coord_ieee_;
                    mseq = mac_seq_++;
                    nseq = nwk_seq_++;
                    fc = nwk_frame_counter_++;
                    ok = true;
                    db_dirty_ = true;
                }
            }
            if (ok) {
                std::vector<uint8_t> rsp_pay{0x07}; // Rejoin Response
                zigbee::write_le16(rsp_pay, saddr);
                rsp_pay.push_back(0x00); // Status = Success
                // Always reply to the short address the device actually sent the Rejoin Request from
                // (when valid), because sleepy devices poll using that address until they receive the response.
                const uint16_t dst = zigbee::is_valid_device_short_addr(nwk.src_short)
                    ? nwk.src_short : saddr;
                auto nwk_pkt = zigbee::build_nwk_frame(
                    1, dst, 0x0000, nseq, rsp_pay, nwk.security, key_snap, fc, cie, true, src_ieee, true);
                auto mac_psdu = zigbee::build_mac_data_short(mseq, pid, dst, 0x0000, true, nwk_pkt);
                queue_rejoin_response(src_ieee, dst, std::move(mac_psdu), secured_button);
                LOGI("Zigbee", "Handled NWK Rejoin from %s -> 0x%04X (sec=%d)",
                     zigbee::ieee_to_hex(src_ieee).c_str(), saddr, nwk.security ? 1 : 0);
            }
        }
        return;
    }

    if (nwk.frame_type == 1) {
        if (!nwk.security || nwk.payload.empty()) return;
        std::lock_guard<std::mutex> lk(state_mu_);
        if (const auto it = devices_.find(nwk.sec_src_ext); it != devices_.end())
            handle_nwk_command_locked(it->second, mac, nwk, rssi);
        return;
    }
    if (nwk.frame_type != 0) return;

    // NWK security is hop by hop: the auxiliary header names the router that sent
    // this copy, the NWK header names the author. They differ in a relayed frame.
    const uint64_t sender_ieee = nwk.sec_src_ext ? nwk.sec_src_ext : (nwk.has_src_ext ? nwk.src_ext : fallback_ieee);
    const bool relayed = mac.src_mode == 2 && mac.src_short != nwk.src_short;
    if (sender_ieee == 0 || (relayed && !nwk.security)) return;
    uint64_t dev_ieee = sender_ieee;

    std::array<uint8_t, 16> dev_tclk = zigbee::kDefaultTrustCenterLinkKey;
    std::array<uint8_t, 16> pending_tclk = zigbee::kDefaultTrustCenterLinkKey;
    bool has_pending_tclk = false;
    bool replayed = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        const auto sender = devices_.find(sender_ieee);
        if (sender == devices_.end()) return;
        // The frame counter belongs to the sender as well
        if (nwk.security && nwk.frame_counter > 0) {
            if (sender->second.last_nwk_fc > 0 && nwk.frame_counter <= sender->second.last_nwk_fc &&
                (sender->second.last_nwk_fc - nwk.frame_counter) < 0x80000000u) {
                replayed = true;
            } else {
                sender->second.last_nwk_fc = nwk.frame_counter;
            }
        }
        if (replayed) {
            const int64_t now_ms = steady_ms_now();
            if ((now_ms - last_decrypt_err_log_ms_) > 2000) {
                last_decrypt_err_log_ms_ = now_ms;
                LOGW("Zigbee", "Dropped replayed NWK frame from %s (fc=%u <= last=%u)",
                     zigbee::ieee_to_hex(sender_ieee).c_str(), nwk.frame_counter, sender->second.last_nwk_fc);
            }
            return;
        }
        // Signal strength is known for the last hop only
        sender->second.lqi = lqi;
        sender->second.rssi = rssi;
        sender->second.online = true;
        sender->second.last_seen_epoch = epoch_sec_now();
        if (relayed) {
            if (nwk.src_short == 0x0000) { // our own broadcast, repeated by a router
                if (permit_.seconds && nwk.seq == permit_.nwk_seq && permit_.relayed.emplace(sender_ieee, true).second)
                    LOGI("Zigbee", "Permit Join broadcast repeated by %s", zigbee::ieee_to_hex(sender_ieee).c_str());
                return;
            }
            dev_ieee = nwk.has_src_ext ? nwk.src_ext : 0;
            if (!dev_ieee) {
                if (const auto* d = find_device_by_short_locked(nwk.src_short)) dev_ieee = d->ieee;
                // A device that has just changed its address introduces itself
                if (const auto announced = zigbee::device_annce_ieee(nwk.payload)) dev_ieee = announced;
            }
        }
        const auto it = devices_.find(dev_ieee);
        if (it == devices_.end()) return;
        // Every router in range repeats a broadcast
        if (nwk.dst_short >= 0xFFF8 && repeated_broadcast_locked(nwk.src_short, nwk.seq)) return;
        if (zigbee::is_valid_device_short_addr(nwk.src_short) && it->second.short_addr != nwk.src_short) {
            auto* existing = find_device_by_short_locked(nwk.src_short);
            if (!existing || existing->ieee == dev_ieee) {
                const uint16_t old_short = it->second.short_addr;
                it->second.short_addr = nwk.src_short;
                db_dirty_ = true;
                sync_src_match_locked(dev_ieee, old_short);
                sync_src_match_locked(dev_ieee, nwk.src_short);
            } else {
                LOGW("Zigbee", "Short addr collision 0x%04X for %s (owned by %s)",
                     nwk.src_short, zigbee::ieee_to_hex(dev_ieee).c_str(),
                     zigbee::ieee_to_hex(existing->ieee).c_str());
            }
        }
        it->second.online = true;
        it->second.last_seen_epoch = epoch_sec_now();
        // Answer the way the device has reached us. A broadcast says little: it may
        // be heard directly once from far away.
        if (nwk.dst_short == 0x0000) set_route_locked(it->second, relayed ? sender_ieee : 0);
        pending_transport_key_.erase(dev_ieee);
        dev_tclk = it->second.link_key;
        pending_tclk = it->second.pending_link_key;
        has_pending_tclk = it->second.has_pending_link_key;
        dev_ieee_for_update = dev_ieee;
    }

    zigbee::ApsFrame aps;
    if (!zigbee::parse_aps_frame(nwk.payload, dev_tclk, dev_ieee, aps)) {
        if (!(has_pending_tclk && zigbee::parse_aps_frame(nwk.payload, pending_tclk, dev_ieee, aps)) &&
            !zigbee::parse_aps_frame(nwk.payload, zigbee::kDefaultTrustCenterLinkKey, dev_ieee, aps)) {
            LOGW("Zigbee", "APS parse/decrypt failed from %s (short=0x%04X)",
                 zigbee::ieee_to_hex(dev_ieee).c_str(), nwk.src_short);
            return;
        }
    }

    if (aps.frame_type == 1 && !aps.payload.empty() && aps.payload[0] == 0x06) {
        bool joined = false;
        {
            std::lock_guard<std::mutex> lk(state_mu_);
            const auto it = devices_.find(dev_ieee_for_update);
            zigbee::ApsUpdateDevice update;
            // Only a member of the network may introduce a device
            if (it == devices_.end() || !nwk.security || !zigbee::parse_aps_update_device(aps.payload, update)) return;
            handle_update_device_locked(it->second, update);
            joined = std::exchange(device_joined_, false);
        }
        if (joined) emit_zigbee_event("device_joined");
        return;
    }

    ZigbeeDevice dev_copy;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(dev_ieee_for_update);
        if (it == devices_.end()) return;
        const bool was_interviewed = it->second.interviewed;
        handle_aps_frame(it->second, nwk, aps);
        const unsigned ep = it->second.report_channel(aps.cluster_id, aps.src_ep);
        if (!ep || (ep != 1 && it->second.multi_gang() && !unique_gang_locked(it->second.logical_id(ep)))) {
            it->second.reported.clear();
            return;
        }
        dev_copy = it->second.view(ep);
        it->second.reported.clear();
        const bool became_interviewed = (!was_interviewed && it->second.interviewed);
        notify = became_interviewed || (aps.frame_type == 0 && (aps.profile_id == 0x0104 || aps.profile_id == 0xC05E));
    }

    if (notify) {
        if (cb_.on_device_updated) {
            cb_.on_device_updated(zigbee::ieee_to_hex(dev_copy.ieee), dev_copy);
        }
        emit_zigbee_event("device_updated", &dev_copy);
    }
}

void ZigbeeManager::handle_aps_frame(ZigbeeDevice& dev,
                                     const zigbee::NwkFrame& nwk,
                                     const zigbee::ApsFrame& aps) {
    if (aps.frame_type == 2) { // APS ACK
        paced_answer_locked(dev.ieee, aps);
        return;
    }
    // The same frame again: a router has repeated it, or our ACK was late. Setting the
    // device up once more would only fill the buffer of its router.
    bool acknowledge = true;
    const bool repeated = aps.frame_type == 0 && nwk.dst_short == 0x0000 && repeated_aps_locked(dev.ieee, aps, acknowledge);
    if (aps.ack_req && aps.frame_type == 0 && acknowledge) {
        const auto ack = zigbee::build_aps_ack(aps);
        send_nwk_aps_to_device(dev.ieee, ack, true, !dev.rx_on_when_idle, false);
    }

    if (aps.frame_type == 1) {
        handle_aps_command(dev, aps);
        return;
    }
    if (repeated) return;

    if (aps.profile_id == 0x0000) {
        handle_zdo_message(dev, aps.cluster_id, aps.payload);
        paced_answer_locked(dev.ieee, aps);
    } else if (aps.profile_id == 0x0104 || aps.profile_id == 0xC05E) {
        handle_zcl_message(dev, aps.cluster_id, aps.src_ep, aps.payload);
        // The interview was cut short: finish it while the device is awake
        const auto asked = last_interview_ms_.find(dev.ieee);
        if (dev.model.empty() && behind_router_asleep_locked(dev) && !paced_.count(dev.ieee) &&
            (asked == last_interview_ms_.end() || steady_ms_now() - asked->second > 60000))
            queue_interview_steps(dev.ieee);
    }
}

void ZigbeeManager::handle_aps_command(ZigbeeDevice& dev, const zigbee::ApsFrame& aps) {
    if (aps.payload.empty()) return;
    const uint8_t cmd = aps.payload[0];
    if (cmd == 0x08 && aps.payload.size() >= 2) { // APS Request Key (0x04 = TCLK for Zigbee 3.0 BDB)
        if (aps.payload[1] == 0x04) {
            // Repeat the same key until the device verifies it. Otherwise it could
            // take key N while we already expect the hash of key N+1.
            const bool repeated = dev.has_pending_link_key;
            if (!repeated) {
                std::array<uint8_t, 16> new_tclk{};
                if (!read_urandom(new_tclk.data(), new_tclk.size())) new_tclk = zigbee::kDefaultTrustCenterLinkKey;
                dev.pending_link_key = new_tclk;
                dev.has_pending_link_key = true;
            }
            tclk_pending_[dev.ieee] = true;
            dev.link_key_asked_ms = steady_ms_now();
            expect_link_key_locked(dev, 6000);

            LOGI("Zigbee", "APS RequestKey(TCLK) from %s -> sending %s TCLK (%s)",
                 zigbee::ieee_to_hex(dev.ieee).c_str(), repeated ? "the same" : "new",
                 next_hop_locked(dev) != dev.short_addr ? "through a router"
                     : waits_for_poll_locked(dev) ? "direct + on next poll" : "direct");

            auto hdr = zigbee::build_aps_transport_link_key(
                aps_seq_++, dev.ieee, coord_ieee_, dev.pending_link_key, zigbee::kDefaultTrustCenterLinkKey,
                aps_frame_counter_++);
            // Some sleepy devices keep the receiver on after RequestKey
            send_nwk_aps_to_device(dev.ieee, hdr, true, false, false, 10, false, true, false);
            if (waits_for_poll_locked(dev)) {
                // The others only listen after a poll. Queue the copy behind older
                // frames: overtaking them would make them look like replays.
                zigbee::replace_pending_write(indirect_queue_, dev.ieee, zigbee::PendingWrite::LinkKey);
                send_nwk_aps_to_device(dev.ieee, hdr, true, true, false, 0, false, false, false,
                                       zigbee::PendingWrite::LinkKey);
            }
        } else {
            LOGW("Zigbee", "APS RequestKey unsupported key_type=0x%02X from %s",
                 aps.payload[1], zigbee::ieee_to_hex(dev.ieee).c_str());
        }
    } else if (cmd == 0x0F && aps.payload.size() >= 10) { // Verify Key Req (Zigbee 3.0 BDB)
        const uint8_t key_type = aps.payload[1];
        if (key_type == 0x04) {
            uint8_t status = 0xAD; // SECURITY_FAIL until hash verified
            std::array<uint8_t, 16> confirmed_key = dev.link_key;
            if (aps.payload.size() >= 26) {
                if (dev.has_pending_link_key &&
                    zigbee::verify_aps_key_hash(dev.pending_link_key, aps.payload.data() + 10)) {
                    dev.link_key = dev.pending_link_key;
                    dev.has_pending_link_key = false;
                    confirmed_key = dev.link_key;
                    status = 0x00;
                    db_dirty_ = true;
                } else if (zigbee::verify_aps_key_hash(dev.link_key, aps.payload.data() + 10)) {
                    dev.has_pending_link_key = false;
                    confirmed_key = dev.link_key;
                    status = 0x00;
                }
            }
            LOGI("Zigbee", "APS VerifyKey(TCLK) from %s -> ConfirmKey status=0x%02X (urgent direct)",
                 zigbee::ieee_to_hex(dev.ieee).c_str(), status);
            purge_indirect_for_locked(dev.ieee, true);
            auto confirm = zigbee::build_aps_verify_key_confirm(
                aps_seq_++, dev.ieee, confirmed_key, confirmed_key, aps_frame_counter_++, status, 0x04);
            send_nwk_aps_to_device(dev.ieee, confirm, true, false, false, 0, false, true, true);
            if (waits_for_poll_locked(dev)) {
                send_nwk_aps_to_device(dev.ieee, confirm, true, true, false, 0, false, false, true);
            }
            if (status == 0x00) {
                tclk_pending_.erase(dev.ieee);
                last_interview_ms_.erase(dev.ieee);
                const auto paced = paced_.find(dev.ieee);
                if (paced != paced_.end()) paced->second.key_until_ms = 0;
                // Requests that have waited for the key go on by themselves
                if (!dev.interviewed && (paced == paced_.end() || paced->second.items.empty())) {
                    queue_interview_steps(dev.ieee);
                }
            }
        }
    } else {
        LOGI("Zigbee", "APS unhandled cmd=0x%02X len=%zu from %s",
             cmd, aps.payload.size(), zigbee::ieee_to_hex(dev.ieee).c_str());
    }
}

void ZigbeeManager::handle_zdo_message(ZigbeeDevice& dev,
                                       uint16_t cluster_id,
                                       const std::vector<uint8_t>& zdo_pay) {
    if (zdo_pay.empty()) return;
    const uint8_t tsn = zdo_pay[0];
    if (cluster_id == 0x0000 && zdo_pay.size() >= 9) { // NWK_addr_req
        std::vector<uint8_t> body{0x00}; // status SUCCESS
        zigbee::write_le64(body, coord_ieee_);
        zigbee::write_le16(body, 0x0000);
        send_zdo_response(dev.ieee, 0x8000, tsn, body);
        return;
    }
    if (cluster_id == 0x0001 && zdo_pay.size() >= 3) { // IEEE_addr_req
        const uint16_t target_s = zigbee::read_le16(zdo_pay.data() + 1);
        std::vector<uint8_t> body;
        if (target_s == 0x0000) {
            body.push_back(0x00);
            zigbee::write_le64(body, coord_ieee_);
            zigbee::write_le16(body, 0x0000);
        } else if (auto* d = find_device_by_short_locked(target_s)) {
            body.push_back(0x00);
            zigbee::write_le64(body, d->ieee);
            zigbee::write_le16(body, d->short_addr);
        } else {
            body.push_back(0x81); // DEVICE_NOT_FOUND
            zigbee::write_le64(body, coord_ieee_);
            zigbee::write_le16(body, target_s);
        }
        send_zdo_response(dev.ieee, 0x8001, tsn, body);
        return;
    }
    if (cluster_id == 0x0002) { // Node_Desc_req
        uint16_t mfg = 0;
#ifdef OPENSTATION_RUST_ZIGBEE
        mfg = zigbee::os_zb_coordinator_code(dev.ieee);
#endif
        // Coordinator Node Descriptor with Zigbee 3.0 stack compliance rev 22 (0x2C00) + TrustCenter/NwkMgr (0x0041)
        std::vector<uint8_t> body{
            0x00,       // Status SUCCESS
            0x00, 0x00, // NWKAddrOfInterest = 0x0000
            0x00, 0x40, // LogicalType=Coord(0), FreqBand=2.4GHz(0x4000)
            0x8F,       // MAC Cap: AltCoord|FFD|Mains|RxOn|AllocAddr
            static_cast<uint8_t>(mfg), static_cast<uint8_t>(mfg >> 8), // Mfg Code
            0x50,       // MaxBufferSize = 80
            0xA0, 0x00, // MaxIncomingTransferSize = 160
            0x41, 0x2C, // ServerMask: PrimaryTC|NwkMgr|StackComplianceRev=22 (0x2C41)
            0xA0, 0x00, // MaxOutgoingTransferSize = 160
            0x00        // DescriptorCap
        };
        send_zdo_response(dev.ieee, 0x8002, tsn, body);
        // A Zigbee 3.0 device asks this right before it requests its link key
        if (dev.network_key_ms >= 0 && steady_ms_now() - dev.network_key_ms < 60000) {
            expect_link_key_locked(dev, 3000);
            LOGI("Zigbee", "Node_Desc_req from %s -> answered", zigbee::ieee_to_hex(dev.ieee).c_str());
        }
        return;
    }
    if (cluster_id == 0x0005 && zdo_pay.size() >= 3) { // Active_EP_req to coordinator
        std::vector<uint8_t> body{0x00, 0x00, 0x00, 0x01, 0x01}; // status=0, addr=0, cnt=1, ep=1
        send_zdo_response(dev.ieee, 0x8005, tsn, body);
        return;
    }
    if (cluster_id == 0x0004 && zdo_pay.size() >= 4) { // Simple_Desc_req to coordinator
        std::vector<uint8_t> body{
            0x00, 0x00, 0x00, // status=0, nwk=0x0000
            14,               // len=14: ep(1)+prof(2)+dev(2)+ver(1)+inCnt(1)+in(4)+outCnt(1)+out(4) -> 1+2+2+1+1+2+1+4 = 14
            0x01,             // EP 1
            0x04, 0x01,       // Profile HA 0x0104
            0x05, 0x00,       // DeviceId Configuration Tool 0x0005
            0x01,             // DeviceVersion
            0x01, 0x0A, 0x00, // InClusters: [Time 0x000A]
            0x02, 0x00, 0x00, 0x19, 0x00 // OutClusters: [Basic 0x0000, OTA 0x0019]
        };
        body[3] = static_cast<uint8_t>(body.size() - 4);
        send_zdo_response(dev.ieee, 0x8004, tsn, body);
        return;
    }
    if (cluster_id == 0x0006 && zdo_pay.size() >= 7) { // Match_Desc_req
        const uint16_t prof = zigbee::read_le16(zdo_pay.data() + 3);
        const bool match_ok = (prof == 0x0104 || prof == 0xFFFF);
        std::vector<uint8_t> body{
            static_cast<uint8_t>(match_ok ? 0x00 : 0x82),
            0x00, 0x00,
            static_cast<uint8_t>(match_ok ? 0x01 : 0x00)
        };
        if (match_ok) body.push_back(0x01); // Endpoint 1
        send_zdo_response(dev.ieee, 0x8006, tsn, body);
        return;
    }
    if (cluster_id == 0x0013 && zdo_pay.size() >= 12) { // Device_annce
        if (zigbee::read_le64(zdo_pay.data() + 3) != dev.ieee) return; // about another device
        const uint16_t new_short = zigbee::read_le16(zdo_pay.data() + 1);
        if (zigbee::is_valid_device_short_addr(new_short) && dev.short_addr != new_short) {
            auto* existing = find_device_by_short_locked(new_short);
            if (!existing || existing->ieee == dev.ieee) {
                const uint16_t old_short = dev.short_addr;
                dev.short_addr = new_short;
                sync_src_match_locked(dev.ieee, old_short);
                sync_src_match_locked(dev.ieee, new_short);
            } else {
                LOGW("Zigbee", "Device_annce short addr collision 0x%04X for %s (owned by %s)",
                     new_short, zigbee::ieee_to_hex(dev.ieee).c_str(),
                     zigbee::ieee_to_hex(existing->ieee).c_str());
            }
        }
        const uint8_t cap = zdo_pay[11];
        dev.is_ffd = (cap & 0x02) != 0;
        dev.rx_on_when_idle = (cap & 0x08) != 0;
        db_dirty_ = true;
        LOGI("Zigbee", "Device_annce %s short=0x%04X (rx_on=%d)",
             zigbee::ieee_to_hex(dev.ieee).c_str(), dev.short_addr, dev.rx_on_when_idle ? 1 : 0);
        // A router that has just joined doesn't know that the network is open
        if (const int64_t left = permit_join_until_ms_ - steady_ms_now(); left > 5000 && dev.is_ffd && dev.rx_on_when_idle)
            send_zdo_request(dev.ieee, 0x0036, {static_cast<uint8_t>(left / 1000), 0x01});
        configure_button_locked(dev);
        queue_interview_steps(dev.ieee);
    } else if (cluster_id == 0x8002 && zdo_pay.size() >= 9 && zdo_pay[1] == 0x00) { // Node_Desc_rsp
        if (!behind_router_asleep_locked(dev)) return;
        const uint16_t mfg = zigbee::read_le16(zdo_pay.data() + 7);
        LOGI("Zigbee", "Node_Desc_rsp %s mfg=0x%04X", zigbee::ieee_to_hex(dev.ieee).c_str(), mfg);
        // Same as zigbee-herdsman does. Tuya end devices leave the network if they are
        // questioned at once (zigbee2mqtt#5814), others fall asleep soon (#7553).
        if (mfg == 0x120B) paced_[dev.ieee].settle_until_ms = steady_ms_now() + 10000;
        else if (mfg == 0x0000 || mfg == 0x1002)
            send_zcl_frame(dev, 1, 0x0000, 0x00, 0x00, {0x04, 0x00, 0x05, 0x00});
        std::vector<uint8_t> ep_req;
        zigbee::write_le16(ep_req, dev.short_addr);
        send_zdo_request(dev.ieee, 0x0005, ep_req); // Active_EP_req
    } else if (cluster_id == 0x8036 && zdo_pay.size() >= 2) { // Mgmt_Permit_Joining_rsp
        permit_.waiting.erase(dev.ieee);
        LOGI("Zigbee", "Permit Join answer from %s status=0x%02X", zigbee::ieee_to_hex(dev.ieee).c_str(), zdo_pay[1]);
    } else if (cluster_id == 0x8005 && zdo_pay.size() >= 6) { // Active_EP_rsp
        if (zdo_pay[1] == 0x00) {
            const uint8_t cnt = zdo_pay[4];
            dev.endpoints.clear();
            for (uint8_t i = 0; i < cnt && static_cast<size_t>(5 + i) < zdo_pay.size(); ++i) {
                const uint8_t ep = zdo_pay[5 + i];
                if (ep > 0 && ep <= 240) {
                    dev.endpoints.push_back(ep);
                    std::vector<uint8_t> sd_req;
                    zigbee::write_le16(sd_req, dev.short_addr);
                    sd_req.push_back(ep);
                    send_zdo_request(dev.ieee, 0x0004, sd_req); // Simple_Desc_req
                }
            }
            LOGI("Zigbee", "Active_EP_rsp %s -> %zu endpoints", zigbee::ieee_to_hex(dev.ieee).c_str(), dev.endpoints.size());
            db_dirty_ = true;
        }
    } else if (cluster_id == 0x8004 && zdo_pay.size() >= 12) { // Simple_Desc_rsp
        if (zdo_pay[1] == 0x00) {
            const uint8_t sd_len = zdo_pay[4];
            if (5 + sd_len <= zdo_pay.size() && sd_len >= 8) {
                const uint8_t* sd = zdo_pay.data() + 5;
                const uint8_t ep = sd[0];
                const uint8_t in_cnt = sd[6];
                if (!ep || ep > 240 || 8 + in_cnt * 2 > sd_len) return;
                // Use this endpoint's server list for binding and setup, not
                // the accumulated union of all preceding simple descriptors.
                const auto serves = [&](uint16_t cluster) {
                    for (size_t i = 0; i < in_cnt; ++i)
                        if (zigbee::read_le16(sd + 7 + i * 2) == cluster) return true;
                    return false;
                };
                bool color_server = false;
                size_t off = 7;
                for (uint8_t i = 0; i < in_cnt && off + 2 <= sd_len; ++i) {
                    const uint16_t cl = zigbee::read_le16(sd + off);
                    off += 2;
                    const uint16_t ep_profile = zigbee::read_le16(sd + 1);
                    if (cl == 0x0300 && (ep_profile == 0x0104 || ep_profile == 0xC05E) && (!dev.color_ep || dev.color_ep == ep)) {
                        color_server = true;
                        dev.color_ep = ep;
                        dev.color_device_type = zigbee::read_le16(sd + 3);
                    }
                    if (!dev.has_cluster(cl)) dev.in_clusters.push_back(cl);
                }
                if (off < sd_len) {
                    const uint8_t out_cnt = sd[off++];
                    for (uint8_t i = 0; i < out_cnt && off + 2 <= sd_len; ++i) {
                        const uint16_t cl = zigbee::read_le16(sd + off);
                        off += 2;
                        if (std::find(dev.out_clusters.begin(), dev.out_clusters.end(), cl) == dev.out_clusters.end()) {
                            dev.out_clusters.push_back(cl);
                        }
                    }
                }
                if (serves(0x0006) && (!dev.on_ep || color_server)) dev.on_ep = ep;
                if (serves(0x0008) && (!dev.level_ep || color_server)) dev.level_ep = ep;
                if (zigbee::is_tuya_dimmer_nero8pii(dev.model, dev.manufacturer)) {
                    dev.has_target_temp = false;
                    dev.has_hvac_mode = false;
                    dev.tuya_setpoint_known = false;
                    dev.has_on = true;
                    dev.has_brightness = true;
                }
                update_device_category_locked(dev);
                // Behind a router the setup waits in the queue until the key is delivered
                const bool tclk_busy = tclk_pending_.count(dev.ieee) && tclk_pending_[dev.ieee] &&
                                       !behind_router_asleep_locked(dev);
                dev.interviewed = !tclk_busy;
                db_dirty_ = true;
                LOGI("Zigbee", "Simple_Desc_rsp %s ep=%u cat=%s in_clusters=%zu out_clusters=%zu tclk_busy=%d",
                     zigbee::ieee_to_hex(dev.ieee).c_str(), ep, dev.category.c_str(),
                     dev.in_clusters.size(), dev.out_clusters.size(), tclk_busy ? 1 : 0);

                if (tclk_busy) {
                    return;
                }

                // Read Basic cluster Manufacturer & Model
                if (serves(0x0000)) {
                    send_zcl_frame(dev, ep, 0x0000, 0x00, 0x00, {0x04, 0x00, 0x05, 0x00});
                }
                // Bind key reporting clusters (including Thermostat 0x0201) to coordinator
                for (uint16_t bcl : {0x0001u, 0x0006u, 0x0008u, 0x0201u, 0x0300u, 0x0402u, 0x0405u, 0x0406u, 0x0B04u}) {
                    if (bcl == 0x0300 && !color_server) continue;
                    if (serves(bcl)) {
                        std::vector<uint8_t> breq;
                        zigbee::write_le64(breq, dev.ieee);
                        breq.push_back(ep);
                        zigbee::write_le16(breq, bcl);
                        breq.push_back(0x03); // Ext dst mode
                        zigbee::write_le64(breq, coord_ieee_);
                        breq.push_back(0x01); // Coordinator ep 1
                        send_zdo_request(dev.ieee, 0x0021, breq);
                    }
                }
                if (dev.category == "light" || dev.category == "switch" || dev.category == "plug") {
                    if (ep >= 2 && ep <= dev.gang_count() && serves(6)) {
                        dev.gangs[ep].pending = true;
                        send_zcl_frame(dev, ep, 6, 0, 0, {0, 0});
                    } else if (dev.on_ep == ep && serves(0x0006)) read_light_locked(dev, 0x0006, true);
                    if (dev.level_ep == ep && serves(0x0008)) read_light_locked(dev, 0x0008, true);
                }
                if (color_server) {
                    dev.color_reporting_pending = true;
                    read_color_locked(dev, ep);
                }
                // Configure Thermostat limits & attribute reporting BEFORE reading attributes
                if (serves(0x0201)) {
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x02,
                                   zigbee::build_zcl_write_thermostat_limits_payload(500, 3000));
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x06,
                                   zigbee::build_zcl_configure_reporting_thermostat_payload());
                    send_zcl_frame(dev, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
                }
                // Query Tuya MCU datapoints if device exposes 0xEF00
                if (serves(0xEF00) && (!dev.tuya_ep || dev.tuya_ep == ep)) {
                    dev.tuya_ep = ep;
                    send_zcl_frame(dev, ep, 0xEF00, 0x01, 0x03, {});
                }
                // Write CIE IEEE address + Enroll for IAS Zone sensors (door/motion/leak)
                if (serves(0x0500)) {
                    std::vector<uint8_t> cie_w{0x10, 0x00, 0xF0}; // WriteAttributes CIE addr (0x0010, type=IEEE 0xF0)
                    zigbee::write_le64(cie_w, coord_ieee_);
                    send_zcl_frame(dev, ep, 0x0500, 0x00, 0x02, cie_w);
#ifdef OPENSTATION_RUST_ZIGBEE
                    read_zone_locked(dev, ep);
#endif
                }
            }
        }
    }
}

void ZigbeeManager::restore_reporting_locked(ZigbeeDevice& dev) {
    if (zigbee::is_aqara_t1_button(dev.model)) {
        if (!dev.button_event_mode) configure_button_locked(dev, true);
        return;
    }
#ifdef OPENSTATION_RUST_ZIGBEE
    if (dev.multi_gang()) {
        relay_locked(dev, 0, RelayEvent::Start);
        return;
    }
#else
    // Tuya TS0013 needs this exact Basic read to enable independent outputs.
    // See zigbee-herdsman-converters configureMagicPacket.
    if (dev.is_ts0013()) {
        send_zcl_frame(dev, 1, 0, 0x10, 0, {4, 0, 0, 0, 1, 0, 5, 0, 7, 0, 0xfe, 0xff});
    }
#endif
    // Older databases only stored the union of clusters. One interview
    // recovers all missing endpoint mappings.
    const bool light = dev.category == "light" || dev.category == "switch" || dev.category == "plug";
    const bool unknown_ep = (light && ((!dev.on_ep && dev.has_cluster(6)) ||
                                        (!dev.level_ep && dev.has_cluster(8)))) ||
                            (!dev.tuya_ep && dev.has_cluster(0xEF00));
    if ((dev.endpoints.size() > 1 && unknown_ep) || (!dev.color_ep && dev.has_cluster(0x0300)))
        queue_interview_steps(dev.ieee);
#ifndef OPENSTATION_RUST_ZIGBEE
    if (dev.is_ts0013()) {
        dev.on_ep = 1;
        read_light_locked(dev, 0x0006, true);
        for (uint8_t ep : {2, 3}) {
            dev.gangs[ep].pending = true;
            send_zcl_frame(dev, ep, 6, 0, 0, {0, 0});
        }
    } else
#endif
    if (light && dev.has_cluster(0x0006)) {
        read_light_locked(dev, 0x0006, true);
    }
    if (light && dev.has_cluster(0x0008)) read_light_locked(dev, 0x0008, true);
    const uint8_t ep = dev.endpoints.empty() ? 1 : dev.endpoints.front();
    if (dev.has_cluster(0x0300)) {
        dev.color_reporting_pending = true;
        read_color_locked(dev, dev.color_ep ? dev.color_ep : ep);
    }
    if (dev.has_cluster(0x0201))
        send_zcl_frame(dev, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
    if (dev.has_cluster(0xEF00))
        send_zcl_frame(dev, dev.tuya_endpoint(), 0xEF00, 0x01, 0x03, {});
}

void ZigbeeManager::read_light_locked(ZigbeeDevice& dev, uint16_t cluster, bool configure) {
    // OnOff and CurrentLevel are both attribute 0. Defer reporting setup
    // until the first valid response to avoid a burst of writes on startup.
    if (configure) {
        if (cluster == 0x0006) dev.on_reporting_pending = true;
        else dev.level_reporting_pending = true;
    }
    send_zcl_frame(dev, dev.light_endpoint(cluster), cluster, 0x00, 0x00, {0, 0});
}

void ZigbeeManager::read_color_locked(ZigbeeDevice& dev, uint8_t ep) {
    // ColorCapabilities, ColorMode, CurrentHue/Saturation, CurrentX/Y, ColorTemperatureMireds.
    send_zcl_frame(dev, ep, 0x0300, 0x00, 0x00,
                   {0x0A, 0x40, 0x08, 0, 0x00, 0, 0x01, 0, 0x03, 0, 0x04, 0, 0x07, 0});
}

static void apply_color_report(ZigbeeDevice& d, uint8_t ep,
                               const std::vector<zigbee::ZclAttrUpdate>& updates) {
    if (updates.empty() || !ep || ep > 240 || (d.color_ep && d.color_ep != ep)) return;
    d.color_ep = ep;
    int mode = -1;
    bool hs = false, xy = false, ct = false;
    for (const auto& u : updates) {
        const int n = static_cast<int>(u.num_val);
        if (u.key == "color_caps") d.color_capabilities = n;
        if (u.key == "color_mode") mode = n;
        if (u.key == "color_hue") { d.color_hue = n; hs = true; }
        if (u.key == "color_sat") { d.color_sat = n; hs = true; }
        if (u.key == "color_x") { d.color_x = n; xy = true; }
        if (u.key == "color_y") { d.color_y = n; xy = true; }
        if (u.key == "color_temp") {
            d.has_color_temp = ct = true;
            d.color_temp_mireds = std::clamp(n, 150, 550);
        }
    }
    // A read response may contain all three representations. A device's mode
    // wins over the order of attributes. Accept split X/Y and hue/sat reports.
    const int caps = d.color_caps();
    hs = hs && (caps & zigbee::kColorHS);
    xy = xy && (caps & zigbee::kColorXY);
    ct = ct && (caps & zigbee::kColorCT);
    if (mode >= 0 && (caps & (mode == 0 ? zigbee::kColorHS : mode == 1 ? zigbee::kColorXY : zigbee::kColorCT)))
        d.color_mode = mode;
    else if (hs + xy + ct == 1) d.color_mode = ct ? 2 : xy ? 1 : 0;
    if (ct) d.reported.push_back("color_temp");
    if (!d.supports_color()) { d.color_rgb = -1; return; }
    // ColorMode can arrive separately after a read containing all coordinates.
    // Rebuild using the cached attributes for that mode, not the previous RGB.
    if ((d.color_mode == 1 && (xy || mode == 1)) || (d.color_mode == 0 && (hs || mode == 0))) {
        const int rgb = d.color_mode == 1 ? zigbee::xy_to_rgb(d.color_x, d.color_y)
                                         : zigbee::hs_to_rgb(d.color_hue, d.color_sat);
        if (rgb >= 0) {
            d.color_rgb = rgb;
            d.reported.push_back("color");
        } else d.color_rgb = -1;
    }
}

void ZigbeeManager::handle_zcl_message(ZigbeeDevice& dev,
                                       uint16_t cluster_id,
                                       uint8_t src_ep,
                                       const std::vector<uint8_t>& zcl_pay) {
    uint8_t cmd_id = 0, tsn = 0;
    bool cluster_spec = false;
    const bool button = zigbee::is_aqara_t1_button(dev.model);
    const bool ts0044 = zigbee::is_tuya_ts0044_button(dev.model, dev.manufacturer);
    const bool any_button = button || ts0044;
    const bool was_multi_gang = dev.multi_gang();
    const bool tuya_dimmer = zigbee::is_tuya_dimmer_nero8pii(dev.model, dev.manufacturer);
    const bool tuya_soil = zigbee::is_tuya_soil_sensor_npj9bug3(dev.model, dev.manufacturer);
    const bool tuya_brt100 = zigbee::is_tuya_brt100_trv(dev.model, dev.manufacturer);
    auto updates = zigbee::decode_zcl_frame(cluster_id, src_ep, zcl_pay, cmd_id, tsn, cluster_spec,
                                           button, tuya_dimmer, tuya_soil, ts0044, tuya_brt100);

    if (!src_ep || src_ep > 240 || !dev.report_channel(cluster_id, src_ep)) return;
    if (std::find(dev.endpoints.begin(), dev.endpoints.end(), src_ep) == dev.endpoints.end()) {
        dev.endpoints.push_back(src_ep);
    }
    // A dimmer remote sending a command, or a failed Read Attributes reply,
    // is not evidence that the sender exposes a lamp server.
    const bool light_cluster = cluster_id == 6 || cluster_id == 8 || cluster_id == 0x0300;
    if (!dev.has_cluster(cluster_id) && !(any_button && cluster_id == 0x0006) &&
        (!light_cluster || (!cluster_spec && !updates.empty()))) {
        dev.in_clusters.push_back(cluster_id);
    }

    // Respond to IAS Zone Enroll Request automatically
    if (cluster_id == 0x0500 && cluster_spec && cmd_id == 0x01) {
        send_zcl_frame(dev, src_ep, 0x0500, 0x11, 0x00, {0x00, 0x01}); // ZoneEnrollRsp: SUCCESS, zone=1
    }

    // Respond to Tuya MCU Time Sync Request (0xEF00 cmd=0x24)
    if (cluster_id == 0xEF00 && cluster_spec && cmd_id == 0x24) {
        const time_t now_utc = time(nullptr);
        struct tm tm_loc{};
        localtime_r(&now_utc, &tm_loc);
        const uint32_t utc32 = static_cast<uint32_t>(now_utc > 0 ? now_utc : 0);
        const uint32_t loc32 = static_cast<uint32_t>(static_cast<int64_t>(now_utc) + tm_loc.tm_gmtoff);
        // 0x19 = cluster-specific (0x01) | server->client (0x08) | disable default response (0x10)
        std::vector<uint8_t> pay{0x19, tsn, 0x24};
        if (zcl_pay.size() >= 5) {
            pay.push_back(zcl_pay[3]);
            pay.push_back(zcl_pay[4]);
        } else {
            pay.push_back(0x00);
            pay.push_back(0x01);
        }
        auto push_be32 = [&](uint32_t v) {
            pay.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            pay.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            pay.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            pay.push_back(static_cast<uint8_t>(v & 0xFF));
        };
        push_be32(utc32);
        push_be32(loc32);
        send_nwk_aps_to_device(dev.ieee,
                               zigbee::build_aps_data(src_ep, 0xEF00, 0x0104, 1, aps_seq_++, false, pay),
                               true, !dev.rx_on_when_idle, false);
    }

    // Respond to incoming ZCL ReadAttributes (cmd=0x00) on Time (0x000A) / Basic (0x0000) clusters
    bool replied_read_attr = false;
    if (!cluster_spec && cmd_id == 0x00 && zcl_pay.size() >= 5) {
        const uint8_t rsp_fc = static_cast<uint8_t>(((zcl_pay[0] & 0x08) ^ 0x08) | 0x10);
        if (cluster_id == 0x000A) {
            const time_t now_utc = time(nullptr);
            struct tm tm_loc{};
            localtime_r(&now_utc, &tm_loc);
            const int64_t zb_utc_raw = static_cast<int64_t>(now_utc) - kZigbeeEpochOffsetSec;
            const uint32_t zb_utc = static_cast<uint32_t>(std::max<int64_t>(0, zb_utc_raw));
            const uint32_t zb_loc = static_cast<uint32_t>(std::max<int64_t>(0, zb_utc_raw + tm_loc.tm_gmtoff));
            std::vector<uint8_t> rsp{rsp_fc, tsn, 0x01};
            for (size_t off = 3; off + 2 <= zcl_pay.size(); off += 2) {
                const uint16_t aid = zigbee::read_le16(zcl_pay.data() + off);
                zigbee::write_le16(rsp, aid);
                if (aid == 0x0000) { // Time (UTC uint32 0xE2)
                    rsp.push_back(0x00);
                    rsp.push_back(0xE2);
                    zigbee::write_le32(rsp, zb_utc);
                } else if (aid == 0x0001) { // TimeStatus (bitmap8 0x18)
                    rsp.push_back(0x00);
                    rsp.push_back(0x18);
                    rsp.push_back(0x07);
                } else if (aid == 0x0002) { // TimeZone (int32 0x2B)
                    rsp.push_back(0x00);
                    rsp.push_back(0x2B);
                    zigbee::write_le32(rsp, static_cast<uint32_t>(static_cast<int32_t>(tm_loc.tm_gmtoff)));
                } else if (aid == 0x0007) { // LocalTime (uint32 0x23)
                    rsp.push_back(0x00);
                    rsp.push_back(0x23);
                    zigbee::write_le32(rsp, zb_loc);
                } else {
                    rsp.push_back(0x86); // UNSUPPORTED_ATTRIBUTE
                }
            }
            send_nwk_aps_to_device(dev.ieee,
                                   zigbee::build_aps_data(src_ep, 0x000A, 0x0104, 1, aps_seq_++, false, rsp),
                                   true, !dev.rx_on_when_idle, false);
            replied_read_attr = true;
        } else if (cluster_id == 0x0000) {
            std::vector<uint8_t> rsp{rsp_fc, tsn, 0x01};
            for (size_t off = 3; off + 2 <= zcl_pay.size(); off += 2) {
                const uint16_t aid = zigbee::read_le16(zcl_pay.data() + off);
                zigbee::write_le16(rsp, aid);
                if (aid == 0x0000) { // ZCLVersion
                    rsp.push_back(0x00);
                    rsp.push_back(0x20);
                    rsp.push_back(0x08);
                } else if (aid == 0x0007) { // PowerSource = Mains
                    rsp.push_back(0x00);
                    rsp.push_back(0x30);
                    rsp.push_back(0x01);
                } else {
                    rsp.push_back(0x86);
                }
            }
            send_nwk_aps_to_device(dev.ieee,
                                   zigbee::build_aps_data(src_ep, 0x0000, 0x0104, 1, aps_seq_++, false, rsp),
                                   true, !dev.rx_on_when_idle, false);
            replied_read_attr = true;
        }
    }

    // DefaultResponse when disableDefaultResponse bit (0x10) is clear and command wasn't DefaultResponse/ReadAttr reply
    if (!replied_read_attr && zcl_pay.size() >= 3 && (zcl_pay[0] & 0x10) == 0 && (cluster_spec || cmd_id != 0x0B)) {
        const uint8_t dir_flip = static_cast<uint8_t>((zcl_pay[0] & 0x08) ^ 0x08) | 0x10;
        const std::vector<uint8_t> drsp{dir_flip, tsn, 0x0B, cmd_id, 0x00};
        send_nwk_aps_to_device(dev.ieee,
                               zigbee::build_aps_data(src_ep, cluster_id, 0x0104, 1, aps_seq_++, false, drsp),
                               true, !dev.rx_on_when_idle, false);
    }

#ifdef OPENSTATION_RUST_ZIGBEE
    if (cluster_id == 0xEF00 && dev.hobeian_switch() == 2) {
        updates.clear();
        const auto& b = dev.gangs[2];
        const int occupied = os_relay_observe(&dev.relay_observation, zcl_pay.data(), zcl_pay.size(),
            dev.has_on, dev.on_state, b.known, b.on);
        if (occupied >= 0)
            updates.push_back({cluster_id, src_ep, "occupancy", true, false, false, occupied != 0, 0.0, ""});
    }
    // Apply ZoneType to the whole response even when ZoneStatus arrived first.
    if (cluster_id == 0x0500) {
        for (const auto& u : updates)
            if (u.key == "zone_type") dev.zone_type = static_cast<int32_t>(u.num_val);
    }
    const auto zone = dev.sensor();
    const bool lumi_battery = !dev.rx_on_when_idle && zigbee::os_zb_lumi(dev.model.data(), dev.model.size());
    if (lumi_battery && !dev.has_battery) log_lumi_raw_locked(dev, cluster_id, zcl_pay);
    // Some Aqara sensors leave the percentage at 0
    if (cluster_id == 0x0001 && lumi_battery)
        updates.erase(std::remove_if(updates.begin(), updates.end(), [](const auto& u) {
            return u.key == "battery" && u.num_val <= 0;
        }), updates.end());
    const bool has_percent = std::any_of(updates.begin(), updates.end(), [](const auto& u) { return u.key == "battery"; });
#endif
    if (cluster_id == 0x0300) {
        apply_color_report(dev, src_ep, updates);
        if (dev.color_reporting_pending && dev.color_ep == src_ep && cmd_id == 0x01 &&
            !updates.empty() && (dev.supports_color() || dev.supports_color_temp())) {
            dev.color_reporting_pending = false;
            send_zcl_frame(dev, src_ep, 0x0300, 0x00, 0x06,
                           zigbee::build_zcl_configure_reporting_color_payload(dev.color_caps()));
        }
    } else for (auto& u : updates) {
        if (cluster_id == 0xEF00 && dev.hobeian_switch() && u.key != "on" && u.key != "occupancy") continue;
#ifdef OPENSTATION_RUST_ZIGBEE
        const auto change = zigbee::os_zb_change(zone, cluster_id, dev.rx_on_when_idle,
                                                  u.key.data(), u.key.size(), u.bool_val);
        if (change.drop) continue;
        if (change.rename) {
            u.key = change.rename;
            u.bool_val = change.value;
        }
        if (u.key == "battery_voltage") {
            const int64_t now = steady_ms_now();
            const auto mv = static_cast<uint32_t>(std::lround(u.num_val * 1000));
            const auto cell = zigbee::os_zb_battery_reading(dev.model.data(), dev.model.size(), !dev.rx_on_when_idle,
                cluster_id, mv, dev.battery_exact_ms < 0 ? -1 : now - dev.battery_exact_ms, has_percent);
            if (!cell.accept) continue;
            dev.battery_mv = static_cast<int>(mv);
            if (cell.exact) dev.battery_exact_ms = now;
            if (cell.percent >= 0) {
                dev.has_battery = true;
                dev.battery_pct = cell.percent;
                dev.reported.push_back("battery");
            }
            dev.reported.push_back(u.key);
            continue;
        }
#endif
        if ((cluster_id == 0x0006 && u.key == "on" && !any_button) ||
            (cluster_id == 0x0008 && u.key == "brightness")) {
#ifdef OPENSTATION_RUST_ZIGBEE
            if (cluster_id == 6 && dev.multi_gang()) {
                if (relay_locked(dev, src_ep, RelayEvent::Report, u.bool_val) == 0) dev.reported.push_back("on");
                continue;
            }
#else
            if (cluster_id == 6 && dev.is_ts0013() && src_ep != 1) {
                if (src_ep == 2 || src_ep == 3) {
                    auto& g = dev.gangs[src_ep];
                    g.known = true;
                    g.on = u.bool_val;
                    dev.reported.push_back("on");
                    if (g.pending) {
                        g.pending = false;
                        send_zcl_frame(dev, src_ep, 6, 0, 6, {0, 0, 0, 0x10, 1, 0, 8, 7});
                    }
                }
                continue;
            }
            if (cluster_id == 6 && dev.is_ts0013()) dev.on_ep = 1;
#endif
            const bool level = cluster_id == 0x0008;
            auto& ep = level ? dev.level_ep : dev.on_ep;
            if (ep && ep != src_ep) continue;
            ep = src_ep;
            auto& pending = level ? dev.level_reporting_pending : dev.on_reporting_pending;
            if (pending) {
                pending = false;
                // Configure Reporting, min 1s, max 900s (0x0384) so mains routers stay comfortably
                // inside the 3900s offline timeout. Only CurrentLevel (uint8) has a change threshold.
                std::vector<uint8_t> setup{0, 0, 0, uint8_t(level ? 0x20 : 0x10), 1, 0, 0x84, 0x03};
                if (level) setup.push_back(1);
                send_zcl_frame(dev, ep, cluster_id, 0, 6, setup);
            }
        }
        if ((u.is_num || u.is_bool) && !(any_button && u.key == "on")) dev.reported.push_back(u.key);
        if (u.key == "manufacturer") {
            dev.manufacturer = sanitize_device_text(u.str_val);
            if (!dev.manufacturer.empty() && dev.name.rfind("Zigbee ", 0) == 0 && !dev.model.empty()) {
                dev.name = dev.model;
            }
        } else if (u.key == "model") {
            dev.model = sanitize_device_text(u.str_val);
            if (dev.name.rfind("Zigbee ", 0) == 0 && !dev.model.empty()) {
                dev.name = dev.model;
            }
        } else if (u.key == "on") {
            if (any_button) continue;
            dev.has_on = true;
            dev.on_state = u.bool_val;
        } else if (u.key == "brightness") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_brightness = true;
            dev.brightness_pct = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 100);
        } else if (u.key == "temperature") {
            dev.has_temp = true;
            dev.temperature_c = u.num_val;
        } else if (u.key == "target_temp" || (u.key == "cool_setpoint" && !dev.has_target_temp)) {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.set_target(u.num_val, u.tuya_dp, u.tuya_scale);
        } else if (u.key == "hvac_mode") {
            dev.update_hvac(u.str_val, false);
        } else if (u.key == "preset") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.trv_preset = u.str_val;
            dev.has_hvac_mode = true;
            dev.hvac_mode = "heat";
            dev.has_on = true;
            dev.on_state = true;
        } else if (u.key == "position") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_position = true;
            dev.trv_position_pct = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 100);
        } else if (u.key == "boost_heating") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_boost = true;
            dev.trv_boost = u.bool_val;
        } else if (u.key == "boost_heating_countdown") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_boost_countdown = true;
            dev.trv_boost_countdown_min = static_cast<int>(u.num_val + 0.5);
        } else if (u.key == "boost_heating_countdown_time_set") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_boost_time_set = true;
            dev.trv_boost_time_set_sec = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 900);
        } else if (u.key == "valve_closed") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_valve_closed = true;
            dev.trv_valve_closed = u.bool_val;
        } else if (u.key == "window_detection") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_window_detection = true;
            dev.trv_window_detection = u.bool_val;
        } else if (u.key == "window_closed") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_window_closed = true;
            dev.trv_window_closed = u.bool_val;
        } else if (u.key == "child_lock") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_child_lock = true;
            dev.trv_child_lock = u.bool_val;
        } else if (u.key == "local_temperature_calibration") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_calibration = true;
            dev.trv_calibration_c = static_cast<int>(u.num_val + (u.num_val >= 0 ? 0.5 : -0.5));
        } else if (u.key == "eco_mode") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_eco_mode = true;
            dev.trv_eco_mode = u.bool_val;
        } else if (u.key == "eco_temperature") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_eco_temp = true;
            dev.trv_eco_temp_c = static_cast<int>(u.num_val + 0.5);
        } else if (u.key == "max_temperature") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_max_temp = true;
            dev.trv_max_temp_c = static_cast<int>(u.num_val + 0.5);
        } else if (u.key == "min_temperature") {
            if (u.tuya_dp) dev.tuya_ep = src_ep;
            dev.has_trv_min_temp = true;
            dev.trv_min_temp_c = static_cast<int>(u.num_val + 0.5);
        } else if (u.key == "humidity") {
            dev.has_humidity = true;
            dev.humidity_pct = u.num_val;
        } else if (u.key == "soil_moisture") {
            dev.has_soil_moisture = true;
            dev.soil_moisture_pct = std::clamp(u.num_val, 0.0, 100.0);
        } else if (u.key == "pressure") {
            dev.has_pressure = true;
            dev.pressure_hpa = u.num_val;
        } else if (u.key == "illuminance") {
            dev.has_illuminance = true;
            dev.illuminance_lux = u.num_val;
        } else if (u.key == "occupancy") {
            dev.has_occupancy = true;
            dev.occupancy = u.bool_val;
        } else if (u.key == "alarm") {
            dev.has_alarm = true;
            dev.alarm = u.bool_val;
        } else if (u.key == "contact") {
            dev.has_contact = true;
            dev.contact = u.bool_val;
        } else if (u.key == "battery") {
            dev.has_battery = true;
            dev.battery_pct = std::clamp(static_cast<int>(u.num_val + 0.5), 0, 100);
        } else if (u.key == "power") {
            dev.has_power = true;
            dev.power_w = u.num_val;
        } else if (u.key == "voltage") {
            dev.has_voltage = true;
            dev.voltage_v = u.num_val;
        } else if (u.key == "action") {
            if (any_button) {
                if (button && cluster_id == 0x0006) {
                    // Toggle/off in command mode are ambiguous. Retry setup
                    // without manufacturing a click from a command or rejoin.
                    dev.button_event_mode = false;
                    continue;
                }
                const auto now = steady_ms_now();
                if (button) dev.button_event_mode = true;
                if (dev.last_action_ms >= 0 && now - dev.last_action_ms < 3000 &&
                    dev.last_action_tsn == tsn && dev.last_action_ep == src_ep && u.str_val == dev.last_action) continue;
                dev.last_action_ms = now;
                dev.last_action_tsn = tsn;
                dev.last_action_ep = src_ep;
                LOGI("Zigbee", "%s action=%s ep=%u tsn=%u",
                     ts0044 ? "TS0044" : "Aqara T1", u.str_val.c_str(), src_ep, tsn);
            }
            dev.reported.push_back("action");
            dev.last_action = u.str_val;
            dev.last_action_epoch = epoch_sec_now();
        }
    }
    if (ts0044) {
        dev.has_on = false;
        dev.on_state = false;
    }
    if (zigbee::is_tuya_dimmer_nero8pii(dev.model, dev.manufacturer)) {
        dev.has_target_temp = false;
        dev.has_hvac_mode = false;
        dev.tuya_setpoint_known = false;
        dev.has_on = true;
        dev.has_brightness = true;
    }
    update_device_category_locked(dev);
#ifdef OPENSTATION_RUST_ZIGBEE
    if (dev.zone_type < 0 && dev.has_cluster(0x0500))
        read_zone_locked(dev, cluster_id == 0x0500 ? src_ep : 0);
    if (lumi_battery) {
        const bool answered = std::find(dev.reported.begin(), dev.reported.end(), "battery") != dev.reported.end();
        if (answered || (!any_button && !dev.has_pending_link_key)) read_lumi_battery_locked(dev, answered);
    }
#endif
    configure_button_locked(dev);
    if (!was_multi_gang && dev.multi_gang()) restore_reporting_locked(dev);
    db_dirty_ = true;
}

#ifdef OPENSTATION_RUST_ZIGBEE
void ZigbeeManager::read_zone_locked(ZigbeeDevice& dev, uint8_t ep) {
    const bool pending = dev.has_pending_link_key || (tclk_pending_.count(dev.ieee) && tclk_pending_.at(dev.ieee));
    const auto probe = zigbee::os_zb_probe({dev.next_zone_read_ms, dev.zone_reads, dev.zone_ep, 0},
        steady_ms_now(), dev.zone_type >= 0, dev.has_cluster(0x0500), pending, ep,
        dev.endpoints.empty() ? 0 : dev.endpoints.front());
    dev.next_zone_read_ms = probe.due_ms;
    dev.zone_reads = probe.attempts;
    dev.zone_ep = probe.endpoint;
    if (probe.request) send_zcl_frame(dev, probe.request, 0x0500, 0x00, 0x00, {1, 0, 2, 0});
}

// The hourly private report of an Aqara sensor may never come. Ask for the battery
// while it is awake: the standard attributes, then the private list.
void ZigbeeManager::read_lumi_battery_locked(ZigbeeDevice& dev, bool answered) {
    using Action = zigbee::BatteryAction;
    constexpr auto kind = zigbee::PendingWrite::BatteryRead;
    if (answered && dev.battery_reads > 0)
        LOGI("Zigbee", "Battery of %s (%s): %d%%, %d mV", zigbee::ieee_to_hex(dev.ieee).c_str(), dev.model.c_str(),
             dev.battery_pct, dev.battery_mv);
    const auto waiting = std::count_if(indirect_queue_.begin(), indirect_queue_.end(),
        [&](const auto& e) { return e.dst_ieee == dev.ieee && e.kind == kind; });
    const auto next = zigbee::os_zb_battery_schedule({dev.next_battery_read_ms, dev.battery_reads, Action::None},
        steady_ms_now(), answered, static_cast<uint32_t>(waiting));
    dev.next_battery_read_ms = next.due_ms;
    dev.battery_reads = next.attempts;
    if (next.action == Action::None) return;
    if (next.action == Action::Ask)
        LOGI("Zigbee", "Battery of %s (%s) is %s, asked for it (%u)", zigbee::ieee_to_hex(dev.ieee).c_str(),
             dev.model.c_str(), dev.has_battery ? "more than a day old" : "unknown", dev.battery_reads);
    zigbee::replace_pending_write(indirect_queue_, dev.ieee, kind);
    if (next.action == Action::Cancel) { // the sensor has told it by itself
        sync_src_match_locked(dev.ieee, dev.short_addr);
        return;
    }
    send_zcl_frame(dev, 1, 0x0001, 0x00, 0x00, {0x20, 0x00, 0x21, 0x00}, kind); // voltage, percentage
    const std::vector<uint8_t> read{0x04, 0x5F, 0x11, zcl_tsn_++, 0x00, 0xF7, 0x00};
    send_nwk_aps_to_device(dev.ieee, zigbee::build_aps_data(1, 0xFCC0, 0x0104, 1, aps_seq_++, true, read),
                           true, !dev.rx_on_when_idle, false, 0, false, false, false, kind);
}

// Until the battery is known, show what the sensor sends. Sensor data only, there
// are no keys in ZCL attributes. The log is short: one line per attribute in 30 min.
void ZigbeeManager::log_lumi_raw_locked(const ZigbeeDevice& dev, uint16_t cluster_id,
                                        const std::vector<uint8_t>& zcl_pay) {
    const int attr = zigbee::os_zb_lumi_raw(cluster_id, zcl_pay.data(), zcl_pay.size());
    if (attr < 0) return;
    const uint64_t key = dev.ieee ^ (static_cast<uint64_t>(cluster_id) << 48) ^ (static_cast<uint64_t>(attr) << 32);
    const int64_t now = steady_ms_now();
    const auto [it, first] = raw_logged_ms_.emplace(key, now);
    if (!first && now - it->second < 1800000) return;
    it->second = now;
    LOGI("Zigbee", "Raw %s (%s) cluster=0x%04X attr=0x%04X len=%zu: %s", zigbee::ieee_to_hex(dev.ieee).c_str(),
         dev.model.c_str(), cluster_id, attr, zcl_pay.size(),
         bytes_to_hex(zcl_pay.data(), std::min<size_t>(zcl_pay.size(), 64)).c_str());
}
#endif

void ZigbeeManager::configure_button_locked(ZigbeeDevice& dev, bool force) {
    if (!zigbee::is_aqara_t1_button(dev.model) || !zigbee::is_valid_device_short_addr(dev.short_addr)) return;
    if (tclk_pending_.count(dev.ieee) && tclk_pending_.at(dev.ieee)) return;
    const auto now = steady_ms_now();
    if (!force && (dev.button_event_mode ||
                   (dev.button_setup_ms >= 0 && now - dev.button_setup_ms < 30000))) return;
    dev.button_setup_ms = now;
    zigbee::replace_pending_write(indirect_queue_, dev.ieee, zigbee::PendingWrite::AqaraEventMode);
    auto write = zigbee::aqara_event_mode_write(zcl_tsn_++);
    const auto aps = zigbee::build_aps_data(1, 0xFCC0, 0x0104, 1, aps_seq_++, true, write);
    send_nwk_aps_to_device(dev.ieee, aps, true, !dev.rx_on_when_idle, false,
                           0, false, false, false, zigbee::PendingWrite::AqaraEventMode);
    LOGI("Zigbee", "Aqara T1 event mode requested ep=1 tsn=%u indirect=%d", write[3], !dev.rx_on_when_idle);
}

void ZigbeeManager::update_device_category_locked(ZigbeeDevice& d) {
#ifdef OPENSTATION_RUST_ZIGBEE
    const auto zone = d.sensor();
    if (zone.sensor) {
        const auto s = zigbee::os_zb_signals(zone, {d.has_contact, d.contact, d.has_occupancy, d.occupancy,
            d.has_on, d.on_state}, d.has_cluster(0x0006));
        d.has_contact = s.has_contact;
        d.contact = s.contact;
        d.has_occupancy = s.has_motion;
        d.occupancy = s.motion;
        d.has_on = s.has_on;
        d.on_state = s.on;
        d.has_hvac_mode = d.has_target_temp = d.tuya_setpoint_known = false;
        if (zone.info) {
            d.category = zone.motion ? "motion" : "contact";
            return;
        }
    }
#endif
    if (d.hobeian_switch()) {
        d.has_hvac_mode = d.has_target_temp = d.tuya_setpoint_known = false;
        d.category = "switch";
    } else if (zigbee::is_aqara_t1_button(d.model) || zigbee::is_tuya_ts0044_button(d.model, d.manufacturer)) d.category = "button";
    else if (zigbee::is_tuya_soil_sensor_npj9bug3(d.model, d.manufacturer)) d.category = "sensor";
    else if (zigbee::is_tuya_dimmer_nero8pii(d.model, d.manufacturer)) d.category = "light";
    else if (zigbee::is_tuya_brt100_trv(d.model, d.manufacturer)) {
        d.category = "thermostat";
        if (!d.has_hvac_mode) {
            d.has_hvac_mode = true;
            d.hvac_mode = "heat";
        }
    }
    else if (d.has_cluster(0x0201) || d.has_target_temp || d.has_hvac_mode) d.category = "thermostat";
    else if (d.has_cluster(0x0300) || d.has_cluster(0x0008)) d.category = "light";
    else if (d.has_cluster(0x0B04) || d.has_cluster(0x0702)) d.category = "plug";
    else if (d.has_cluster(0x0006) && d.rx_on_when_idle) d.category = "switch";
    else if (d.has_cluster(0x0406) || d.has_occupancy) d.category = "motion";
    else if (d.has_cluster(0x0500) || d.has_contact) d.category = "contact";
    else if (d.has_cluster(0x0402) || d.has_cluster(0x0405) || d.has_temp || d.has_humidity || d.has_soil_moisture) d.category = "sensor";
    else if (!d.last_action.empty()) d.category = "button";
    else if (d.has_cluster(0x0006)) d.category = "switch";
}

void ZigbeeManager::send_nwk_aps_to_device(uint64_t ieee,
                                           const std::vector<uint8_t>& aps_payload,
                                           bool nwk_secure,
                                           bool force_indirect,
                                           bool include_dst_ext,
                                           int delay_before_ms,
                                           bool include_src_ext,
                                           bool force_direct,
                                           bool prioritize,
                                           zigbee::PendingWrite kind) {
    // Expects caller holds state_mu_
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    const uint16_t dst_short = it->second.short_addr;
    // The router holds frames for its sleepy children itself
    const uint16_t hop = next_hop_locked(it->second);
    const bool routed = hop != dst_short;
    if (routed) prioritize = false; // keep the order of counters on the router
    const bool indirect = !routed && !force_direct && (force_indirect || !it->second.rx_on_when_idle);

    auto nwk_pkt = zigbee::build_nwk_frame(
        0, dst_short, 0x0000, nwk_seq_++, aps_payload, nwk_secure, nwk_key_,
        nwk_frame_counter_++, coord_ieee_, include_src_ext || nwk_secure, ieee, include_dst_ext);
    if (++tx_since_save_ >= 200) {
        tx_since_save_ = 0;
        db_dirty_ = true;
    }
    auto mac_psdu = zigbee::build_mac_data_short(mac_seq_++, pan_id_, hop, 0x0000, true, nwk_pkt);
    if (indirect) {
        const int64_t now_ms = steady_ms_now();
        for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
            if (qit->expires_steady_ms < now_ms) {
                const uint64_t ex_ieee = qit->dst_ieee;
                const uint16_t ex_short = qit->dst_short;
                qit = indirect_queue_.erase(qit);
                sync_src_match_locked(ex_ieee, ex_short);
            } else {
                ++qit;
            }
        }
        if (indirect_queue_.size() > 64) {
            const uint64_t ev_ieee = indirect_queue_.front().dst_ieee;
            const uint16_t ev_short = indirect_queue_.front().dst_short;
            indirect_queue_.pop_front();
            sync_src_match_locked(ev_ieee, ev_short);
        }
        // A sensor may poll as rarely as once an hour
        const int64_t ttl_ms = kind == zigbee::PendingWrite::BatteryRead ? 7200000 : 600000;
        IndirectTxEntry entry{ieee, dst_short, std::move(mac_psdu), true, now_ms + ttl_ms, false, now_ms, kind};
        if (prioritize) indirect_queue_.push_front(std::move(entry));
        else indirect_queue_.push_back(std::move(entry));
        sync_src_match_locked(ieee, dst_short, prioritize);
    } else if (prioritize) {
        send_raw_mac_frame(mac_psdu, false, 2, delay_before_ms, true, 0);
    } else {
        send_raw_mac_frame(mac_psdu, true, 3, delay_before_ms, false, 3);
    }
}

void ZigbeeManager::send_zdo_request(uint64_t ieee, uint16_t cluster_id, const std::vector<uint8_t>& zdo_body) {
    const uint8_t tsn = zdo_tsn_++, counter = aps_seq_++;
    std::vector<uint8_t> pay{tsn};
    pay.insert(pay.end(), zdo_body.begin(), zdo_body.end());
    auto aps = zigbee::build_aps_data(0, cluster_id, 0x0000, 0, counter, true, pay);
    // Mgmt_Leave_req goes at once: the device is about to be deleted from the table
    if (cluster_id != 0x0034 && pace_locked(ieee, {true, cluster_id, 0, tsn, zdo_body, aps, counter})) return;
    send_nwk_aps_to_device(ieee, aps, true, false, false);
}

void ZigbeeManager::send_zdo_response(uint64_t ieee, uint16_t rsp_cluster_id, uint8_t tsn, const std::vector<uint8_t>& zdo_body) {
    std::vector<uint8_t> pay{tsn};
    pay.insert(pay.end(), zdo_body.begin(), zdo_body.end());
    auto aps = zigbee::build_aps_data(0, rsp_cluster_id, 0x0000, 0, aps_seq_++, true, pay);
    send_nwk_aps_to_device(ieee, aps, true, false, false);
}

void ZigbeeManager::send_zcl_frame(ZigbeeDevice& dev,
                                   uint8_t dst_ep,
                                   uint16_t cluster_id,
                                   uint8_t fc,
                                   uint8_t cmd_id,
                                   const std::vector<uint8_t>& cmd_payload,
                                   zigbee::PendingWrite kind) {
    const uint8_t tsn = zcl_tsn_++, counter = aps_seq_++;
    std::vector<uint8_t> pay{fc, tsn, cmd_id};
    pay.insert(pay.end(), cmd_payload.begin(), cmd_payload.end());
    auto aps = zigbee::build_aps_data(dst_ep, cluster_id, 0x0104, 1, counter, true, pay);
    // Reading and setup can wait and be repeated, a command of the user can't
    if ((fc & 0x03) == 0 && kind == zigbee::PendingWrite::Other) {
        std::vector<uint8_t> body{fc, cmd_id};
        body.insert(body.end(), cmd_payload.begin(), cmd_payload.end());
        if (pace_locked(dev.ieee, {false, cluster_id, dst_ep, tsn, std::move(body), aps, counter})) return;
    }
    send_nwk_aps_to_device(dev.ieee, aps, true, !dev.rx_on_when_idle, false,
                           0, false, false, false, kind);
}

void ZigbeeManager::queue_interview_steps(uint64_t ieee) {
    const int64_t now = steady_ms_now();
    if (last_interview_ms_.count(ieee) && (now - last_interview_ms_[ieee]) < 4000) return;
    last_interview_ms_[ieee] = now;
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    std::vector<uint8_t> ep_req;
    zigbee::write_le16(ep_req, it->second.short_addr);
    send_zdo_request(ieee, 0x0002, ep_req); // Node_Desc_req
    // Behind a router the answer decides how to go on, see Node_Desc_rsp
    if (!behind_router_asleep_locked(it->second)) send_zdo_request(ieee, 0x0005, ep_req); // Active_EP_req
}

bool ZigbeeManager::behind_router_asleep_locked(const ZigbeeDevice& dev) const {
    return !dev.rx_on_when_idle && next_hop_locked(dev) != dev.short_addr;
}

// Takes the request over, or returns false if it should be sent the usual way.
bool ZigbeeManager::pace_locked(uint64_t ieee, PacedRequest request) {
    const auto dev = devices_.find(ieee);
    if (dev == devices_.end() || !behind_router_asleep_locked(dev->second)) return false;
    auto& q = paced_[ieee];
    for (size_t i = 0; i < q.items.size(); ++i) {
        // A new read must not rely on one that may have been answered before a command
        if (i == 0 && q.sent_ms >= 0 && !request.zdo) continue;
        const auto& other = q.items[i];
        if (other.zdo == request.zdo && other.cluster == request.cluster && other.ep == request.ep &&
            other.body == request.body) return true;
    }
    if (q.items.size() >= 48) {
        LOGW("Zigbee", "Too many requests are waiting for %s, cluster 0x%04X dropped",
             zigbee::ieee_to_hex(ieee).c_str(), request.cluster);
        return true;
    }
    q.items.push_back(std::move(request));
    pump_paced_locked(ieee, steady_ms_now());
    return true;
}

// Sends the next request, or repeats the current one if nobody has answered.
void ZigbeeManager::pump_paced_locked(uint64_t ieee, int64_t now) {
    const auto it = paced_.find(ieee);
    if (it == paced_.end()) return;
    const auto dev = devices_.find(ieee);
    if (dev == devices_.end()) {
        paced_.erase(it);
        return;
    }
    if (!behind_router_asleep_locked(dev->second)) { // it's our own child now, or doesn't sleep
        const auto items = std::move(it->second.items);
        paced_.erase(it);
        for (const auto& r : items) send_nwk_aps_to_device(ieee, r.aps, true, !dev->second.rx_on_when_idle, false);
        if (!dev->second.interviewed) {
            std::vector<uint8_t> ep_req;
            zigbee::write_le16(ep_req, dev->second.short_addr);
            send_zdo_request(ieee, 0x0005, ep_req);
        }
        return;
    }
    auto& q = it->second;
    const bool joining = dev->second.network_key_ms >= 0 && now - dev->second.network_key_ms < 60000;
    while (!q.items.empty()) {
        auto& r = q.items.front();
        if (q.sent_ms >= 0) {
            // A router keeps a frame for 7.68 s. While joining the device polls often.
            if (now - q.sent_ms < (r.acked ? 5000 : joining ? 3000 : 8000)) return;
            if (r.acked || r.sends >= 3) {
                LOGW("Zigbee", "No %s from %s, cluster=0x%04X ep=%u", r.acked ? "response" : "answer",
                     zigbee::ieee_to_hex(ieee).c_str(), r.cluster, r.ep);
                const bool node_desc = r.zdo && r.cluster == 0x0002;
                q.items.pop_front();
                q.sent_ms = -1;
                if (node_desc) { // go on without it
                    std::vector<uint8_t> ep_req;
                    zigbee::write_le16(ep_req, dev->second.short_addr);
                    send_zdo_request(ieee, 0x0005, ep_req);
                    return;
                }
                continue;
            }
        }
        if (now < std::max(q.key_until_ms, q.settle_until_ms)) return;
        ++r.sends;
        q.sent_ms = now;
        // A repeated request keeps its APS counter: the device recognises the copy
        send_nwk_aps_to_device(ieee, r.aps, true, false, false);
        return;
    }
    if (now >= std::max(q.key_until_ms, q.settle_until_ms)) paced_.erase(it);
}

void ZigbeeManager::paced_answer_locked(uint64_t ieee, const zigbee::ApsFrame& aps) {
    const auto it = paced_.find(ieee);
    if (it == paced_.end() || it->second.sent_ms < 0 || it->second.items.empty()) return;
    auto& q = it->second;
    auto& r = q.items.front();
    if (aps.frame_type == 2) {
        if (aps.aps_counter != r.aps_counter) return;
        if (r.zdo) { // the response itself comes later
            r.acked = true;
            return;
        }
    } else if (!r.zdo || aps.cluster_id != (r.cluster | 0x8000) || aps.payload.empty() || aps.payload[0] != r.tsn) {
        return;
    }
    q.items.pop_front();
    q.sent_ms = -1;
    pump_paced_locked(ieee, steady_ms_now());
}

// Our own requests must not push the key out of the router's buffer.
void ZigbeeManager::expect_link_key_locked(const ZigbeeDevice& dev, int64_t ms) {
    if (!behind_router_asleep_locked(dev)) return;
    auto& q = paced_[dev.ieee];
    q.key_until_ms = std::max(q.key_until_ms, steady_ms_now() + ms);
}

void ZigbeeManager::forget_exchange_locked(uint64_t ieee) {
    paced_.erase(ieee);
    heard_.erase(ieee);
}

// Called twice a second
void ZigbeeManager::maintain_joins_locked(int64_t now) {
    std::vector<uint64_t> waiting;
    for (const auto& kv : paced_) waiting.push_back(kv.first);
    for (const uint64_t ieee : waiting) pump_paced_locked(ieee, now);

    // A device that never verifies its link key still works with the old one
    waiting.clear();
    for (const auto& kv : tclk_pending_) {
        const auto dev = devices_.find(kv.first);
        if (dev == devices_.end() || (dev->second.link_key_asked_ms >= 0 && now - dev->second.link_key_asked_ms > 20000))
            waiting.push_back(kv.first);
    }
    for (const uint64_t ieee : waiting) {
        tclk_pending_.erase(ieee);
        const auto dev = devices_.find(ieee);
        if (dev == devices_.end()) continue;
        LOGW("Zigbee", "%s hasn't verified its link key, going on without it", zigbee::ieee_to_hex(ieee).c_str());
        last_interview_ms_.erase(ieee);
        if (!dev->second.interviewed) queue_interview_steps(ieee);
    }
}

// APS duplicate rejection. Only an exact copy counts, the payload has its own
// sequence number. A copy within half a second needs no other ACK.
bool ZigbeeManager::repeated_aps_locked(uint64_t ieee, const zigbee::ApsFrame& aps, bool& acknowledge) {
    const int64_t now = steady_ms_now();
    auto& recent = heard_[ieee];
    while (!recent.empty() && (now - recent.front().first_ms > 8000 || recent.size() > 16)) recent.pop_front();
    for (auto& h : recent) {
        if (h.counter != aps.aps_counter || h.src_ep != aps.src_ep || h.cluster != aps.cluster_id ||
            h.payload != aps.payload) continue;
        acknowledge = now - h.last_ms >= 500;
        h.last_ms = now;
        return true;
    }
    recent.push_back({aps.aps_counter, aps.src_ep, aps.cluster_id, aps.payload, now, now});
    return false;
}

bool ZigbeeManager::has_pending_indirect_ext_locked(uint64_t ieee) const {
    const int64_t now = steady_ms_now();
    for (const auto& e : indirect_queue_) {
        if (e.expires_steady_ms >= now && e.dst_ieee == ieee) return true;
    }
    return false;
}

bool ZigbeeManager::has_pending_indirect_short_locked(uint16_t short_addr) const {
    const int64_t now = steady_ms_now();
    for (const auto& e : indirect_queue_) {
        if (e.expires_steady_ms >= now && e.dst_short == short_addr) return true;
    }
    return false;
}

void ZigbeeManager::sync_src_match_locked(uint64_t ieee, uint16_t short_addr, bool urgent_spinel) {
    const bool want_ext = (ieee != 0) && has_pending_indirect_ext_locked(ieee);
    const bool want_short = (short_addr != 0xFFFF && short_addr < 0xFFF8) && has_pending_indirect_short_locked(short_addr);
    const bool has_ext = (src_matched_exts_.count(ieee) && src_matched_exts_[ieee]);
    const bool has_short = (src_matched_shorts_.count(short_addr) && src_matched_shorts_[short_addr]);

    auto queue_spinel = [&](const std::vector<uint8_t>& sp, bool urgent) {
        std::lock_guard<std::mutex> txk(tx_mu_);
        QueuedTx qt;
        qt.raw_spinel = sp;
        qt.urgent = urgent;
        if (urgent) tx_queue_.push_front(std::move(qt));
        else tx_queue_.push_back(std::move(qt));
        tx_cv_.notify_one();
    };

    if (ieee != 0 && want_ext != has_ext) {
        std::vector<uint8_t> eb;
        zigbee::write_be64(eb, ieee);
        if (want_ext) {
            src_matched_exts_[ieee] = true;
            queue_spinel(zigbee::build_spinel_prop_insert(alloc_tid(), kPropSrcMatchExt, eb), urgent_spinel);
        } else {
            src_matched_exts_.erase(ieee);
            queue_spinel(zigbee::build_spinel_prop_remove(alloc_tid(), kPropSrcMatchExt, eb), false);
        }
    }
    if (short_addr != 0xFFFF && short_addr < 0xFFF8 && want_short != has_short) {
        std::vector<uint8_t> sb;
        zigbee::write_le16(sb, short_addr);
        if (want_short) {
            src_matched_shorts_[short_addr] = true;
            queue_spinel(zigbee::build_spinel_prop_insert(alloc_tid(), kPropSrcMatchShort, sb), urgent_spinel);
        } else {
            src_matched_shorts_.erase(short_addr);
            queue_spinel(zigbee::build_spinel_prop_remove(alloc_tid(), kPropSrcMatchShort, sb), false);
        }
    }
}

void ZigbeeManager::purge_indirect_for_locked(uint64_t ieee, bool keep_assoc_rsp, int64_t min_age_ms) {
    const int64_t now_ms = steady_ms_now();
    uint16_t short_hint = 0xFFFF;
    if (auto dit = devices_.find(ieee); dit != devices_.end()) {
        short_hint = dit->second.short_addr;
    }
    bool removed = false;
    for (auto qit = indirect_queue_.begin(); qit != indirect_queue_.end();) {
        if (qit->dst_ieee == ieee && !(keep_assoc_rsp && qit->is_assoc_rsp) &&
            (min_age_ms <= 0 || (qit->queued_steady_ms > 0 && (now_ms - qit->queued_steady_ms) >= min_age_ms))) {
            if (short_hint == 0xFFFF) short_hint = qit->dst_short;
            qit = indirect_queue_.erase(qit);
            removed = true;
        } else {
            ++qit;
        }
    }
    if (removed) {
        sync_src_match_locked(ieee, short_hint, false);
    }
}

void ZigbeeManager::queue_rejoin_response(uint64_t ieee, uint16_t destination,
                                             std::vector<uint8_t> psdu, bool secured_button) {
    std::lock_guard<std::mutex> lk(state_mu_);
    auto it = devices_.find(ieee);
    if (it == devices_.end()) return;
    const int64_t now = steady_ms_now();
    auto& dev = it->second;
    if (secured_button) {
        // Never deliver an old configuration request before a Rejoin Response.
        // Keep source matching armed until the replacement frames are queued.
        zigbee::replace_pending_write(indirect_queue_, ieee, zigbee::PendingWrite::RejoinResponse);
        zigbee::replace_pending_write(indirect_queue_, ieee, zigbee::PendingWrite::AqaraEventMode);
    }
    if (dev.rx_on_when_idle) {
        send_raw_mac_frame(psdu, true, 3, 0, true);
    } else {
        if (indirect_queue_.size() > 64) {
            const uint64_t ev_ieee = indirect_queue_.front().dst_ieee;
            const uint16_t ev_short = indirect_queue_.front().dst_short;
            indirect_queue_.pop_front();
            sync_src_match_locked(ev_ieee, ev_short);
        }
        // A key queued before the rejoin would delay the response. The device
        // asks for it again if it still needs one.
        zigbee::replace_pending_write(indirect_queue_, ieee, zigbee::PendingWrite::LinkKey);
        IndirectTxEntry entry{ieee, destination, std::move(psdu), true, now + 12000,
                              false, now, zigbee::PendingWrite::RejoinResponse};
        if (secured_button) indirect_queue_.push_front(std::move(entry));
        else indirect_queue_.push_back(std::move(entry));
        sync_src_match_locked(ieee, destination);
        if (dev.short_addr != destination) sync_src_match_locked(ieee, dev.short_addr);
    }
    if (secured_button && !dev.button_event_mode) configure_button_locked(dev, true);
}

void ZigbeeManager::flush_indirect_for(uint64_t src_ext, uint16_t src_short) {
    std::vector<uint8_t> to_send;
    bool is_assoc_rsp = false;
    bool direct_transport = false;
    uint64_t popped_ieee = 0;
    uint16_t popped_short = 0xFFFF;
    bool queued_tk_indirect = false;
    bool is_link_key = false;

    {
        std::lock_guard<std::mutex> lk(state_mu_);
        const int64_t now = steady_ms_now();
        for (auto it = indirect_queue_.begin(); it != indirect_queue_.end(); ++it) {
            if (it->expires_steady_ms < now) continue;
            const bool ext_match = (src_ext != 0 && it->dst_ieee == src_ext);
            const bool short_match = (src_short != 0xFFFF && it->dst_short == src_short);
            if (ext_match || short_match) {
                to_send = std::move(it->mac_psdu);
                popped_ieee = it->dst_ieee;
                popped_short = it->dst_short;
                is_assoc_rsp = it->is_assoc_rsp;
                is_link_key = it->kind == zigbee::PendingWrite::LinkKey;
                indirect_queue_.erase(it);

                if (is_assoc_rsp && pending_transport_key_[popped_ieee]) {
                    pending_transport_key_.erase(popped_ieee);
                    if (auto dit = devices_.find(popped_ieee); dit != devices_.end()) {
                        auto apdu = zigbee::build_aps_transport_network_key(
                            aps_seq_++, popped_ieee, coord_ieee_, nwk_key_, zigbee::kDefaultTrustCenterLinkKey,
                            aps_frame_counter_++, 0);
                        direct_transport = dit->second.rx_on_when_idle;
                        queued_tk_indirect = !direct_transport;
                        // Give always-on devices 60ms after AssocRsp to switch to their short addr before TransportKey
                        send_nwk_aps_to_device(popped_ieee, apdu, false, !direct_transport, true,
                                               direct_transport ? 60 : 0, true);
                    }
                }
                sync_src_match_locked(popped_ieee, popped_short, false);
                // Set IEEE 802.15.4 MAC Frame Pending bit (bit 4 of FCF byte 0) when another
                // non-expired frame remains queued for this device so sleepy devices poll again immediately.
                if (!to_send.empty()) {
                    bool more_pending = false;
                    for (const auto& rem : indirect_queue_) {
                        if (rem.expires_steady_ms < now) continue;
                        if ((popped_ieee != 0 && rem.dst_ieee == popped_ieee) ||
                            (popped_short != 0xFFFF && rem.dst_short == popped_short)) {
                            more_pending = true;
                            break;
                        }
                    }
                    if (more_pending) to_send[0] |= 0x10u;
                }
                break;
            }
        }
    }

    // Transmit polled frame IMMEDIATELY at front of TX queue (no CSMA wait, within ~4ms over UART)
    if (!to_send.empty()) {
        send_raw_mac_frame(to_send, false, 1, 0, true, 0);
        if (is_assoc_rsp) {
            LOGI("Zigbee", "DataReq poll from %s -> flushed AssocRsp + queued TransportKey (%s)",
                 zigbee::ieee_to_hex(popped_ieee).c_str(),
                 queued_tk_indirect ? "indirect" : "direct+60ms");
        } else if (is_link_key) {
            LOGI("Zigbee", "DataReq poll from %s -> sent queued TCLK",
                 zigbee::ieee_to_hex(popped_ieee).c_str());
        }
    }
}

uint16_t ZigbeeManager::next_hop_locked(const ZigbeeDevice& dev) const {
    const ZigbeeDevice* d = &dev;
    for (int hops = 0; d->via && hops < 4; ++hops) {
        const auto it = devices_.find(d->via);
        if (it == devices_.end() || !zigbee::is_valid_device_short_addr(it->second.short_addr)) break;
        d = &it->second;
    }
    // The router is gone or the chain is a loop: try the device itself
    return d->via ? dev.short_addr : d->short_addr;
}

bool ZigbeeManager::waits_for_poll_locked(const ZigbeeDevice& dev) const {
    return !dev.rx_on_when_idle && next_hop_locked(dev) == dev.short_addr;
}

void ZigbeeManager::set_route_locked(ZigbeeDevice& dev, uint64_t via) {
    if (via == dev.ieee) via = 0;
    if (dev.via == via) return;
    dev.via = via;
    db_dirty_ = true;
    // Queued frames wait for a poll that the router will get now
    if (via) purge_indirect_for_locked(dev.ieee, false);
    const int64_t now = steady_ms_now();
    if (dev.route_logged_ms >= 0 && now - dev.route_logged_ms < 600000) return; // on the edge of the range
    dev.route_logged_ms = now;
    LOGI("Zigbee", "Route to %s: %s", zigbee::ieee_to_hex(dev.ieee).c_str(),
         via ? ("through " + zigbee::ieee_to_hex(via)).c_str() : "direct");
}

uint32_t ZigbeeManager::take_nwk_counter_locked() {
    if (++tx_since_save_ >= 200) {
        tx_since_save_ = 0;
        db_dirty_ = true;
    }
    return nwk_frame_counter_++;
}

void ZigbeeManager::send_nwk_broadcast_locked(uint8_t frame_type, uint8_t seq, const std::vector<uint8_t>& payload,
                                              uint8_t radius) {
    const auto nwk = zigbee::build_nwk_frame(frame_type, 0xFFFC, 0x0000, seq, payload, true, nwk_key_,
                                             take_nwk_counter_locked(), coord_ieee_, true, 0, false, radius, false);
    send_raw_mac_frame(zigbee::build_mac_data_short(mac_seq_++, pan_id_, 0xFFFF, 0x0000, false, nwk), true, 0);
}

void ZigbeeManager::handle_nwk_command_locked(ZigbeeDevice& sender, const zigbee::MacFrame& mac,
                                              const zigbee::NwkFrame& nwk, int8_t rssi) {
    const auto& cmd = nwk.payload;
    const int64_t now = steady_ms_now();
    if (cmd[0] == 0x01) { // Route Request
        zigbee::NwkRouteRequest req;
        if (!zigbee::parse_nwk_route_request(cmd, req) || !req.to_unicast || req.target != 0x0000 ||
            !zigbee::is_valid_device_short_addr(nwk.src_short) || mac.src_mode != 2) return;
        // Copies arrive over several paths. Answer the first and any better one.
        const uint8_t cost = static_cast<uint8_t>(std::min(255, req.cost + zigbee::link_cost(rssi)));
        for (auto it = route_replies_.begin(); it != route_replies_.end();)
            it = now - it->second.sent_ms > 10000 ? route_replies_.erase(it) : std::next(it);
        const auto known = route_replies_.find(nwk.src_short);
        if (known != route_replies_.end() && known->second.id == req.id && known->second.cost <= cost) return;
        route_replies_[nwk.src_short] = {req.id, cost, now};
        const auto reply = zigbee::build_nwk_frame(
            1, mac.src_short, 0x0000, nwk_seq_++,
            zigbee::build_nwk_route_reply(req.id, nwk.src_short, 0x0000, coord_ieee_), true, nwk_key_,
            take_nwk_counter_locked(), coord_ieee_, true, 0, false, 30, false);
        send_raw_mac_frame(zigbee::build_mac_data_short(mac_seq_++, pan_id_, mac.src_short, 0x0000, true, reply), true, 3);
        LOGI("Zigbee", "Route Request from 0x%04X through %s cost=%u -> Route Reply",
             nwk.src_short, zigbee::ieee_to_hex(sender.ieee).c_str(), cost);
    } else if (cmd[0] == 0x03 && cmd.size() >= 4) { // Network Status
        LOGW("Zigbee", "Network Status 0x%02X for 0x%04X from 0x%04X (through %s)", cmd[1],
             zigbee::read_le16(cmd.data() + 2), nwk.src_short, zigbee::ieee_to_hex(sender.ieee).c_str());
    } else if (cmd[0] == 0x04 && cmd.size() >= 2 && mac.src_mode == 2 && mac.src_short == nwk.src_short) { // Leave
        const bool request = cmd[1] & 0x40, rejoin = cmd[1] & 0x20;
        LOGI("Zigbee", "Leave from %s (request=%d rejoin=%d)", zigbee::ieee_to_hex(sender.ieee).c_str(), request, rejoin);
        if (!request && !rejoin) sender.online = false;
    } else if (cmd[0] == 0x08 && mac.src_mode == 2 && mac.src_short == nwk.src_short) { // Link Status
        if (sender.short_addr != nwk.src_short) return;
        auto& n = neighbors_[sender.ieee];
        if (!n.seen_ms) LOGI("Zigbee", "Router %s is in range (rssi=%d)", zigbee::ieee_to_hex(sender.ieee).c_str(), rssi);
        n = {zigbee::link_cost(rssi), zigbee::link_status_cost_of(cmd, 0x0000), now};
        sender.is_ffd = sender.online = true;
        sender.lqi = static_cast<uint8_t>(std::clamp((static_cast<int>(rssi) + 100) * 4, 0, 255));
        sender.rssi = rssi;
        sender.last_seen_epoch = epoch_sec_now();
    }
}

// Trust Center side of a join through a router. The new device can't talk to us
// before it has the network key, so the router reports it and passes the key on.
void ZigbeeManager::handle_update_device_locked(ZigbeeDevice& router, const zigbee::ApsUpdateDevice& u) {
    const auto ieee = zigbee::ieee_to_hex(u.ieee);
    LOGI("Zigbee", "APS Update Device from %s: %s short=0x%04X status=0x%02X",
         zigbee::ieee_to_hex(router.ieee).c_str(), ieee.c_str(), u.short_addr, u.status);
    if (!u.ieee || u.ieee == coord_ieee_ || u.ieee == router.ieee) return;
    auto it = devices_.find(u.ieee);
    const bool known = it != devices_.end();
    if (u.status == zigbee::ApsUpdateDevice::Left) {
        // It may have moved to another parent already
        if (known && it->second.parent == router.ieee) {
            it->second.online = false;
            it->second.parent = 0;
            set_route_locked(it->second, 0);
        }
        return;
    }
    if (!zigbee::is_valid_device_short_addr(u.short_addr)) return;
    const int64_t now = steady_ms_now();
    const bool open = permit_join_until_ms_ > now;
    const bool own_key = known && it->second.link_key != zigbee::kDefaultTrustCenterLinkKey;
    // The default link key is public. It may only protect the network key while
    // the user is adding devices.
    const bool allowed = u.secured_rejoin() ? known || open
                       : u.unsecured_join() ? open
                       : u.trust_center_rejoin() && (own_key || open);
    if (!allowed) {
        LOGW("Zigbee", "%s is not allowed to join through %s (permit join %s)", ieee.c_str(),
             zigbee::ieee_to_hex(router.ieee).c_str(), open ? "open" : "closed");
        return;
    }
    if (const auto* owner = find_device_by_short_locked(u.short_addr); owner && owner->ieee != u.ieee) {
        // Without the key the device gives up and comes back with another address
        LOGW("Zigbee", "Short addr 0x%04X of %s belongs to %s, waiting for another one", u.short_addr,
             ieee.c_str(), zigbee::ieee_to_hex(owner->ieee).c_str());
        return;
    }
    if (!known) {
        ZigbeeDevice d;
        d.ieee = u.ieee;
        d.name = "Zigbee " + ieee.substr(12);
        it = devices_.emplace(u.ieee, std::move(d)).first; // `router` stays valid
    }
    auto& dev = it->second;
    purge_indirect_for_locked(dev.ieee, false);
    const bool repeated = u.short_addr == dev.short_addr && router.ieee == dev.parent &&
                          dev.network_key_ms >= 0 && now - dev.network_key_ms < 500;
    dev.short_addr = u.short_addr;
    dev.parent = router.ieee;
    set_route_locked(dev, router.via ? router.via : router.ieee);
    dev.online = true;
    dev.last_seen_epoch = epoch_sec_now();
    router.is_ffd = true;
    db_dirty_ = true;
    device_joined_ = true;
    if (u.secured_rejoin() || repeated) return;

    pending_transport_key_.erase(dev.ieee);
    tclk_pending_.erase(dev.ieee);
    last_interview_ms_.erase(dev.ieee);
    forget_broadcasts_locked(dev.short_addr);
    forget_exchange_locked(dev.ieee);
    dev.last_nwk_fc = 0;
    dev.has_pending_link_key = false;
    // A device that joins from scratch has forgotten its own link key
    if (u.unsecured_join()) dev.link_key = zigbee::kDefaultTrustCenterLinkKey;
    last_db_save_ms_ = 0; // save it now, whatever becomes of the interview and its link key
    LOGI("Zigbee", "Device %s %s, %zu in the table", ieee.c_str(), known ? "is back" : "added", devices_.size());
    dev.network_key_ms = now;
    send_network_key_via_locked(router, dev);
}

void ZigbeeManager::send_network_key_via_locked(ZigbeeDevice& router, ZigbeeDevice& dev) {
    const auto key = zigbee::build_aps_transport_network_key(
        aps_seq_++, dev.ieee, coord_ieee_, nwk_key_, dev.link_key, aps_frame_counter_++, 0);
    send_nwk_aps_to_device(router.ieee, zigbee::build_aps_tunnel(aps_seq_++, dev.ieee, key), true, false, false, 0,
                           false, true);
    LOGI("Zigbee", "Network key for %s sent through %s (APS Tunnel)", zigbee::ieee_to_hex(dev.ieee).c_str(),
         zigbee::ieee_to_hex(router.ieee).c_str());
}

void ZigbeeManager::send_permit_join_locked() {
    const auto aps = zigbee::build_aps_data(0, 0x0036, 0x0000, 0, permit_.aps_seq, false,
                                            {permit_.zdo_tsn, permit_.seconds, 0x01}); // TC_Significance
    send_nwk_broadcast_locked(0, permit_.nwk_seq, aps, 30);
}

void ZigbeeManager::start_permit_round_locked(int seconds) {
    const int64_t now = steady_ms_now();
    permit_ = PermitRound{};
    permit_.seconds = static_cast<uint8_t>(seconds);
    permit_.nwk_seq = nwk_seq_++;
    permit_.aps_seq = aps_seq_++;
    permit_.zdo_tsn = zdo_tsn_++;
    permit_.repeats = 2;
    permit_.next_ms = now + 500;
    permit_.check_ms = now + 5000;
    // Routers may forget it or restart. Remind them while the network is open.
    if (seconds > 60) permit_.refresh_ms = now + 45000;
    send_permit_join_locked();
    for (auto& [ieee, d] : devices_) {
        if (!d.rx_on_when_idle || !d.online || permit_.waiting.size() >= 16) continue;
        send_zdo_request(ieee, 0x0036, {permit_.seconds, 0x01});
        permit_.waiting[ieee] = true;
    }
    LOGI("Zigbee", "Permit Join %ds sent: broadcast and %zu routers", seconds, permit_.waiting.size());
}

// Called twice a second. Only what neighbours need to use us as a router's peer.
void ZigbeeManager::maintain_mesh_locked(int64_t now) {
    if (permit_.repeats > 0 && now >= permit_.next_ms) {
        --permit_.repeats;
        permit_.next_ms = now + 500;
        send_permit_join_locked();
    }
    if (permit_.check_ms && now >= permit_.check_ms) {
        permit_.check_ms = 0;
        for (const auto& kv : permit_.waiting)
            LOGW("Zigbee", "Permit Join: no answer from %s%s", zigbee::ieee_to_hex(kv.first).c_str(),
                 permit_.relayed.count(kv.first) ? ", but it repeated the broadcast" : "");
    }
    if (permit_.refresh_ms && now >= permit_.refresh_ms) {
        const int left = static_cast<int>((permit_join_until_ms_ - now) / 1000);
        permit_.refresh_ms = 0;
        if (left > 5) start_permit_round_locked(left);
    }
    if (now >= next_link_status_ms_) {
        // Without it routers consider the link to us dead: they don't use it for
        // routes and drop route discovery that comes over it.
        next_link_status_ms_ = now + 15000;
        std::vector<zigbee::NwkLink> links;
        for (auto it = neighbors_.begin(); it != neighbors_.end();) {
            const auto dev = devices_.find(it->first);
            if (dev == devices_.end() || now - it->second.seen_ms > 60000) {
                it = neighbors_.erase(it);
                continue;
            }
            links.push_back({dev->second.short_addr, it->second.incoming, it->second.outgoing});
            ++it;
        }
        send_nwk_broadcast_locked(1, nwk_seq_++, zigbee::build_nwk_link_status(std::move(links)), 1);
    }
}

// Broadcast transaction table: true if this broadcast has been handled already.
bool ZigbeeManager::repeated_broadcast_locked(uint16_t src_short, uint8_t seq) {
    const int64_t now = steady_ms_now();
    for (auto it = broadcasts_.begin(); it != broadcasts_.end();)
        it = now - it->second > 9000 ? broadcasts_.erase(it) : std::next(it);
    return !broadcasts_.emplace((static_cast<uint32_t>(src_short) << 8) | seq, now).second;
}

void ZigbeeManager::forget_broadcasts_locked(uint16_t src_short) {
    for (auto it = broadcasts_.begin(); it != broadcasts_.end();)
        it = (it->first >> 8) == src_short ? broadcasts_.erase(it) : std::next(it);
}

uint16_t ZigbeeManager::allocate_short_addr_locked() {
    for (int tries = 0; tries < 500; ++tries) {
        uint16_t rnd = 0;
        if (!read_urandom(reinterpret_cast<uint8_t*>(&rnd), sizeof(rnd))) {
            rnd = static_cast<uint16_t>(steady_ms_now() ^ (tries * 2654435761u));
        }
        uint16_t candidate = static_cast<uint16_t>(0x1000u + (rnd % 0xE000u));
        if (find_device_by_short_locked(candidate) == nullptr) return candidate;
    }
    for (uint32_t candidate = 0x1000u; candidate < 0xF000u; ++candidate) {
        if (find_device_by_short_locked(static_cast<uint16_t>(candidate)) == nullptr) {
            return static_cast<uint16_t>(candidate);
        }
    }
    return 0xFFFE;
}

ZigbeeDevice* ZigbeeManager::find_device_by_short_locked(uint16_t short_addr) {
    for (auto& kv : devices_) {
        if (kv.second.short_addr == short_addr) return &kv.second;
    }
    return nullptr;
}

// Never publish two relays under the same ID. Adjacent IEEE addresses
// can otherwise produce the same alias for EP2 and EP3.
bool ZigbeeManager::unique_gang_locked(uint64_t id) const {
#ifdef OPENSTATION_RUST_ZIGBEE
    return relay_route_locked(id) > 1;
#else
    if (devices_.count(id)) return false;
    unsigned matches = 0;
    for (const auto& kv : devices_) {
        const auto& d = kv.second;
        if (d.is_ts0013() && (id == d.logical_id(2) || id == d.logical_id(3))) ++matches;
    }
    return matches == 1;
#endif
}

std::vector<ZigbeeDevice> ZigbeeManager::views_locked() const {
    std::vector<ZigbeeDevice> out;
    for (const auto& kv : devices_) {
        const auto& d = kv.second;
        out.push_back(d.view(1));
#ifdef OPENSTATION_RUST_ZIGBEE
        if (d.multi_gang()) {
#else
        if (d.is_ts0013() && transport_.load() == TransportMode::Spinel) {
#endif
            for (unsigned ep = 2, count = d.gang_count(); ep <= count; ++ep) {
                if (unique_gang_locked(d.logical_id(ep))) out.push_back(d.view(ep));
            }
        }
    }
    return out;
}

ZigbeeDevice* ZigbeeManager::find_device_by_query_locked(const std::string& q, unsigned& endpoint) {
    endpoint = 1;
    if (q.find_first_not_of(" \t\r\n") == std::string::npos) return nullptr;
    if (auto hex = zigbee::hex_to_ieee(q)) {
#ifdef OPENSTATION_RUST_ZIGBEE
        endpoint = relay_route_locked(*hex);
        if (endpoint) {
            const auto it = devices_.find(os_relay_id(*hex, endpoint));
            return it == devices_.end() ? nullptr : &it->second;
        }
#else
        auto it = devices_.find(*hex);
        if (it != devices_.end()) return &it->second;
        if (transport_.load() == TransportMode::Spinel && unique_gang_locked(*hex)) {
            for (auto& kv : devices_) {
                if (!kv.second.is_ts0013()) continue;
                for (unsigned ep : {2, 3}) {
                    if (kv.second.logical_id(ep) != *hex) continue;
                    endpoint = ep;
                    return &kv.second;
                }
            }
        }
#endif
        if (q.size() >= 16 || q.rfind("0x", 0) == 0 || q.rfind("0X", 0) == 0) return nullptr;
    }
    const auto lq = ascii_and_ru_lower(q);
    const auto views = views_locked();
    // Reject ambiguous matches, including collisions between names and rooms.
    for (bool exact : {true, false}) {
        std::string match;
        for (const auto& d : views) {
            const auto name = ascii_and_ru_lower(d.name), room = ascii_and_ru_lower(d.room);
            const bool hit = exact ? (name == lq || room == lq) :
                name.find(lq) != std::string::npos || room.find(lq) != std::string::npos;
            if (!hit) continue;
            if (!match.empty()) return nullptr;
            match = zigbee::ieee_to_hex(d.ieee);
        }
        if (!match.empty()) return find_device_by_query_locked(match, endpoint);
    }
    return nullptr;
}

bool ZigbeeManager::is_permit_join_active() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    return permit_join_until_ms_ > steady_ms_now();
}

int ZigbeeManager::permit_join_remaining_sec() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    const int64_t rem = permit_join_until_ms_ - steady_ms_now();
    return rem > 0 ? static_cast<int>((rem + 999) / 1000) : 0;
}

bool ZigbeeManager::set_permit_join(int seconds) {
    if (!hw_present_.load() || !ready_.load()) return false;
    const int clamped = std::clamp(seconds, 0, 254);
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        permit_join_until_ms_ = (clamped > 0) ? (steady_ms_now() + static_cast<int64_t>(clamped) * 1000) : 0;
        // Mgmt_Permit_Joining_req (ZDO 0x0036): devices also join through routers
        if (transport_.load() != TransportMode::Zbhci) start_permit_round_locked(clamped);
    }
    if (transport_.load() == TransportMode::Zbhci) {
        send_zbhci_raw(zigbee::zbhci::build_permit_join(static_cast<uint8_t>(clamped)));
        LOGI("Zigbee", "ZBHCI Permit Join set to %ds", clamped);
        emit_zigbee_event("permit_join_changed");
        return true;
    }
    LOGI("Zigbee", "Permit Join set to %ds", clamped);
    emit_zigbee_event("permit_join_changed");
    return true;
}

bool ZigbeeManager::set_channel(int channel, const std::function<bool()>& persist) {
    std::lock_guard<std::mutex> change(channel_mu_);
    if (channel < 11 || channel > 26 || !hw_present_.load() ||
        !ready_.load() || cfg_dirty_.load()) return false;
    const auto ch = static_cast<uint8_t>(channel);
    if (transport_.load() == TransportMode::Zbhci) {
        const bool ok = send_zbhci_raw(zigbee::zbhci::build_channel_set(ch));
        if (!ok || (persist && !persist())) return false;
        {
            std::scoped_lock lk(cfg_mu_, state_mu_);
            cfg_.channel = ch;
            channel_ = ch;
            db_dirty_ = true;
        }
        save_network_db(true);
        emit_zigbee_event("channel_changed");
        return true;
    }
    std::vector<uint8_t> reply;
    // A matching transaction id alone also matches LAST_STATUS errors.
    // Some radios reply with a status only, so request the property back.
    auto matches = [&]() {
        return reply.size() == 4 && reply[1] == 0x06 && reply[2] == kPropPhyChan && reply[3] == ch;
    };
    bool confirmed = send_mux_spinel_wait(
        zigbee::build_spinel_prop_set(alloc_tid(), kPropPhyChan, {ch}), reply, 400) && matches();
    if (!confirmed) confirmed = send_mux_spinel_wait(
        zigbee::build_spinel_prop_get(alloc_tid(), kPropPhyChan), reply, 400) && matches();
    if (!confirmed || !ready_.load() || cfg_dirty_.load() || (persist && !persist())) {
        // The radio may have switched even if the acknowledgement was lost.
        // Restore the previous persisted channel on the next initialization.
        ready_.store(false);
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            cfg_dirty_.store(true);
        }
        cfg_cv_.notify_one();
        return false;
    }
    {
        std::scoped_lock lk(cfg_mu_, state_mu_);
        cfg_.channel = ch;
        channel_ = ch;
        db_dirty_ = true;
    }
    save_network_db(true);
    emit_zigbee_event("channel_changed");
    return true;
}

bool ZigbeeManager::control_device(const std::string& id_or_name,
                                   const std::string& command,
                                   int value,
                                   std::string* error_out) {
    if (!ready_.load()) {
        if (error_out) *error_out = "zigbee_not_ready";
        return false;
    }
    ZigbeeDevice dev_copy;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        unsigned channel = 1;
        ZigbeeDevice* d = find_device_by_query_locked(id_or_name, channel);
        if (!d) {
            if (error_out) *error_out = "device_not_found";
            return false;
        }
        const uint8_t ep = d->light_endpoint(0x0300);
        const uint8_t on_ep = d->multi_gang() ? channel : d->light_endpoint(0x0006);
        auto turn_on_for_color = [&] {
            if (!d->has_on || !d->on_state) send_zcl_frame(*d, on_ep, 0x0006, 0x01, 0x01, {});
            d->has_on = d->on_state = true;
        };
        const std::string cmd = normalize_ascii_lower(command);
        if ((d->hobeian_switch()
#ifdef OPENSTATION_RUST_ZIGBEE
             || d->sensor().sensor
#endif
            ) && (cmd == "target_temp" || cmd == "setpoint" ||
            cmd == "temperature" || cmd == "hvac_mode")) {
            if (error_out) *error_out = "unsupported_command";
            return false;
        }
#ifdef OPENSTATION_RUST_ZIGBEE
        if (d->multi_gang()) {
            const auto result = relay_locked(*d, channel, RelayEvent::Command, false, cmd);
            if (result) {
                if (error_out) *error_out = result == 1 ? "unsupported_command" : "transport_error";
                return false;
            }
#else
        if (d->is_ts0013() && transport_.load() == TransportMode::Spinel) {
            if (cmd != "refresh") {
                uint8_t op;
                if (cmd == "on" || cmd == "turn_on") op = 1;
                else if (cmd == "off" || cmd == "turn_off") op = 0;
                else if (cmd == "toggle") op = 2;
                else {
                    if (error_out) *error_out = "unsupported_command";
                    return false;
                }
                send_zcl_frame(*d, on_ep, 6, 1, op, {});
            }
            // Only a report or read response changes the displayed relay state.
            send_zcl_frame(*d, on_ep, 6, 0, 0, {0, 0});
#endif
        } else if (transport_.load() == TransportMode::Zbhci) {
            if (cmd == "on" || cmd == "turn_on") {
                send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffOn, d->short_addr, on_ep));
                d->has_on = true;
                d->on_state = true;
            } else if (cmd == "off" || cmd == "turn_off") {
                send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffOff, d->short_addr, on_ep));
                d->has_on = true;
                d->on_state = false;
            } else if (cmd == "toggle") {
                send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffToggle, d->short_addr, on_ep));
                d->has_on = true;
                d->on_state = !d->on_state;
            } else if (cmd == "brightness") {
                if (value < 0 || value > 100) {
                    if (error_out) *error_out = "invalid_brightness";
                    return false;
                }
                const uint8_t lvl = static_cast<uint8_t>(std::clamp(value * 254 / 100, 0, 254));
                send_zbhci_raw(zigbee::zbhci::build_zcl_level(d->short_addr, d->light_endpoint(0x0008), lvl));
                d->has_brightness = true;
                d->brightness_pct = value;
                d->has_on = true;
                d->on_state = (value > 0);
            } else if (cmd == "color") {
                if (value < 0 || value > 0xFFFFFF) {
                    if (error_out) *error_out = "invalid_color";
                    return false;
                }
                if (!value) {
                    send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffOff, d->short_addr, on_ep));
                    d->has_on = true;
                    d->on_state = false;
                } else {
                    const auto [hue, sat] = zigbee::rgb_to_hs(value);
                    send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffOn, d->short_addr, on_ep));
                    send_zbhci_raw(zigbee::zbhci::build_zcl_hue_sat(d->short_addr, ep, hue, sat));
                    d->has_on = d->on_state = true;
                    d->color_hue = hue;
                    d->color_sat = sat;
                    d->color_mode = 0;
                    d->color_rgb = value;
                }
            } else if (cmd == "color_temp") {
                if (value < 153 || value > 500) {
                    if (error_out) *error_out = "invalid_color_temp";
                    return false;
                }
                send_zbhci_raw(zigbee::zbhci::build_zcl_onoff(zigbee::zbhci::kCmdZclOnOffOn, d->short_addr, on_ep));
                send_zbhci_raw(zigbee::zbhci::build_zcl_color_temp(d->short_addr, ep, static_cast<uint16_t>(value)));
                d->has_on = d->on_state = true;
                d->has_color_temp = true;
                d->color_temp_mireds = value;
                d->color_mode = 2;
            } else if (cmd == "refresh") {
                send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(d->short_addr, on_ep, 0x0000, {0x0004, 0x0005}));
                send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(d->short_addr, on_ep, 0x0006, {0x0000}));
                if (d->has_cluster(0x0008) || d->has_brightness) {
                    send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(d->short_addr, d->light_endpoint(0x0008), 0x0008, {0x0000}));
                }
                if (d->has_cluster(0x0402) || d->has_temp) {
                    send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(d->short_addr, on_ep, 0x0402, {0x0000}));
                }
                if (d->has_cluster(0x0405) || d->has_humidity) {
                    send_zbhci_raw(zigbee::zbhci::build_zcl_attr_read(d->short_addr, on_ep, 0x0405, {0x0000}));
                }
            } else {
                if (error_out) *error_out = "unsupported_command";
                return false;
            }
            db_dirty_ = true;
            dev_copy = *d;
        } else if (cmd == "on" || cmd == "turn_on") {
            if (zigbee::is_tuya_dimmer_nero8pii(d->model, d->manufacturer)) {
                send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, 0x01});
            } else {
                send_zcl_frame(*d, on_ep, 0x0006, 0x01, 0x01, {});
            }
            d->has_on = true;
            d->on_state = true;
        } else if (cmd == "off" || cmd == "turn_off") {
            if (zigbee::is_tuya_dimmer_nero8pii(d->model, d->manufacturer)) {
                send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, 0x00});
            } else {
                send_zcl_frame(*d, on_ep, 0x0006, 0x01, 0x00, {});
            }
            d->has_on = true;
            d->on_state = false;
        } else if (cmd == "toggle") {
            const bool next_on = !d->on_state;
            if (zigbee::is_tuya_dimmer_nero8pii(d->model, d->manufacturer)) {
                send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, static_cast<uint8_t>(next_on ? 1 : 0)});
            } else {
                send_zcl_frame(*d, on_ep, 0x0006, 0x01, 0x02, {});
            }
            d->has_on = true;
            d->on_state = next_on;
        } else if (cmd == "brightness") {
            if (value < 0 || value > 100) {
                if (error_out) *error_out = "invalid_brightness";
                return false;
            }
            if (zigbee::is_tuya_dimmer_nero8pii(d->model, d->manufacturer)) {
                const int pct = value;
                if (pct == 0) {
                    send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, 0x00});
                } else {
                    const uint32_t raw = static_cast<uint32_t>(std::clamp(pct * 10, 10, 1000));
                    std::vector<uint8_t> pl{0x00, zcl_tsn_, 0x02, 0x02, 0x00, 0x04,
                        static_cast<uint8_t>((raw >> 24) & 0xFF),
                        static_cast<uint8_t>((raw >> 16) & 0xFF),
                        static_cast<uint8_t>((raw >> 8) & 0xFF),
                        static_cast<uint8_t>(raw & 0xFF)};
                    send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, pl);
                    if (!d->on_state) {
                        send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, 0x01});
                    }
                }
                d->has_brightness = true;
                d->brightness_pct = pct;
                d->has_on = true;
                d->on_state = (pct > 0);
            } else {
                if (!d->has_cluster(0x0008) && !d->has_brightness) {
                    if (error_out) *error_out = "unsupported_brightness";
                    return false;
                }
                const int pct = value;
                const uint8_t lvl = static_cast<uint8_t>(std::clamp(pct * 254 / 100, 0, 254));
                std::vector<uint8_t> pl{lvl, 0x03, 0x00}; // MoveToLevelWithOnOff, 0.3s transition
                send_zcl_frame(*d, d->light_endpoint(0x0008), 0x0008, 0x01, 0x04, pl);
                d->has_brightness = true;
                d->brightness_pct = pct;
                d->has_on = true;
                d->on_state = (pct > 0);
            }
        } else if (cmd == "color") {
            if (value < 0 || value > 0xFFFFFF) {
                if (error_out) *error_out = "invalid_color";
                return false;
            }
            if (!d->supports_color()) {
                if (error_out) *error_out = "unsupported_color";
                return false;
            }
            if (!value) {
                // Black has no chromaticity. Keep the last non-black shade.
                send_zcl_frame(*d, on_ep, 0x0006, 0x01, 0x00, {});
                d->has_on = true;
                d->on_state = false;
            } else {
                turn_on_for_color();
                if (d->color_caps() & zigbee::kColorXY) {
                    const auto [x, y] = zigbee::rgb_to_xy(value);
                    std::vector<uint8_t> pl;
                    zigbee::write_le16(pl, x);
                    zigbee::write_le16(pl, y);
                    zigbee::write_le16(pl, 3);
                    send_zcl_frame(*d, ep, 0x0300, 0x01, 0x07, pl); // MoveToColor
                    d->color_x = x;
                    d->color_y = y;
                    d->color_mode = 1;
                } else {
                    const auto [hue, sat] = zigbee::rgb_to_hs(value);
                    send_zcl_frame(*d, ep, 0x0300, 0x01, 0x06, {hue, sat, 3, 0}); // MoveToHueAndSaturation
                    d->color_hue = hue;
                    d->color_sat = sat;
                    d->color_mode = 0;
                }
                d->color_rgb = value;
            }
        } else if (cmd == "color_temp") {
            if (value < 153 || value > 500) {
                if (error_out) *error_out = "invalid_color_temp";
                return false;
            }
            if (!d->supports_color_temp() && (d->color_capabilities >= 0 || !d->has_cluster(0x0300))) {
                if (error_out) *error_out = "unsupported_color_temp";
                return false;
            }
            const int mireds = value;
            turn_on_for_color();
            std::vector<uint8_t> pl;
            zigbee::write_le16(pl, static_cast<uint16_t>(mireds));
            zigbee::write_le16(pl, 3);
            send_zcl_frame(*d, ep, 0x0300, 0x01, 0x0A, pl);
            d->has_color_temp = true;
            d->color_temp_mireds = mireds;
            d->color_mode = 2;
        } else if (cmd == "identify") {
            std::vector<uint8_t> pl{0x0A, 0x00}; // 10s
            send_zcl_frame(*d, ep, 0x0003, 0x01, 0x00, pl);
        } else if (cmd == "target_temp" || cmd == "setpoint" || cmd == "temperature") {
            if (value < 5 || (value > 45 && value < 50) || value > 450) {
                if (error_out) *error_out = "invalid_target_temp";
                return false;
            }
            const bool is_yndx = zigbee::is_yndx_00518_device(d->model, d->manufacturer, d->name);
            double temp_c = zigbee::normalize_thermostat_target_temp(value, is_yndx);
            constexpr auto kind = zigbee::PendingWrite::Setpoint;
            zigbee::replace_pending_write(indirect_queue_, d->ieee, kind);
            if (d->has_cluster(0x0201)) {
                // Ensure Min/MaxHeatSetpointLimit unlock full range (YNDX-00518 defaults max to 22.0C)
                const int16_t max_lim = (is_yndx || temp_c <= 30.0) ? 3000 : 4500;
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02,
                               zigbee::build_zcl_write_thermostat_limits_payload(500, max_lim), kind);
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02,
                               zigbee::build_zcl_write_thermostat_setpoint_payload(temp_c), kind);
            } else if (d->has_cluster(0xEF00)) {
                const bool is_brt = zigbee::is_tuya_brt100_trv(d->model, d->manufacturer);
                const uint8_t dp = is_brt ? 2 : d->tuya_setpoint_dp;
                const uint8_t scale = is_brt ? 1 : d->tuya_setpoint_scale;
                if (is_brt) {
                    const double lo = d->has_trv_min_temp ? d->trv_min_temp_c : 5.0;
                    const double hi = d->has_trv_max_temp ? d->trv_max_temp_c : 35.0;
                    temp_c = std::clamp(std::round(temp_c), lo, hi);
                }
                const int32_t raw = static_cast<int32_t>(temp_c * scale + (temp_c >= 0 ? 0.5 : -0.5));
                temp_c = static_cast<double>(raw) / scale;
                std::vector<uint8_t> pl{0x00, zcl_tsn_, dp, 0x02, 0x00, 0x04,
                    static_cast<uint8_t>((raw >> 24) & 0xFF),
                    static_cast<uint8_t>((raw >> 16) & 0xFF),
                    static_cast<uint8_t>((raw >> 8) & 0xFF),
                    static_cast<uint8_t>(raw & 0xFF)};
                send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, pl, kind);
            } else {
                if (error_out) *error_out = "unsupported_command";
                return false;
            }
            if (zigbee::is_tuya_brt100_trv(d->model, d->manufacturer)) d->set_target(temp_c, 2, 1);
            else d->set_target(temp_c);
        } else if (cmd == "preset" && zigbee::is_tuya_brt100_trv(d->model, d->manufacturer)) {
            if (value < 0 || value > 3) {
                if (error_out) *error_out = "invalid_preset";
                return false;
            }
            const uint8_t pv = static_cast<uint8_t>(value);
            send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x04, 0x00, 0x01, pv});
            if (const char* pn = zigbee::tuya_brt100_preset_name(pv)) d->trv_preset = pn;
            d->has_hvac_mode = true;
            d->hvac_mode = "heat";
        } else if ((cmd == "boost_heating" || cmd == "window_detection" || cmd == "child_lock" || cmd == "eco_mode") &&
                   zigbee::is_tuya_brt100_trv(d->model, d->manufacturer)) {
            const uint8_t dp = (cmd == "boost_heating") ? 4 : (cmd == "window_detection") ? 8 : (cmd == "child_lock") ? 13 : 106;
            const bool b = (value != 0);
            send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, dp, 0x01, 0x00, 0x01, static_cast<uint8_t>(b ? 1 : 0)});
            if (cmd == "boost_heating") { d->has_trv_boost = true; d->trv_boost = b; }
            else if (cmd == "window_detection") { d->has_trv_window_detection = true; d->trv_window_detection = b; }
            else if (cmd == "child_lock") { d->has_trv_child_lock = true; d->trv_child_lock = b; }
            else { d->has_trv_eco_mode = true; d->trv_eco_mode = b; }
        } else if ((cmd == "boost_heating_countdown_time_set" || cmd == "local_temperature_calibration" ||
                    cmd == "eco_temperature" || cmd == "max_temperature" || cmd == "min_temperature") &&
                   zigbee::is_tuya_brt100_trv(d->model, d->manufacturer)) {
            uint8_t dp = 103;
            int32_t raw = value;
            if (cmd == "boost_heating_countdown_time_set") { dp = 103; if (raw < 0 || raw > 900) { if (error_out) *error_out = "invalid_value"; return false; } }
            else if (cmd == "local_temperature_calibration") { dp = 105; if (raw < -9 || raw > 9) { if (error_out) *error_out = "invalid_value"; return false; } }
            else if (cmd == "eco_temperature") { dp = 107; if (raw < 5 || raw > 35) { if (error_out) *error_out = "invalid_value"; return false; } }
            else if (cmd == "max_temperature") { dp = 108; if (raw < 5 || raw > 45) { if (error_out) *error_out = "invalid_value"; return false; } }
            else { dp = 109; if (raw < 5 || raw > 35) { if (error_out) *error_out = "invalid_value"; return false; } }
            const uint32_t u = static_cast<uint32_t>(raw);
            std::vector<uint8_t> pl{0x00, zcl_tsn_, dp, 0x02, 0x00, 0x04,
                static_cast<uint8_t>((u >> 24) & 0xFF),
                static_cast<uint8_t>((u >> 16) & 0xFF),
                static_cast<uint8_t>((u >> 8) & 0xFF),
                static_cast<uint8_t>(u & 0xFF)};
            send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, pl);
            if (cmd == "boost_heating_countdown_time_set") { d->has_trv_boost_time_set = true; d->trv_boost_time_set_sec = raw; }
            else if (cmd == "local_temperature_calibration") { d->has_trv_calibration = true; d->trv_calibration_c = raw; }
            else if (cmd == "eco_temperature") { d->has_trv_eco_temp = true; d->trv_eco_temp_c = raw; }
            else if (cmd == "max_temperature") { d->has_trv_max_temp = true; d->trv_max_temp_c = raw; }
            else { d->has_trv_min_temp = true; d->trv_min_temp_c = raw; }
        } else if (cmd == "hvac_mode") {
            if (!zigbee::valid_hvac_mode(value)) {
                if (error_out) *error_out = "invalid_hvac_mode";
                return false;
            }
            const auto mode_val = static_cast<uint8_t>(value);
            if (zigbee::is_tuya_brt100_trv(d->model, d->manufacturer)) {
                // BRT-100-TRV system mode is always heat; DP1 is preset, not on/off.
                if (mode_val != 4) {
                    if (error_out) *error_out = "unsupported_hvac_mode";
                    return false;
                }
                d->has_hvac_mode = true;
                d->hvac_mode = "heat";
                d->has_on = true;
                d->on_state = true;
            } else {
            const bool yndx = zigbee::is_yndx_00518_device(d->model, d->manufacturer, d->name);
            if (yndx && value == 3) {
                if (error_out) *error_out = "unsupported_hvac_mode";
                return false;
            }
            constexpr auto kind = zigbee::PendingWrite::Mode;
            zigbee::replace_pending_write(indirect_queue_, d->ieee, kind);
            if (d->has_cluster(0x0201)) {
                send_zcl_frame(*d, ep, 0x0201, 0x00, 0x02, {0x1C, 0x00, 0x30, mode_val}, kind);
                if (yndx && d->has_cluster(0x0006) && (value == 0 || value == 4)) {
                    const uint8_t on = value == 4 ? 1 : 0;
                    send_zcl_frame(*d, on_ep, 0x0006, 0x01, on, {}, kind);
                }
            } else if (d->has_cluster(0xEF00)) {
                const uint8_t on_b = (mode_val != 0) ? 1 : 0;
                send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x00, {0x00, zcl_tsn_, 0x01, 0x01, 0x00, 0x01, on_b}, kind);
            } else {
                if (error_out) *error_out = "unsupported_command";
                return false;
            }
            d->update_hvac(mode_val == 0 ? "off" : mode_val == 1 ? "auto" :
                           mode_val == 3 ? "cool" : "heat", true);
            }
        } else if (cmd == "refresh") {
            if (d->has_cluster(0x0300)) read_color_locked(*d, ep);
            if (d->has_cluster(0x0006)) read_light_locked(*d, 0x0006, false);
            if (d->has_cluster(0x0008)) read_light_locked(*d, 0x0008, false);
            if (d->has_cluster(0x0201)) send_zcl_frame(*d, ep, 0x0201, 0x00, 0x00, {0x00, 0x00, 0x12, 0x00, 0x1C, 0x00});
            if (d->has_cluster(0x0402)) send_zcl_frame(*d, ep, 0x0402, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0405)) send_zcl_frame(*d, ep, 0x0405, 0x00, 0x00, {0x00, 0x00});
            if (d->has_cluster(0x0001)) send_zcl_frame(*d, ep, 0x0001, 0x00, 0x00, {0x21, 0x00});
            if (d->has_cluster(0xEF00)) send_zcl_frame(*d, d->tuya_endpoint(), 0xEF00, 0x01, 0x03, {});
        } else {
            if (error_out) *error_out = "unsupported_command";
            return false;
        }
        db_dirty_ = true;
        dev_copy = d->view(channel);
    }
    if (cb_.on_device_updated) cb_.on_device_updated(zigbee::ieee_to_hex(dev_copy.ieee), dev_copy);
    emit_zigbee_event("device_updated", &dev_copy);
    return true;
}

std::string ZigbeeManager::find_device_ieee(const std::string& id_or_name) const {
    std::lock_guard<std::mutex> lk(state_mu_);
    unsigned ep = 1;
    auto* d = const_cast<ZigbeeManager*>(this)->find_device_by_query_locked(id_or_name, ep);
    return d ? zigbee::ieee_to_hex(d->logical_id(ep)) : std::string();
}

bool ZigbeeManager::rename_device(const std::string& ieee_hex,
                                  const std::string& new_name,
                                  const std::string* new_room) {
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    const std::string clean_name = sanitize_device_text(new_name);
    const std::string clean_room = new_room ? sanitize_device_text(*new_room) : std::string();
    if (clean_name.empty() && !new_room) return false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        unsigned ep = 1;
        auto* d = find_device_by_query_locked(zigbee::ieee_to_hex(*parsed), ep);
        if (!d) return false;
        if (!clean_name.empty()) (ep == 1 ? d->name : d->gangs[ep].name) = clean_name;
        if (new_room) (ep == 1 ? d->room : d->gangs[ep].room) = clean_room;
        db_dirty_ = true;
    }
    save_network_db(true);
    emit_zigbee_event("device_updated");
    return true;
}

bool ZigbeeManager::set_device_room(const std::string& ieee_hex, const std::string& room) {
    return rename_device(ieee_hex, "", &room);
}

bool ZigbeeManager::interview_device(const std::string& ieee_hex) {
    if (!ready_.load()) return false;
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    std::lock_guard<std::mutex> lk(state_mu_);
    auto it = devices_.find(*parsed);
    if (it == devices_.end()) return false;
#ifdef OPENSTATION_RUST_ZIGBEE
    if (it->second.multi_gang()) return relay_locked(it->second, 0, RelayEvent::Start) == 0;
#endif
    last_interview_ms_.erase(*parsed);
    configure_button_locked(it->second, true);
    queue_interview_steps(*parsed);
    return true;
}

bool ZigbeeManager::remove_device(const std::string& ieee_hex, bool send_leave) {
    const auto parsed = zigbee::hex_to_ieee(ieee_hex);
    if (!parsed) return false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        auto it = devices_.find(*parsed);
        if (it == devices_.end()) return false;
        const uint64_t rem_ieee = it->second.ieee;
        const uint16_t rem_short = it->second.short_addr;
        const bool rem_rx_on = it->second.rx_on_when_idle;
        purge_indirect_for_locked(rem_ieee, false);
        if (send_leave && ready_.load()) {
            if (transport_.load() == TransportMode::Zbhci) {
                send_zbhci_raw(zigbee::zbhci::build_mgmt_leave(rem_short, rem_ieee));
                send_zbhci_raw(zigbee::zbhci::build_node_delete(rem_ieee));
            } else {
                std::vector<uint8_t> req;
                zigbee::write_le64(req, rem_ieee);
                req.push_back(0x00);
                send_zdo_request(rem_ieee, 0x0034, req); // Mgmt_Leave_req
            }
        }
        pending_transport_key_.erase(rem_ieee);
        tclk_pending_.erase(rem_ieee);
        last_interview_ms_.erase(rem_ieee);
        forget_exchange_locked(rem_ieee);
        LOGI("Zigbee", "Device %s (%s) removed by request, %zu left", zigbee::ieee_to_hex(rem_ieee).c_str(),
             it->second.name.c_str(), devices_.size() - 1);
        devices_.erase(it);
        if (!send_leave || !ready_.load() || rem_rx_on) {
            purge_indirect_for_locked(rem_ieee, false);
            sync_src_match_locked(rem_ieee, rem_short);
        }
        db_dirty_ = true;
    }
    save_network_db(true);
    emit_zigbee_event("device_removed");
    return true;
}

bool ZigbeeManager::reset_network() {
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        LOGW("Zigbee", "Network reset by request, %zu devices forgotten", devices_.size());
        devices_.clear();
        paced_.clear();
        heard_.clear();
        indirect_queue_.clear();
        pending_transport_key_.clear();
        tclk_pending_.clear();
        last_interview_ms_.clear();
        broadcasts_.clear();
        neighbors_.clear();
        route_replies_.clear();
        permit_ = PermitRound{};
        src_matched_exts_.clear();
        src_matched_shorts_.clear();
        if (!read_urandom(nwk_key_.data(), nwk_key_.size())) {
            nwk_key_ = {0x4F,0x50,0x45,0x4E,0x53,0x54,0x41,0x54,0x49,0x4F,0x4E,0x5A,0x42,0x33,0x30,0x21};
        }
        nwk_frame_counter_ = 2000;
        aps_frame_counter_ = 100;
        permit_join_until_ms_ = 0;
        db_dirty_ = true;
    }
    if (ready_.load()) {
        if (transport_.load() == TransportMode::Zbhci) {
            send_zbhci_raw(zigbee::zbhci::build_permit_join(0));
        } else {
            std::vector<uint8_t> reply;
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchShort, {}), reply, 300);
            send_mux_spinel_wait(zigbee::build_spinel_prop_set(alloc_tid(), kPropSrcMatchExt, {}), reply, 300);
        }
    }
    save_network_db(true);
    emit_zigbee_event("network_reset");
    return true;
}

std::vector<ZigbeeDevice> ZigbeeManager::list_devices() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    auto out = views_locked();
    std::sort(out.begin(), out.end(), [](const ZigbeeDevice& a, const ZigbeeDevice& b) {
        return a.name < b.name;
    });
    return out;
}

json::Value ZigbeeManager::get_status_json() const {
    using json::Value;
    Value root = Value::make_obj();
    root["hardwarePresent"] = Value::make_bool(hw_present_.load());
    root["expectedByHardware"] = Value::make_bool(expected_by_hw_.load());
    root["ready"] = Value::make_bool(ready_.load());
    root["protocol"] = Value::make_str(transport_.load() == TransportMode::Zbhci ? "zbhci" : "spinel");
    const int pj_rem = permit_join_remaining_sec();
    root["permitJoin"] = Value::make_bool(pj_rem > 0);
    root["permitJoinRemainingSec"] = Value::make_int(pj_rem);

    std::lock_guard<std::mutex> lk(state_mu_);
    root["dtPresent"] = Value::make_bool(dt_present_);
    root["pcbaHasZigbee"] = Value::make_bool(pcba_has_zigbee_);
    root["uartPath"] = Value::make_str(hw_present_.load() ? uart_path_ : "");
    root["diagnosticError"] = Value::make_str(diag_error_);
    root["ncpVersion"] = Value::make_str(ncp_version_);
    root["ieee"] = Value::make_str(coord_ieee_ ? zigbee::ieee_to_hex(coord_ieee_) : "");
    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "0x%04X", pan_id_);
    root["panId"] = Value::make_str(pbuf);
    root["channel"] = Value::make_int(channel_);

    Value devs = Value::make_arr();
    for (const auto& d : views_locked()) {
        Value o = Value::make_obj();
        o["ieee"] = Value::make_str(zigbee::ieee_to_hex(d.ieee));
        char sbuf[16];
        snprintf(sbuf, sizeof(sbuf), "0x%04X", d.short_addr);
        o["shortAddr"] = Value::make_str(sbuf);
        o["name"] = Value::make_str(d.name);
        if (!d.room.empty()) o["room"] = Value::make_str(d.room);
        o["manufacturer"] = Value::make_str(d.manufacturer);
        o["model"] = Value::make_str(d.model);
        o["category"] = Value::make_str(d.category);
#ifdef OPENSTATION_RUST_ZIGBEE
        if (d.zone_type >= 0) o["zoneType"] = Value::make_int(d.zone_type);
#endif
        if (d.multi_gang()) {
            o["channel"] = Value::make_int(d.on_ep);
            o["channels"] = Value::make_int(d.gang_count());
        }
        // A newly paired dimmable lamp may not have reported its current level yet.
        o["supportsBrightness"] = Value::make_bool(d.has_cluster(0x0008) || d.has_brightness);
        o["supportsColor"] = Value::make_bool(d.supports_color());
        o["supportsColorTemp"] = Value::make_bool(d.supports_color_temp());
        o["online"] = Value::make_bool(d.online);
        o["rxOnWhenIdle"] = Value::make_bool(d.rx_on_when_idle);
        o["interviewed"] = Value::make_bool(d.interviewed);
        o["lqi"] = Value::make_int(d.lqi);
        o["rssi"] = Value::make_int(d.rssi);
        o["lastSeen"] = Value::make_int(d.last_seen_epoch);
        if (d.via) o["via"] = Value::make_str(zigbee::ieee_to_hex(d.via));
        if (d.parent) o["parent"] = Value::make_str(zigbee::ieee_to_hex(d.parent));

        Value st = Value::make_obj();
        if (d.has_on) st["on"] = Value::make_bool(d.on_state);
        if (d.has_brightness) st["brightness"] = Value::make_int(d.brightness_pct);
        if (d.has_color_temp && d.supports_color_temp()) st["colorTemp"] = Value::make_int(d.color_temp_mireds);
        if (d.supports_color() && d.color_rgb >= 0) st["color"] = Value::make_str(zigbee::rgb_hex(d.color_rgb));
        if (const auto* mode = d.active_color_mode()) st["colorMode"] = Value::make_str(mode);
        if (d.has_temp) st["temperature"] = Value::make_num(d.temperature_c);
        if (d.has_target_temp) st["targetTemperature"] = Value::make_num(d.target_temp_c);
        if (d.has_hvac_mode) st["hvacMode"] = Value::make_str(d.hvac_mode);
        if (!d.trv_preset.empty()) st["preset"] = Value::make_str(d.trv_preset);
        if (d.has_trv_position) st["position"] = Value::make_int(d.trv_position_pct);
        if (d.has_trv_boost) st["boost_heating"] = Value::make_bool(d.trv_boost);
        if (d.has_trv_boost_countdown) st["boost_heating_countdown"] = Value::make_int(d.trv_boost_countdown_min);
        if (d.has_trv_boost_time_set) st["boost_heating_countdown_time_set"] = Value::make_int(d.trv_boost_time_set_sec);
        if (d.has_trv_valve_closed) {
            st["valve_state"] = Value::make_str(d.trv_valve_closed ? "CLOSED" : "OPEN");
            st["running_state"] = Value::make_str(d.trv_valve_closed ? "idle" : "heat");
        }
        if (d.has_trv_window_detection) st["window_detection"] = Value::make_bool(d.trv_window_detection);
        if (d.has_trv_window_closed) st["window"] = Value::make_str(d.trv_window_closed ? "CLOSED" : "OPEN");
        if (d.has_trv_child_lock) st["child_lock"] = Value::make_bool(d.trv_child_lock);
        if (d.has_trv_calibration) st["local_temperature_calibration"] = Value::make_int(d.trv_calibration_c);
        if (d.has_trv_eco_mode) st["eco_mode"] = Value::make_bool(d.trv_eco_mode);
        if (d.has_trv_eco_temp) st["eco_temperature"] = Value::make_int(d.trv_eco_temp_c);
        if (d.has_trv_max_temp) st["max_temperature"] = Value::make_int(d.trv_max_temp_c);
        if (d.has_trv_min_temp) st["min_temperature"] = Value::make_int(d.trv_min_temp_c);
        if (d.has_humidity) st["humidity"] = Value::make_num(d.humidity_pct);
        if (d.has_soil_moisture) st["soilMoisture"] = Value::make_num(d.soil_moisture_pct);
        if (d.has_pressure) st["pressure"] = Value::make_num(d.pressure_hpa);
        if (d.has_illuminance) st["illuminance"] = Value::make_num(d.illuminance_lux);
        if (d.has_occupancy) st["occupancy"] = Value::make_bool(d.occupancy);
#ifdef OPENSTATION_RUST_ZIGBEE
        if (d.relay_observation.seen) {
            auto values = Value::make_obj();
            os_relay_observed(&d.relay_observation, &values, [](void* ctx, const char* key, uint32_t value) {
                (*static_cast<Value*>(ctx))[key] = Value::make_int(value);
            });
            o["tuyaObserved"] = std::move(values);
        }
#endif
        if (d.has_alarm) st["alarm"] = Value::make_bool(d.alarm);
        if (d.has_contact) st["contact"] = Value::make_bool(d.contact);
        if (d.has_battery) st["battery"] = Value::make_int(d.battery_pct);
        if (d.battery_mv > 0) st["batteryVoltage"] = Value::make_num(d.battery_mv / 1000.0);
        if (d.has_power) st["power"] = Value::make_num(d.power_w);
        if (d.has_voltage) st["voltage"] = Value::make_num(d.voltage_v);
        if (!d.last_action.empty()) st["action"] = Value::make_str(d.last_action);
        o["state"] = std::move(st);

        Value eps = Value::make_arr();
        for (uint8_t ep : d.endpoints) eps.push(Value::make_int(ep));
        o["endpoints"] = std::move(eps);
        devs.push(std::move(o));
    }
    root["devices"] = std::move(devs);
    return root;
}

std::string ZigbeeManager::get_assistant_summary() const {
    if (!hw_present_.load()) return "";
    std::lock_guard<std::mutex> lk(state_mu_);
    std::string out = "- Встроенный Zigbee 3.0 координатор: ";
    const auto views = views_locked();
    out += ready_.load() ? ("активен (канал " + std::to_string(channel_) + ", устройств: " + std::to_string(views.size()) + ")")
                         : "ожидает инициализации";
    if (devices_.empty()) {
        out += ". Для поиска устройств используйте zigbee_permit_join.\n";
        return out;
    }
    out += ":\n";
    for (const auto& d : views) {
        out += "  * " + d.name + (d.room.empty() ? "" : (" [" + d.room + "]")) +
               " [" + zigbee::ieee_to_hex(d.ieee) + "] (" + d.category + ")";
        if (d.has_on) out += d.on_state ? " ВКЛ" : " ВЫКЛ";
        if (d.supports_color()) {
            out += " RGB";
            if (d.color_rgb >= 0 && d.color_mode != 2) out += " " + zigbee::rgb_hex(d.color_rgb);
        }
        if (d.supports_color_temp()) {
            out += " CT";
            if (d.has_color_temp && d.color_mode == 2) out += " " + std::to_string(d.color_temp_mireds) + " mired";
        }
        if (d.has_temp) out += " " + std::to_string(d.temperature_c).substr(0, 5) + "°C";
        if (d.has_target_temp) out += " (цель " + std::to_string(d.target_temp_c).substr(0, 4) + "°C)";
        if (!d.trv_preset.empty()) out += " [" + d.trv_preset + "]";
        if (d.has_trv_position) out += " клапан " + std::to_string(d.trv_position_pct) + "%";
        if (d.has_humidity) out += " " + std::to_string(static_cast<int>(d.humidity_pct)) + "%";
        if (d.has_soil_moisture) out += " почва " + std::to_string(static_cast<int>(d.soil_moisture_pct)) + "%";
        if (d.has_contact) out += d.contact ? " закрыто" : " ОТКРЫТО";
        if (d.has_occupancy && d.occupancy) out += " ДВИЖЕНИЕ";
        out += "\n";
    }
    return out;
}

void ZigbeeManager::emit_zigbee_event(const char* kind, const ZigbeeDevice* dev) {
    if (!cb_.broadcast_event) return;
    json::Value evt = json::Value::make_obj();
    evt["type"] = json::Value::make_str("zigbee");
    evt["event"] = json::Value::make_str(kind ? kind : "update");
    if (dev) evt["ieee"] = json::Value::make_str(zigbee::ieee_to_hex(dev->ieee));
    evt["zigbee"] = get_status_json();
    cb_.broadcast_event(evt);
}

void ZigbeeManager::mark_db_dirty() {
    std::lock_guard<std::mutex> lk(state_mu_);
    db_dirty_ = true;
}

bool ZigbeeManager::load_network_db() {
    std::lock_guard<std::mutex> lk(state_mu_);
    if (!read_urandom(nwk_key_.data(), nwk_key_.size())) {
        nwk_key_ = {0x4F,0x50,0x45,0x4E,0x53,0x54,0x41,0x54,0x49,0x4F,0x4E,0x5A,0x42,0x33,0x30,0x21};
    }
    FILE* fp = fopen(db_path_.c_str(), "rbe");
    if (!fp) return false;
    std::string raw;
    char buf[4096];
    while (size_t n = fread(buf, 1, sizeof(buf), fp)) raw.append(buf, n);
    fclose(fp);

    json::Value v;
    if (!json::Parser::parse(raw, v) || !v.is_obj()) return false;
    if (auto* x = v.get("panId"); x && x->is_num()) pan_id_ = static_cast<uint16_t>(x->as_int(pan_id_));
    if (auto* x = v.get("extPanId"); x && x->is_str()) {
        if (auto p = zigbee::hex_to_ieee(x->as_str())) ext_pan_id_ = *p;
    }
    if (auto* x = v.get("channel"); x && x->is_num()) channel_ = std::clamp(x->as_int(channel_), 11, 26);
    if (auto* x = v.get("nwkKey"); x && x->is_str()) {
        std::array<uint8_t, 16> tmp{};
        if (hex_to_bytes(x->as_str(), tmp.data(), 16)) nwk_key_ = tmp;
    }
    if (auto* x = v.get("nwkFrameCounter"); x && x->is_num()) {
        const int64_t fc = std::clamp<int64_t>(x->as_i64(2000), 0, 0xFFFFF000LL) + 2000;
        nwk_frame_counter_ = static_cast<uint32_t>(std::clamp<int64_t>(fc, 2000, 0xFFFFFFFFLL));
    }
    if (auto* x = v.get("apsFrameCounter"); x && x->is_num()) {
        const int64_t fc = std::clamp<int64_t>(x->as_i64(100), 0, 0xFFFFFF00LL) + 100;
        aps_frame_counter_ = static_cast<uint32_t>(std::clamp<int64_t>(fc, 100, 0xFFFFFFFFLL));
    }

    if (auto* arr = v.get("devices"); arr && arr->is_arr()) {
        devices_.clear();
        for (const auto& item : arr->arr_val) {
            if (!item.is_obj()) continue;
            auto* ix = item.get("ieee");
            if (!ix || !ix->is_str()) continue;
            auto parsed = zigbee::hex_to_ieee(ix->as_str());
            if (!parsed) continue;
            ZigbeeDevice d;
            d.ieee = *parsed;
            if (auto* x = item.get("shortAddr"); x && x->is_num()) d.short_addr = static_cast<uint16_t>(x->as_int());
            if (auto* x = item.get("name"); x && x->is_str()) d.name = sanitize_device_text(x->as_str());
            if (auto* x = item.get("room"); x && x->is_str()) d.room = sanitize_device_text(x->as_str());
            if (auto* x = item.get("manufacturer"); x && x->is_str()) d.manufacturer = sanitize_device_text(x->as_str());
            if (auto* x = item.get("model"); x && x->is_str()) d.model = sanitize_device_text(x->as_str());
            if (auto* x = item.get("category"); x && x->is_str()) d.category = x->as_str();
            if (const auto* x = item.get("tuyaEp"); x && x->as_int() > 0 && x->as_int() <= 240 &&
                x->as_double() == x->as_int()) d.tuya_ep = static_cast<uint8_t>(x->as_int());
            const auto* dp = item.get("tuyaSetpointDp");
            const auto* scale = item.get("tuyaSetpointScale");
            if (dp && scale) d.remember_tuya_setpoint(dp->as_double(), scale->as_double());
            if (auto* x = item.get("onEp"); x && x->as_int() > 0 && x->as_int() <= 240)
                d.on_ep = static_cast<uint8_t>(x->as_int());
            if (auto* x = item.get("levelEp"); x && x->as_int() > 0 && x->as_int() <= 240)
                d.level_ep = static_cast<uint8_t>(x->as_int());
            if (auto* x = item.get("colorEp"); x && x->as_int() > 0 && x->as_int() <= 240)
                d.color_ep = static_cast<uint8_t>(x->as_int());
            if (auto* x = item.get("colorDeviceType"); x && x->as_int() > 0 && x->as_int() <= 65535)
                d.color_device_type = static_cast<uint16_t>(x->as_int());
            if (auto* x = item.get("colorCaps"); x && x->as_int(-1) >= 0 && x->as_int() < 65535)
                d.color_capabilities = x->as_int();
            if (auto* x = item.get("rxOnWhenIdle"); x && x->is_bool()) d.rx_on_when_idle = x->as_bool();
            if (auto* x = item.get("interviewed"); x && x->is_bool()) d.interviewed = x->as_bool();
            for (auto [key, field] : {std::pair{"via", &d.via}, std::pair{"parent", &d.parent}})
                if (auto* x = item.get(key); x && x->is_str()) *field = zigbee::hex_to_ieee(x->as_str()).value_or(0);
            if (auto* x = item.get("linkKey"); x && x->is_str()) {
                hex_to_bytes(x->as_str(), d.link_key.data(), 16);
            }
            if (auto* eps = item.get("endpoints"); eps && eps->is_arr()) {
                for (const auto& ev : eps->arr_val) d.endpoints.push_back(static_cast<uint8_t>(ev.as_int(1)));
            }
            if (auto* cls = item.get("inClusters"); cls && cls->is_arr()) {
                for (const auto& cv : cls->arr_val) d.in_clusters.push_back(static_cast<uint16_t>(cv.as_int()));
            }
            if (auto* ocls = item.get("outClusters"); ocls && ocls->is_arr()) {
                for (const auto& cv : ocls->arr_val) d.out_clusters.push_back(static_cast<uint16_t>(cv.as_int()));
            }
#ifdef OPENSTATION_RUST_ZIGBEE
            if (const auto* zone = item.get("zoneType"); zone && zone->is_num())
                d.zone_type = zigbee::os_zb_zone_type(zone->as_int(-1));
            if (d.sensor().sensor) update_device_category_locked(d);
#endif
            if (d.hobeian_switch()) update_device_category_locked(d);
            if (zigbee::is_aqara_t1_button(d.model) || zigbee::is_tuya_ts0044_button(d.model, d.manufacturer)) {
                d.has_on = false;
                d.on_state = false;
                update_device_category_locked(d);
            }
            if (zigbee::is_tuya_soil_sensor_npj9bug3(d.model, d.manufacturer)) {
                update_device_category_locked(d);
            }
            if (zigbee::is_tuya_dimmer_nero8pii(d.model, d.manufacturer)) {
                d.has_target_temp = false;
                d.has_hvac_mode = false;
                d.tuya_setpoint_known = false;
                d.has_on = true;
                d.has_brightness = true;
                update_device_category_locked(d);
            }
            if (d.multi_gang()) {
                d.on_ep = 1;
                for (unsigned ep = 2, count = d.gang_count(); ep <= count; ++ep) {
                    auto key = "gang" + std::to_string(ep);
                    if (auto* x = item.get(key + "Name"); x && x->is_str()) d.gangs[ep].name = sanitize_device_text(x->as_str());
                    if (auto* x = item.get(key + "Room"); x && x->is_str()) d.gangs[ep].room = sanitize_device_text(x->as_str());
                }
            }
            devices_[d.ieee] = std::move(d);
        }
    }
    return true;
}

bool ZigbeeManager::save_network_db(bool force) {
    // Serialize the snapshot too, so a delayed flush cannot overwrite a
    // more recent frame counter or device report on disk.
    std::lock_guard<std::mutex> flk(db_save_mu_);
    std::string body;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        if (!force && !db_dirty_) return true;
        db_dirty_ = false;
        last_db_save_ms_ = steady_ms_now();

        using json::Value;
        Value v = Value::make_obj();
        v["panId"] = Value::make_int(pan_id_);
        v["extPanId"] = Value::make_str(zigbee::ieee_to_hex(ext_pan_id_));
        v["channel"] = Value::make_int(channel_);
        v["nwkKey"] = Value::make_str(bytes_to_hex(nwk_key_.data(), 16));
        v["nwkFrameCounter"] = Value::make_int(nwk_frame_counter_);
        v["apsFrameCounter"] = Value::make_int(aps_frame_counter_);

        Value devs = Value::make_arr();
        for (const auto& kv : devices_) {
            const auto& d = kv.second;
            Value o = Value::make_obj();
            o["ieee"] = Value::make_str(zigbee::ieee_to_hex(d.ieee));
            o["shortAddr"] = Value::make_int(d.short_addr);
            o["name"] = Value::make_str(d.name);
            if (!d.room.empty()) o["room"] = Value::make_str(d.room);
            o["manufacturer"] = Value::make_str(d.manufacturer);
            o["model"] = Value::make_str(d.model);
            o["category"] = Value::make_str(d.category);
            if (d.multi_gang()) {
                for (unsigned ep = 2, count = d.gang_count(); ep <= count; ++ep) {
                    const auto key = "gang" + std::to_string(ep);
                    o[key + "Name"] = Value::make_str(d.gangs[ep].name);
                    o[key + "Room"] = Value::make_str(d.gangs[ep].room);
                }
            }
            if (d.tuya_ep) o["tuyaEp"] = Value::make_int(d.tuya_ep);
#ifdef OPENSTATION_RUST_ZIGBEE
            if (d.zone_type >= 0) o["zoneType"] = Value::make_int(d.zone_type);
#endif
            if (d.tuya_setpoint_known) {
                o["tuyaSetpointDp"] = Value::make_int(d.tuya_setpoint_dp);
                o["tuyaSetpointScale"] = Value::make_int(d.tuya_setpoint_scale);
            }
            if (d.on_ep) o["onEp"] = Value::make_int(d.on_ep);
            if (d.level_ep) o["levelEp"] = Value::make_int(d.level_ep);
            if (d.color_ep) o["colorEp"] = Value::make_int(d.color_ep);
            if (d.color_device_type) o["colorDeviceType"] = Value::make_int(d.color_device_type);
            if (d.color_capabilities >= 0) o["colorCaps"] = Value::make_int(d.color_capabilities);
            o["rxOnWhenIdle"] = Value::make_bool(d.rx_on_when_idle);
            o["interviewed"] = Value::make_bool(d.interviewed);
            o["linkKey"] = Value::make_str(bytes_to_hex(d.link_key.data(), 16));
            if (d.via) o["via"] = Value::make_str(zigbee::ieee_to_hex(d.via));
            if (d.parent) o["parent"] = Value::make_str(zigbee::ieee_to_hex(d.parent));
            Value eps = Value::make_arr();
            for (uint8_t ep : d.endpoints) eps.push(Value::make_int(ep));
            o["endpoints"] = std::move(eps);
            Value cls = Value::make_arr();
            for (uint16_t cl : d.in_clusters) cls.push(Value::make_int(cl));
            o["inClusters"] = std::move(cls);
            Value ocls = Value::make_arr();
            for (uint16_t cl : d.out_clusters) ocls.push(Value::make_int(cl));
            o["outClusters"] = std::move(ocls);
            devs.push(std::move(o));
        }
        v["devices"] = std::move(devs);
        body = v.dump(2) + "\n";
    }

    auto retry_later = [&] {
        std::lock_guard<std::mutex> lk(state_mu_);
        db_dirty_ = true;
        return false;
    };
    auto slash = db_path_.find_last_of('/');
    if (slash != std::string::npos) mkdir(db_path_.substr(0, slash).c_str(), 0755);
    std::string tmp = db_path_ + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return retry_later();
    (void)fchmod(fd, 0600);
    FILE* fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        unlink(tmp.c_str());
        return retry_later();
    }
    bool ok = fwrite(body.data(), 1, body.size(), fp) == body.size();
    if (fflush(fp) != 0) ok = false;
    if (fsync(fileno(fp)) != 0) ok = false;
    if (fclose(fp) != 0) ok = false;
    if (!ok || rename(tmp.c_str(), db_path_.c_str()) != 0) {
        unlink(tmp.c_str());
        return retry_later();
    }
    return true;
}

} // namespace openstation
