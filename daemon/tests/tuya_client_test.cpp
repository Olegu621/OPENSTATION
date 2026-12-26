#include "net/tuya_client.hpp"
#include "utils/qr_svg.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> with_zero_retcode(const std::vector<uint8_t>& body) {
    std::vector<uint8_t> out(4, 0);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

} // namespace

int main(int argc, char** argv) {
    using namespace openstation;

    if (argc >= 3 && std::string(argv[1]) == "--dump-qr") {
        const std::string svg = qr_encode_svg(argv[2], 4);
        if (svg.empty()) return 2;
        std::printf("%s\n", svg.c_str());
        return 0;
    }

    // 1. Offline SVG QR code generator
    {
        assert(qr_encode_svg("").empty());
        const std::string data = "tuyaSmart--qrLogin?token=TEST_QR_TOKEN_0123456789";
        const std::string svg = qr_encode_svg(data, 4);
        assert(svg.find("<svg ") == 0);
        assert(svg.find("viewBox=\"0 0 ") != std::string::npos);
        assert(svg.find("<rect ") != std::string::npos);
        const auto path = svg.find("<path ");
        assert(path != std::string::npos && svg.find(" d=\"M", path) < svg.find('>', path));
        assert(svg.find("</svg>") != std::string::npos);
    }

    // 2. Cloud AES-128-GCM payload encryption, decryption & HMAC-SHA256 signing
    {
        const std::string rid = "11223344-5566-4777-8888-99aabbccddeeff";
        const std::string refresh_tok = "ref_secret_token_xyz";
        const std::string hash_key = tuya_md5_hex(rid + refresh_tok);
        assert(hash_key.size() == 32);

        const std::string secret = tuya_cloud_derive_secret(rid, hash_key);
        assert(secret.size() == 16);

        const std::string plain = R"({"homeId":"98765","switch":true})";
        const std::string nonce(12, 'A');
        const std::string enc = tuya_cloud_encrypt_payload(plain, secret, nonce);
        assert(!enc.empty());

        std::string dec;
        assert(tuya_cloud_decrypt_payload(enc, secret, dec));
        assert(dec == plain);

        // Random nonce produces different ciphertext yet identical plaintext
        const std::string enc2 = tuya_cloud_encrypt_payload(plain, secret);
        assert(enc2 != enc);
        std::string dec2;
        assert(tuya_cloud_decrypt_payload(enc2, secret, dec2));
        assert(dec2 == plain);

        // Tampered payload must fail GCM auth tag verification
        std::string bad = enc;
        bad[bad.size() - 2] = (bad[bad.size() - 2] == 'A') ? 'B' : 'A';
        std::string dec_bad;
        assert(!tuya_cloud_decrypt_payload(bad, secret, dec_bad));

        const std::string sig1 = tuya_cloud_sign_request(
            hash_key, "", enc, tuya_proto::kTuyaClientId, rid, "", "1700000000000", "acc_123");
        const std::string sig2 = tuya_cloud_sign_request(
            hash_key, "", enc, tuya_proto::kTuyaClientId, rid, "", "1700000000000", "acc_other");
        assert(sig1.size() == 64);
        assert(sig1 != sig2);
    }

    // 3. Mocked Smart Life QR login flow (start + pending + authorized)
    {
        int poll_calls = 0;
        auto mock_qr_http = [&](const HttpClientRequest& req) -> HttpClientResponse {
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            if (req.method == "POST" && req.url.find("/qrcode/tokens?") != std::string::npos) {
                assert(req.url.find("clientid=HA_3y9q4ak7g4ephrvke") != std::string::npos);
                assert(req.url.find("usercode=uc_demo_42") != std::string::npos);
                assert(req.url.find("schema=haauthorize") != std::string::npos);
                resp.body = R"({"success":true,"t":1700000000000,"result":{"qrcode":"QRTK_9988"}})";
                return resp;
            }
            if (req.method == "GET" && req.url.find("/qrcode/tokens/QRTK_9988") != std::string::npos) {
                ++poll_calls;
                if (poll_calls == 1) {
                    resp.body = R"({"success":false,"code":1004,"msg":"waiting for scan"})";
                } else {
                    resp.body = R"({
                        "success":true,
                        "t":1700000100000,
                        "result":{
                            "access_token":"acc_live_1",
                            "refresh_token":"ref_live_1",
                            "expire_time":7200,
                            "endpoint":"https://apigw.tuyaeu.com",
                            "terminal_id":"term_7",
                            "uid":"eu_uid_99",
                            "username":"smartlife_user"
                        }
                    })";
                }
                return resp;
            }
            assert(false && "Unexpected QR HTTP URL");
            return resp;
        };

        auto start_res = tuya_qr_start_with("uc_demo_42", mock_qr_http);
        assert(start_res.body.get("ok")->as_bool(false));
        assert(start_res.body.get("qrToken")->as_str() == "QRTK_9988");
        assert(start_res.body.get("qrData")->as_str() == "tuyaSmart--qrLogin?token=QRTK_9988");
        assert(start_res.body.get("qrSvg")->as_str().find("<svg ") == 0);

        auto poll1 = tuya_qr_poll_with("uc_demo_42", "QRTK_9988", mock_qr_http);
        assert(poll1.body.get("ok")->as_bool(false));
        assert(!poll1.body.get("authorized")->as_bool(true));
        assert(poll1.body.get("pending")->as_bool(false));

        auto poll2 = tuya_qr_poll_with("uc_demo_42", "QRTK_9988", mock_qr_http);
        assert(poll2.body.get("ok")->as_bool(false));
        assert(poll2.body.get("authorized")->as_bool(false));
        assert(poll2.body.get("endpoint")->as_str() == "https://apigw.tuyaeu.com");
        assert(poll2.body.get("accessToken")->as_str() == "acc_live_1");
        assert(poll2.body.get("refreshToken")->as_str() == "ref_live_1");
        assert(poll2.body.get("expireTimeMs")->as_i64() == 1700007300000LL);
        auto invalid = tuya_qr_poll_with("uc_demo_42", "token", [](const HttpClientRequest&) {
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = R"({"success":true,"t":1700000100000,"result":{"access_token":"a","refresh_token":"b","endpoint":"https://example.test","expire_time":1e18}})";
            return resp;
        });
        assert(!invalid.body.get("ok")->as_bool());
    }

    // Resolve all known names before sending a command. Every response is from the local mock.
    {
        TuyaConfig cfg;
        cfg.enabled = true;
        cfg.endpoint = "https://example.test";
        cfg.access_token = "a";
        cfg.refresh_token = "b";
        cfg.expire_time_ms = 4102444800000LL;
        bool updated = false;
        int calls = 0;
        auto mock = [&](const HttpClientRequest& req) {
            ++calls;
            assert(req.method == "POST");
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = R"({"success":true,"result":true})";
            return resp;
        };
        json::Value devices;
        assert(json::Parser::parse(R"([
            {"id":"a","name":"Свет кухня","on":true,"switches":[{"code":"switch_2","on":true}]},
            {"id":"b","name":"Свет стол","on":true,"switches":[{"code":"switch_1","on":null}]},
            {"id":"c","name":"Лампа","on":true,"switches":[{"code":"switch_2","on":true},{"code":"switch_1","on":false}]},
            {"id":"d","name":"Лампа","on":false,"switches":[{"code":"switch_led","on":false}]},
            {"id":"e","name":"Торшер","on":true},
            {"id":"f","name":"Бра","online":false,"switches":[{"code":"switch","on":false}]}
        ])", devices));
        auto control = [&](const std::string& query, const std::string& command, int channel = 1,
                           const std::atomic<bool>* abort = nullptr) {
            return tuya_control_device_with(cfg, mock, &devices, query, command, "", channel, 0,
                                            false, false, updated, abort);
        };
        assert(control("Свет", "on").http_status == 409);
        assert(control("ЛАМПА", "off").http_status == 409);
        assert(control("a", "toggle").http_status == 409);
        assert(control("a", "on").http_status == 409);
        assert(control("b", "toggle").http_status == 409);
        assert(control("e", "toggle", 2).http_status == 409);
        assert(control("f", "toggle").http_status == 409);
        assert(control("c", "on", 9).http_status == 400);
        std::atomic<bool> cancelled{true};
        assert(control("d", "off", 1, &cancelled).http_status == 499);
        assert(calls == 0);

        TuyaLocalDevice local;
        local.id = "local";
        local.name = "Свет";
        cfg.local_devices.push_back(local);
        assert(control("local", "on", 2).http_status == 409);
        assert(control("local", "off", 2).http_status == 409);
        assert(control("local", "toggle", 2).http_status == 409);
        assert(calls == 0);
        auto exact = control("СВЕТ", "on");
        assert(exact.body.get("deviceId") && exact.body.get("deviceId")->as_str() == "local");
        cfg.local_devices.front().name = "Свет кухня";
        assert(control("Свет кухня", "on").http_status == 409);
        cfg.local_devices.front().id = "a"; // Cached + local alias of one ID is unambiguous.
        auto same = control("Свет кухня", "off", 2);
        assert(same.body.get("deviceId") && same.body.get("deviceId")->as_str() == "a");
        auto target = control("c", "toggle");
        assert(target.body.get("deviceId") && target.body.get("deviceId")->as_str() == "c");
        const auto& sw = target.body.get("commands")->arr_val[0];
        assert(sw.get("code")->as_str() == "switch_1" && sw.get("value")->as_bool());
        assert(calls == 3);
    }

    // Scale bounded finite percentages using a wide intermediate. Bad device ranges send nothing.
    {
        TuyaConfig cfg;
        cfg.enabled = true;
        cfg.endpoint = "https://example.test";
        cfg.access_token = "a";
        cfg.refresh_token = "b";
        cfg.expire_time_ms = 4102444800000LL;
        bool updated = false;
        int calls = 0;
        auto mock = [&](const HttpClientRequest& req) {
            ++calls;
            assert(req.method == "POST");
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = R"({"success":true,"result":true})";
            return resp;
        };
        json::Value devices;
        assert(json::Parser::parse(R"([{"id":"lamp","brightnessCode":"bright_value_v2","brightnessMax":2147483647,"brightnessMin":1}])", devices));
        auto brightness = [&](double pct) {
            return tuya_control_device_with(cfg, mock, &devices, "lamp", "brightness", "", 0, pct,
                                            false, false, updated);
        };
        auto scaled = [&](double pct) {
            const auto response = brightness(pct);
            assert(response.http_status == 200);
            return response.body.get("commands")->arr_val[0].get("value")->as_i64();
        };
        assert(scaled(50.0) == 1073741824LL);
        assert(scaled(1e300) == 2147483647LL);
        assert(scaled(-1e300) == 21474836LL);
        assert(brightness(std::numeric_limits<double>::quiet_NaN()).http_status == 400);
        assert(brightness(std::numeric_limits<double>::infinity()).http_status == 400);
        devices.arr_val[0]["brightnessMax"] = json::Value::make_int(100);
        devices.arr_val[0]["brightnessMin"] = json::Value::make_int(101);
        assert(brightness(50).http_status == 409);
        assert(calls == 3);
    }

    // A cancelled or malformed refresh must not proceed to the actual command.
    for (bool cancel : {true, false}) {
        TuyaConfig cfg;
        cfg.enabled = true;
        cfg.endpoint = "https://example.test";
        cfg.access_token = "expired";
        cfg.refresh_token = "r";
        cfg.expire_time_ms = INT64_MIN;
        std::atomic<bool> stop{false};
        bool updated = false;
        int calls = 0;
        auto mock = [&](const HttpClientRequest& req) {
            ++calls;
            assert(req.method == "GET" && req.url == "https://example.test/v1.0/m/token/r");
            stop.store(cancel);
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;
            resp.body = cancel
                ? R"({"success":true,"t":4102444800000,"result":{"accessToken":"x","refreshToken":"y","expireTime":7200}})"
                : R"({"success":true,"t":4102444800000,"result":{"accessToken":"x","refreshToken":"y","expireTime":1e18}})";
            return resp;
        };
        json::Value devices;
        assert(json::Parser::parse(R"([{"id":"a","name":"Device"}])", devices));
        auto result = tuya_control_device_with(cfg, mock, &devices, "a", "on", "", 1, 0,
                                               false, false, updated, &stop);
        assert(result.http_status == (cancel ? 499 : 502));
        assert(calls == 1 && !updated && cfg.access_token == "expired");
    }

    // 4. Mocked Cloud API: auto token refresh + device fetch + Cyrillic relay control
    {
        TuyaConfig cfg;
        cfg.enabled = true;
        cfg.user_code = "uc_demo_42";
        cfg.endpoint = "https://apigw.tuyaeu.com";
        cfg.uid = "eu_uid_99";
        cfg.access_token = "acc_expired";
        cfg.refresh_token = "ref_initial";
        cfg.expire_time_ms = 1; // forces automatic refresh

        std::string captured_command_json;
        std::vector<std::string> requested_homes;
        auto mock_cloud_http = [&](const HttpClientRequest& req) -> HttpClientResponse {
            HttpClientResponse resp;
            resp.ok = true;
            resp.status_code = 200;

            const std::string rid = req.headers.at("X-requestId");
            const std::string hash_key = tuya_md5_hex(rid + cfg.refresh_token);
            const std::string secret = tuya_cloud_derive_secret(rid, hash_key);

            if (req.url == "https://apigw.tuyaeu.com/v1.0/m/token/ref_initial") {
                const std::string body = R"({
                    "accessToken":"acc_fresh_2",
                    "refreshToken":"ref_fresh_2",
                    "expireTime":7200,
                    "uid":"eu_uid_99"
                })";
                json::Value wrap = json::Value::make_obj();
                wrap["success"] = json::Value::make_bool(true);
                wrap["t"] = json::Value::make_int(4102444800000LL);
                wrap["result"] = json::Value::make_str(tuya_cloud_encrypt_payload(body, secret));
                resp.body = wrap.dump(-1);
                return resp;
            }

            if (req.url == "https://apigw.tuyaeu.com/v1.0/m/life/users/homes") {
                assert(req.headers.at("X-token") == "acc_fresh_2");
                const std::string body = R"([{"ownerId":4102444800000,"name":"Дом"},{"ownerId":null,"homeId":5102444800000}])";
                json::Value wrap = json::Value::make_obj();
                wrap["success"] = json::Value::make_bool(true);
                wrap["result"] = json::Value::make_str(tuya_cloud_encrypt_payload(body, secret));
                resp.body = wrap.dump(-1);
                return resp;
            }

            if (req.url.find("https://apigw.tuyaeu.com/v1.0/m/life/ha/home/devices?encdata=") == 0) {
                std::string encoded = req.url.substr(req.url.find('=') + 1);
                for (auto off = encoded.find('%'); off != std::string::npos; off = encoded.find('%', off + 1)) {
                    encoded.replace(off, 3, 1, static_cast<char>(std::stoi(encoded.substr(off + 1, 2), nullptr, 16)));
                }
                std::string params;
                json::Value query;
                assert(tuya_cloud_decrypt_payload(encoded, secret, params) && json::Parser::parse(params, query));
                requested_homes.push_back(query.get("homeId")->as_str());
                const std::string devs = R"([
                    {
                        "id":"bf1122relay",
                        "name":"Реле в прихожей",
                        "category":"kg",
                        "product_name":"2CH WiFi Relay",
                        "online":true,
                        "ip":"192.168.0.55",
                        "local_key":"SecretKeyMustStay",
                        "status":[
                            {"code":"switch_1","value":false},
                            {"code":"switch_2","value":true},
                            {"code":"cur_power","value":125}
                        ]
                    },
                    {
                        "id":"bf99light",
                        "name":"Ночник",
                        "category":"dj",
                        "online":true,
                        "ip":"85.114.12.34",
                        "status":[
                            {"code":"switch_led","value":true},
                            {"code":"bright_value_v2","value":1e300}
                        ]
                    }
                ])";
                json::Value wrap = json::Value::make_obj();
                wrap["success"] = json::Value::make_bool(true);
                wrap["result"] = json::Value::make_str(tuya_cloud_encrypt_payload(devs, secret));
                resp.body = wrap.dump(-1);
                return resp;
            }

            if (req.url == "https://apigw.tuyaeu.com/v1.1/m/thing/bf1122relay/commands") {
                json::Value body_wrap;
                assert(json::Parser::parse(req.body, body_wrap) && body_wrap.get("encdata"));
                assert(tuya_cloud_decrypt_payload(body_wrap.get("encdata")->as_str(), secret, captured_command_json));
                json::Value wrap = json::Value::make_obj();
                wrap["success"] = json::Value::make_bool(true);
                wrap["result"] = json::Value::make_str(tuya_cloud_encrypt_payload("true", secret));
                resp.body = wrap.dump(-1);
                return resp;
            }

            if (req.url == "https://apigw.tuyaeu.com/v1.1/m/thing/bf99light/commands") {
                json::Value body_wrap;
                assert(json::Parser::parse(req.body, body_wrap) && body_wrap.get("encdata"));
                assert(tuya_cloud_decrypt_payload(body_wrap.get("encdata")->as_str(), secret, captured_command_json));
                json::Value wrap = json::Value::make_obj();
                wrap["success"] = json::Value::make_bool(true);
                wrap["result"] = json::Value::make_str(tuya_cloud_encrypt_payload("true", secret));
                resp.body = wrap.dump(-1);
                return resp;
            }

            assert(false && "Unexpected Cloud URL");
            return resp;
        };

        bool tok_updated = false;
        std::map<std::string, std::string> cloud_local_keys;
        TuyaResult fetched = tuya_fetch_all_devices_with(
            cfg, mock_cloud_http, tok_updated, /*probe_lan=*/false, nullptr, &cloud_local_keys);
        assert(tok_updated);
        assert(cfg.access_token == "acc_fresh_2");
        assert(cfg.refresh_token == "ref_fresh_2");
        assert(cfg.expire_time_ms == 4102452000000LL);
        assert((requested_homes == std::vector<std::string>{"4102444800000", "5102444800000"}));
        assert(fetched.body.get("ok")->as_bool(false));
        assert(cloud_local_keys.at("bf1122relay") == "SecretKeyMustStay");

        const json::Value* devs = fetched.body.get("devices");
        assert(devs && devs->arr_val.size() == 2);
        const auto& relay = devs->arr_val[0];
        assert(!relay.get("local_key") && !relay.get("localKey"));
        assert(relay.get("hasLocalKey")->as_bool(false));
        assert(relay.get("ip")->as_str() == "192.168.0.55");
        assert(devs->arr_val[1].get("ip")->as_str().empty());
        assert(devs->arr_val[1].get("wanIp")->as_str() == "85.114.12.34");
        assert(devs->arr_val[1].get("brightness")->as_int() == 100);
        assert(relay.get("switches")->arr_val.size() == 2);
        assert(relay.get("on")->as_bool(false)); // switch_2 is true
        assert(relay.get("sensors")->get("cur_power")->as_int(0) == 125);

        // Toggle channel 2 of "РЕЛЕ В ПРИХОЖЕЙ" (Cyrillic uppercase -> lowercase fold match)
        bool tok_upd2 = false;
        TuyaResult ctrl = tuya_control_device_with(
            cfg, mock_cloud_http, devs, "РЕЛЕ В ПРИХОЖЕЙ", "toggle", "", 2, 0.0, false, false, tok_upd2);
        assert(ctrl.body.get("ok")->as_bool(false));
        assert(ctrl.body.get("via")->as_str() == "cloud");
        json::Value sent;
        assert(json::Parser::parse(captured_command_json, sent));
        assert(sent.get("commands")->arr_val[0].get("code")->as_str() == "switch_2");
        assert(sent.get("commands")->arr_val[0].get("value")->as_bool(true) == false);

        // Brightness scaling (50% of 1000 = 500 -> test 25% -> 250)
        captured_command_json.clear();
        TuyaResult ctrl_b = tuya_control_device_with(
            cfg, mock_cloud_http, devs, "ночник", "brightness", "", 0, 25.0, false, false, tok_upd2);
        assert(ctrl_b.body.get("ok")->as_bool(false));
        assert(json::Parser::parse(captured_command_json, sent));
        assert(sent.get("commands")->arr_val[0].get("code")->as_str() == "bright_value_v2");
        assert(sent.get("commands")->arr_val[0].get("value")->as_int(0) == 250);

        // Both "dp" and "set" aliases work
        captured_command_json.clear();
        TuyaResult ctrl_set = tuya_control_device_with(
            cfg, mock_cloud_http, devs, "реле", "set", "countdown_1", 0, 300.0, false, false, tok_upd2);
        assert(ctrl_set.body.get("ok")->as_bool(false));
        assert(json::Parser::parse(captured_command_json, sent));
        assert(sent.get("commands")->arr_val[0].get("code")->as_str() == "countdown_1");
        assert(sent.get("commands")->arr_val[0].get("value")->as_int(0) == 300);
    }

    // 5. LAN 55AA (CRC32 + HMAC-SHA256) & 6699 (AES-128-GCM 14B AAD) framing + session keys + UDP decrypt
    {
        const std::vector<uint8_t> local_key{'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'};
        const std::string json_s = R"({"dps":{"1":true}})";
        const std::vector<uint8_t> body(json_s.begin(), json_s.end());

        // 5a. 55AA CRC32
        std::vector<uint8_t> f_crc = tuya_lan_pack_55aa(7, tuya_proto::kCmdControl, body, nullptr);
        TuyaLanMessage m_crc;
        assert(tuya_lan_unpack_55aa(f_crc, nullptr, m_crc, false));
        assert(m_crc.integrity_ok);
        assert(m_crc.seqno == 7 && m_crc.cmd == tuya_proto::kCmdControl);
        assert(m_crc.payload == body);
        f_crc[16] ^= 0x01;
        assert(tuya_lan_unpack_55aa(f_crc, nullptr, m_crc, false));
        assert(!m_crc.integrity_ok);

        // 5b. 55AA HMAC-SHA256
        std::vector<uint8_t> f_hmac = tuya_lan_pack_55aa(9, tuya_proto::kCmdDpQueryNew, body, &local_key);
        TuyaLanMessage m_hmac;
        assert(tuya_lan_unpack_55aa(f_hmac, &local_key, m_hmac, false));
        assert(m_hmac.integrity_ok);
        assert(m_hmac.payload == body);
        std::vector<uint8_t> wrong_key(16, 0x42);
        assert(tuya_lan_unpack_55aa(f_hmac, &wrong_key, m_hmac, false));
        assert(!m_hmac.integrity_ok);

        // 5c. 6699 AES-128-GCM
        const std::vector<uint8_t> iv(12, 0x33);
        std::vector<uint8_t> f_gcm = tuya_lan_pack_6699(11, tuya_proto::kCmdControlNew, body, local_key, &iv);
        TuyaLanMessage m_gcm;
        assert(tuya_lan_unpack_6699(f_gcm, local_key, m_gcm, false));
        assert(m_gcm.integrity_ok);
        assert(m_gcm.seqno == 11 && m_gcm.cmd == tuya_proto::kCmdControlNew);
        assert(m_gcm.payload == body);
        // Flip a byte in the AAD header (seqno) -> GCM must fail auth tag check!
        f_gcm[9] ^= 0xFF;
        assert(!tuya_lan_unpack_6699(f_gcm, local_key, m_gcm, false));

        // 5d. v3.4 & v3.5 session key derivation
        const std::vector<uint8_t> lnonce(16, 0x11);
        const std::vector<uint8_t> rnonce(16, 0x22);
        const std::vector<uint8_t> sk34 = tuya_lan_derive_session_key("3.4", local_key, lnonce, rnonce);
        const std::vector<uint8_t> sk35 = tuya_lan_derive_session_key("3.5", local_key, lnonce, rnonce);
        assert(sk34.size() == 16 && sk35.size() == 16);
        assert(sk34 != sk35);

        // 5e. UDP broadcast packet decryption (both v3.3 55AA ECB and v3.5 6699 GCM)
        const std::vector<uint8_t> udp_key = tuya_md5_raw(tuya_proto::kTuyaUdpKeySeed);
        const std::string udp_msg = R"({"ip":"192.168.0.77","gwId":"bf_udp_1","version":"3.4"})";
        const std::vector<uint8_t> udp_bytes(udp_msg.begin(), udp_msg.end());

        const std::vector<uint8_t> ecb_pl = with_zero_retcode(tuya_aes_ecb_encrypt(udp_key, udp_bytes, true));
        const std::vector<uint8_t> udp_55aa = tuya_lan_pack_55aa(1, 0x13, ecb_pl, nullptr);
        json::Value parsed_55aa;
        assert(tuya_lan_decrypt_udp(udp_55aa, parsed_55aa));
        assert(parsed_55aa.get("gwId")->as_str() == "bf_udp_1");
        assert(parsed_55aa.get("ip")->as_str() == "192.168.0.77");

        const std::vector<uint8_t> udp_6699 = tuya_lan_pack_6699(1, 0x13, with_zero_retcode(udp_bytes), udp_key);
        json::Value parsed_6699;
        assert(tuya_lan_decrypt_udp(udp_6699, parsed_6699));
        assert(parsed_6699.get("gwId")->as_str() == "bf_udp_1");
    }

    // 6. Disabled vs LAN-only device normalization without network probe
    {
        TuyaConfig cfg;
        cfg.enabled = false;
        bool upd = false;
        auto noop_http = [](const HttpClientRequest&) -> HttpClientResponse {
            assert(false && "No HTTP expected when disabled");
            return {};
        };
        auto r0 = tuya_fetch_all_devices_with(cfg, noop_http, upd, /*probe_lan=*/false);
        assert(r0.body.get("ok")->as_bool(false));
        assert(!r0.body.get("enabled")->as_bool(true));
        assert(r0.body.get("devices")->arr_val.empty());

        cfg.enabled = true;
        TuyaLocalDevice ld;
        ld.id = "bf_local_2ch";
        ld.name = "Выключатель зал";
        ld.ip = "192.168.0.88";
        ld.local_key = "0123456789abcdef";
        ld.version = "3.4";
        ld.channels = 2;
        ld.room = "Зал";
        cfg.local_devices.push_back(ld);

        auto r1 = tuya_fetch_all_devices_with(cfg, noop_http, upd, /*probe_lan=*/false);
        assert(r1.body.get("ok")->as_bool(false));
        const auto& arr = r1.body.get("devices")->arr_val;
        assert(arr.size() == 1);
        assert(arr[0].get("mode")->as_str() == "lan");
        assert(arr[0].get("hasLocalKey")->as_bool(false));
        assert(arr[0].get("switches")->arr_val.size() == 2);
        assert(arr[0].get("switches")->arr_val[0].get("code")->as_str() == "1");
        assert(arr[0].get("switches")->arr_val[1].get("code")->as_str() == "2");
        assert(!arr[0].get("switches")->arr_val[0].get("on") ||
               !arr[0].get("switches")->arr_val[0].get("on")->is_bool());
    }

    std::printf("TUYA_CLIENT_TEST_OK\n");
    return 0;
}
