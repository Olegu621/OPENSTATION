#include "../src/plugins/live_personas_data.hpp"

#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using namespace openstation;

    // 30 voices: 14 female + 16 male.
    int male = 0;
    for (const auto& v : personas::all_voices()) male += v.male ? 1 : 0;
    assert(personas::all_voices().size() == 30);
    assert(male == 16);
    assert(30 - male == 14);

    // Canonicalization + Russian descriptive hints.
    assert(personas::canonical_voice("leda") == "Leda");
    assert(personas::canonical_voice("ALGENIB") == "Algenib");
    assert(personas::canonical_voice("хриплый голос") == "Algenib");
    assert(personas::canonical_voice("бархатный") == "Charon");
    assert(personas::canonical_voice("свойский пацан") == "Zubenelgenubi");
    assert(personas::canonical_voice("диктор новостей") == "Orus");
    assert(personas::canonical_voice("нежный") == "Sulafat");
    assert(personas::canonical_voice("энергичный") == "Puck");
    assert(personas::canonical_voice("глубокий") == "Enceladus");
    assert(personas::canonical_voice("несуществующий") == "Leda");
    assert(personas::canonical_voice("несуществующий", "Puck") == "Puck");

    assert(personas::is_male_voice("Charon"));
    assert(personas::is_male_voice("ALGENIB"));
    assert(!personas::is_male_voice("Leda"));
    assert(!personas::is_male_voice("Sulafat"));

    // Six built-in personas.
    const auto& builtins = personas::builtin_personas();
    assert(builtins.size() == 6);
    const char* ids[] = {"alice_live", "jarvis", "cyber_demon", "bro_max", "liza_soul", "standup"};
    for (const char* id : ids) {
        bool found = false;
        for (const auto& p : builtins) found = found || p.id == id;
        assert(found);
    }

    // Russian aliases.
    for (const auto& c : personas::builtin_personas()) {
        assert(personas::find_persona(builtins, c.id) == &c);
    }
    auto alias = [&](const char* q) {
        const auto* p = personas::find_persona(builtins, q);
        return p ? p->id : std::string();
    };
    assert(alias("алиса") == "alice_live");
    assert(alias("алису") == "alice_live");
    assert(alias("Джарвис") == "jarvis");
    assert(alias("демон") == "cyber_demon");
    assert(alias("кибер демон") == "cyber_demon");
    assert(alias("макс") == "bro_max");
    assert(alias("Макса") == "bro_max");
    assert(alias("лиза") == "liza_soul");
    assert(alias("комик") == "standup");
    assert(alias("неизвестный") == "");
    assert(personas::find_persona(builtins, "") == nullptr);

    // Custom persona validation.
    json::Value src;
    assert(json::Parser::parse(R"JSON({
      "id": "captain",
      "name": "Капитан",
      "voiceName": "хриплый",
      "faceStyle": "cyber_demon",
      "temperature": 2.5,
      "humor": 250,
      "expressiveness": -10
    })JSON", src));
    personas::Persona p;
    std::string err;
    assert(personas::persona_from_json(src, p, err));
    assert(p.voice_name == "Algenib");
    assert(p.temperature == 1.4);
    assert(p.humor == 100);
    assert(p.expressiveness == 0);
    assert(p.face_style == "cyber_demon");
    assert(!p.builtin);

    json::Value bad;
    assert(json::Parser::parse(R"JSON({"id":"Bad Id","name":"X"})JSON", bad));
    assert(!personas::persona_from_json(bad, p, err));
    assert(!err.empty());

    assert(personas::face_scene("classic") == "face_classic");
    assert(personas::face_scene("humanoid") == "face_humanoid");
    assert(personas::face_scene("cyber_demon") == "face_cyber_demon");
    assert(personas::face_scene("unknown") == "face_classic");

    // Prompt composition keeps character + memory + tuning hints.
    std::string prompt = personas::profile_prompt(builtins[1], "user: привет");
    assert(prompt.find("Джарвис") != std::string::npos);
    assert(prompt.find("user: привет") != std::string::npos);
    assert(prompt.find("Юмор") != std::string::npos);

    std::printf("ALL_LIVE_PERSONAS_TESTS_PASSED\n");
    return 0;
}
