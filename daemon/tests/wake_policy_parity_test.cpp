// Compare the legacy recognizer policies and the Rust ABI on identical inputs.
#define OPENSTATION_WAKE_PARITY 1
#include "assistant/wake_interrupt_policy.hpp"
#include "assistant/wake_recovery_policy.hpp"
#include "assistant/wake_music.hpp"

#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

using namespace openstation;
namespace old = openstation::legacy_wake;
#ifdef NDEBUG
#error Parity checks require assertions
#endif

static void check_music_commands() {
    const std::string labels[]{"music_next","music_next_s","music_prev","music_pause",
        "music_louder","music_quieter","стоп","хватит","замолчи","алиса","кибер"};
    std::mt19937 rng(914);
    MusicTracker current,previous;
    WakeAddressHistory frames;
    int64_t now=10000, name=-10000;
    int accepted=0, deferred=0, passed=0;
    for (int i=0;i<100000;++i) {
        const auto phase=i%31;
        const bool voice=phase>=10 && phase<19;
        frames.push(voice?1000.f:12.f,20.f,voice,rng()%3==0);
        now+=32;
        if (rng()%379==0) name=now;
        if (rng()%511==0) {current.clear();previous.clear();frames.reset();}
        std::string hit;
        if (phase==18 || phase==23 || rng()%29==0) hit=labels[rng()%std::size(labels)];
        const uint32_t flags=(rng()%13?uint32_t(MusicEligible):0U) |
            (is_voice_stop_keyword(hit)?uint32_t(MusicStopHit):0U) | (rng()%2?uint32_t(MusicGuard):0U);
        const auto ref=old::recognize_music(previous,frames,hit,now,name,flags);
        const auto result=recognize_music(current,frames,hit,now,name,flags);
        assert(result==ref && current.last_ms==previous.last_ms);
        assert(current.candidate==previous.candidate && current.remaining==previous.remaining);
        if (music_action_name(result)) ++accepted;
        if (current.pending()) ++deferred;
        if (result==MusicAction::Pass) ++passed;
    }
    assert(accepted>800 && deferred>500 && passed>100);
    std::printf("music: 100000 frames, %d commands, %d pending frames, %d other keywords\n",accepted,deferred,passed);
    for (int i=0; i<20000; ++i) {
        frames.reset();
        const auto level = 10 + rng()%140;
        const int silence = 5+rng()%54, talk = 1+rng()%57, tail = rng()%40;
        for (int j=0; j<silence+talk+tail; ++j) {
            const bool speech = j>=silence && j<silence+talk && rng()%7;
            frames.push(float(level + rng()%(speech?1900:20)), float(level), speech, rng()%4==0);
        }
        const std::string label = i%5==0 ? "music_louder_long" : i%5==1 ? "music_quieter_long" : i%5==2 ? "music_pause_long" : labels[rng()%7];
        const uint32_t flags=MusicEligible|MusicGuard|(label=="стоп"?uint32_t(MusicStopHit):0U);
        MusicTracker a,b;
        const auto expected=old::recognize_music(a,frames,label,10000,0,flags);
        assert(recognize_music(b,frames,label,10000,0,flags)==expected);
        assert(a.last_ms==b.last_ms && a.candidate==b.candidate && a.remaining==b.remaining);
    }
    std::puts("music: 20000 noisy utterances, identical decisions");
}

