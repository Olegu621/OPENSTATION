#pragma once

#include "web/http_ws_server.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <thread>

namespace openstation {

class LocalHomeAssistant {
public:
    ~LocalHomeAssistant();
    HttpResponse handle(const HttpRequest& request);

private:
    void reap();
    void stop();
    bool run_job_shell(const char* command);
    bool quiesce();
    bool start_process();
    bool wait_ready();
    std::string perform(const std::string& action);
    HttpResponse status(const char* override_state = nullptr, int code = 200);

    std::mutex mutex_;
    std::thread job_;
    std::atomic<bool> shutdown_{false};
    pid_t pid_ = -1;
    pid_t job_pid_ = -1;
    bool stopping_ = false;
    bool failed_ = false;
    bool installer_ready_ = false;
    std::string operation_;
    std::string error_;
};

} // namespace openstation
