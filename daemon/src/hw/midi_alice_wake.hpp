#pragma once

// Runs the stock Yandex «Алиса» wake chain (VQE preset "cucumber" + Kaldi/NPU spotter
// from /system/vendor/quasar/libs/libyandex_evil.so) for Station Midi.
//
// A separate glibc child loads the stock library for the matching ABI.
// This class streams raw hw:0,2 frames (8 ch @ 96 kHz S16: 4 mics + 4 reference) to the
// helper over stdin and dispatches WAKE lines to the daemon's native wake callback.
//
// POSIX-only (included from audio_engine.cpp, which is built for Linux/Android only).

#include "utils/logger.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <signal.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifdef OPENSTATION_RUST_MIDI_WAKE
extern "C" int os_midi_wake_start(int*, int*, char*, size_t);
#endif

namespace openstation {

class MidiAliceWake {
public:
    static constexpr int kFrames = 3072;   // VQE "cucumber" input chunk @ 96 kHz
    static constexpr int kChannels = 8;    // 4 microphones + 4 reference channels
    static constexpr int kRefOffset = 4;
    static constexpr size_t kChunkSamples = static_cast<size_t>(kFrames) * kChannels;
    static constexpr size_t kQueueMax = 8; // ~256 ms of audio

    MidiAliceWake() = default;
    ~MidiAliceWake() { stop(); }
    MidiAliceWake(const MidiAliceWake&) = delete;
    MidiAliceWake& operator=(const MidiAliceWake&) = delete;

    bool running() const { return running_.load(std::memory_order_relaxed); }
    bool ready() const { return ready_.load(std::memory_order_relaxed); }
    bool helper_found() const { return helper_found_.load(std::memory_order_relaxed); }
    uint64_t wakes() const { return wakes_.load(std::memory_order_relaxed); }
    uint64_t chunks_sent() const { return chunks_sent_.load(std::memory_order_relaxed); }
    uint64_t chunks_dropped() const { return chunks_dropped_.load(std::memory_order_relaxed); }
    int last_exit_code() const { return last_exit_code_.load(std::memory_order_relaxed); }
    std::string last_error() const {
        if (incompatible_stream_.load(std::memory_order_relaxed)) {
            return "Несовместимый аудиопоток захвата (" +
                   std::to_string(last_stream_rate_.load(std::memory_order_relaxed)) + " Гц / " +
                   std::to_string(last_stream_ch_.load(std::memory_order_relaxed)) +
                   " кан. вместо 96 кГц / 8 кан.)";
        }
        std::lock_guard<std::mutex> lk(err_mu_);
        return last_error_;
    }

    bool start(std::function<void(const std::string&)> on_wake,
               std::function<void(bool)> on_status = {}) {
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            saved_on_wake_ = on_wake;
            saved_on_status_ = on_status;
        }
        explicitly_stopped_.store(false, std::memory_order_relaxed);
        fail_streak_ = 0;
        last_respawn_tp_ = {};
        return spawn_internal(std::move(on_wake), std::move(on_status));
    }

    // Called periodically on the capture thread: if the external glibc helper died
    // (e.g. replaced during OTA or killed by OOM), reap it and respawn with backoff.
    void ensure_alive() {
        if (running_.load(std::memory_order_relaxed) || explicitly_stopped_.load(std::memory_order_relaxed)) {
            return;
        }
        std::function<void(const std::string&)> w;
        std::function<void(bool)> s;
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            w = saved_on_wake_;
            s = saved_on_status_;
        }
        if (!w) return;
        const auto now = std::chrono::steady_clock::now();
        const int backoff_sec = (fail_streak_ < 3) ? 5 : (fail_streak_ < 6 ? 15 : 60);
        if (last_respawn_tp_.time_since_epoch().count() != 0 &&
            now - last_respawn_tp_ < std::chrono::seconds(backoff_sec)) {
            return;
        }
        last_respawn_tp_ = now;
        ++fail_streak_;
        LOGW("MidiWake", "Wake helper is not running; respawning stock «Алиса» helper (attempt %d, backoff %ds)",
             fail_streak_, backoff_sec);
        spawn_internal(std::move(w), std::move(s));
    }

