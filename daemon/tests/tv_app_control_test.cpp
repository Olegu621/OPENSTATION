#include "system/tv_app_control.hpp"
#include "system/station_helpers.hpp"
#include "hw/uinput_keys.hpp"
#include <cassert>
#include <algorithm>
#include <chrono>
#include <iostream>

namespace openstation {
using json::Value;
std::atomic<bool> g_stop{false};
namespace {
std::string pkg = "ru.kinopoisk.tv";
std::string focus = pkg + "/.Main", media, xml, typed;
std::vector<std::vector<std::string>> calls;
bool lose_focus = false, reject_play = false, change_activity = false;
bool reject_search = false, timeout_launch = false, change_during_media = false;
int sends = 0, screenshots = 0;
std::string after_tap, after_text, after_key;
bool launch_to_foreground = false;
int missing_after_input = 0;
std::chrono::steady_clock::time_point last_input;
void note_input() { last_input = std::chrono::steady_clock::now(); }
std::string node(const std::string& text, const std::string& extra = "", const std::string& bounds="[10,40][50,100]") {
    return "<node package=\"" + pkg + "\" enabled=\"true\" text=\"" + text +
           "\" bounds=\"" + bounds + "\" " + extra + "/>";
}
std::string screen(std::string contents) { return "<hierarchy>" + contents + "</hierarchy>"; }
std::string card(const std::string& children, const std::string& extra = "") {
    return "<node package=\"" + pkg + "\" clickable=\"true\" " + extra + ">" + children + "</node>";
}
std::string search_box(std::string text = {}) {
    return node(text,"class=\"androidx.leanback.widget.SearchEditText\" focused=\"true\" resource-id=\"ru.kinopoisk.tv:id/lb_search_text_editor\"");
}
Value app(const char* package) {
    auto item = Value::make_obj();
    item["package"] = Value::make_str(package);
    item["label"] = Value::make_str("Кинопоиск HD");
    return item;
}
}
UinputKeys::~UinputKeys() = default;
bool UinputKeys::send_android_action(const std::string& key) {
    note_input();
    calls.push_back({"key",key});
    if (!after_key.empty()) xml = after_key;
    return true;
}
bool is_valid_package_name(const std::string& p) { return !p.empty() && p.find('.') != std::string::npos; }
bool is_udp_port_bound(int port) { return port == 8085; }
void dispatch_remote_text(const std::string& s) {
    note_input();
    ++sends;
    typed = s;
    if (!after_text.empty()) xml = after_text;
}
std::string get_tv_media_summary() {
    if (change_during_media) focus = pkg + "/.Login";
    return media;
}
std::string get_tv_foreground_summary() { return focus; }
TvScreenCapture capture_tv_screen_for_assistant(int) { ++screenshots; return {}; }
ShellResult run_argv_with_timeout(const std::vector<std::string>& argv, int, size_t, int) {
    calls.push_back(argv);
    if (argv.front() == "/system/bin/uiautomator") {
        if (lose_focus) focus = "another.app/.Main";
        if (change_activity) focus = pkg + "/.Login";
        if (missing_after_input && sends > 0) {
            --missing_after_input;
            return {0,false,"ERROR: null root node"};
        }
        return {0,false,xml};
    }
    if (argv.front() == "/system/bin/am") {
        assert(argv[4] == "-p" && argv[5] == pkg);
        if (timeout_launch) return {-1,true,""};
        if (launch_to_foreground) focus = pkg + "/.Main";
        if (reject_search && argv[3].find("SEARCH") != std::string::npos) return {1,false,"Error"};
        if (reject_play && argv[3] == "android.media.action.MEDIA_PLAY_FROM_SEARCH")
            return {0,false,"Error: Activity not started, unable to resolve Intent"};
    }
    if (argv.front() == "/system/bin/input") {
        note_input();
        if (!after_tap.empty()) xml = after_tap;
    }
    return {0,false,""};
}
} // namespace openstation

