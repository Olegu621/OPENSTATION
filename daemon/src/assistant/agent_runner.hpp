#pragma once

#include "assistant/assistant_catalog.hpp"
#include "assistant/gemini_key_pool.hpp"
#include "config.hpp"
#include "net/http_client.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace openstation {

struct AgentProfile {
    std::string id;
    std::string title;
    std::string led_icon;
    int max_steps = 6;
    std::string thinking_level = "low"; // "minimal" | "low" | "medium"
    bool vision_enabled = false;
    bool requires_agent_mode = false;
    std::vector<std::string> allowed_tools;
    std::string system_prompt;
    int max_output_tokens = 1024;
    std::string description;
};

struct AgentStepLog {
    int step = 0;
    std::string tool;
    std::string detail;
    bool ok = true;
    int64_t elapsed_ms = 0;
};

struct AgentRunResult {
    bool ok = false;
    bool stopped = false;
    bool background = false;
    bool needs_user_action = false;
    bool fallback_to_live = false;
    std::string task_id;
    std::string agent;
    std::string goal;
    std::string model_used;
    std::string summary;
    std::string error;
    int steps = 0;
    int64_t elapsed_ms = 0;
    std::vector<AgentStepLog> step_logs;

    json::Value to_json() const;
};

struct AgentExecConfig {
    AssistantConfig assistant;
    std::string google_connect_host;
    json::Value plugin_tools;
    ToolCatalogOptions tool_options;
    int step_timeout_ms = 22000;
    int max_total_ms = 42000;
    std::function<bool(const json::Value&)> display_action;
    std::vector<std::string> home_tools;
};

using AgentHttpTransportFn = std::function<HttpClientResponse(const HttpClientRequest&)>;
using AgentToolExecutorFn = std::function<json::Value(const std::string& name,
                                                      const json::Value& args,
                                                      const std::atomic<bool>* abort)>;
using AgentEventSinkFn = std::function<void(const json::Value& event)>;
using AgentDoneCallbackFn = std::function<void(const AgentRunResult& result)>;

// Pure lookup, policy & safety helpers (directly unit-testable without network/Android).
const AgentProfile* find_agent_profile(std::string_view id);
std::vector<AgentProfile> all_agent_profiles();
json::Value agent_profiles_to_json(bool agent_mode_enabled);
bool is_dangerous_agent_command(std::string_view cmd, std::string& out_reason);
bool is_safe_workspace_rel_path(std::string_view rel_path, std::string& out_error);
std::string detect_code_runtime_from_path(std::string_view path);
bool is_parallel_safe_agent_tool(std::string_view tool_name);
std::string format_agent_step_detail(std::string_view tool_name, const json::Value& args, bool ok);
std::string build_agent_date_context();

// Single-shot LLM semantic compaction helper (Gemini REST with key rotation, fallback to OpenAI-compatible cloud).
// Returns empty string if no API key/endpoint is configured, request fails, or aborted.
struct LlmCompactRequest {
    AssistantConfig assistant;
    std::string google_connect_host;
    std::string instructions;
    std::string payload;
    int max_output_tokens = 2048;
    int timeout_ms = 20000;
};
std::string llm_compact_text(const LlmCompactRequest& req,
                             const std::shared_ptr<GeminiKeyPool>& pool,
                             const AgentHttpTransportFn& http_transport = nullptr,
                             const std::atomic<bool>* abort_req = nullptr,
                             std::string* out_model = nullptr);

// Filters full Gemini tool declarations down to a specialist agent's allowed tool list,
// stripping Live-API-only keys like `behavior` so REST :generateContent accepts them cleanly.
json::Value filter_agent_tool_decls_gemini(const json::Value& full_decls,
                                           const std::vector<std::string>& allowed_tools);
json::Value filter_agent_tool_decls_openai(const json::Value& full_decls,
                                           const std::vector<std::string>& allowed_tools);

class AgentOrchestrator {
public:
    AgentOrchestrator(const std::atomic<bool>& shutdown_flag,
                      AgentToolExecutorFn tool_exec,
                      AgentEventSinkFn event_sink = nullptr,
                      AgentHttpTransportFn http_transport = nullptr,
                      std::shared_ptr<GeminiKeyPool> gemini_key_pool = nullptr);
    ~AgentOrchestrator();

