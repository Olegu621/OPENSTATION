#include "assistant/room_light.hpp"
#include "assistant/fast_wake.hpp"
#include "assistant/command_transcript_gate.hpp"
#include <cassert>

using namespace openstation;
struct Device {
    uint64_t ieee;
    std::string room, name, category;
};

static void check_wake_only_reply() {
    using K = live::LiveEvent::Kind;
    const std::string alisa = "▁а ли са @алиса";
    CommandTranscriptGate gate;
    live::LiveEvent input, output;
    input.kind = K::UserTextDelta;
    output.kind = K::ModelAudio;
    input.user_text_finished = true;
    for (const auto* text : {"", "…", "да", "нет", "Алиса, 5", "Алиса, стоп!",
                             "Алиса, дальше", "Алиса, да", "Алиса, включи свет", "Это Алиса"}) {
        gate.reset();
        input.text = text;
        gate.input(input, 100);
        assert(!gate.ignore_initial_address(true, alisa, false, 101));
    }
    // Final transcript before the first output. Remote / follow-up input
    // must pass through, even for the exact same text.
    gate.reset();
    input.text = "Алиса!";
    gate.input(input, 100);
    assert(!gate.ignore_initial_address(false, alisa, false, 101));
    assert(!gate.ignore_initial_address(true, "яндекс", false, 101));
    assert(gate.ignore_initial_address(true, alisa, false, 101));
    gate.begin_audio_input(false, 99); // audioStreamEnd for this same wake
    for (auto k : {K::ModelTurnBegin, K::ModelAudio, K::ModelTextDelta, K::ToolCalls, K::TurnDone, K::TurnDone}) {
        output.kind = k;
        assert(gate.ignore_wake_event(output));
    }
    input.text = "дальше";
    assert(!gate.ignore_wake_event(input) && !gate.resolved);
    gate.input(input, 1800);
    assert(gate.text == "дальше" && !gate.ignore_initial_address(true, alisa, false, 1800));
    // Gemini with no finished flag. A partial name must not eat the rest
    // of a single request, including short commands.
    gate.reset();
    input.user_text_finished = false;
    input.text = "Алиса";
    gate.input(input, 100);
    output.kind = K::ModelAudio;
    assert(gate.stash(output, 200));
    assert(!gate.ignore_initial_address(true, alisa, false, 599));
    input.text = ", пауза!";
    gate.input(input, 599);
    assert(!gate.ignore_initial_address(true, alisa, false, 1099));
    gate.reset();
    input.text = "Звёздочка, Звёздочка!";
    gate.input(input, 100);
    assert(gate.stash(output, 200));
    assert(gate.ignore_initial_address(true, "звёздочка", false, 600));
    assert(gate.ignore_wake_event(output));
    input.text = "который час";
    assert(!gate.ignore_wake_event(input)); // new speech before old TurnDone
    gate.input(input, 650);
    assert(gate.text == "который час" && gate.held.empty() && !gate.resolved);
    // Both completion flags for the ignored address can arrive after ASR
    // starts transcribing the next command. Neither ends that command.
    output.kind = K::TurnDone;
    assert(gate.ignore_wake_event(output));
    assert(gate.ignore_wake_event(output));
    assert(gate.text == "который час" && !gate.resolved && !gate.first_output);
    output.kind = K::ModelTurnBegin;
    assert(!gate.ignore_wake_event(output));
    output.kind = K::TurnDone;
    assert(!gate.ignore_wake_event(output));
    // Explicit interruption discards both the suppressed and the new turns.
    gate.reset();
    input.text = "Алиса";
    input.user_text_finished = true;
    gate.input(input, 100);
    assert(gate.ignore_initial_address(true, alisa, false, 110));
    assert(gate.ignore_wake_event(output)); // generationComplete
    input.text = "расскажи о море";
    assert(!gate.ignore_wake_event(input));
    assert(gate.ignore_wake_event(output)); // delayed turnComplete
    gate.reset();
    assert(!gate.ignore_wake_event(output));
    // OpenAI replacement finals and a new command without an ASR result.
    for (bool openai : {false, true}) {
        gate.reset();
        input.user_text_final = openai;
        input.user_text_finished = !openai;
        input.text = "Alice";
        gate.input(input, 100);
        assert(gate.ignore_initial_address(true, alisa, openai, 110));
        gate.begin_audio_input(openai, 800);
        output.kind = K::TurnDone;
        assert(gate.ignore_wake_event(output));
        output.kind = K::ModelAudio;
        assert(!gate.ignore_wake_event(output));
        assert(gate.stash(output, 900));
        output.kind = K::TurnDone;
        assert(!gate.ignore_wake_event(output));
        assert(gate.release_due(openai, false, 1850));
        assert(!gate.ignore_initial_address(true, alisa, openai, 1850));
    }
}

