// Link the real manager against this test transport instead of tls_ws_client.cpp.
// No API key, audio device, network or live tools are needed.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "assistant/tls_ws_client.hpp"
#include "assistant/assistant_manager.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <deque>
#include <thread>

using namespace openstation;
namespace {
enum class Reply { OK, RejectSetup, JsonExpiry, AfterText };
struct Session {
    Reply reply;
    const char* expected_handle;
    const char* new_handle;
    const char* text;
    int submitted = 0;
};
Session steps[] = {
    {Reply::OK,          "",   "h1", "probe-one"},
    {Reply::RejectSetup, "h1", "",   ""},
    {Reply::OK,          "",   "h2", "probe-two"},
    {Reply::JsonExpiry,  "h2", "",   ""},
    {Reply::OK,          "",   "h3", "probe-three"},
    {Reply::AfterText,   "h3", "",   "probe-four"},
    {Reply::OK,          "",   "h4", "probe-five"},
    {Reply::RejectSetup, "h4", "",   ""},
    {Reply::RejectSetup, "",   "",   ""},
    {Reply::OK,          "",   "h5", "probe-seven"}
};
constexpr int count = sizeof(steps) / sizeof(steps[0]);
std::atomic<int> attempts{0};
std::atomic<int> requests{0};
std::deque<WsFrame> queue;
void message(const std::string& data) {
    WsFrame frame;
    frame.opcode = 1;
    frame.payload = data;
    queue.push_back(frame);
}
void expired() {
    WsFrame frame;
    frame.opcode = 8;
    frame.close_code = 1008;
    frame.close_reason = "BidiGenerateContent session not found or expired";
    queue.push_back(frame);
}
}
namespace openstation {
bool ensure_sntp_time(int, bool) { return true; }
int64_t last_sntp_sync_epoch() { return 0; }
TlsWsClient::~TlsWsClient() = default;
void TlsWsClient::close() { connected_ = false; }
void TlsWsClient::request_abort() { connected_ = false; }
bool TlsWsClient::send_ping(const std::string&) { return true; }
bool TlsWsClient::send_pong(const std::string&) { return true; }
void TlsWsClient::send_close(uint16_t) {}
bool TlsWsClient::connect(const std::string&, int, const std::string& path, const std::string&,
                          std::string&, int, const std::string&, bool,
                          const std::vector<std::pair<std::string,std::string>>&,
                          WsUpgradeInfo*, bool, const std::atomic<bool>*) {
    assert(path.find("BidiGenerateContent") != std::string::npos);
    assert(path.find("offline-probe") != std::string::npos);
    assert(++attempts <= count);
    queue.clear();
    connected_ = true;
    return true;
}
bool TlsWsClient::send_text(const std::string& data) {
    assert(connected_);
    auto& step = steps[attempts.load() - 1];
    if (data.find("\"setup\"") != std::string::npos) {
        const auto pos = data.find("\"sessionResumption\"");
        const auto key = data.find("\"handle\":");
        assert(pos != std::string::npos);
        assert(data.find("gemini-4-live") != std::string::npos);
        if (step.expected_handle[0]) {
            assert(key != std::string::npos);
            assert(data.find(std::string("\"") + step.expected_handle + "\"", key) != std::string::npos);
        } else {
            assert(key == std::string::npos);
        }
        if (step.reply == Reply::RejectSetup) expired();
        else if (step.reply == Reply::JsonExpiry) {
            message(R"({"error":{"code":404,"status":"NOT_FOUND","message":"BidiGenerateContent session not found or expired"}})");
        } else {
            message(R"({"setupComplete":{}})");
        }
    } else if (data.find(R"("turnComplete":false)") == std::string::npos) {
        assert(step.text[0] && data.find(step.text) != std::string::npos);
        assert(++step.submitted == 1);
        ++requests;
        if (step.reply == Reply::AfterText) expired();
        else {
            message(std::string(R"({"sessionResumptionUpdate":{"newHandle":")") +
                    step.new_handle + R"(","resumable":true}})");
            message(R"({"serverContent":{"modelTurn":{"parts":[{"text":"ok"}]},"turnComplete":true}})");
        }
    }
    return true;
}
WsRecvStatus TlsWsClient::recv_frame(WsFrame& frame, int, std::string&) {
    if (!connected_) return WsRecvStatus::Closed;
    if (queue.empty()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return WsRecvStatus::Timeout;
    }
    frame = queue.front();
    queue.pop_front();
    return frame.opcode == 8 ? WsRecvStatus::Closed : WsRecvStatus::Frame;
}
} // namespace openstation

int main() {
    AssistantConfig cfg;
    cfg.enabled = true;
    cfg.gemini_api_key = "offline-probe";
    cfg.gemini_proxy_host.clear();
    cfg.gemini_model = "gemini-4-live";
    cfg.agent_orchestrator = false;
    cfg.wake_word_enabled = false;
    cfg.quick_commands = false;
    cfg.quick_music_commands = false;
    cfg.follow_up_sec = 0;
    AssistantCallbacks cb;
    cb.is_playback_or_tail_active = [] { return false; };
    cb.is_music_playing = [] { return false; };
    cb.execute_tool = [](const std::string&, const json::Value&, const std::atomic<bool>*) {
        std::abort();
        return json::Value::make_obj();
    };
    AssistantManager manager;
    assert(manager.start(cfg, cb));
    auto turn = [&](const char* text, int expected_attempts, int expected_requests) {
        assert(manager.send_text_prompt(text));
        for (int i = 0; i < 1500 && (attempts.load() < expected_attempts || manager.is_active()); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::printf("STEP %s setups=%d requests=%d active=%d\n", text, attempts.load(),
                    requests.load(), manager.is_active() ? 1 : 0);
        std::fflush(stdout);
        assert(!manager.is_active());
        assert(attempts.load() == expected_attempts && requests.load() == expected_requests);
        assert(manager.effective_gemini_live_model(cfg.gemini_model) == cfg.gemini_model);
    };
    turn("probe-one", 1, 1);
    turn("probe-two", 3, 2);
    turn("probe-three", 5, 3);
    turn("probe-four", 6, 4);
    turn("probe-five", 7, 5);
    turn("probe-six", 9, 5);
    turn("probe-seven", 10, 6);
    manager.stop();
    std::puts("PASS Gemini session expiry: 1008, JSON, fresh setup, no replay and no downgrade");
}