int main() {
    using namespace openstation;
    using namespace openstation::tvapp;
    assert(rank("КиноПоиск",pkg,"KP") > 0);
    assert(rank("Кино Поиск",pkg,"Кинопоиск HD") > 0);
    assert(rank("ютуб","com.google.android.youtube.tv","YT") > 0);
    assert(rank("Кинопоиске","com.example.video","Кинопоиск ТВ") > 0);
    assert(rank("Ютубе","com.example.video","YouTube TV") > 0);
    assert(!rank("Кинопоиск","fake.kinopoiskfake.tv","Other"));
    assert(!music_app("Яндекс Кинопоиск") && music_app("Яндекс Музыка"));
    assert(!valid_text(" \n ") && !valid_key("power") && !valid_key("home"));
    assert(!started(0,"java.lang.SecurityException"));
    assert(playing(pkg+" [3]: Дюна, 2021",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна, null, null",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Дюна, 2021, фильм",pkg,"Дюна (2021)"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна, 2021, фильм"));
    assert(!playing(pkg+" [3]: Дюна, 2021, трейлер",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна, 2021, трейлер",pkg,"Дюна (2021)"));
    assert(!playing(pkg+" [3]: Дюна, null, Трейлер",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна (2021), 2 серия",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна, 1984, фильм",pkg,"Дюна (2021)"));
    assert(playing(pkg+" [3]: Дюна (2021), null, null",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна (1984)",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна, 2021, бонус",pkg,"Дюна 2021 года"));
    assert(!playing(pkg+" [3]: Дюна, 2021, 2",pkg,"Дюна"));
    assert(playing(pkg+" [3]: Метод, сезон 2, серия 3",pkg,"Метод 2 сезон 3 серия"));
    assert(playing(pkg+" [3]: Метод, S02E03, null",pkg,"Метод сезон 2 серия 3"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 13",pkg,"Метод 2 сезон 3 серия"));
    assert(!playing(pkg+" [3]: Метод, сезон 1, серия 3",pkg,"Метод S02E03"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 3",pkg,"Метод"));
    assert(!playing(pkg+" [3]: Метод, сезон 2, серия 3, трейлер",pkg,"Метод S02E03"));
    assert(!playing(pkg+" [3]: Такси 2, 2000, фильм",pkg,"Такси"));
    assert(playing(pkg+" [3]: Такси 2, 2000, фильм",pkg,"Такси 2 2000 года"));
    assert(!playing(pkg+" [3]: Бегущий по лезвию 2049",pkg,"Бегущий по лезвию"));
    assert(!playing(pkg+" [3]: Дюна, часть 2",pkg,"Дюна"));
    assert(!playing(pkg+" [2]: Дюна",pkg,"Дюна"));
    assert(!playing(pkg+" [3]: Дюна 2",pkg,"Дюна"));
    assert(!playing("other.tv [3]: Дюна",pkg,"Дюна"));
    assert(!read_screen(screen(node("Дюна")), "other.tv").unique("Дюна"));
    assert(!read_screen(screen(node("Дюна")+node("Дюна","","[0,0][100,120]")),pkg).unique("Дюна"));
    assert(read_screen(screen(node("A &amp; B")),pkg).unique("A & B"));
    assert(!read_screen(screen(node("Купить")),pkg).unique("Купить"));
    assert(!read_screen(screen(node("Смотреть","content-desc=\"Оплатить 99 ₽\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(node("Войти")),pkg).unique("Войти"));
    assert(!read_screen(screen(node("Выбрать","","[]")),pkg).unique("Выбрать"));
    const auto dune = node("","content-desc=\"Дюна, 2021, фильм\"");
    const auto remake = node("Дюна (1984)","","[5,90][99,190]");
    assert(read_screen(screen(dune),pkg).unique("Дюна"));
    assert(!read_screen(screen(dune + remake),pkg).unique("Дюна"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна (1984)"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна (2021)"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна 2021"));
    assert(read_screen(screen(dune + remake),pkg).unique("Дюна, 1984, фильм"));
    assert(!read_screen(screen(dune + remake),pkg).unique("Дюна (2024)"));
    const auto trailer = node("Дюна","content-desc=\"Дюна, 2021, трейлер\"");
    assert(!read_screen(screen(trailer),pkg).unique("Дюна"));
    assert(!read_screen(screen(trailer),pkg).unique("Дюна (2021)"));
    assert(!read_screen(screen(card(search_box("Дюна"),"enabled=\"false\"")),pkg).has_query("Дюна"));
    assert(read_screen(screen(dune+remake),pkg).unique("Дюна 2021 года"));
    assert(!read_screen(screen(node("Дюна","content-desc=\"Дюна, трейлер\"")),pkg).unique("Дюна"));
    assert(!read_screen(screen(node("Дюна, трейлер","content-desc=\"Дюна\"")),pkg).unique("Дюна"));
    const auto episodes = read_screen(screen(node("Серия 3")+node("13 серия","","[60,90][100,150]")),pkg);
    assert(episodes.unique("3 серию") && episodes.unique("3 серию")->x == 30);
    assert(episodes.unique("эпизод 13") && episodes.unique("эпизод 13")->x == 80);
    assert(!episodes.unique("3") && !episodes.unique("сезон 3") && !episodes.unique("серия 1"));
    assert(!read_screen(screen(node("Метод","content-desc=\"Метод S01E03\"")),pkg).unique("Метод"));
    assert(!read_screen(screen(node("Дюна, часть 2")),pkg).unique("Дюна"));
    assert(!read_screen(screen(node("Дюна 2")),pkg).unique("Дюна"));
    assert(!read_screen(screen(card(node("Смотреть"),"enabled=\"false\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть"),"content-desc=\"Купить\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть")+node("399 ₽"))),pkg).unique("Смотреть"));
    assert(!read_screen(screen(card(node("Смотреть"),"resource-id=\"tv:id/btn_pay\"")),pkg).unique("Смотреть"));
    assert(read_screen(screen(card(node("499 ₽")) + card(node("Смотреть"))),pkg).unique("Смотреть"));
    assert(read_screen(screen(node("","clickable=\"true\" resource-id=\"tv:id/search_button\"")),pkg).unique("Поиск"));
    assert(!read_screen(screen(node("","clickable=\"true\" resource-id=\"tv:id/search_history\"")),pkg).unique("Поиск"));
    assert(!read_screen(screen(node("Смотреть","visible-to-user=\"false\"")),pkg).unique("Смотреть"));
    assert(!read_screen(screen(search_box()+search_box()),pkg).focused());
    assert(!read_screen("<hierarchy>"+node("Смотреть"),pkg).readable);
    UinputKeys remote;
    auto args = Value::make_obj(), apps = Value::make_arr();
    args["app"] = Value::make_str("Кинопоиск");
    apps.push(app(pkg.c_str()));
    std::atomic<bool> abort{false};
    auto step = [&](const char* action, const char* text) {
        calls.clear();
        args["action"] = Value::make_str(action);
        args["query"] = Value::make_str(text);
        auto result = execute(args,apps,remote,&abort);
        assert(!result.get("stopSession"));
        return result;
    };
    xml = screen(node("Дюна"));
    auto opened = step("open","");
    assert(opened.get("ok")->as_bool() && opened.get("visibleLabels")->arr_val.size() == 1);
    timeout_launch = true;
    assert(!step("play","Дюна").get("ok")->as_bool() && calls.size() == 1);
    timeout_launch = false;
    media = pkg+" [3]: Дюна, 2021";
    auto r = step("play","Дюна (2021)");
    assert(r.get("playbackVerified")->as_bool() && calls.size() == 1);
    change_during_media = true;
    r = step("play","Дюна");
    assert(!r.get("ok")->as_bool() && !r.get("playbackVerified"));
    focus = pkg + "/.Main";
    r = step("inspect","");
    assert(!r.get("ok")->as_bool() && !r.get("visibleLabels") && !r.get("media"));
    focus = pkg + "/.Main";
    change_during_media = false;
    r = step("search","Дюна");
    assert(r.get("screenReadable")->as_bool() && !r.get("playbackVerified")->as_bool());
    reject_play = true;
    r = step("play","Дюна");
    assert(r.get("screenReadable")->as_bool() && !r.get("textVerified")->as_bool());
    media.clear();
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    assert(calls[0][3] == "android.media.action.MEDIA_PLAY_FROM_SEARCH");
    assert(calls[1][3] == "android.intent.action.SEARCH" && calls[1].back() == "Дюна");
    args["title"] = Value::make_str("Дюна");
    r = step("select","дюна");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"/system/bin/input","tap","30","70"}));
    xml = screen(card(node("Дюна"),"enabled=\"true\" focused=\"true\""));
    r = step("select","Дюна");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"key","center"}));
    media = pkg+" [3]: Дюна, 2021";
    assert(step("inspect","").get("playbackVerified")->as_bool());
    media.clear();
    xml = screen(node("","class=\"android.widget.EditText\" focused=\"true\""));
    assert(!step("type","Дюна").get("ok")->as_bool() && typed.empty());
    xml = screen(search_box());
    r = step("type","Дюна");
    assert(r.get("ok")->as_bool() && typed == "Дюна" && !r.get("textVerified")->as_bool());
    reject_search = true;
    xml = screen(node("Поиск"));
    after_tap = screen(search_box());
    after_text = screen(search_box("Дюна")+dune);
    r = step("play","Дюна");
    assert(r.get("ok")->as_bool() && sends == 2 && r.get("textVerified")->as_bool());
    assert(!r.get("playbackVerified")->as_bool());
    r = step("type","Дюна");
    assert(sends == 2 && r.get("stage")->as_str() == "already_entered");
    after_tap.clear();
    after_text.clear();
    xml = screen(node("Рекомендации"));
    r = step("search","Дюна");
    assert(!r.get("ok")->as_bool() && !r.get("textVerified")->as_bool());
    assert(r.get("visibleLabels")->arr_val.size() == 1 && sends == 2);
    reject_search = false;
    xml = screen(node("Дюна","class=\"android.widget.EditText\" focused=\"true\" resource-id=\"ru.kinopoisk.tv:id/search\""));
    args["key"] = Value::make_str("center");
    assert(!step("key","Другой фильм").get("ok")->as_bool());
    assert(step("key","Дюна").get("ok")->as_bool());
    assert(!step("type","Дюна 2").get("ok")->as_bool());
    xml = screen(node("Дюна","focused=\"true\" content-desc=\"Дюна, 2021, фильм\"")+remake);
    r = step("inspect","");
    assert(r.get("visibleLabels")->arr_val[0].as_str() == "Дюна, 2021, фильм");
    assert(!step("key","").get("ok")->as_bool() && calls.size() == 1);
    assert(!step("key","Дюна").get("ok")->as_bool() && calls.size() == 1);
    r = step("key","Дюна 2021 года");
    assert(r.get("ok")->as_bool() && calls[1] == (std::vector<std::string>{"key","center"}));
    xml = screen(node("Метод, S01E03")+node("Метод, S02E03","","[60,90][100,150]"));
    args["title"] = Value::make_str("Метод 2 сезон 3 серия");
    media = pkg+" [3]: Метод, сезон 2, серия 3";
    r = step("select","Метод сезон 2 серия 3");
    assert(r.get("playbackVerified")->as_bool() && calls[1] == (std::vector<std::string>{"/system/bin/input","tap","80","120"}));
    xml = screen(node("Поиск","focused=\"true\""));
    r = step("select","Поиск");
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    media.clear();
    xml = screen(node("Смотреть","focused=\"true\"")+node("Ещё","focused=\"true\""));
    assert(!step("select","Смотреть").get("ok")->as_bool() && calls.size() == 1);
    xml = screen(node("Трейлер","focused=\"true\""));
    assert(!step("key","Смотреть").get("ok")->as_bool());
    xml = screen(card(node("Смотреть","focused=\"true\"")+node("Оформить подписку")));
    assert(!step("key","Смотреть").get("ok")->as_bool());
    r = step("select","Смотреть");
    assert(!r.get("ok")->as_bool() && r.get("userActionRequired")->as_bool());
    xml = screen(node("Введите код из СМС")+node("1234","class=\"android.widget.EditText\" focused=\"true\""));
    args["image"] = Value::make_bool(true);
    r = step("inspect","");
    assert(!r.get("ok")->as_bool() && r.get("userActionRequired")->as_bool());
    assert(!screenshots && r.dump(-1).find("1234") == std::string::npos);
    xml = screen(node("","class=\"android.widget.EditText\" focused=\"true\" resource-id=\"tv:id/otp_field\""));
    assert(!step("type","Дюна").get("ok")->as_bool() && sends == 2);
    xml = screen(node("secret","focused=\"true\" password=\"true\""));
    r = step("type","123");
    assert(!r.get("ok")->as_bool() && typed == "Дюна" && r.dump(-1).find("secret") == std::string::npos);
    xml = screen(node("Дюна"));
    change_activity = true;
    assert(!step("select","Дюна").get("ok")->as_bool() && calls.size() == 1);
    focus = pkg + "/.Main";
    change_activity = false;
    lose_focus = true;
    assert(!step("select","Дюна").get("ok")->as_bool() && calls.size() == 1);
    args["key"] = Value::make_str("right");
    assert(!step("key","").get("ok")->as_bool() && calls.empty());
    abort = true;
    assert(!step("play","Дюна").get("ok")->as_bool() && calls.empty());
    abort = false;
    apps.push(app("ru.kinopoisk.other"));
    r = step("play","Дюна");
    assert(!r.get("ok")->as_bool() && r.get("candidates")->arr_val.size() == 2 && calls.empty());
    // Fully local, staged TV app. The command gate and UI parser are real.
    // The stubs above are the only Activity, keyboard and media-session transports.
    pkg = "com.google.android.youtube.tv";
    const std::string video = "OpenStation Max прошивка";
    const std::string query = "openstation max прошивка";
    auto tv = [&](const std::string& children) {
        return screen("<node enabled=\"true\" package=\"" + pkg +
                      "\" bounds=\"[0,0][1920,1080]\">" + children + "</node>");
    };
    auto editor = [&](const std::string& text) {
        return node(text,"class=\"android.widget.EditText\" focused=\"true\" "
                         "resource-id=\"com.google.android.youtube.tv:id/search\"","[800,100][900,165]");
    };
    apps = Value::make_arr();
    auto yt = app(pkg.c_str());
    yt["label"] = Value::make_str("YouTube");
    apps.push(yt);
    args = Value::make_obj();
    args["app"] = Value::make_str("YouTube");
    args["title"] = Value::make_str(video);
    args["key"] = Value::make_str("center");
    focus = "org.example.other/.Home";
    media.clear();
    typed.clear();
    sends = 0;
    lose_focus = false;
    launch_to_foreground = true;
    xml = tv(node("Поиск"));
    std::vector<Value> events;
    std::chrono::steady_clock::time_point announced;
    bool navigate_away = false;
    auto cue = [&](const Value& packet) {
        const auto phase = agent_action::get(packet,"phase");
        assert(packet.dump().find("прошивка") == std::string::npos);
        if (phase == "start") {
            announced = std::chrono::steady_clock::now();
            if (navigate_away) focus = pkg + "/.Login";
        } else if (phase == "done") {
            assert(last_input - announced >= std::chrono::milliseconds(300));
        }
        events.push_back(packet);
        return true;
    };
    auto run = [&](const std::string& action, const std::string& value) {
        calls.clear();
        args["action"] = Value::make_str(action);
        args["query"] = Value::make_str(value);
        return execute(args,apps,remote,&abort,cue);
    };
    r = run("open","");
    assert(r.get("ok")->as_bool() && calls.front()[0] == "/system/bin/am");
    assert(r.get("visibleLabels")->arr_val[0].as_str() == "Поиск");
    after_tap = tv(editor(""));
    r = run("select","Поиск");
    assert(r.get("ok")->as_bool() && r.get("editable")->as_bool());
    assert(calls[1] == (std::vector<std::string>{"/system/bin/input","tap","30","70"}));
    after_text = tv(editor(query));
    missing_after_input = 2;
    r = run("type",query);
    assert(!missing_after_input && calls.size() == 4);
    assert(r.get("ok")->as_bool() && r.get("textVerified")->as_bool());
    assert(typed == query && sends == 1);
    after_key = tv(node(video,"","[700,280][1610,560]"));
    r = run("key",query);
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    assert(calls[1] == (std::vector<std::string>{"key","center"}));
    assert(r.get("visibleLabels")->arr_val[0].as_str() == video);
    after_tap = tv(node("Пауза"));
    media = pkg + " [2]: " + video;
    r = run("select",video);
    assert(r.get("ok")->as_bool() && !r.get("playbackVerified")->as_bool());
    assert(calls[1] == (std::vector<std::string>{"/system/bin/input","tap","1155","420"}));
    media = pkg + " [3]: " + video;
    r = run("inspect","");
    assert(r.get("playbackVerified")->as_bool());
    assert(events.size() == 8);
    for (size_t n = 0; n < events.size(); n += 2) {
        assert(agent_action::get(events[n],"phase") == "start");
        assert(agent_action::get(events[n+1],"phase") == "done");
        assert(events[n].get("id")->as_i64() == events[n+1].get("id")->as_i64());
        assert(events[n].get("x") && events[n].get("y"));
    }
    assert(agent_action::get(events[2],"tool") == "type_text");
    assert(agent_action::get(events[4],"key") == "OK");
    assert(events[6].get("x")->as_double() == 1155.0/1920.0);
    assert(events[6].get("y")->as_double() == 420.0/1080.0);
    // App stays installed but the activity changes *after* animation start.
    // No dispatch is allowed to land on that new window.
    navigate_away = true;
    for (const std::string action : {"type", "key", "select"}) {
        focus = pkg + "/.Main";
        xml = action == "select" ? tv(node(video)) : tv(editor(action == "key" ? query : ""));
        const auto count = events.size();
        r = run(action, action == "select" ? video : query);
        assert(!r.get("ok")->as_bool() && sends == 1 && calls.size() == 1);
        assert(events.size() == count+2 && agent_action::get(events.back(),"phase") == "error");
    }
    std::cout << "YouTube staged actions, media verification and foreground changes OK\n";
    std::cout << "TV app control OK\n";
}
