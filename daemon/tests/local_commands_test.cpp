#include "test_directory.hpp"
#include "assistant/local_commands.hpp"
#include "net/youtube_id.hpp"
#include <cassert>
#include <cstdio>
#include <unistd.h>

int main() {
    using namespace openstation;
    using namespace openstation::local_voice;
    const auto timer = parse("алиса, поставь таймер на пять минут!", "алиса");
    assert(timer.kind == Kind::Timer && timer.number == 300);
    assert(parse("таймер на 25 часов").kind == Kind::Invalid);
    auto timer_is = [](const char* command, int seconds) {
        const auto result = parse(command, "алиса");
        assert(result.kind == Kind::Timer && result.number == seconds);
    };
    timer_is("алиса, поставь, пожалуйста, таймер на час двадцать пять минут", 5100);
    timer_is("запусти таймер на две минуты и пятнадцать секунд", 135);
    timer_is("таймер на час, одну минуту и одну секунду", 3661);
    timer_is("включи  таймер на  двадцать одна минута", 1260);
    timer_is("поставь пожалуйста таймер на 3 минуты 20 секунд!", 200);
    timer_is("таймер на полчаса", 1800);
    timer_is("таймер на 1 ч. 2 мин. и 15 сек.", 3735);
    timer_is("таймер на полминуты", 30);
    timer_is("таймер на 1,5 минуты", 90);
    timer_is("таймер на полтора часа", 5400);
    timer_is("таймер на четверть часа", 900);
    timer_is("таймер на две с половиной минуты", 150);
    timer_is("таймер на час с половиной", 5400);
    timer_is("таймер на две минуты с половиной", 150);
    timer_is("таймер на 1ч 20мин 3сек", 4803);
    timer_is("таймер на 0,5 часа", 1800);
    timer_is("таймер на 2.5мин", 150);
    timer_is("таймер на 23,5ч 30мин", 86400);
    timer_is("таймер на 23 часа 59 минут 59 секунд", 86399);
    timer_is("установи таймер на 24 часа", 86400);
    for (auto invalid : {"таймер", "поставь таймер", "включи таймер", "заведи таймер",
                         "таймер на час с половиной и", "таймер на полчаса с половиной",
                         "таймер на два с половиной часа с половиной", "таймер на 1,5мин с половиной",
                         "таймер на 1,5сек", "таймер на ,5 минут", "таймер на 0,5 секунд",
                         "таймер на 24,5ч", "таймер на 23,5ч 31мин", "таймер на 99999999999999,5ч",
                         "таймер на не 5мин", "таймер на 1 5мин", "таймер на 1ч 60мин",
                         "таймер на 24 часа и секунду", "таймер на 24 с половиной часа",
                         "таймер на 2147483647 часов", "таймер на две минуты и",
                         "таймер на 5 минут и 3 минуты", "таймер на 20 секунд пять минут",
                         "таймер на минуту 60 секунд", "таймер на -1 минуту",
                         "таймер на час если выйду", "таймер на час и погромче",
                         "таймер на пять минут не надо", "таймер на час, нет на два"})
        assert(parse(invalid).kind == Kind::Invalid);
    assert(parse("не ставь таймер на 10 минут").kind == Kind::Unknown);
    assert(parse("отключи таймер, пожалуйста").kind == Kind::CancelTimer);
    assert(parse("сколько времени осталось на таймере?").kind == Kind::Remaining);
    assert(parse("таймер на ноль секунд").kind == Kind::Invalid);
    assert(parse("сколько осталось на таймере").kind == Kind::Remaining);
    assert(parse("отмени таймер").kind == Kind::CancelTimer);
    assert(parse("алиса, отмени, пожалуйста, последний таймер!", "алиса").kind == Kind::CancelTimer);
    assert(parse("алиса, отключи, пожалуйста, будильник!", "алиса").media.alarm_target == AlarmTarget::Alarm);
    assert(parse("стоп таймер").media.alarm_target == AlarmTarget::Timer);
    for (auto phrase : {"отмени таймер?", "алиса, выключи будильник?", "поставь таймер на пять минут?",
                        "выключи не таймер", "выключи будильник, нет", "выключи «будильник»",
                        "выключи \"таймер\"", "выключи таймер,не надо", "включи будильник на 7:30",
                        "выключи таймер и будильник", "выключи будильник через час",
                        "выключи все таймеры", "не отключи будильник", "«отмени таймер»",
                        "если отмени таймер", "скажи выключи будильник", "отмени таймер на кухне"})
        assert(parse(phrase,"алиса").kind == Kind::Unknown);
    assert(parse("запомни «отмени таймер?»").kind == Kind::Remember);
    assert(parse("включи таймерную розетку").kind == Kind::ZigbeeOn);
    assert(parse("громкость двадцать пять процентов").number == 25);
    assert(parse("громкость 0%").kind == Kind::Volume);
    assert(parse("громкость сто").number == 100);
    assert(parse("громкость 101").kind == Kind::Invalid);
    assert(parse("алиса, пожалуйста, выставь громкость на девяносто один процент", "алиса").number == 91);
    assert(parse("сделай звук на  45 %").number == 45);
    assert(parse("поставь громкость до 25 процентов, пожалуйста").number == 25);
    for (auto invalid : {"громкость 30 или 50", "громкость 101%", "громкость на -1",
                         "громкость сто если можно", "громкость двадцать десять процентов",
                         "громкость 50 и поставь таймер", "сделай звук на на 80"})
        assert(parse(invalid).kind == Kind::Invalid);
    for (auto negative : {"не сделай громче", "не включай радио", "пожалуйста, не убавляй громкость",
                          "если громкость на сто", "прибавь громкость на пять процентов",
                          "включи радио если придут гости", "включи свет и выключи музыку",
                          "включи музыку с колонки если будет тихо"})
        assert(parse(negative).kind == Kind::Unknown);
    assert(parse("выключи музыку").media.command == QuickCommand::Stop);
    assert(parse("включи следующую песню").media.command == QuickCommand::Next);
    assert(parse("запомни  ответ  пожалуйста").text == "ответ  пожалуйста");
    assert(parse("выключи лампу").kind == Kind::ZigbeeOff);
    {
        std::vector<std::string> names{"лампа в спальне","лента","розетка 2","розетка 1","лампа"};
        auto match = [&](const char* command) {
            const auto request = parse(command, "алиса");
            assert(request.kind == Kind::ZigbeeOn || request.kind == Kind::ZigbeeOff);
            return power_device_index(names, request.text, [](const auto& n){ return n; });
        };
        assert(match("алиса, включи лампу в спальне") == 0);
        assert(match("выключи ленту") == 1);
        assert(match("включи розетку 1") == 3);
        assert(match("включи лампу") == 4);
        assert(match("выключи лампы") == -1);
        assert(match("выключи розетку") == -1);
        names.push_back("лента");
        assert(match("включи ленту") == -2);
        names.push_back("ленту");
        assert(match("включи ленту") == 6);
        names.push_back("ленту");
        assert(match("включи ленту") == -2);
    }
    {
        auto red=parse("алиса, сделай ленту красной", "алиса");
        assert(red.kind==Kind::ZigbeeColor && red.number==0xff0000 && light_name(red.text)=="лента");
        auto blue=parse("сделай лампу в спальне синей, пожалуйста");
        assert(blue.kind==Kind::ZigbeeColor && blue.number==0x0000ff && light_name(blue.text)=="лампа в спальне");
        auto green=parse("поменяй цвет подсветки на зелёный");
        assert(green.kind==Kind::ZigbeeColor && green.number==0x00ff00 && light_name(green.text)=="подсветка");
        assert(parse("включи фиолетовый свет").number==0x8000ff);
        assert(parse("сделай свет голубым").number==0x00bfff);
        for (auto text : {"не включай красный свет", "сделай лампу синей?", "сделай ленту красной и выключи свет",
                          "сделай лампу не синей", "сделай лампу красной если темно", "сделай синей", "сделай лампу тёплой",
                          "сделай лампу синтетической", "установи цвет на красный"})
            assert(parse(text).kind!=Kind::ZigbeeColor);
    }
    assert(parse("не выключи лампу").kind == Kind::Unknown);
    assert(parse("включи музыку с колонки").kind == Kind::Library);
    assert(parse("включи из библиотеки кино").text == "кино");
    assert(parse("запомни я люблю зелёный чай").text == "я люблю зелёный чай");
    assert(parse("какая погода завтра").kind == Kind::Unknown);
    for (auto phrase : {"сделай потише","сделай тише","следующий трек"})
        assert(parse(phrase).kind == Kind::Media);
    for (auto addr : {"10.0.0.5:8080","192.168.1.8:1234","172.31.0.8:65535"}) assert(valid_pc(addr));
    for (auto addr : {"example.org:8080","172.32.0.1:8080","192.168.1.8:1234/","192.168.1.8:0",
                      "127.0.0.1:80","10.0.0.1:65536","10.256.0.1:8080"}) assert(!valid_pc(addr));
    DaemonConfig c;
    c.assistant.memory_notes = {"note_only"};
    c.assistant.gemini_api_key = "private_key";
    c.assistant.pc_model = "test_model";
    const auto body = chat_body(c.assistant,"привет").dump(-1);
    assert(body.find("test_model") != body.npos && body.find("привет") != body.npos);
    assert(body.find("note_only") == body.npos && body.find("private_key") == body.npos);
    {
        DaemonConfig test;
        auto& a = test.assistant;
        a.routing="cloud";
        a.cloud_model="test-model";
        a.cloud_api_key="test-key";
        a.gemini_api_key="other-key";
        a.memory_notes={"private-note"};
        HttpClientRequest req;
        assert(make_chat_request(a,"привет",req));
        assert(req.url=="https://api.deepseek.com/chat/completions" && req.verify_tls && req.max_redirects==0);
        assert(req.headers.at("Authorization")=="Bearer test-key" && req.method=="POST");
        for (auto v:{"private-note","other-key","test-key"}) assert(req.body.find(v)==body.npos);
        assert(req.body.find("test-model")!=body.npos);
        json::Value update;
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"glm"}})",update));
        test.from_json(update);
        assert(a.cloud_api_key.empty() && !make_chat_request(a,"hi",req));
        a.cloud_api_key="test-key";
        assert(make_chat_request(a,"hi",req) && req.url=="https://api.z.ai/api/paas/v4/chat/completions");
        a.cloud_provider="qwen";
        for (auto v:{"","foo","a.b.cn-beijing","foo@bar.cn-beijing","/test.cn-beijing","x.example"}) {
            a.cloud_workspace=v;
            assert(!make_chat_request(a,"hi",req));
        }
        a.cloud_workspace="ws-test.ap-southeast-1";
        assert(make_chat_request(a,"hi",req) && req.url=="https://ws-test.ap-southeast-1.maas.aliyuncs.com/compatible-mode/v1/chat/completions");
        a.cloud_provider="openai";
        assert(make_chat_request(a,"hi",req) && req.body.find("max_completion_tokens")!=body.npos);
        a.cloud_api_key="bad\r\nvalue";
        assert(!make_chat_request(a,"hi",req));
        a.cloud_api_key="test-key";
        a.routing="pc"; a.pc_model="local"; a.pc_address="192.168.1.12:8000";
        assert(make_chat_request(a,"hi",req) && !req.headers.count("Authorization"));
        a.routing="live";
        assert(!make_chat_request(a,"hi",req));
        assert(json::Parser::parse(R"({"assistant":{"clearCloudKey":true}})",update));
        test.from_json(update);
        assert(a.cloud_api_key.empty());
    }
    {
        DaemonConfig cloud;
        json::Value patch;
        assert(json::Parser::parse(R"({"assistant":{"routing":"cloud","cloudApiKey":"test-key","cloudModel":"deepseek-chat"}})",patch));
        cloud.from_json(patch);
        assert(!cloud.assistant.deepseek_voice && cloud.assistant.cloud_model == "deepseek-flash");
        assert(json::Parser::parse(R"({"assistant":{"deepseekVoice":true}})",patch));
        cloud.from_json(patch);
        DaemonConfig reloaded;
        reloaded.from_json(cloud.to_json());
        assert(reloaded.assistant.deepseek_voice && reloaded.assistant.cloud_api_key == "test-key");
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"glm"}})",patch));
        reloaded.from_json(patch);
        assert(!reloaded.assistant.deepseek_voice && reloaded.assistant.cloud_api_key.empty());
        // Switching back to deepseek restores its previously stored per-provider key!
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"deepseek"}})",patch));
        reloaded.from_json(patch);
        assert(reloaded.assistant.cloud_api_key == "test-key");
        // Custom OpenAI-compatible providers (Groq, OpenRouter, Ollama, custom base URL + /models)
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"groq","cloudApiKey":"Bearer gsk_test123","cloudModel":"llama-3.3-70b-versatile"}})",patch));
        reloaded.from_json(patch);
        assert(reloaded.assistant.cloud_api_key == "gsk_test123");
        HttpClientRequest creq;
        assert(make_chat_request(reloaded.assistant, "привет", creq));
        assert(creq.url == "https://api.groq.com/openai/v1/chat/completions");
        assert(cloud_chat::models_endpoint("groq", "", "") == "https://api.groq.com/openai/v1/models");
        // The Gemini OpenAI-compatible endpoint uses the same restricted text-model set as REST.
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"gemini_openai","cloudApiKey":"test-gemini","cloudModel":"gemini-unlisted-pro"}})",patch));
        reloaded.from_json(patch);
        assert(reloaded.assistant.cloud_model == "gemini-3.6-flash");
        assert(make_chat_request(reloaded.assistant, "привет", creq));
        assert(creq.url == "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions");
        assert(creq.headers.at("Authorization") == "Bearer test-gemini");
        json::Value gemini_body;
        assert(json::Parser::parse(creq.body, gemini_body));
        assert(gemini_body.get("model")->as_str() == "gemini-3.6-flash");
        assert(!gemini_body.get("tools") && !gemini_body.get("googleSearch"));
        assert(cloud_chat::model("gemini_openai", "models/gemini-3.5-flash-lite") == "gemini-3.5-flash-lite");
        assert(cloud_chat::model("groq", "llama-3.3-70b-versatile") == "llama-3.3-70b-versatile");
        // Keyless LAN Ollama and SSRF loopback protection
        assert(json::Parser::parse(R"({"assistant":{"cloudProvider":"ollama","cloudBaseUrl":"http://192.168.1.50:11434/v1","cloudModel":"qwen2.5:7b"}})",patch));
        reloaded.from_json(patch);
        assert(reloaded.assistant.cloud_api_key.empty());
        assert(make_chat_request(reloaded.assistant, "привет", creq));
        assert(creq.url == "http://192.168.1.50:11434/v1/chat/completions" && !creq.headers.count("Authorization"));
        assert(cloud_chat::sanitize_base_url("http://127.0.0.1:8080/v1").empty());
        assert(cloud_chat::sanitize_base_url("http://localhost:11434/v1").empty());
    }
    // Voice video playback commands ("включи видео ...", "найди видео ...")
    {
        auto v1 = parse("алиса, включи видео про космос", "алиса");
        assert(v1.kind == Kind::Media && v1.media.command == QuickCommand::YouTube && v1.media.query == "про космос");
        auto v2 = parse("поставь ролик обзор станции на ютубе");
        assert(v2.kind == Kind::Media && v2.media.command == QuickCommand::YouTube && v2.media.query == "обзор станции");
        auto v3 = parse("найди видео котики");
        assert(v3.kind == Kind::Media && v3.media.command == QuickCommand::YouTubeSearch && v3.media.query == "котики");
        assert(extract_youtube_video_id("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=10s") == "dQw4w9WgXcQ");
        assert(extract_youtube_video_id("https://youtu.be/9bZkp7q19f0?si=abc") == "9bZkp7q19f0");
        assert(extract_youtube_video_id("{\"contents\":[{\"videoRenderer\":{\"videoId\":\"M7lc1UVf-VE\",\"title\":{}}}]}") == "M7lc1UVf-VE");
        assert(extract_youtube_video_id("not a youtube link").empty());
    }
    json::Value reply;
    assert(chat_answer(reply).empty());
    assert(json::Parser::parse(R"({"choices":[{"message":{"content":"Привет!"}}]})",reply));
    assert(chat_answer(reply) == "Привет!");
    assert(c.change_listener("create","Маша"));
    assert(c.assistant.memory_notes.empty() && c.to_json().dump(-1).find("note_only")==body.npos);
    assert(!c.change_listener("delete","Общий"));
    assert(!c.change_listener("create","Маша"));
    c.assistant.voice_name="Kore";
    c.assistant.memory_notes={"вторая заметка"};
    c.assistant.routing="hybrid";
    TestDirectory dir("local_commands_test");
    c.path=dir.path()+"/listener_test.json";
    assert(c.save());
    DaemonConfig d;
    d.path=c.path;
    bool ok=d.load();
    std::remove(c.path.c_str());
    assert(ok && d.assistant.listener=="Маша" && d.assistant.routing=="live");
    assert(d.change_listener("select","Общий") && d.assistant.memory_notes.at(0)=="note_only");
    assert(d.change_listener("select","Маша") && d.assistant.memory_notes.at(0)=="вторая заметка");
    assert(d.assistant.voice_name=="Kore");
    assert(d.change_listener("select","Общий") && d.change_listener("delete","Маша"));
    assert(!d.change_listener("select","Маша"));
}
