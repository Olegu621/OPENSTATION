// Compare the entire FFI result, including text and alarm routing. Never
// execute the intents: every string here is a synthetic parser input.
#define OPENSTATION_SPOKEN_PARITY
#define OPENSTATION_MODEL_PARITY
#include "assistant/wake_model_policy.hpp"
#include "assistant/local_commands.hpp"

#include <cassert>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace openstation;
namespace old = openstation::local_voice::legacy;
namespace qold = openstation::legacy_quick;

namespace {
int commands = 0, durations = 0;
bool same(const QuickAction& a, const QuickAction& b) {
    return a.command == b.command && a.alarm_target == b.alarm_target &&
           a.query == b.query && a.seconds == b.seconds;
}
[[noreturn]] void fail(const char* type, const std::string& text) {
    std::fprintf(stderr, "%s mismatch on %zu bytes [%s]\n", type, text.size(), text.c_str());
    std::abort();
}
// The old parser is the reference except for the newer, stricter rules
// below. Build expected results from the input only, never from the FFI.
bool unsafe_target(std::string target, bool device = false, bool timed = true) {
    if (target.find('?') != target.npos) return true;
    for (char& c : target)
        if (c == ',' || c == ';' || c == '!') c = ',';
    std::istringstream clauses(target);
    std::string clause, previous;
    bool boundary = false;
    while (std::getline(clauses, clause, ',')) {
        std::istringstream words(clause);
        for (std::string word; words >> word; previous = word, boundary = false) {
            if (word == "если" || word == "когда" || word == "потом" || word == "затем" ||
                (previous == "не" && (word == "включай" || word == "надо")) ||
                ((boundary || previous == "и" || previous == "или" || previous == "а") &&
                 (word == "включи" || word == "выключи" || word == "поставь" || word == "не")))
                return true;
            if (device && (word == "и" || word == "не" || word == "или" || word == "нет"))
                return true;
            if (!timed) continue;
            if (word == "через" || word == "завтра" || word == "позже" || word == "отмена")
                return true;
            if (previous == "в" || previous == "на" || previous == "до" || previous == "к") {
                if (word.find(':') != word.npos ||
                    (word.find_first_of("0123456789") == word.npos && qold::quick_duration_number(word) > 0) ||
                    qold::quick_duration_seconds("1 " + word, INT_MAX) > 0)
                    return true;
            }
        }
        boundary = true;
    }
    return false;
}

QuickAction expected_quick(std::string_view text) {
    auto action = qold::quick_command_from_transcript(text);
    if (action.command == QuickCommand::None && qold::take_prefix(text, "радио ") &&
        (qold::take_suffix(text, " включи") || qold::take_suffix(text, " поставь") ||
         qold::take_suffix(text, " вруби")) && qold::quick_single_target(text, 120) &&
        !unsafe_target(std::string(text), true))
        return {QuickCommand::RadioPlay, 0, std::string(text)};
    if (!action.query.empty() && unsafe_target(action.query, false, action.command == QuickCommand::RadioPlay))
        return {};
    return action;
}

local_voice::Intent expected_intent(std::string_view text, std::string_view wake) {
    using local_voice::Kind;
    auto result = old::parse(text, wake);
    auto request = qold::quick_request(old::strip_name(text, wake));
    if (text.find('?') != text.npos) return result;
    if (result.kind == Kind::Invalid && qold::take_prefix(request, "поставь громкость на ") &&
        qold::take_suffix(request, " процентов") && !request.empty() &&
        request.find_first_not_of('0') == request.npos)
        return {Kind::Volume, 0};
    if (result.kind == Kind::Unknown && request.find("радио ") == 0) {
        auto action = expected_quick(request);
        if (action.command == QuickCommand::RadioPlay) return {Kind::Media, 0, {}, action};
    }
    if (result.kind == Kind::Media && result.media.command == QuickCommand::RadioPlay &&
        unsafe_target(result.media.query)) return {};
    const bool device = result.kind == Kind::ZigbeeOn || result.kind == Kind::ZigbeeOff;
    if (device && result.text.find("радио ") == 0) return {};
    if (result.kind == Kind::Scene) {
        std::string_view name = result.text;
        if (qold::take_prefix(name, "«") && qold::take_suffix(name, "»")) result.text = std::string(name);
    }
    if ((device || result.kind == Kind::Scene || result.kind == Kind::Library) &&
        unsafe_target(result.text, device)) return {};
    return result;
}

void compare(const std::string& text, std::string_view wake = "алиса") {
    const auto a = expected_intent(text, wake);
    const auto b = local_voice::parse(text, wake);
    if (!same(expected_quick(text), quick_command_from_transcript(text)))
        fail("quick", text);
    if (a.kind != b.kind || a.number != b.number || a.text != b.text || !same(a.media, b.media)) {
        std::fprintf(stderr, "expected %d / %d / %s, received %d / %d / %s\n",
                     int(a.kind), a.number, a.text.c_str(), int(b.kind), b.number, b.text.c_str());
        fail("intent", text);
    }
    if (old::power_target(text) != local_voice::power_target(text)) fail("power target", text);
    if (old::light_name(text) != local_voice::light_name(text)) fail("light name", text);
    if (old::scene_candidate_phrase(text, wake) != local_voice::scene_candidate_phrase(text, wake))
        fail("scene", text);
    ++commands;
}
void duration(const std::string& text) {
    for (int limit : {-1, 0, 1, 30, 59, 60, 600, 3599, 86400, INT_MAX}) {
        auto expected = qold::quick_duration_seconds(text, limit);
        auto actual = quick_duration_seconds(text, limit);
        if (expected != actual) {
            std::fprintf(stderr, "duration limit=%d expected=%d actual=%d\n", limit, expected, actual);
            fail("duration", text);
        }
        ++durations;
    }
}
} // namespace