int main(int argc, char** argv) {
    check_music_commands();
    const std::vector<int64_t> times{-1200, -1, 0, 1, 698, 699, 700, 701, 1499, 1500, 1501, 3005, 80000000};
    unsigned decisions = 0;
    for (int mask = 0; mask < 64; ++mask) {
        const bool a = mask & 1, b = mask & 2, c = mask & 4, d = mask & 8, e = mask & 16, f = mask & 32;
        assert(wake_keyword_action(a,b,c,d,e,f) == old::wake_keyword_action(a,b,c,d,e,f));
        assert(pause_wake_for_session_start(a,b) == old::pause_wake_for_session_start(a,b));
        assert(allow_voice_reply_tail(a,b,c,d) == old::allow_voice_reply_tail(a,b,c,d));
        for (auto now : times) for (auto last : times) {
            const auto x = wake_capture_policy(now,last,a,b,c,d,e);
            const auto y = old::wake_capture_policy(now,last,a,b,c,d,e);
            assert(x.last_reference_ms == y.last_reference_ms);
            assert(x.local_echo_checked == y.local_echo_checked);
            assert(x.guard_playback == y.guard_playback);
            ++decisions;
        }
    }
    for (int i = -10; i <= 160; ++i) {
        assert(with_voice_stop_keywords("имя",i) == old::with_voice_stop_keywords("имя",i));
    }

    const std::vector<std::string> words{
        "", "стоп", "СТОП", "Тише", "замолчи", "хваТИТ", "стопка", "стоп!", "Хватит",
        "Алиса", "Jarvis", "Стоп", "Алиса Макс", "Алиса, стоп", "Серёга", "вЕга",
        "Включи музыку", "кто такая Алиса", "Кибер-Демон", "кибер демон", "Хотя бы Алиса",
        "тест / тест", "ООО", "Маруся", "Friday", "Jarvis, stop", "Jarvisi", "тест\tстоп", "д'Артаньян",
        "фрайдей", "Ёж", "X Æ A-12", "алисавета", std::string(173,'f'), "ОК, станция",
        "Alice", "Katya", "What's up", "Саша", "Bang-Bang", "Vega-f", "Ё-ё",
    };
    WakeKeywordCooldown cooldown;
    old::WakeKeywordCooldown original;
    WakePlaybackKeywords recent;
    old::WakePlaybackKeywords expected;
    std::mt19937 gen(19046);
    int64_t cursor=1;
    for (int i=0; i<25000; ++i) {
        const auto& word = words[gen() % words.size()];
        cursor += gen()%280;
        const int64_t now = cursor + int(gen() % 6000) - 3000;
        assert(cooldown.accept(word,now) == original.accept(word,now));
        assert(cooldown.name_ms == original.name_ms && cooldown.stop_ms == original.stop_ms);
        if (i%3==0) { recent.record(word,now); expected.record(word,now); }
        else assert(recent.contains(word,now) == expected.contains(word,now));
        assert(recent.recent == expected.recent);
        if (i%153==0) { recent.clear(); expected.clear(); }
    }
    std::vector<std::string> entries{
        "▁Ал и са :1.5 #0.17 @алиса\n▁Се рё га :2", "\n\n:1 @bob", "▁о к ▁ста нция\n▁о к", "\tA   B #1\n @test",
        "Alice, Катя;Алиса Макс/стоп", "Кибер-Демон:2\nХватит", "alice\nалисавета", "a;aa;a", "\n", "Вега",
        "▁Ja rvis\t :1.7", "▁ки бер ▁де мон\t :2.0", "Jarvis#0.33", std::string(173,'f')
    };
    for (const auto& names:entries) for (const auto& stops:entries) {
        assert(named_stop_continuations(names,stops) == old::named_stop_continuations(names,stops));
    }
    auto compare = [](const std::string& text, const std::string& names) {
        auto result = recovery_wake_prefix(text,names);
        auto reference = old::recovery_wake_prefix(text,names);
        if (result != reference)
            std::fprintf(stderr,"prefix: %s [%s]: %s / %s\n",text.c_str(),names.c_str(),result.c_str(),reference.c_str());
        assert(result == reference);
        auto normalized=SentencePieceTokenizer().normalize_spoken_phrase(text);
        auto expected=old::SentencePieceTokenizer().normalize_spoken_phrase(text);
        if (normalized!=expected) std::fprintf(stderr,"normalize: %s: %s / %s\n",text.c_str(),normalized.c_str(),expected.c_str());
        assert(normalized==expected);
    };
    for (const auto& word:words) for (const auto& names:entries) compare(word,names);
    const std::vector<std::string> pieces{
        "а","П","Ё","Ш","с","Л","ь","а","x","a","b","ch","dj","sch","shch","oo","Y","sh","zh","qu",
        "ck","ye","yo","ee","ai","ea","th","kh","f","yu","Alice","jarvis","Friday","vega","c","ph","ts",
        " ","   ","'","’","-", "1", ".", "~", "▁",";","/", ":", "@", "#", "\r", "\n", "\t", "🎵",std::string("\0",1)
    };
    std::string fixture = "<blk> 0\r\n#1 0\n▁ 1\n▁а 2\nли 3\nса 4\nл 5\n▁али 6\nё 7\n- 8\n▁а 2\n";
    if (argc > 1) {
        std::ifstream input(argv[1]);
        assert(input.good());
        std::ostringstream bytes;
        bytes << input.rdbuf();
        fixture = bytes.str();
        assert(fixture.size() > 2000);
    }
    SentencePieceTokenizer active;
    old::SentencePieceTokenizer previous;
    assert(active.parse_tokens_text(fixture) && previous.parse_tokens_text(fixture));
    auto other = active;
    assert(!other.parse_tokens_text("<unk> 0\n#1 33\n"));
    assert(other.empty() && !active.empty() && active.has_token("▁"));
    assert(other.music_graph(85).empty());
    // Rust adds four private rejection labels only for the unmodified Alice
    // graph with a complete dictionary. Validate the entire graph, including
    // the original threshold and the sensitivity boundary, byte for byte.
    const std::string stock = "▁а ли са @алиса\n";
    const std::string alternatives =
        "▁а ли за :0.40 #0.11 @os_reject_0\n"
        "▁ли са :0.40 #0.11 @os_reject_1\n"
        "▁ли за :0.40 #0.11 @os_reject_2\n"
        "▁а ле са :0.40 #0.11 @os_reject_3\n";
    bool complete = true;
    for (const char* token : {"▁а", "ли", "са", "за", "▁ли", "ле"})
        complete = complete && previous.has_token(token);
    assert(complete == (argc > 1));
    for (int s=10;s<=100;++s) {
        const auto words=active.music_graph(s);
        assert(words==previous.music_graph(s));
        if (argc>1) {
            assert(words.find("@music_quieter")!=std::string::npos);
            assert(words.find("@music_pause_long")!=std::string::npos);
            assert(words.find("▁у м ень ши ▁гр ом ко сть :1.20")!=std::string::npos);
        }
        auto check_idle = [&](const std::string& names) {
            const float bias=idle_name_score(names,s);
            const bool guarded = complete && names == stock;
            const float reference = guarded && s >= 80 ? std::max(bias, 0.40f) : bias;
            auto expected = previous.idle_graph(names,s,reference);
            if (guarded) expected += alternatives;
            assert(active.idle_graph(names,s,bias)==expected);
        };
        check_idle(stock);
        for (const auto& entry:entries) check_idle(active.format_keywords_buf(entry));
    }
    std::puts("music: 91 sensitivities, identical keyword graphs");
    for (const auto* token : {"#", "#1", "<blk>", "▁", "▁а", "-", "ё", " ", "я", "к", "♭"})
        assert(active.has_token(token) == previous.has_token(token));
    unsigned dictionary_checks = 0;
    auto phrase_check = [&](const std::string& phrase) {
        assert(previous.normalize_spoken_phrase(phrase) == active.normalize_spoken_phrase(phrase));
        assert(previous.tokenize_phrase(phrase) == active.tokenize_phrase(phrase));
        const auto line = active.encode_phrase_line(phrase);
        const auto expected = previous.encode_phrase_line(phrase);
        if (line != expected)
            std::fprintf(stderr,"encode: %s [%s] [%s]\n", phrase.c_str(), expected.c_str(), line.c_str());
        assert(line == expected);
        assert(previous.format_keywords_buf(phrase) == active.format_keywords_buf(phrase));
        ++dictionary_checks;
    };
    for (const auto& entry : entries) phrase_check(entry);
    for (const auto& entry : words) phrase_check(entry);
    for (int i=0; i<12000; ++i) {
        std::string phrase;
        const int count=1+gen()%24;
        for (int k=0;k<count;++k) phrase += pieces[gen()%pieces.size()];
        compare(phrase+" стоп",phrase);
        phrase_check(phrase);
    }
    std::printf("KWS: %u dictionary comparisons (%zu bytes)\n", dictionary_checks, fixture.size());
    std::printf("wake: %u capture decisions, 25000 cooldown/echo, %zu phrase comparisons\n",decisions,
        12000 + words.size()*entries.size());
}