private:
    static void rotate_log_if_large(const char* log_path, off_t max_bytes = 128 * 1024) {
        struct stat st {};
        if (::stat(log_path, &st) == 0 && st.st_size > max_bytes) {
            std::string bak = std::string(log_path) + ".1";
            ::rename(log_path, bak.c_str());
        }
    }

    void set_error(const std::string& msg) {
        std::lock_guard<std::mutex> lk(err_mu_);
        last_error_ = msg;
    }

    bool spawn_internal(std::function<void(const std::string&)> on_wake,
                        std::function<void(bool)> on_status) {
        cleanup_process_only();
        if (!on_wake) return false;
#ifdef OPENSTATION_RUST_MIDI_WAKE
        rotate_log_if_large("/data/openstation/midi_alice_wake.log");
        char detail[512]{};
        const pid_t pid = os_midi_wake_start(&in_fd_, &out_fd_, detail, sizeof(detail));
        helper_found_.store(pid > 0, std::memory_order_relaxed);
        if (pid <= 0) {
            set_error(detail);
            LOGW("MidiWake", "%s", detail);
            return false;
        }
        const std::string helper(detail);
#else
        std::string helper = find_helper();
        if (helper.empty()) {
            helper_found_.store(false, std::memory_order_relaxed);
            set_error("Не найден бинарник /data/openstation/midi_alice_wake");
            LOGW("MidiWake", "Wake helper not found (expected /data/openstation/midi_alice_wake); voice wake disabled");
            return false;
        }
        helper_found_.store(true, std::memory_order_relaxed);
        rotate_log_if_large("/data/openstation/midi_alice_wake.log");
        int in_pipe[2] = {-1, -1};
        int out_pipe[2] = {-1, -1};
        if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
            const std::string em = std::string("pipe() failed: ") + strerror(errno);
            set_error(em);
            LOGW("MidiWake", "%s", em.c_str());
            if (in_pipe[0] >= 0) { ::close(in_pipe[0]); ::close(in_pipe[1]); }
            return false;
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            const std::string em = std::string("fork() failed: ") + strerror(errno);
            set_error(em);
            LOGW("MidiWake", "%s", em.c_str());
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            return false;
        }
        if (pid == 0) {
            // Child: stdin <- pipe, stdout -> pipe, stderr -> helper log file.
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::close(in_pipe[0]); ::close(in_pipe[1]);
            ::close(out_pipe[0]); ::close(out_pipe[1]);
            int logfd = ::open("/data/openstation/midi_alice_wake.log",
                               O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
            if (logfd >= 0) {
                ::dup2(logfd, STDERR_FILENO);
                if (logfd > STDERR_FILENO) ::close(logfd);
            }
            // libyandex_evil.so needs libtflite.so / libnnsdk.so from its own directory
            // (DT_NEEDED without RUNPATH).
            ::setenv("LD_LIBRARY_PATH",
                     "/system/vendor/quasar/libs:/system/vendor/quasar/libs64:"
                     "/usr/lib/arm-linux-gnueabihf:/usr/lib:/lib/arm-linux-gnueabihf:/lib",
                     1);
            char* const argv[] = {const_cast<char*>(helper.c_str()), nullptr};
            ::execv(helper.c_str(), argv);
            const int e = errno;
            char errline[256];
            const int elen = ::snprintf(errline, sizeof(errline),
                                        "ERR execv(%s) failed: %s\n", helper.c_str(), ::strerror(e));
            if (elen > 0) (void)::write(STDOUT_FILENO, errline, static_cast<size_t>(elen));
            ::_exit(127);
        }
        // Parent.
        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        in_fd_ = in_pipe[1];
        out_fd_ = out_pipe[0];
#endif
        pid_ = pid;
        saw_helper_err_.store(false, std::memory_order_relaxed);
        last_exit_code_.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            on_wake_ = std::move(on_wake);
            on_status_ = std::move(on_status);
        }
        {
            std::lock_guard<std::mutex> lk(q_mu_);
            queue_.clear();
            acc_frames_ = 0;
        }
        ready_.store(false, std::memory_order_relaxed);
        running_.store(true, std::memory_order_relaxed);
        writer_ = std::thread(&MidiAliceWake::writer_loop, this);
        reader_ = std::thread(&MidiAliceWake::reader_loop, this);
        LOGI("MidiWake", "Started stock «Алиса» wake helper %s (pid=%d)", helper.c_str(), static_cast<int>(pid));
        return true;
    }

