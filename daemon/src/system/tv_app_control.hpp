#pragma once
#include "system/tv_app_policy.hpp"
#include "assistant/agent_action.hpp"
#include "utils/json_min.hpp"
#include <atomic>

namespace openstation {
class UinputKeys;
namespace tvapp {
json::Value execute(const json::Value& args, const json::Value& apps, UinputKeys& remote,
                    const std::atomic<bool>* abort, const agent_action::Sink& display = {});
}
}
