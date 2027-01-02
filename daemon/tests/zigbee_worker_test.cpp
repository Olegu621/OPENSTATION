#include "zigbee/zigbee_manager.hpp"
#include "zigbee/zigbee_probe_policy.hpp"
#include "test_directory.hpp"

#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <future>

namespace openstation {
using namespace std::chrono_literals;

struct ZigbeeWorkerTest {
    static inline std::mutex mu;
    static inline std::condition_variable cv;
    static inline unsigned probes = 0;
    static inline bool finish_first = false;

    static zigbee::ZigbeeProbeResult missing(bool*) {
        std::unique_lock lock(mu);
        ++probes;
        cv.notify_one();
        if (probes == 1) cv.wait(lock, [] { return finish_first; });
        return {};
    }

    static void queue_wakes_for_earlier_deadline_and_stop() {
        TestDirectory dir("zigbee_tx");
        ZigbeeManager mgr;
        mgr.db_path_ = dir.path() + "/test.json";
        mgr.running_ = true;
        auto enqueue = [&](int delay_ms) {
            std::lock_guard lock(mgr.tx_mu_);
            auto& item = mgr.tx_queue_.emplace_back();
            item.delay_before_ms = delay_ms;
            item.not_before_ms = mgr.steady_ms_now() + delay_ms;
            mgr.tx_cv_.notify_one();
        };
        auto take = [&]() {
            ZigbeeManager::QueuedTx item;
            if (!mgr.take_tx(item)) return -1;
            if (mgr.steady_ms_now() < item.not_before_ms) std::abort();
            return item.delay_before_ms;
        };
        enqueue(30'000);
        auto first = std::async(std::launch::async, take);
        if (first.wait_for(20ms) != std::future_status::timeout) std::abort();
        enqueue(50);
        if (first.wait_for(1s) != std::future_status::ready || first.get() != 50) std::abort();
        auto second = std::async(std::launch::async, take);
        if (second.wait_for(20ms) != std::future_status::timeout) std::abort();
        mgr.stop();
        if (second.wait_for(1s) != std::future_status::ready || second.get() != -1) std::abort();
    }

    static void run() {
        TestDirectory dir("zigbee_worker");
        ZigbeeManager mgr;
        mgr.db_path_ = dir.path() + "/test.json";
        const std::string original = R"({"channel":20,"devices":[{"ieee":"0x0000000000001234"}]})";
        if (!(std::ofstream(mgr.db_path_) << original)) std::abort();
        mgr.running_ = true;
        mgr.worker_ = std::thread(&ZigbeeManager::worker_loop, &mgr, missing);
        std::unique_lock lock(mu);
        if (!cv.wait_for(lock, 2s, [] { return probes == 1; })) std::abort();
        // A change during detection must interrupt exactly one retry delay.
        ZigbeeConfig cfg;
        cfg.enabled = false;
        mgr.update_config(cfg);
        finish_first = true;
        cv.notify_one();
        if (!cv.wait_for(lock, 1s, [] { return probes >= 2; })) std::abort();
        mgr.update_config(cfg);
        lock.unlock();
        std::this_thread::sleep_for(200ms);
        lock.lock();
        std::fprintf(stderr, "UART probes after one update and 200 ms: %u\n", probes);
        if (probes != 2) std::abort();
        // A new channel must wake the worker even with the radio disabled.
        cfg.channel = 20;
        mgr.update_config(cfg);
        if (!cv.wait_for(lock, 1s, [] { return probes >= 3; })) std::abort();
        if (cv.wait_for(lock, 100ms, [] { return probes > 3; })) std::abort();
        lock.unlock();
        const auto start = std::chrono::steady_clock::now();
        mgr.stop();
        if (std::chrono::steady_clock::now() - start > 1s) std::abort();
        std::string saved;
        if (!std::getline(std::ifstream(mgr.db_path_), saved) || saved != original) {
            std::fprintf(stderr, "Stopping without a UART replaced the uninitialized network database\n");
            std::abort();
        }
        // A coordinator which has actually loaded its data must still flush it.
        mgr.db_loaded_ = mgr.load_network_db();
        if (!mgr.db_loaded_ || mgr.channel_ != 20) std::abort();
        mgr.channel_ = 18;
        mgr.running_ = true;
        mgr.stop();
        mgr.channel_ = 0;
        if (!mgr.load_network_db() || mgr.channel_ != 18 || !mgr.devices_.count(0x1234)) std::abort();
    }
};
} // namespace openstation

int main() {
    openstation::ZigbeeWorkerTest::run();
    openstation::ZigbeeWorkerTest::queue_wakes_for_earlier_deadline_and_stop();
    std::puts("ZIGBEE_WORKER_TEST_OK");
}