static void verify_model_plans() {
    using wake_model::Plan;
    int checked = 0;
    auto compare = [&](const WakeWordSettings& a, const WakeWordSettings& b, Plan expected) {
        ++checked;
        if (wake_model::legacy::choose(a, b) != expected || wake_model::choose(a, b) != expected ||
            wake_model::choose(b, a) != expected) std::abort();
    };
    for (unsigned flags = 0; flags < 64; ++flags) {
        WakeWordSettings a;
        a.enabled = flags & 1;
        a.kws_enabled = flags & 2;
        a.giga_ezh_enabled = flags & 4;
        a.idle_guard = flags & 8;
        a.quick_music_commands = flags & 16;
        if (flags & 32) a.stop_keywords = "стоп";
        auto b = a;
        const auto swap = (flags & 35) == 35 ? Plan::Streams : Plan::Reload;
        compare(a, b, Plan::Unchanged);
        b.keywords = "Джарвис"; compare(a, b, swap);
        b.keywords.clear(); compare(a, b, swap);
        b = a; b.idle_guard = !b.idle_guard; compare(a, b, swap);
        b = a; b.quick_music_commands = !b.quick_music_commands; compare(a, b, swap);
        b = a; b.stop_keywords = "замолчи"; compare(a, b, Plan::Reload);
        b = a; b.enabled = !a.enabled; compare(a, b, Plan::Reload);
        b = a; b.kws_enabled = !a.kws_enabled; compare(a, b, Plan::Reload);
        b = a; b.giga_ezh_enabled = !a.giga_ezh_enabled; compare(a, b, Plan::Reload);
        b = a; b.num_threads++; compare(a, b, Plan::Reload);
        b = a; b.mic_sensitivity--; compare(a, b, Plan::Reload);
        b = a; b.score += .01f; compare(a, b, Plan::Reload);
        b = a; b.threshold -= .01f; compare(a, b, Plan::Reload);
        b = a; b.giga_ezh_threshold -= .01f; compare(a, b, Plan::Reload);
        b = a; b.threshold += .00001f; compare(a, b, Plan::Unchanged);
        b.keywords = "Ника"; compare(a, b, Plan::Reload);
    }
    std::printf("PASS detector models %d plans\n", checked);
}

