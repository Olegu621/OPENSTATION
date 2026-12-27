#include "system/tv_app_control.hpp"
#include "system/station_helpers.hpp"
#include "hw/uinput_keys.hpp"
#include <chrono>
#include <mutex>
#include <thread>

namespace openstation::tvapp {
using json::Value;
using namespace std::chrono_literals;

namespace {
std::string field(const Value& obj, const char* name) {
    auto* v = obj.get(name);
    return v ? v->as_str() : "";
}

struct Step {
    UinputKeys& remote;
    const std::atomic<bool>* abort;
    const std::string pkg;
    const agent_action::Sink& display;
    int width = 0, height = 0;
    // Leave room for returning the tool response before the 20 s session deadline.
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + 17s;
    std::string inspected_window{};
    bool launch_timeout = false;
    bool cancelled() const {
        return g_stop.load() || (abort && abort->load()) || std::chrono::steady_clock::now() >= deadline;
    }
    std::string window() const {
        if (cancelled()) return {};
        const auto token = get_tv_foreground_summary();
        if (cancelled() || token.rfind(pkg + "/",0) != 0) return {};
        return token;
    }
    bool foreground() const { return !window().empty(); }
    bool unchanged() const { return !inspected_window.empty() && window() == inspected_window; }
    bool wait_focus() const {
        for (int i=0; i<10 && !cancelled(); ++i) {
            if (foreground()) return true;
            std::this_thread::sleep_for(180ms);
        }
        return false;
    }
    bool start(const std::string& action, const std::string& query = {}, const std::string& category = {}) {
        if (cancelled() || launch_timeout) return false;
        std::vector<std::string> argv{"/system/bin/am","start","-a",action,"-p",pkg};
        if (!category.empty()) argv.insert(argv.end(),{"-c",category});
        if (!query.empty()) argv.insert(argv.end(),{"--es","query",query});
        const auto r = run_argv_with_timeout(argv,2,2048);
        // A timed-out activity start can still complete on the Android side.
        // Do not race it with a second launch or a tap in the previous activity.
        launch_timeout = r.timed_out;
        return !launch_timeout && started(r.exit_code,r.output);
    }
    bool open() {
        return !launch_timeout && (foreground() ||
                start("android.intent.action.MAIN",{},"android.intent.category.LEANBACK_LAUNCHER") ||
                start("android.intent.action.MAIN",{},"android.intent.category.LAUNCHER")) && wait_focus();
    }
    Screen inspect() {
        inspected_window = window();
        if (inspected_window.empty()) return {};
        // Pipe the XML directly. Do not leave app data in a file on shared storage.
        // The keyboard may publish an empty hierarchy while it commits text.
        // Retry only the read in the very same window, never the input itself.
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (attempt) {
                std::this_thread::sleep_for(110ms * attempt);
                if (!unchanged()) return {};
            }
            const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining < 2) return {};
            const auto r = run_argv_with_timeout({"/system/bin/uiautomator","dump","--compressed",
                                                 "/proc/self/fd/1"},std::min(5,int(remaining)),384*1024);
            if (r.exit_code || r.timed_out || !unchanged()) return {};
            if (r.output.find("</hierarchy>") == std::string::npos) {
                // UiTestAutomationBridge may return null repeatedly while the IME has focus.
                // A truncated large tree will not fit on a subsequent attempt either.
                if (r.output.size() >= 384*1024 || (attempt > 0 &&
                    r.output.find("null root node") == std::string::npos)) return {};
                continue;
            }
            auto view = read_screen(r.output,pkg);
            width = view.width;
            height = view.height;
            return view;
        }
        return {};
    }
    // Coordinate the last part of the on-screen approach with the input event.
    // Wait only for a delivered cue. The user can change apps or cancel at any point.
    bool ready_after_cue(bool delivered) const {
        if (!delivered) return !cancelled();
        const auto until = std::chrono::steady_clock::now() + 320ms;
        while (std::chrono::steady_clock::now() < until) {
            if (cancelled()) return false;
            std::this_thread::sleep_until(std::min(until, std::chrono::steady_clock::now() + 20ms));
        }
        return unchanged();
    }
    // Send only validated coordinates and key names. Never include a field
    // value, view text, window title, password or user query in the overlay.
    bool tap(const Item& item) const {
        if (!item.enabled || item.blocked() || item.x < 0 || item.y < 0 || !unchanged()) return false;
        agent_action::Event touch(display, {"remote_control","SYSTEM","Нажать кнопку"});
        touch.target(item.x,item.y,width,height);
        if (!ready_after_cue(touch.start())) {
            touch.finish(false);
            return false;
        }
        const auto r = run_argv_with_timeout({"/system/bin/input","tap",
                        std::to_string(item.x),std::to_string(item.y)},2,512);
        const bool sent = r.exit_code == 0 && !r.timed_out;
        touch.finish(sent);
        return sent;
    }
    bool press(const std::string& key, const Item* item = nullptr) const {
        if (!valid_key(key) || !(key == "back" ? foreground() : unchanged())) return false;
        agent_action::Event press(display, {"remote_control","SYSTEM","Кнопка пульта"});
        if (item && key == "center" && item->enabled && !item->blocked())
            press.target(item->x,item->y,width,height);
        auto params = Value::make_obj();
        params["action"] = Value::make_str(key);
        const bool cue = press.start(params);
        if (key == "back" ? !foreground() : !ready_after_cue(cue)) {
            press.finish(false);
            return false;
        }
        const bool sent = remote.send_android_action(key);
        press.finish(sent);
        return sent;
    }
    bool enter_query(const Item& editor, const std::string& query) const {
        if (!editor.accepts_query() || !editor.empty_query() || !is_udp_port_bound(8085) || !unchanged()) return false;
        agent_action::Event typing(display, {"type_text","SEARCH","Ввести запрос"});
        typing.target(editor.x,editor.y,width,height);
        if (!ready_after_cue(typing.start())) {
            typing.finish(false);
            return false;
        }
        dispatch_remote_text(query);
        typing.finish(true);
        return true;
    }
};

