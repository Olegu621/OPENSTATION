#pragma once

#include "config.hpp"
#include "net/http_client.hpp"
#include "utils/json_min.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace openstation {

struct TuyaResult {
    int http_status = 200;
    json::Value body = json::Value::make_obj();
};

struct TuyaLanMessage {
    uint32_t seqno = 0;
    uint32_t cmd = 0;
    uint32_t retcode = 0;
    std::vector<uint8_t> payload;
    bool integrity_ok = false;
};

namespace tuya_proto {

constexpr const char* kTuyaQrGateway = "https://apigw.iotbing.com";
constexpr const char* kTuyaClientId = "HA_3y9q4ak7g4ephrvke";
constexpr const char* kTuyaSchema = "haauthorize";
constexpr const char* kTuyaUdpKeySeed = "yGAdlopoPVldABfn";

constexpr uint32_t kCmdSessKeyNegStart = 0x03;
constexpr uint32_t kCmdSessKeyNegResp = 0x04;
constexpr uint32_t kCmdSessKeyNegFinish = 0x05;
constexpr uint32_t kCmdControl = 0x07;
constexpr uint32_t kCmdStatus = 0x08;
constexpr uint32_t kCmdHeartBeat = 0x09;
constexpr uint32_t kCmdDpQuery = 0x0A;
constexpr uint32_t kCmdControlNew = 0x0D;
constexpr uint32_t kCmdDpQueryNew = 0x10;
constexpr uint32_t kCmdUpdateDps = 0x12;
constexpr uint32_t kCmdReqDevInfo = 0x25;

} // namespace tuya_proto

// --- Crypto & protocol framing helpers (exposed for unit tests) ---

std::string tuya_md5_hex(const std::string& data);
std::vector<uint8_t> tuya_md5_raw(const std::string& data);
std::string tuya_hmac_sha256_hex(const std::string& key, const std::string& data);
std::vector<uint8_t> tuya_hmac_sha256_raw(const uint8_t* key, size_t key_len,
                                          const uint8_t* data, size_t data_len);

std::string tuya_cloud_derive_secret(const std::string& rid, const std::string& hash_key);
std::string tuya_cloud_encrypt_payload(const std::string& plain_json,
                                       const std::string& secret_16,
                                       const std::string& fixed_nonce_12 = "");
bool tuya_cloud_decrypt_payload(const std::string& b64_blob,
                                const std::string& secret_16,
                                std::string& out_plain);
std::string tuya_cloud_sign_request(const std::string& hash_key,
                                    const std::string& query_encdata,
                                    const std::string& body_encdata,
                                    const std::string& app_key,
                                    const std::string& rid,
                                    const std::string& sid,
                                    const std::string& time_ms_str,
                                    const std::string& access_token);

std::vector<uint8_t> tuya_aes_ecb_encrypt(const std::vector<uint8_t>& key16,
                                          const std::vector<uint8_t>& plain,
                                          bool pkcs7_pad = true);
bool tuya_aes_ecb_decrypt(const std::vector<uint8_t>& key16,
                          const std::vector<uint8_t>& cipher,
                          std::vector<uint8_t>& out_plain,
                          bool pkcs7_unpad = true);

std::vector<uint8_t> tuya_lan_pack_55aa(uint32_t seqno,
                                        uint32_t cmd,
                                        const std::vector<uint8_t>& payload,
                                        const std::vector<uint8_t>* hmac_key16 = nullptr);
bool tuya_lan_unpack_55aa(const std::vector<uint8_t>& frame,
                          const std::vector<uint8_t>* hmac_key16,
                          TuyaLanMessage& out_msg,
                          bool expect_retcode = true);

std::vector<uint8_t> tuya_lan_pack_6699(uint32_t seqno,
                                        uint32_t cmd,
                                        const std::vector<uint8_t>& plaintext,
                                        const std::vector<uint8_t>& key16,
                                        const std::vector<uint8_t>* fixed_iv12 = nullptr);
bool tuya_lan_unpack_6699(const std::vector<uint8_t>& frame,
                          const std::vector<uint8_t>& key16,
                          TuyaLanMessage& out_msg,
                          bool strip_retcode = true);

std::vector<uint8_t> tuya_lan_derive_session_key(const std::string& version,
                                                 const std::vector<uint8_t>& real_local_key16,
                                                 const std::vector<uint8_t>& local_nonce16,
                                                 const std::vector<uint8_t>& remote_nonce16);

bool tuya_lan_decrypt_udp(const std::vector<uint8_t>& pkt, json::Value& out_json);

// --- Cloud Smart Life / Tuya Device Sharing API (injectable HttpFn) ---

using TuyaHttpFn = std::function<HttpClientResponse(const HttpClientRequest&)>;

TuyaResult tuya_qr_start_with(const std::string& user_code,
                              TuyaHttpFn http_fn,
                              const std::atomic<bool>* abort_req = nullptr);

TuyaResult tuya_qr_poll_with(const std::string& user_code,
                             const std::string& qr_token,
                             TuyaHttpFn http_fn,
                             const std::atomic<bool>* abort_req = nullptr);

TuyaResult tuya_cloud_api_request_with(TuyaConfig& cfg,
                                       const std::string& method,
                                       const std::string& path,
                                       const json::Value* params_obj,
                                       const json::Value* body_obj,
                                       TuyaHttpFn http_fn,
                                       bool& out_token_updated,
                                       const std::atomic<bool>* abort_req = nullptr,
                                       bool skip_refresh = false);

TuyaResult tuya_cloud_fetch_devices_with(TuyaConfig& cfg,
                                         TuyaHttpFn http_fn,
                                         bool& out_token_updated,
                                         std::map<std::string, std::string>* out_cloud_local_keys = nullptr,
                                         const std::atomic<bool>* abort_req = nullptr);

TuyaResult tuya_cloud_send_commands_with(TuyaConfig& cfg,
                                          const std::string& device_id,
                                          const json::Value& commands_arr,
                                          TuyaHttpFn http_fn,
                                          bool& out_token_updated,
                                          const std::atomic<bool>* abort_req = nullptr);

// --- Local Wi-Fi LAN discovery & TCP 6668 control (v3.3 / v3.4 / v3.5) ---

TuyaResult tuya_lan_scan(int duration_ms = 2800,
                         const std::atomic<bool>* abort_req = nullptr);

bool tuya_lan_query_dps(const TuyaLocalDevice& dev,
                        json::Value& out_dps,
                        std::string& out_error,
                        int timeout_ms = 2000);

bool tuya_lan_set_dps(const TuyaLocalDevice& dev,
                      const json::Value& dps_obj,
                      json::Value& out_dps,
                      std::string& out_error,
                      int timeout_ms = 2500);

// --- Unified merge + control for Web UI and Voice Assistant ---

TuyaResult tuya_fetch_all_devices_with(TuyaConfig& cfg,
                                       TuyaHttpFn http_fn,
                                       bool& out_token_updated,
                                       bool probe_lan = true,
                                       const std::atomic<bool>* abort_req = nullptr,
                                       std::map<std::string, std::string>* out_cloud_local_keys = nullptr);

TuyaResult tuya_control_device_with(TuyaConfig& cfg,
                                    TuyaHttpFn http_fn,
                                    const json::Value* cached_devices,
                                    const std::string& device_query,
                                    const std::string& command,
                                    const std::string& explicit_code,
                                    int channel,
                                    double num_value,
                                    bool has_bool_value,
                                    bool bool_value,
                                    bool& out_token_updated,
                                    const std::atomic<bool>* abort_req = nullptr);

} // namespace openstation
