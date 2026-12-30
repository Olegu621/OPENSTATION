#include "assistant/gemini_free_tier.hpp"
#include "assistant/gemini_refusal.hpp"
#include "assistant/cloud_chat.hpp"
#include <cassert>
using namespace openstation;
int main() {
    using namespace gemini_free;
    assert(live("models/gemini-3.8-live") == "gemini-3.8-live");
    assert(live("gemini-2.5-flash-native-audio-preview") == "gemini-2.5-flash-native-audio-preview-12-2025");
    assert(live("models/gemini-4-live-premium") == "gemini-4-live");
    assert(text("models/gemini-3.5-flash-lite") == "gemini-3.5-flash-lite");
    assert(!text_allowed("gemini-3.1-pro-preview"));
    assert(!text_allowed("gemini-3.6-flash:generateContent"));
    assert(!live_allowed("models/models/gemini-4-live"));
    assert(cloud_chat::model("gemini_openai","some-premium-model") == "gemini-3.6-flash");
    assert(cloud_chat::model("openai","my-model") == "my-model");
    assert(classify("1008: user location is not supported") == Denial::none);
    assert(classify("quota exceeded: generate_content_free_tier_requests") == Denial::none);
    assert(classify("FREE_TIER_VERIFICATION_REQUIRED") == Denial::verification);
    assert(classify("Project must be verified before it can use the Gemini API Free tier") == Denial::verification);
    Access gate;
    assert(!gate.can_warm("test"));
    gate.ready("test");
    assert(gate.can_warm("test"));
    auto error = gate.reject("test","1008: The Gemini API free tier is not available for this project.");
    assert(error == Denial::project && std::string(kind(error)) == "free_tier_unavailable");
    assert(!gate.can_warm("test"));
    assert(gate.status("different") == Denial::none);
    // A race with an older socket cannot revive a blocked project.
    gate.ready("test");
    assert(gate.status("test") == Denial::project && !gate.can_warm("test"));
    gate.ready("test",true);
    assert(gate.status("test") == Denial::none && gate.can_warm("test"));
    gate.pause_warm("other");
    assert(gate.can_warm("test"));
    gate.pause_warm("test");
    assert(!gate.can_warm("test") && gate.status("test") == Denial::none);

    using R = GeminiRefusal;
    assert(gemini_refusal(400, "bad request") == R::Request);
    assert(gemini_refusal(401, "") == R::Credentials);
    assert(gemini_refusal(403, "forbidden") == R::Access);
    assert(gemini_refusal(403, "API_KEY_INVALID") == R::Credentials);
    assert(gemini_refusal(0, "API_KEY_EXPIRED") == R::Credentials);
    assert(gemini_refusal(0, "PERMISSION_DENIED") == R::Access);
    assert(gemini_refusal(0, "API_KEY_SERVICE_BLOCKED") == R::Access);
    assert(gemini_refusal(0, "Permission denied for model") == R::None);
    assert(gemini_refusal(0, "policy violation") == R::None);
    assert(std::string(gemini_policy_message()).find("1008") != std::string::npos);
    assert(std::string(gemini_refusal_message(R::Access)).find("отклонил ключ") == std::string::npos);
    assert(gemini_refusal(0, "API key not valid. Please pass a valid API key.") == R::Credentials);
    assert(gemini_refusal(429, "") == R::Quota);
    assert(gemini_refusal(0, "rate limit") == R::Quota);
    assert(gemini_refusal(429, "Daily quota exceeded") == R::DailyQuota);
    assert(gemini_refusal(0, "Internal error") == R::None);
    assert(gemini_refusal(0, "Please try again later") == R::None);
    assert(gemini_refusal(0, "user location is not supported") == R::None);
    assert(gemini_refusal(408, "") == R::None);
    assert(gemini_refusal(503, "") == R::None);

    GeminiKeyPool pool;
    pool.configure("a", {});
    constexpr int64_t t = 1735747200;
    assert(!pool.report_quota_error(0, false, t, "old"));
    assert(pool.pick_available(t).key == "a");
    assert(!pool.report_quota_error(0, false, t, "a"));
    pool.configure("a", {});
    assert(pool.pick_available(t+119).key.empty());
    assert(pool.pick_available(t+120).key == "a");
    pool.configure("new", {"spare"});
    assert(pool.report_quota_error(0, true, t, "new"));
    assert(pool.pick_available(t).key == "spare");
    assert(!pool.report_quota_error(1, false, t, "spare"));
    assert(pool.pick_available(t+1).key.empty());
    assert(pool.pick_available(t+900).key == "new");
}
