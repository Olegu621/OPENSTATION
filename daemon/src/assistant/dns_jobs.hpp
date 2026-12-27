#pragma once

#include "web/http_ws_server.hpp"
#include <mutex>
#include <string>
#include <utility>

namespace openstation {

// The existing DNS worker consumes at most one manual request at a time.
// The HTTP/Bluetooth transport only carries short submissions and polls.
class DnsJobs {
public:
    enum class Kind { None, Compare, Select };

    static HttpResponse busy() {
        return HttpResponse::json(R"({"error":"Проверка DNS уже идёт. Дождитесь её завершения."})", 409);
    }

    HttpResponse submit(Kind kind, bool background_busy = false) {
        std::lock_guard<std::mutex> lk(mu_);
        if (kind_ != Kind::None) return kind == kind_ ? ticket() : busy();
        if (background_busy) return busy();
        kind_ = kind;
        id_ = std::to_string(++sequence_);
        running_ = false;
        return ticket();
    }

    Kind take() {
        std::lock_guard<std::mutex> lk(mu_);
        if (kind_ == Kind::None || running_) return Kind::None;
        running_ = true;
        return kind_;
    }

    void finish(HttpResponse result) {
        std::lock_guard<std::mutex> lk(mu_);
        complete(cancelled_ ? cancelled() : std::move(result));
    }

    // A settings change may land between take() and the probe resetting its
    // stop flag. Serialize the reset with cancellation, never with network I/O.
    bool begin_scan(std::atomic<bool>& abort) {
        std::lock_guard<std::mutex> lk(mu_);
        if (cancelled_) return false;
        abort.store(false);
        return true;
    }

    void cancel(std::atomic<bool>& abort) {
        std::lock_guard<std::mutex> lk(mu_);
        abort.store(true);
        if (running_) cancelled_ = true;
        else if (kind_ != Kind::None) complete(cancelled());
    }

    HttpResponse poll(const std::string& id) {
        std::lock_guard<std::mutex> lk(mu_);
        if (!id.empty() && id == done_id_) return done_;
        if (!id.empty() && id == id_ && kind_ != Kind::None) return ticket();
        return HttpResponse::json(R"({"error":"Результат устарел. Повторите проверку DNS."})", 404);
    }

    bool active() {
        std::lock_guard<std::mutex> lk(mu_);
        return kind_ != Kind::None;
    }

private:
    static HttpResponse cancelled() {
        return HttpResponse::json(R"({"error":"Проверка DNS отменена. Обновите состояние станции."})", 409);
    }
    void complete(HttpResponse result) {
        done_ = std::move(result);
        done_id_ = id_;
        kind_ = Kind::None;
        running_ = false;
        cancelled_ = false;
    }
    HttpResponse ticket() const {
        return HttpResponse::json("{\"pending\":true,\"jobId\":\"" + id_ + "\"}");
    }
    std::mutex mu_;
    uint64_t sequence_ = 0;
    std::string id_, done_id_;
    HttpResponse done_;
    Kind kind_ = Kind::None;
    bool running_ = false, cancelled_ = false;
};

} // namespace openstation
