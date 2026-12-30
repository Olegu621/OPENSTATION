#include "net/intercom_logic.hpp"
#include "net/intercom_manager.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

int main() {
    using namespace openstation;

    // 1. Portable logic: folding, stemming, target normalization, broadcast, matching
    {
        assert(intercom_fold_lower("  Ёлка — ЗАЛ!  ") == "елка зал");
        assert(intercom_normalize_target("передай в комнату детскую") == "детскую");
        assert(intercom_normalize_target("на кухню") == "кухню");
        assert(intercom_normalize_target("в зал") == "зал");
        assert(intercom_is_broadcast_target("всем"));
        assert(intercom_is_broadcast_target("во все комнаты"));
        assert(!intercom_is_broadcast_target("в зал"));

        std::vector<IntercomPeer> peers;
        {
            IntercomPeer p;
            p.id = "p1";
            p.room = "Зал";
            p.aliases = "большая комната";
            p.ip = "192.168.0.25";
            p.online = true;
            peers.push_back(p);
        }
        {
            IntercomPeer p;
            p.id = "p2";
            p.room = "Детская";
            p.aliases = "комната сына, игровая";
            p.ip = "192.168.0.26";
            p.online = true;
            peers.push_back(p);
        }
        {
            IntercomPeer p;
            p.id = "p3";
            p.room = "Кухня";
            p.ip = "192.168.0.27";
            p.online = false;
            peers.push_back(p);
        }

        // Exact + preposition + declensions
        auto m_hall = intercom_match_peers(peers, "в зал");
        assert(m_hall.size() == 1 && m_hall[0].id == "p1");
        auto m_kids = intercom_match_peers(peers, "в детскую");
        assert(m_kids.size() == 1 && m_kids[0].id == "p2");
        auto m_alias = intercom_match_peers(peers, "в комнату сына");
        assert(m_alias.size() == 1 && m_alias[0].id == "p2");
        auto m_kitchen = intercom_match_peers(peers, "на кухню");
        assert(m_kitchen.size() == 1 && m_kitchen[0].id == "p3");
        // Synonym Зал <-> Гостиная
        auto m_syn = intercom_match_peers(peers, "в гостиную");
        assert(m_syn.size() == 1 && m_syn[0].id == "p1");
        // Broadcast prefers online peers
        auto m_all = intercom_match_peers(peers, "всем");
        assert(m_all.size() == 2);
        // Single peer auto-selects when target omitted
        auto m_single = intercom_match_peers({peers[0]}, "");
        assert(m_single.size() == 1 && m_single[0].id == "p1");

        // Speech phrasing
        assert(intercom_format_speech("Кухня", "идите есть", true) == "Сообщение с кухни: идите есть");
        assert(intercom_format_speech("Зал", "привет", true) == "Сообщение из зала: привет");
        assert(intercom_format_speech("Детская", "ок", true) == "Сообщение из детской: ок");
        assert(intercom_format_speech("Терраса", "ок", true) == "Сообщение из комнаты Терраса: ок");
        assert(intercom_format_speech("Кухня", "тихо", false) == "тихо");

        // Chime PCM bounds and zero endpoints
        const auto pcm = intercom_build_chime_pcm_48k();
        assert(pcm.size() == (7200 + 1200 + 12000) * 2);
        assert(pcm.front() == 0 && pcm.back() == 0);
        int max_abs = 0;
        for (int16_t s : pcm) max_abs = std::max(max_abs, std::abs(static_cast<int>(s)));
        assert(max_abs > 1000 && max_abs <= 12000);

        // Private LAN IP & PIN checks
        assert(intercom_is_private_lan_ipv4("192.168.0.25", false));
        assert(intercom_is_private_lan_ipv4("10.0.0.5", false));
        assert(intercom_is_private_lan_ipv4("172.16.0.1", false));
        assert(!intercom_is_private_lan_ipv4("172.32.0.1", false));
        assert(!intercom_is_private_lan_ipv4("8.8.8.8", false));
        assert(!intercom_is_private_lan_ipv4("127.0.0.1", false));
        assert(intercom_is_private_lan_ipv4("127.0.0.1", true));
        assert(intercom_pin_matches("", ""));
        assert(intercom_pin_matches("4242", "4242"));
        assert(!intercom_pin_matches("4242", "4243"));
    }

    // 2. IntercomManager send/receive with mocked HTTP, PIN, DND, deduplication, and playback queue
    {
        IntercomConfig cfg_a;
        cfg_a.enabled = true;
        cfg_a.room = "Кухня";
        cfg_a.pin = "7788";
        IntercomManualPeer mp;
        mp.room = "Зал";
        mp.aliases = "гостиная";
        mp.ip = "192.168.0.50";
        mp.port = 8080;
        cfg_a.manual_peers.push_back(mp);

        IntercomConfig cfg_b;
        cfg_b.enabled = true;
        cfg_b.room = "Зал";
        cfg_b.pin = "7788";
        cfg_b.accept_messages = true;
        cfg_b.play_chime = true;
        cfg_b.announce_sender = true;
        cfg_b.voice_mode = "assistant";

        std::mutex spy_mu;
        std::string spoken;
        std::string screen_banner;
        std::string ws_last_dir;
        std::string ws_last_from_id;

        IntercomHost hb;
        hb.get_config = [&]() { return cfg_b; };
        hb.get_device_hostname = []() { return std::string("station-hall"); };
        hb.get_platform = []() { return std::string("max"); };
        hb.get_firmware_version = []() { return std::string("2.0.35"); };
        hb.get_web_port = []() { return 8080; };
        hb.get_local_ip = []() { return std::string("192.168.0.50"); };
        hb.show_screen_text = [&](const std::string& txt, uint8_t, uint8_t, uint8_t, int) {
            std::lock_guard<std::mutex> lk(spy_mu);
            screen_banner = txt;
        };
        hb.speak_announcement = [&](const std::string& txt, const std::string&) {
            std::lock_guard<std::mutex> lk(spy_mu);
            spoken = txt;
            return true;
        };
        hb.broadcast_ws = [&](const std::string& ev, const json::Value& payload) {
            if (ev == "intercom_message") {
                std::lock_guard<std::mutex> lk(spy_mu);
                ws_last_dir = payload.get("direction")->as_str();
                if (const auto* id = payload.get("fromId")) ws_last_from_id = id->as_str();
            }
        };
        hb.self_id_override = "node-b";
        IntercomManager mgr_b(std::move(hb));

        std::string captured_url;
        IntercomHost ha;
        ha.get_config = [&]() { return cfg_a; };
        ha.get_device_hostname = []() { return std::string("station-kitchen"); };
        ha.get_platform = []() { return std::string("max"); };
        ha.get_firmware_version = []() { return std::string("2.0.35"); };
        ha.get_web_port = []() { return 8080; };
        ha.get_local_ip = []() { return std::string("192.168.0.25"); };
        ha.http_fn = [&](const HttpClientRequest& req) -> HttpClientResponse {
            captured_url = req.url;
            json::Value parsed;
            assert(json::Parser::parse(req.body, parsed));
            auto res = mgr_b.handle_receive(parsed);
            HttpClientResponse hr;
            hr.ok = true;
            hr.status_code = res.http_status;
            hr.body = res.body.dump(-1);
            return hr;
        };
        ha.self_id_override = "node-a";
        IntercomManager mgr_a(std::move(ha));

        auto send_ok = mgr_a.send_message("в гостиную", "Дети, пора обедать!");
        assert(captured_url == "http://192.168.0.50:8080/api/intercom/receive");
        assert(send_ok.http_status == 200);
        assert(send_ok.body.get("ok")->as_bool(false));
        assert(send_ok.body.get("delivered")->arr_val.size() == 1);
        assert(send_ok.body.get("stopSession")->as_bool(false));
        assert(mgr_a.get_status_json().get("history")->arr_val.size() == 1);
        assert(mgr_b.get_status_json().get("history")->arr_val.size() == 1);
        {
            std::lock_guard<std::mutex> lk(spy_mu);
            assert(ws_last_dir == "in");
        }

        // Wrong PIN rejected (403)
        cfg_a.pin = "0000";
        auto bad_pin = mgr_a.send_message("в зал", "тест");
        assert(!bad_pin.body.get("ok")->as_bool(true));
        assert(bad_pin.body.get("failed")->arr_val[0].get("error")->as_str().find("PIN") != std::string::npos);

        // DND mode rejected (409)
        cfg_a.pin = "7788";
        cfg_b.accept_messages = false;
        auto dnd_res = mgr_a.send_message("в зал", "тихий час");
        assert(!dnd_res.body.get("ok")->as_bool(true));
        assert(dnd_res.body.get("failed")->arr_val[0].get("error")->as_str().find("принимает") != std::string::npos);

        // Disabled room rejected (409) and deduplication check
        cfg_b.accept_messages = true;
        json::Value dup_body = json::Value::make_obj();
        dup_body["fromRoom"] = json::Value::make_str("Кухня");
        dup_body["text"] = json::Value::make_str("повтор");
        dup_body["msgId"] = json::Value::make_str("idemp-1");
        dup_body["pin"] = json::Value::make_str("7788");
        auto r1 = mgr_b.handle_receive(dup_body);
        assert(r1.http_status == 200 && !r1.body.get("deduplicated")->as_bool(true));
        auto r2 = mgr_b.handle_receive(dup_body);
        assert(r2.http_status == 200 && r2.body.get("deduplicated")->as_bool(false));

        // A non-broadcast must not fan out, even when two names tie for best match.
        cfg_a.manual_peers.front().room = "Спальня родителей";
        mp.ip = "192.168.0.51";
        mp.room = "Спальня детей";
        cfg_a.manual_peers.push_back(mp);
        captured_url.clear();
        assert(mgr_a.send_message("в спальню", "личное").http_status == 409);
        assert(captured_url.empty());
        assert(mgr_a.send_message("peer:manual-192.168.0.51", "привет").http_status == 200);
        assert(captured_url == "http://192.168.0.51:8080/api/intercom/receive");
        assert(mgr_a.send_message("всем", "обед").body.get("delivered")->arr_val.size() == 2);
        assert(mgr_a.send_message("всем", std::string(601, 'a')).http_status == 400);
        assert(mgr_b.get_status_json().get("history")->arr_val.front().get("fromId")->as_str() == "node-a");
        assert(ws_last_from_id == "node-a");
        for (const std::string& bad : {std::string("OK"), std::string("{}"), std::string("{\"ok\":false}"),
                                       std::string("{\"ok\":1}"), std::string("{\"ok\":\"true\"}")}) {
            IntercomHost invalid;
            invalid.get_config = [&]() { return cfg_a; };
            invalid.http_fn = [&](const HttpClientRequest&) {
                HttpClientResponse resp;
                resp.ok = true;
                resp.status_code = 200;
                resp.body = bad;
                return resp;
            };
            IntercomManager other(std::move(invalid));
            assert(other.send_message("в спальню детей", "проверка").http_status == 502);
        }

        IntercomHost cancellable;
        IntercomManager* sender = nullptr;
        int posted = 0;
        cancellable.get_config = [&]() { return cfg_a; };
        cancellable.http_fn = [&](const HttpClientRequest& req) {
            ++posted;
            cfg_a.enabled = false;
            sender->update_config(cfg_a);
            cfg_a.enabled = true;
            sender->update_config(cfg_a);
            assert(req.abort_req && req.abort_req->load());
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = "{\"ok\":true}";
            return resp;
        };
        IntercomManager cancel_mgr(std::move(cancellable));
        sender = &cancel_mgr;
        auto partial = cancel_mgr.send_message("всем", "объявление");
        assert(posted == 1 && partial.body.get("partial")->as_bool(false));
        assert(partial.body.get("failed")->arr_val.size() == 1);
    }

    // A full queue must reject a new message without acknowledging its ID or dropping an older item.
    {
        IntercomManager receiver;
        IntercomConfig cfg;
        receiver.update_config(cfg);
        json::Value msg = json::Value::make_obj();
        msg["text"] = json::Value::make_str("disabled");
        assert(receiver.handle_receive(msg).http_status == 409);
        cfg.enabled = true;
        receiver.update_config(cfg);
        msg["text"] = json::Value::make_str(std::string(599, 'a') + "я");
        assert(receiver.handle_receive(msg).http_status == 400);
        msg["text"] = json::Value::make_str(std::string(598, 'a') + "я");
        for (int i = 0; i < 8; ++i) {
            msg["msgId"] = json::Value::make_str(std::to_string(i));
            assert(receiver.handle_receive(msg).http_status == 200);
        }
        assert(receiver.handle_receive(msg).body.get("deduplicated")->as_bool(false));
        msg["msgId"] = json::Value::make_str("retry");
        assert(receiver.handle_receive(msg).http_status == 429);
        assert(receiver.handle_receive(msg).http_status == 429);
        assert(receiver.get_status_json().get("history")->arr_val.size() == 8);
        cfg.accept_messages = false;
        receiver.update_config(cfg);
        assert(receiver.handle_receive(msg).http_status == 409);
        cfg.accept_messages = true;
        receiver.update_config(cfg);
        auto retry = receiver.handle_receive(msg);
        assert(retry.http_status == 200 && !retry.body.get("deduplicated")->as_bool(true));
        receiver.stop();
        assert(receiver.handle_receive(msg).http_status == 409);
    }

    // 3. Real UDP loopback discovery + playback worker execution on two IntercomManager instances
    {
        IntercomConfig cfg1;
        cfg1.enabled = true;
        cfg1.room = "Спальня";
        cfg1.discovery_port = 18722;

        IntercomConfig cfg2;
        cfg2.enabled = true;
        cfg2.room = "Детская";
        cfg2.discovery_port = 18722;
        cfg2.play_chime = false;

        std::mutex pmu;
        std::string played_speech;
        std::condition_variable speech_ready;
        std::vector<std::string> spoken_lines;
        IntercomHost h1;
        h1.get_config = [&]() { return cfg1; };
        h1.get_device_hostname = []() { return std::string("st1"); };
        h1.get_platform = []() { return std::string("max"); };
        h1.get_firmware_version = []() { return std::string("2.0.35"); };
        h1.get_web_port = []() { return 18081; };
        h1.get_local_ip = []() { return std::string("127.0.0.2"); };
        h1.allow_loopback_for_test = true;
        h1.self_id_override = "udp-node-1";
        h1.bind_ip_override = "127.0.0.2";
        IntercomManager node1(std::move(h1));

        IntercomHost h2;
        IntercomManager* receiving_node = nullptr;
        h2.get_config = [&]() { return cfg2; };
        h2.get_device_hostname = []() { return std::string("st2"); };
        h2.get_platform = []() { return std::string("midi"); };
        h2.get_firmware_version = []() { return std::string("2.0.35"); };
        h2.get_web_port = []() { return 18082; };
        h2.get_local_ip = []() { return std::string("127.0.0.3"); };
        h2.show_screen_text = [&](const std::string& banner, uint8_t, uint8_t, uint8_t, int) {
            if (banner != "старое") return;
            // Enter and immediately leave DND while the first item is out of
            // the queue and another is pending. Neither should reach speech.
            json::Value pending = json::Value::make_obj();
            pending["text"] = json::Value::make_str("в очереди");
            assert(receiving_node->handle_receive(pending).http_status == 200);
            auto dnd = cfg2;
            dnd.accept_messages = false;
            receiving_node->update_config(dnd);
            assert(receiving_node->handle_receive(pending).http_status == 409);
            receiving_node->update_config(cfg2);
            pending["text"] = json::Value::make_str("новое");
            assert(receiving_node->handle_receive(pending).http_status == 200);
        };
        h2.speak_announcement = [&](const std::string& txt, const std::string&) {
            std::lock_guard<std::mutex> lk(pmu);
            played_speech = txt;
            spoken_lines.push_back(txt);
            speech_ready.notify_all();
            return true;
        };
        h2.allow_loopback_for_test = true;
        h2.self_id_override = "udp-node-2";
        h2.bind_ip_override = "127.0.0.3";
        IntercomManager node2(std::move(h2));
        receiving_node = &node2;

        assert(node1.start());
        assert(node2.start());
        node1.trigger_scan(true);

        bool found = false;
        for (int i = 0; i < 20; ++i) {
            auto peers = node1.list_peers();
            for (const auto& p : peers) {
                if (p.id == "udp-node-2" && p.room == "Детская") found = true;
            }
            if (found) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        assert(found);

        json::Value inc = json::Value::make_obj();
        inc["fromRoom"] = json::Value::make_str("Спальня");
        inc["text"] = json::Value::make_str("пора спать");
        auto rx = node2.handle_receive(inc);
        assert(rx.http_status == 200);
        {
            std::unique_lock<std::mutex> lk(pmu);
            assert(speech_ready.wait_for(lk, std::chrono::seconds(2), [&] { return !played_speech.empty(); }));
            assert(played_speech == "Сообщение из спальни: пора спать");
        }

        inc = json::Value::make_obj();
        inc["text"] = json::Value::make_str("старое");
        assert(node2.handle_receive(inc).http_status == 200);
        {
            std::unique_lock<std::mutex> lk(pmu);
            assert(speech_ready.wait_for(lk, std::chrono::seconds(2), [&] { return played_speech == "новое"; }));
            assert(spoken_lines.size() == 2);
        }

        node2.stop();
        assert(node2.handle_receive(inc).http_status == 409);
        node1.stop();
    }

    std::printf("INTERCOM_TEST_OK\n");
    return 0;
}
