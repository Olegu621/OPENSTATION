#define OPENSTATION_WIFI_PARITY 1
#include "net/wifi_scan_parser.hpp"

#include <cassert>
#include <cstdio>
#include <iostream>
#include <iterator>
#include <tuple>

namespace {
using Networks = std::map<std::string, openstation::WifiScanNetwork>;
using Parser = void (*)(const std::string&, Networks&);
struct Parsers { Parser legacy, current; };
constexpr Parsers wpa{openstation::legacy_wifi::parse_wpa_cli_scan_results,
                      openstation::parse_wpa_cli_scan_results};
constexpr Parsers iw{openstation::legacy_wifi::parse_iw_scan_output,
                     openstation::parse_iw_scan_output};
constexpr Parsers dump{openstation::legacy_wifi::parse_dumpsys_wifi_scan_results,
                       openstation::parse_dumpsys_wifi_scan_results};

auto fields(const openstation::WifiScanNetwork& n) {
    return std::tie(n.ssid, n.rssi, n.frequency, n.has24, n.has5, n.security,
                    n.open, n.saved, n.network_id, n.connected);
}

void compare(const Networks& expected, const Networks& actual) {
    assert(expected.size() == actual.size());
    for (const auto& [ssid, row] : expected) {
        auto it = actual.find(ssid);
        assert(it != actual.end());
        assert(fields(it->second) == fields(row));
    }
}

Networks check(Parsers parsers, const std::string& text, Networks actual = {}) {
    auto expected = actual;
    parsers.legacy(text, expected);
    parsers.current(text, actual);
    compare(expected, actual);
    return actual;
}

void handoff_between_sources() {
    auto nets = check(wpa,
        "bssid / frequency / signal level / flags / ssid\r\n"
        "02:00:00:00:00:01\t2412\t-73\t[WPA2-PSK]\t  \\xD0\\x94\\xd0\\xbe\\xd0\\xbc  \r\n"
        "02:00:00:00:00:02\t2437\t-63\t[ESS]\t\\x00\\x00\r\n"
        "02:00:00:00:00:03\t2437\t-58\t[ESS]\t \r\n"
        "02:00:00:00:00:04\t2437\t-59\t[ESS]\tCafe\\x20Wi-Fi");
    assert(nets.size() == 2 && nets.at("Cafe Wi-Fi").open && nets.at("Дом").security == "WPA2");
    auto& saved = nets.at("Дом");
    saved.connected = saved.saved = true;
    saved.network_id = 17;
    nets = check(iw,
        "SSID: ignored before first BSS\r\n"
        "BSS 02:00:00:00:01:01(on wlan0)\r\n"
        "\tSSID: Дом\r\n  freq: 5180\r\n\tsignal:  -48.50 dBm\r\n"
        "  capability: ESS Privacy\r\n  RSN:\r\n  * Authentication suites: PSK SAE\r\n"
        "BSS 02:00:00:00:01:02\n\tSSID:  \n"
        "BSS 02:00:00:00:01:03\n  SSID: Old\n  capability: ESS Privacy\n"
        "BSS 02:00:00:00:01:04\n\tSSID: Guest", nets);
    const auto& home = nets.at("Дом");
    assert(nets.size() == 4 && home.rssi == -49 && home.frequency == 5180);
    assert(home.has24 && home.has5 && home.security == "WPA2/WPA3");
    assert(home.saved && home.connected && home.network_id == 17);
    assert(nets.at("Old").security == "WEP" && nets.at("Guest").open);
    nets = check(dump,
        "Latest scan results:\r\n BSSID Freq RSSI Flags Age SSID\r\n"
        " 02:00:00:00:02:01\t2412  -49  [ESS]\t0.015   Дом\r\n"
        " 02:00:00:00:02:02  5200 -32 [rsn-eap][SAE]  100  Офис  2\r\n"
        " 02:00:00:00:02:03  5200 -29 [ESS]  12345\r\n\r\n"
        " 02:00:00:00:02:04  5200 -29 [ESS]  ignored", nets);
    assert(nets.size() == 6 && nets.at("12345").open && nets.at("Офис  2").security == "EAP");
    assert(nets.at("Дом").frequency == 5180); // Equal RSSI retains the previous observation.
}

void table_boundaries() {
    auto nets = check(dump,
        "02:00:00:00:00:00 2412 -55 [ESS] before\nLatest scan results:\n"
        "02:00:00:00:00:01 2000 -120 [ESS] min\n"
        "02:00:00:00:00:02 1999 -55 [ESS] tooLow\n"
        "02:00:00:00:00:03 7001 -55 [ESS] tooHigh\n"
        "02:00:00:00:00:04 2412 -121 [ESS] weak\n"
        "02:00:00:00:00:05 2412 1 [ESS] strong\n"
        "Other table:\n02:00:00:00:00:06 2412 -55 [ESS] after\n"
        "Latest scan results:\n02:00:00:00:00:07 7000 0 [SAE] max");
    assert(nets.size() == 2 && nets.at("min").rssi == -120 && nets.at("max").rssi == 0);
    for (auto p : {wpa, iw, dump}) {
        assert(check(p, "").empty());
        assert(check(p, "\r\n \t\nincomplete\nBSS \nLatest scan results:\n02:00:00:00:00:00\t").empty());
    }
}

void merge_and_saved_profiles() {
    using namespace openstation;
    for (int r = -160; r < 100; ++r)
        assert(wifi_rssi_to_pct(r) == legacy_wifi::wifi_rssi_to_pct(r));
    for (int i = 0; i < 256; ++i) {
        char text[48];
        std::snprintf(text, sizeof(text), "\\x%02X-test\\x%02x\\xzz\\x9", i, 255-i);
        assert(decode_wifi_hex_escapes(text) == legacy_wifi::decode_wifi_hex_escapes(text));
    }
    Networks old, cur;
    for (int rssi : {-101,-65,-65,-66,-44}) for (int freq : {0, 2412, 4899, 4900, 5180}) {
        for (auto name : {" A ", "\\x41", "\\x00", "\\x00 \\x00", "\t", "Тест", "\\xfF"}) {
            std::string caps = rssi == -44 ? "" : (freq >= 4900 ? "OPEN" : "WPA2");
            legacy_wifi::upsert_wifi_scan_network(old, name, rssi, freq, caps);
            upsert_wifi_scan_network(cur, name, rssi, freq, caps);
            compare(old, cur);
        }
    }
    json::Value status;
    assert(json::Parser::parse(R"({"connected":true,"ssid":"Main","saved":[{"ssid":"Beta","networkId":7},{"ssid":"Main","networkId":18}]})", status));
    auto rows = check(wpa, "02:00:00:00:00:01\t2412\t-29\t[ESS]\tGuest\n"
                           "02:00:00:00:00:02\t5180\t-80\t[WPA2]\tBeta\n");
    const auto list = build_wifi_scan_networks_json(rows, &status);
    assert(list.is_arr() && list.arr_val.size() == 3);
    assert(list.arr_val[0].get("connected")->as_bool() && list.arr_val[0].get("networkId")->as_int() == 18);
    assert(list.arr_val[1].get("saved")->as_bool() && list.arr_val[1].get("networkId")->as_int() == 7);
    assert(list.arr_val[2].get("ssid")->as_str() == "Guest" && list.arr_val[2].get("signalPct")->as_int() == 100);
}

void generated_batches() {
    // The same scan encoded in three formats. Check both the legacy parser
    // and agreement between independent sources, including repeated SSIDs.
    constexpr const char* caps[] = {"ESS", "WPA-PSK", "RSN", "SAE", "RSN-PSK-SAE", "802.1X", "WEP"};
    for (int batch = 0; batch < 12; ++batch) {
        std::string cli, linux_scan, android = "Latest scan results:\n";
        for (int i = 0; i < 96; ++i) {
            char address[24];
            std::snprintf(address, sizeof(address), "02:00:00:00:%02x:%02x",
                          static_cast<unsigned>(batch), static_cast<unsigned>(i));
            const std::string mac(address), end = i % 2 ? "\n" : "\r\n";
            const auto freq = std::to_string(i % 2 ? 5180 : 2437);
            const auto dbm = std::to_string(-((batch * 17 + i * 31) % 121));
            const std::string security = caps[(batch + i) % 7];
            const auto ssid = "Сеть " + std::to_string(i % 37);
            cli += mac + "\t" + freq + "\t" + dbm + "\t[" + security + "]\t" + ssid + end;
            android += mac + "   " + freq + "\t" + dbm + " [" + security + "]  1.2\t" + ssid + end;
            linux_scan += "BSS " + mac + end + "\tfreq: " + freq + end + "  signal: " + dbm +
                          ".00 dBm" + end + " SSID: " + ssid + end + "\t* Authentication suites: " + security + end;
        }
        const auto expected = check(wpa, cli);
        assert(expected.size() == 37);
        compare(expected, check(iw, linux_scan));
        compare(expected, check(dump, android));
    }
}
} // namespace

int main(int argc, char** argv) {
    // On-device comparison of a cached scan. Do not log nearby SSIDs or addresses.
    if (argc == 2) {
        const std::string source(argv[1]);
        assert(source == "dumpsys" || source == "iw" || source == "wpa");
        const std::string data(std::istreambuf_iterator<char>{std::cin}, {});
        const auto nets = check(source == "dumpsys" ? dump : source == "iw" ? iw : wpa, data);
        std::printf("Compared %zu networks\n", nets.size());
        return nets.empty() ? 2 : 0;
    }
    handoff_between_sources();
    merge_and_saved_profiles();
    table_boundaries();
    generated_batches();
    std::puts("Wi-Fi scan parity passed (3 formats, 3456 generated observations)");
}