public:
    void stop() {
        explicitly_stopped_.store(true, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            saved_on_wake_ = nullptr;
            saved_on_status_ = nullptr;
        }
        cleanup_process_only();
    }

private:
    void cleanup_process_only() {
        const bool was_running = running_.exchange(false, std::memory_order_relaxed);
        q_cv_.notify_all();
        if (pid_ > 0) {
            ::kill(pid_, SIGTERM);
            int status = 0;
            for (int i = 0; i < 40; ++i) {
                const pid_t r = ::waitpid(pid_, &status, WNOHANG);
                if (r == pid_ || r < 0) { pid_ = -1; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            if (pid_ > 0) {
                ::kill(pid_, SIGKILL);
                ::waitpid(pid_, &status, 0);
                pid_ = -1;
            }
        }
        if (writer_.joinable()) writer_.join();
        if (reader_.joinable()) reader_.join();
        if (in_fd_ >= 0) { ::close(in_fd_); in_fd_ = -1; }
        if (out_fd_ >= 0) { ::close(out_fd_); out_fd_ = -1; }
        {
            std::lock_guard<std::mutex> lk(q_mu_);
            queue_.clear();
            acc_frames_ = 0;
        }
        const bool was_ready = ready_.exchange(false, std::memory_order_relaxed);
        std::function<void(bool)> status_cb;
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            status_cb = on_status_;
            on_wake_ = nullptr;
            on_status_ = nullptr;
        }
        if (status_cb && (was_ready || was_running)) {
            try { status_cb(false); } catch (...) {}
        }
    }

public:
    // A capture stream restarted: drop any partial VQE chunk so the next helper chunk
    // starts on a clean 3072-frame boundary.
    void reset_stream() {
        std::lock_guard<std::mutex> lk(q_mu_);
        acc_frames_ = 0;
        incompatible_stream_.store(false, std::memory_order_relaxed);
        fail_streak_ = 0;
    }

    // Called on the capture thread. `interleaved` is S16 interleaved:
    //   ch==8, rate==96000: hw:0,2 layout (mics 0..3, reference 4..7)
    //   ch==4, rate==96000: hw:0,1 PDM fallback (mics 0..3, reference zero-filled)
    void feed(const int16_t* interleaved, size_t frames, int ch, int rate) {
        if (!interleaved || frames == 0) return;
        last_stream_rate_.store(rate, std::memory_order_relaxed);
        last_stream_ch_.store(ch, std::memory_order_relaxed);
        if (rate != 96000 || (ch != 8 && ch != 4)) {
            if (!incompatible_stream_.exchange(true, std::memory_order_relaxed)) {
                LOGW("MidiWake", "Capture stream is %d Hz/%dch (helper expects 96000 Hz/8ch or 4ch); wake paused",
                     rate, ch);
            }
            return;
        }
        incompatible_stream_.store(false, std::memory_order_relaxed);
        if (!running_.load(std::memory_order_relaxed)) return;
        size_t off = 0;
        while (off < frames) {
            size_t take = std::min(frames - off, static_cast<size_t>(kFrames) - acc_frames_);
            {
                std::lock_guard<std::mutex> lk(q_mu_);
                if (acc_.size() != kChunkSamples) acc_.resize(kChunkSamples);
                int16_t* dst = acc_.data() + acc_frames_ * kChannels;
                if (ch == 8) {
                    std::memcpy(dst, interleaved + off * 8, take * 8 * sizeof(int16_t));
                } else {
                    for (size_t i = 0; i < take; ++i) {
                        const int16_t* src = interleaved + (off + i) * 4;
                        int16_t* d = dst + i * kChannels;
                        d[0] = src[0]; d[1] = src[1]; d[2] = src[2]; d[3] = src[3];
                        d[4] = 0; d[5] = 0; d[6] = 0; d[7] = 0;
                    }
                }
                acc_frames_ += take;
                if (acc_frames_ == static_cast<size_t>(kFrames)) {
                    if (queue_.size() >= kQueueMax) {
                        queue_.pop_front();
                        chunks_dropped_.fetch_add(1, std::memory_order_relaxed);
                    }
                    queue_.push_back(acc_);
                    acc_frames_ = 0;
                    q_cv_.notify_one();
                }
            }
            off += take;
        }
    }

private:
#ifndef OPENSTATION_RUST_MIDI_WAKE
    static std::string find_helper() {
        std::vector<std::string> candidates;
        if (const char* env = ::getenv("OPENSTATION_MIDI_WAKE_HELPER"); env && *env) candidates.emplace_back(env);
        candidates.emplace_back("/data/openstation/midi_alice_wake");
        candidates.emplace_back("/data/local/openstation/midi_alice_wake");
        for (const auto& p : candidates) {
            if (::access(p.c_str(), X_OK) == 0) return p;
            struct stat st {};
            if (::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                ::chmod(p.c_str(), 0755);
                if (::access(p.c_str(), X_OK) == 0) {
                    LOGI("MidiWake", "Fixed executable permission on %s", p.c_str());
                    return p;
                }
            }
        }
        return "";
    }

#endif
    void writer_loop() {
        while (true) {
            std::vector<int16_t> chunk;
            {
                std::unique_lock<std::mutex> lk(q_mu_);
                q_cv_.wait(lk, [&] { return !running_.load(std::memory_order_relaxed) || !queue_.empty(); });
                if (!running_.load(std::memory_order_relaxed)) break;
                chunk = std::move(queue_.front());
                queue_.pop_front();
            }
            if (in_fd_ < 0) break;
            const uint8_t* p = reinterpret_cast<const uint8_t*>(chunk.data());
            size_t left = chunk.size() * sizeof(int16_t);
            bool wrote_ok = true;
            while (left > 0) {
                const ssize_t n = ::write(in_fd_, p, left);
                if (n > 0) {
                    p += n;
                    left -= static_cast<size_t>(n);
                    continue;
                }
                if (n < 0 && errno == EINTR) continue;
                wrote_ok = false;
                break;
            }
            if (!wrote_ok) {
                LOGW("MidiWake", "Helper stdin closed (%s); voice wake stopped", strerror(errno));
                running_.store(false, std::memory_order_relaxed);
                break;
            }
            chunks_sent_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void reader_loop() {
        std::string buf;
        char tmp[512];
        while (true) {
            const ssize_t n = ::read(out_fd_, tmp, sizeof(tmp));
            if (n > 0) {
                buf.append(tmp, static_cast<size_t>(n));
                size_t nl = 0;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    std::string line = buf.substr(0, nl);
                    buf.erase(0, nl + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) handle_line(line);
                }
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (running_.load(std::memory_order_relaxed)) {
                int exit_desc_code = 0;
                std::string exit_desc;
                if (pid_ > 0) {
                    int status = 0;
                    for (int i = 0; i < 10; ++i) {
                        const pid_t r = ::waitpid(pid_, &status, WNOHANG);
                        if (r == pid_) {
                            if (WIFEXITED(status)) {
                                exit_desc_code = WEXITSTATUS(status);
                                exit_desc = "midi_alice_wake завершился с кодом " + std::to_string(exit_desc_code);
                            } else if (WIFSIGNALED(status)) {
                                exit_desc_code = -WTERMSIG(status);
                                exit_desc = "midi_alice_wake убит сигналом " + std::to_string(WTERMSIG(status));
                            }
                            break;
                        }
                        if (r < 0) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                }
                if (exit_desc_code != 0) last_exit_code_.store(exit_desc_code, std::memory_order_relaxed);
                if (!saw_helper_err_.load(std::memory_order_relaxed)) {
                    set_error(exit_desc.empty() ? "midi_alice_wake неожиданно остановился" : exit_desc);
                }
                LOGW("MidiWake", "Helper stdout closed (%s); voice wake inactive",
                     exit_desc.empty() ? "eof" : exit_desc.c_str());
                running_.store(false, std::memory_order_relaxed);
                ready_.store(false, std::memory_order_relaxed);
                q_cv_.notify_all();
            }
            notify_status(false);
            break;
        }
    }

    void notify_status(bool ready) {
        std::function<void(bool)> cb;
        {
            std::lock_guard<std::mutex> lk(cb_mu_);
            cb = on_status_;
        }
        if (cb) {
            try { cb(ready); } catch (...) {}
        }
    }

    void handle_line(const std::string& line) {
        if (line.rfind("WAKE", 0) == 0) {
            wakes_.fetch_add(1, std::memory_order_relaxed);
            LOGI("MidiWake", "Stock «Алиса» wake: %s", line.c_str());
            std::function<void(const std::string&)> cb;
            {
                std::lock_guard<std::mutex> lk(cb_mu_);
                cb = on_wake_;
            }
            if (cb) {
                try {
                    cb("alisa");
                } catch (const std::exception& e) {
                    LOGW("MidiWake", "Wake callback threw: %s", e.what());
                }
            }
        } else if (line.rfind("READY", 0) == 0) {
            fail_streak_ = 0;
            saw_helper_err_.store(false, std::memory_order_relaxed);
            last_exit_code_.store(0, std::memory_order_relaxed);
            set_error("");
            ready_.store(true, std::memory_order_relaxed);
            LOGI("MidiWake", "Helper ready: %s", line.c_str());
            notify_status(true);
        } else if (line.rfind("ERR", 0) == 0) {
            saw_helper_err_.store(true, std::memory_order_relaxed);
            std::string detail = line.size() > 4 ? line.substr(4) : line;
            set_error(detail);
            LOGE("MidiWake", "Helper error: %s", line.c_str());
        } else {
            LOGI("MidiWake", "helper: %s", line.c_str());
        }
    }

    mutable std::mutex cb_mu_;
    std::function<void(const std::string&)> on_wake_;
    std::function<void(bool)> on_status_;
    std::function<void(const std::string&)> saved_on_wake_;
    std::function<void(bool)> saved_on_status_;
    mutable std::mutex err_mu_;
    std::string last_error_;
    std::atomic<bool> saw_helper_err_{false};
    std::atomic<bool> helper_found_{false};
    std::atomic<bool> incompatible_stream_{false};
    std::atomic<int> last_stream_rate_{0};
    std::atomic<int> last_stream_ch_{0};
    std::atomic<int> last_exit_code_{0};
    int fail_streak_ = 0;
    std::atomic<bool> explicitly_stopped_{false};
    std::chrono::steady_clock::time_point last_respawn_tp_{};
    pid_t pid_ = -1;
    int in_fd_ = -1;
    int out_fd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> ready_{false};
    std::atomic<uint64_t> wakes_{0};
    std::atomic<uint64_t> chunks_sent_{0};
    std::atomic<uint64_t> chunks_dropped_{0};
    std::thread writer_;
    std::thread reader_;
    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::vector<int16_t> acc_;
    size_t acc_frames_ = 0;
    std::deque<std::vector<int16_t>> queue_;
};

} // namespace openstation
