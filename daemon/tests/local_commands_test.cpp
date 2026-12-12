#include "assistant/local_commands.hpp"
#include <cassert>
#include <cstdio>
#include <unistd.h>

int main() {
    using namespace openstation;
    using namespace openstation::local_voice;
    const auto timer = parse("алиса, поставь таймер на пять минут!", "алиса");
    assert(timer.kind == Kind::Timer && timer.number == 300);
    assert(parse("таймер на 25 часов").kind == Kind::Invalid);
    assert(parse("таймер на ноль секунд").kind == Kind::Invalid);
    assert(parse("сколько осталось на таймере").kind == Kind::Remaining);
    assert(parse("отмени таймер").kind == Kind::CancelTimer);
    assert(parse("громкость двадцать пять процентов").number == 25);
    assert(parse("громкость 0%").kind == Kind::Volume);
    assert(parse("громкость сто").number == 100);
    assert(parse("громкость 101").kind == Kind::Invalid);
    assert(parse("выключи лампу").kind == Kind::ZigbeeOff);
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
    const auto body = pc_request(c.assistant,"привет").dump(-1);
    assert(body.find("test_model") != body.npos && body.find("привет") != body.npos);
    assert(body.find("note_only") == body.npos && body.find("private_key") == body.npos);
    json::Value reply;
    assert(pc_answer(reply).empty());
    assert(json::Parser::parse(R"({"choices":[{"message":{"content":"Привет!"}}]})",reply));
    assert(pc_answer(reply) == "Привет!");
    assert(c.change_listener("create","Маша"));
    assert(c.assistant.memory_notes.empty() && c.to_json().dump(-1).find("note_only")==body.npos);
    assert(!c.change_listener("delete","Общий"));
    assert(!c.change_listener("create","Маша"));
    c.assistant.voice_name="Kore";
    c.assistant.memory_notes={"вторая заметка"};
    c.assistant.routing="offline";
    c.path="listener_test_"+std::to_string(getpid())+".json";
    assert(c.save());
    DaemonConfig d;
    d.path=c.path;
    bool ok=d.load();
    std::remove(c.path.c_str());
    assert(ok && d.assistant.listener=="Маша" && d.assistant.routing=="offline");
    assert(d.change_listener("select","Общий") && d.assistant.memory_notes.at(0)=="note_only");
    assert(d.change_listener("select","Маша") && d.assistant.memory_notes.at(0)=="вторая заметка");
    assert(d.assistant.voice_name=="Kore");
    assert(d.change_listener("select","Общий") && d.change_listener("delete","Маша"));
    assert(!d.change_listener("select","Маша"));
}