    AgentOrchestrator(const AgentOrchestrator&) = delete;
    AgentOrchestrator& operator=(const AgentOrchestrator&) = delete;

    void set_background_done_callback(AgentDoneCallbackFn cb);

    // Executes a specialist agent synchronously (caller can pass a per-session abort flag).
    // When fallback_to_live_on_exhaust is true (active Gemini 4 Live voice session),
    // exhaustion of the configured executor model across all keys returns fallback_to_live=true
    // instead of downgrading to flash-lite, letting Gemini 4 Live handle the request directly.
    AgentRunResult run_sync(const std::string& agent_id,
                            const std::string& goal,
                            const AgentExecConfig& exec_cfg,
                            const std::atomic<bool>* external_abort = nullptr,
                            bool fallback_to_live_on_exhaust = false);

    // Starts a specialist agent asynchronously in the background. Returns immediately with taskId.
    json::Value start_background(const std::string& agent_id,
                                 const std::string& goal,
                                 const AgentExecConfig& exec_cfg);

    // Cancels any active (sync or background) agent task. Returns true if an active task was signalled.
    bool stop_active();

    // Live status, stats, and recent run history for Web UI and `agent_status` tool.
    json::Value status_json(bool agent_mode_enabled) const;

    // Cleanly stops and joins any background worker thread on daemon shutdown.
    void shutdown();

private:
    struct ActiveTaskState {
        bool running = false;
        bool background = false;
        std::string task_id;
        std::string agent;
        std::string goal;
        std::string model;
        std::string last_step_text;
        int current_step = 0;
        int max_steps = 0;
        int64_t started_ms = 0;
    };

    struct AgentStat {
        int64_t total_runs = 0;
        int64_t ok_runs = 0;
        int64_t total_elapsed_ms = 0;
    };

    AgentRunResult execute_loop(const AgentProfile& profile,
                                const std::string& task_id,
                                const std::string& goal,
                                bool background,
                                const AgentExecConfig& exec_cfg,
                                const std::atomic<bool>* external_abort,
                                bool fallback_to_live_on_exhaust = false);

    AgentRunResult run_gemini_rest(const AgentProfile& profile,
                                   const std::string& task_id,
                                   const std::string& goal,
                                   const AgentExecConfig& exec_cfg,
                                   const std::atomic<bool>* external_abort,
                                   int64_t t0_ms,
                                   bool fallback_to_live_on_exhaust = false);

    AgentRunResult run_openai_compat(const AgentProfile& profile,
                                     const std::string& task_id,
                                     const std::string& goal,
                                     const AgentExecConfig& exec_cfg,
                                     const std::atomic<bool>* external_abort,
                                     int64_t t0_ms);

    bool is_aborted(const std::atomic<bool>* external_abort) const;
    void emit_agent_event(const std::string& kind,
                          const std::string& task_id,
                          const std::string& agent,
                          const std::string& text,
                          int step = 0,
                          int max_steps = 0,
                          const std::string& model = "",
                          bool ok = true);
    void record_finished(const AgentRunResult& res);
    std::string next_task_id();
    std::string select_gemini_model(const std::string& configured) const;
    bool is_model_in_cooldown(const std::string& model) const;
    void mark_gemini_model_cooldown(const std::string& model);
    std::string build_fallback_step_summary(const AgentRunResult& res, const AgentProfile& profile) const;

    const std::atomic<bool>& shutdown_flag_;
    AgentToolExecutorFn tool_exec_;
    AgentEventSinkFn event_sink_;
    AgentHttpTransportFn http_transport_;
    std::shared_ptr<GeminiKeyPool> gemini_key_pool_;
    AgentDoneCallbackFn bg_done_cb_;

    mutable std::mutex state_mu_;
    ActiveTaskState active_;
    std::deque<AgentRunResult> history_;
    std::map<std::string, AgentStat> stats_;
    std::atomic<uint64_t> task_seq_{0};
    std::atomic<bool> local_abort_{false};

    mutable std::mutex bg_mu_;
    std::thread bg_thread_;

    mutable std::mutex cooldown_mu_;
    std::map<std::string, int64_t> cooled_models_;
};

} // namespace openstation