void describe(Value& result, const Screen& screen) {
    Value labels = Value::make_arr();
    result["screenReadable"] = Value::make_bool(screen.readable);
    const auto* focus = screen.focused();
    for (const auto& i : screen.items) {
        const auto& text = i.display_label();
        if (&i == focus) {
            result["editable"] = Value::make_bool(i.accepts_query());
            result["protectedFocus"] = Value::make_bool(i.blocked());
            if (!i.editor && valid_text(text)) result["focused"] = Value::make_str(text);
        }
        if (!i.editor && i.enabled && labels.arr_val.size() < 36 && valid_text(text) && text.size() <= 150)
            labels.push(Value::make_str(text));
    }
    result["visibleLabels"] = std::move(labels);
}
} // namespace

Value execute(const Value& args, const Value& apps, UinputKeys& remote, const std::atomic<bool>* abort,
              const agent_action::Sink& display) {
    // Don't interleave a second app call with a pending UI read or selection.
    static std::mutex mu;
    std::unique_lock<std::mutex> lock(mu,std::try_to_lock);
    Value out = Value::make_obj();
    auto fail = [&](const char* reason) {
        out["ok"] = Value::make_bool(false);
        out["error"] = Value::make_str(reason);
        return out;
    };
    auto private_screen = [&]() {
        out["userActionRequired"] = Value::make_bool(true);
        return fail("private screen, user action required");
    };
    if (!lock.owns_lock()) return fail("app control busy");
    const auto action = field(args,"action"), name = field(args,"app"), query = field(args,"query");
    if (!is_step(action) || !valid_text(name)) return fail("specify an installed app");
    if ((action == "type" || action == "search" || action == "play" || action == "select") &&
        !valid_text(query)) return fail("specify a short query or exact visible label");
    int best = 0;
    std::vector<std::string> matches;
    for (const auto& app : apps.arr_val) {
        const auto package = field(app,"package");
        if (!is_valid_package_name(package)) continue;
        const int score = rank(name,package,field(app,"label"));
        if (!score || score < best) continue;
        if (score > best) { matches.clear(); best = score; }
        if (std::find(matches.begin(),matches.end(),package) == matches.end()) matches.push_back(package);
    }
    if (matches.empty()) return fail("app not found, use list");
    if (matches.size() != 1) {
        Value candidates = Value::make_arr();
        for (const auto& p : matches) candidates.push(Value::make_str(p));
        out["candidates"] = std::move(candidates);
        return fail("ambiguous app, ask user to choose");
    }
    Step step{remote,abort,matches.front(),display};
    const auto& pkg = step.pkg;
    out["package"] = Value::make_str(pkg);
    if (step.cancelled()) return fail("cancelled");
    const auto title = action == "play" ? query : field(args,"title");
    std::string stage = "inspected";
    bool check_playback = action == "inspect";
    if (action == "open") {
        if (!step.open()) return fail("app cannot be opened in foreground");
        stage = "app_opened";
    } else if (action == "play" || action == "search") {
        if (action == "play" && step.start("android.media.action.MEDIA_PLAY_FROM_SEARCH",query)) {
            stage = "play_requested";
            check_playback = true;
        } else if (step.start("android.intent.action.SEARCH",query) ||
                   step.start("android.intent.action.MEDIA_SEARCH",query)) {
            stage = "search_requested";
        } else {
            // Some Android TV apps expose only a Leanback launcher. Open the
            // app's own search control, never a global browser/search result.
            if (step.launch_timeout) return fail("launch timed out, inspect before retrying");
            if (!step.open()) return fail("app cannot be opened in foreground");
            const auto view = step.inspect();
            if (view.secret) return private_screen();
            const Item* button = view.unique("Поиск");
            if (!button) button = view.unique("Search");
            const auto* field = view.focused();
            if (view.has_query(query)) stage = "already_entered";
            else if (field && step.enter_query(*field, query)) stage = "text_sent";
            else if (button && step.tap(*button)) stage = "search_opened";
            else if (field && field->editor) stage = "field_focused";
            else stage = "app_opened";
        }
        if (!step.wait_focus()) return fail("target not in foreground");
    } else {
        if (!step.foreground()) return fail("target not in foreground");
        if (action == "key") {
            const auto key = field(args,"key");
            if (!valid_key(key)) return fail("invalid navigation key");
            Screen view;
            if (key != "back") {
                view = step.inspect();
                if (view.secret) return private_screen();
                if (!view.readable) return fail("cannot verify current app screen");
                const auto* i = view.focused();
                if (key == "center" && i && i->blocked()) return private_screen();
                if (key == "center" && (!i || !i->enabled ||
                    (i->editor && !(i->accepts_query() && !i->empty_query() &&
                                    valid_text(query) && normalize(query) == normalize(i->text))) ||
                    (!i->editor && (!valid_text(query) || view.unique(query) != i)) ||
                    (i->text.empty() && i->description.empty())))
                    return fail("unsafe or unidentified selection");
                check_playback = key == "center" && i && !i->editor && i->playback_target(title);
            }
            if (!step.press(key, view.focused())) return fail("key not sent");
            stage = "key_sent";
        } else if (action == "type" || action == "select") {
            const auto view = step.inspect();
            if (view.secret) return private_screen();
            if (action == "select") {
                const auto* i = view.unique(query);
                if (!i) {
                    if (view.protected_label(query)) return private_screen();
                    describe(out,view);
                    return fail("label missing or ambiguous, inspect or ask for clarification");
                }
                if (i->focused && view.focused() != i) return fail("ambiguous app focus");
                const bool sent = i->focused && !i->editor ? step.press("center",i) : step.tap(*i);
                if (!sent) return fail("selection not sent");
                stage = "selection_sent";
                check_playback = !i->editor && i->playback_target(title);
            } else {
                const auto* i = view.focused();
                if (!i || !i->accepts_query()) return fail("no focused search field");
                if (!i->empty_query() && normalize(i->text) == normalize(query)) stage = "already_entered";
                else if (!i->empty_query()) return fail("field already contains different text");
                else if (step.enter_query(*i,query)) stage = "text_sent";
                else return fail("cannot send text to station keyboard");
            }
        }
    }
    if (action != "inspect") std::this_thread::sleep_for(450ms);
    out["stage"] = Value::make_str(stage);
    // A media session can continue playing behind a search or navigation
    // screen. Only a direct playback intent can skip reading the screen.
    std::string media;
    bool verified = false;
    if (stage == "play_requested") {
        const auto window = step.window();
        if (window.empty()) return fail("target changed or cancelled");
        media = get_tv_media_summary();
        if (step.window() != window) return fail("target changed or cancelled");
        verified = playing(media,pkg,title);
    }
    if (!verified) {
        auto screen = step.inspect();
        if (screen.secret) return private_screen();
        // Only fill a verified search box in the requested app. Never type
        // twice if an intent populated the field or the IME is slow.
        if (stage == "search_opened" && std::chrono::steady_clock::now()+5s < step.deadline) {
            const auto* editor = screen.focused();
            if (editor && step.enter_query(*editor, query)) {
                stage = "text_sent";
                out["stage"] = Value::make_str(stage);
                std::this_thread::sleep_for(300ms);
                screen = step.inspect();
                if (screen.secret) return private_screen();
            }
        }
        media = get_tv_media_summary();
        if (!step.unchanged()) return fail("target changed or cancelled");
        verified = check_playback && playing(media,pkg,title);
        describe(out,screen);
        if (action == "play" || action == "search" || action == "type")
            out["textVerified"] = Value::make_bool(screen.has_query(query));
        if (action == "inspect" && args.get("image") && args.get("image")->as_bool() && !screen.items.empty()) {
            const auto cap = capture_tv_screen_for_assistant(640);
            if (!step.unchanged()) return fail("target changed or cancelled");
            if (cap.ok && cap.foreground_app == pkg && cap.focused_window == step.inspected_window) {
                out["__liveImageB64"] = Value::make_str(cap.jpeg_base64);
                out["__liveImageMime"] = Value::make_str("image/jpeg");
            }
        }
    }
    if (step.cancelled()) return fail("cancelled");
    if (media.rfind(pkg + " [",0) == 0 && media.size() < 400)
        out["media"] = Value::make_str(media);
    out["playbackVerified"] = Value::make_bool(verified);
    if ((action == "search" || action == "play") && (stage == "app_opened" || stage == "field_focused") &&
        !out.get("textVerified")->as_bool())
        return fail("search not submitted, inspect the app or select its search control");
    out["ok"] = Value::make_bool(true);
    return out;
}
} // namespace openstation::tvapp