static void check_name_only_cloud_decision() {
    using A = CloudWakeAction;
    const std::string stock = "▁а ли са @алиса";
    assert(is_wake_name_only("Алиса!", stock));                    // stock + punctuation
    assert(is_wake_name_only("алиса, алиса.", stock));              // repeated + punctuation
    assert(is_wake_name_only("Звёздочка…", "звёздочка"));          // accented
    assert(is_wake_name_only("Джарвис", "джарвис;алиса"));         // custom in list
    assert(is_wake_name_only("джарвис", "▁джар вис @джарвис"));    // tokenized custom
    for (const auto* text : {"", "Алиса включи свет", "Алиса, стоп!", "Алиса 5", "5 Алиса",
                             "Это Алиса", "Алиса алиса алиса"})
        assert(!is_wake_name_only(text, stock));
    assert(cloud_wake_transcript_decision(false, true, "Алиса!", stock) == A::RetryOnce);
    assert(cloud_wake_transcript_decision(false, true, "Алиса включи свет", stock) == A::Proceed);
    assert(cloud_wake_transcript_decision(false, false, "Алиса", stock) == A::Proceed);
    assert(cloud_wake_transcript_decision(false, true, "", stock) == A::Proceed);
    assert(cloud_wake_transcript_decision(true, true, "включи свет", stock) == A::Proceed);
    assert(cloud_wake_transcript_decision(true, true, "Алиса, Алиса!", stock) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(true, true, "", stock) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(true, true, " … ", stock) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(true, false, "включи свет", stock) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(true, false, "", stock) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(false, true, "42", stock) == A::Proceed);
    assert(cloud_wake_transcript_decision(true, true, "42", stock) == A::Proceed); // numeric command survives retry
    for (const auto* command : {"Алиса 42", "Алиса, 5", "Алиса, стоп!", "включи свет"}) {
        assert(cloud_wake_transcript_decision(false, true, command, stock) == A::Proceed);
        assert(cloud_wake_transcript_decision(true, true, command, stock) == A::Proceed);
    }
}

static void check_cloud_trigger_phrase_boundary() {
    using A = CloudWakeAction;
    const std::string alisa = "▁а ли са @алиса";
    const std::string custom = "джарвис;" + alisa;
    assert(cloud_wake_keywords_for("яндекс", alisa) == "яндекс");
    assert(cloud_wake_keywords_for("алиса", alisa) == alisa);
    assert(cloud_wake_keywords_for("джарвис", custom) == custom);
    // Yandex stock trigger: only "яндекс" is wake-only; "Алиса" spoken after it is a command.
    const auto yw = cloud_wake_keywords_for("яндекс", alisa);
    assert(cloud_wake_transcript_decision(false, true, "Яндекс", yw) == A::RetryOnce);
    assert(cloud_wake_transcript_decision(false, true, "Яндекс, включи свет", yw) == A::Proceed);
    assert(cloud_wake_transcript_decision(false, true, "Алиса", yw) == A::Proceed);
    assert(cloud_wake_transcript_decision(false, true, "Яндекс", alisa) == A::Proceed);
    // Fallback Sherpa detector fired: match cfg.kws_keywords, not installed stock files.
    const auto aw = cloud_wake_keywords_for("алиса", alisa);
    assert(cloud_wake_transcript_decision(false, true, "Алиса", aw) == A::RetryOnce);
    assert(cloud_wake_transcript_decision(false, true, "Алиса включи свет", aw) == A::Proceed);
    const auto cw = cloud_wake_keywords_for("джарвис", custom);
    assert(cloud_wake_transcript_decision(false, true, "Джарвис", cw) == A::RetryOnce);
    assert(cloud_wake_transcript_decision(false, true, "Джарвис погода", cw) == A::Proceed);
    assert(cloud_wake_transcript_decision(true, true, "!!!", aw) == A::ExitQuietly);
    assert(cloud_wake_transcript_decision(true, true, "Netflix", aw) == A::Proceed);
}

int main() {
    check_wake_only_reply();
    check_name_only_cloud_decision();
    check_cloud_trigger_phrase_boundary();
    using namespace room_light;
    std::istringstream input(
        "0x0000000000000001\tA\tL\tсвет в зале|весь свет\n"
        "0x0000000000000002\tB\tL\tсвет на кухне|весь свет\n");
    auto map = load(input);
    assert(map.lines.size() == 2);
    assert(fast_wake::name_only("алиса") && fast_wake::name_only("алиса алиса"));
    assert(!fast_wake::name_only("алиса свет"));
    assert(fast_wake::question("алиса какая погода"));
    assert(fast_wake::possible_light("алиса выклю"));
    assert(!fast_wake::question("выключи свет на кухне"));
    assert(!parse("не включай свет в зале", map).mask);
    assert(!parse("включи свет в зале через час", map).mask);
    auto single = parse("алиса включи свет на кухне", map);
    assert(single.mask == 2 && single.on);
    auto all = parse("выключи весь свет", map);
    assert(all.mask == 3 && !all.on);
    std::vector<Device> devices{{1,"A","L","switch"}, {2,"B","L","light"}, {3,"C","D","plug"}};
    unsigned calls = 0;
    auto send = [&](uint64_t id, bool on) {
        assert(!on && (id==1 || id==2));
        ++calls;
        return true;
    };
    assert(dispatch(all, devices, send, map) && calls == 2);
    devices[1].room = "A";
    assert(!dispatch(all, devices, send, map) && calls == 2);
    std::istringstream invalid("0x0000000000000001\tA\tL\tсвет\ninvalid\n");
    assert(load(invalid).lines.empty());
}