int main() {
    verify_model_plans();
    for (const char* command : {"радио маяк включи", "радио маяк поставь", "радио маяк вруби"}) {
        compare(command);
        const auto station = quick_command_from_transcript(command);
        assert(station.command == QuickCommand::RadioPlay && station.query == "маяк");
    }
    for (const char* command : {"включи лампу через минуту", "выключи радио маяк",
                                "запусти сценарий утро,не включай", "поставь радио маяк?"}) {
        compare(command);
        assert(local_voice::parse(command).kind == local_voice::Kind::Unknown);
    }
    for (const auto& phrase : qold::kQuickPhrases) {
        const auto actual = quick_command_from_transcript(phrase.text);
        assert(actual.command == phrase.command && actual.alarm_target == phrase.alarm_target);
        const std::string text(phrase.text);
        for (auto prefix : {"", "алиса, ", "алиса ", "пожалуйста, ", "не надо ", "сказал "}) {
            for (auto end : {"", "!", "?", " пожалуйста.", " и поставь таймер", " если не поздно"})
                compare(prefix + text + end);
        }
        compare("серёжа, " + text, "серёжа");
    }
    for (auto amount : {"", "0", "00", "1", "3", "24", "60", "119", "-1", "+1", "0,5", "1.5",
                         "0.05", "1,5", "один", "две", "двадцать одну", "тридцать два",
                         "полторы", "четверть", "сто", "пять с половиной", "миллион",
                         "35791394,5", "2147483647", "2147483648", "60000000000000000000000"}) {
        for (auto unit : {"сек", "сек.", "секунду", "секунд", "минута", "минут", "мин.",
                          "ч", "ч.", "час", "часа", "полчаса", "полминуты", "х"}) {
            for (auto separator : {"", " ", "  "}) {
                const auto term = std::string(amount) + separator + unit;
                for (auto suffix : {"", ",", " ", " и 3 сек", ", две минуты", " с половиной", " 1мин 3сек"}) {
                    const auto text = term + suffix;
                    duration(text);
                    compare("поставь таймер на " + text);
                    compare("перемотай назад на " + text);
                }
            }
        }
        compare(std::string("поставь громкость на ") + amount + " процентов");
    }
    std::vector<std::string> targets = {
        "", "лампочку", "лампу на кухне", "светодиодную ленту", "ленту синей", "красную люстру",
        "свет в комнате", "розетку", "подсветку", "час", "погромче", "кино", "спокойной ночи",
        "видео openstation max прошивка", "ролик чай на ютубе", "свет и включи телевизор",
        "я дома", "запомни, чай  в  семь, пожалуйста", "сколько осталось?", "что сейчас играет?",
        "занесли чай если есть время", "когда будешь дома", "видео и поставь радио", "не включай",
        "радио энергия", "en", "lamp 01", "белым", "на ютубе чай", "«лампу»", "музыку с диска"
    };
    for (int n : {79, 80, 81, 119, 120, 121, 127, 128, 129, 239, 240, 241, 4000})
        targets.emplace_back(n, 'x');
    for (const auto& text : targets) {
        compare(text);
        compare("лампочку " + text);
        for (auto action : {"поставь ", "включи ", "выключи ", "сделай ", "запомни ", "найди видео ",
                            "поставь радио ", "покажи на ютубе ", "включи из библиотеки ", "запусти сценарий "}) {
            const auto request = action + text;
            compare(request);
            compare("алиса, " + request + "!");
            compare(request + "?");
            compare("алиса,  пожалуйста, " + request + " пожалуйста.");
        }
    }
    for (auto limit : {" если ", "\tесли ", "\vесли ", "\fесли "}) {
        std::string text = std::string("найди видео занесли чай") + limit + "есть время";
        compare(text);
        assert(quick_command_from_transcript(text).command == QuickCommand::None);
    }
    // A caller can supply a view without a terminating byte. No malformed
    // input may accidentally operate a device or truncate at an embedded NUL.
    for (auto bad : {std::string("\xc0\x80", 2), std::string(1, '\0'), std::string(1, '\xff')}) {
        assert(local_voice::parse("включи лампу" + bad).kind == local_voice::Kind::Unknown);
        assert(quick_command_from_transcript("найди видео кот" + bad).command == QuickCommand::None);
        assert(local_voice::power_target("лампу" + bad).empty());
    }
    std::mt19937 rng(4721);
    const std::string atoms[] = {"лампу", "стоп", "тише", "включи", "сценарий", "красную", "радио",
        "не", "когда", "если", "еще", "видео", "назад", "на", "громкость", "таймер", "час",
        "сто", "2мин", "30", "5", "минут", "сек", "алиса", "пожалуйста", "?", "\t", " ", ",", "и"};
    for (int i = 0; i < 8192; ++i) {
        std::string phrase;
        for (unsigned j = 1 + rng() % 9; j; --j) {
            if (!phrase.empty() && rng() % 4) phrase += ' ';
            phrase += atoms[rng() % std::size(atoms)];
        }
        compare(phrase);
        duration(phrase);
    }
    std::printf("PASS spoken %zu phrases, %d commands, %d durations\n",
                std::size(qold::kQuickPhrases), commands, durations);
}
