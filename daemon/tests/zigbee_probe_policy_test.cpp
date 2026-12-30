#include "zigbee/zigbee_probe_policy.hpp"
#include "test_directory.hpp"

#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

openstation::zigbee::ZigbeeProbePaths test_paths(const std::string& root) {
    openstation::zigbee::ZigbeeProbePaths p;
    p.dev_zigbee_uart = root + "/zigbee_uart";
    p.dev_lp_uart = root + "/lp_uart";
    p.dev_tty_s4 = root + "/ttyS4";
    p.dev_tty_s2 = root + "/ttyS2";
    p.dt_root = root + "/dt";
    p.sys_zigbee = root + "/sys_zigbee";
    p.kernel_module.clear();
    p.pcba_ids_path = root + "/pcba";
    p.loaded_dt_path = root + "/dt/amlogic-dt-id";
    p.prefer_tty_s2 = false;
    return p;
}

void write_file_str(const std::string& p, const std::string& body) {
    int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert(fd >= 0);
    assert(::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size()));
    ::close(fd);
}

std::string read_file_str(const std::string& p) {
    return openstation::zigbee::probe_detail::read_small_clean(p, 1024);
}

void test_0008_without_zigbee() {
    TestDirectory dir("zigbee_probe");
    const auto& root = dir.path();
    ::mkdir((root + "/dt").c_str(), 0755);
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev3f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":8}])");

    auto p = test_paths(root);
    p.kernel_module = root + "/zigbee-control.ko";

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(!r.hardware_present);
    assert(!r.expected_by_hw);
    assert(!r.dt_present);
    assert(!r.pcba_has_zigbee);
    assert(r.diagnostic_error.empty());
}

void test_fallback_ttys4_creates_symlink_and_powers_zb_power() {
    TestDirectory dir("zigbee_probe");
    const auto& root = dir.path();
    ::mkdir((root + "/dt").c_str(), 0755);
    ::mkdir((root + "/dt/zigbee").c_str(), 0755);
    write_file_str(root + "/dt/zigbee/status", "okay");
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev40f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":53}])");
    write_file_str(root + "/ttyS4", "");
    write_file_str(root + "/zigbee-control.ko", "dummy");

    bool insmod_called = false;
    auto p = test_paths(root);
    p.kernel_module = root + "/zigbee-control.ko";
    p.insmod_hook = [&](const std::string&) {
        insmod_called = true;
        ::mkdir((root + "/sys_zigbee").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-power").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-reset").c_str(), 0755);
        ::mkdir((root + "/sys_zigbee/zb-boot").c_str(), 0755);
        write_file_str(root + "/sys_zigbee/zb-power/value", "0\n");
        write_file_str(root + "/sys_zigbee/zb-reset/value", "0\n");
        write_file_str(root + "/sys_zigbee/zb-boot/value", "0\n");
        return true;
    };

    bool tried = false;
    const auto r = openstation::zigbee::probe_zigbee_hardware(p, &tried);
    assert(tried && insmod_called);
    assert(r.hardware_present);
    assert(r.dt_present);
    assert(r.pcba_has_zigbee);
    assert(r.ctrl_present);
    assert(r.uart_path == p.dev_zigbee_uart);
    assert(read_file_str(root + "/sys_zigbee/zb-power/value") == "1");
}

void test_00053_wrong_dtb_diagnostic() {
    TestDirectory dir("zigbee_probe");
    const auto& root = dir.path();
    ::mkdir((root + "/dt").c_str(), 0755);
    write_file_str(root + "/dt/amlogic-dt-id", "g12a_s905x2_rev3f\n");
    write_file_str(root + "/pcba", R"([{"name":"bp","model":53}])");

    auto p = test_paths(root);
    p.try_repair_fs = false;

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(!r.hardware_present);
    assert(r.expected_by_hw);
    assert(r.pcba_has_zigbee);
    assert(!r.dt_present);
    assert(!r.diagnostic_error.empty());
}

void test_lp_uart_fallback_without_symlink() {
    TestDirectory dir("zigbee_probe");
    const auto& root = dir.path();
    ::mkdir((root + "/dt").c_str(), 0755);
    ::mkdir((root + "/dt/zigbee").c_str(), 0755);
    write_file_str(root + "/dt/zigbee/status", "okay");
    write_file_str(root + "/lp_uart", "");

    const auto p = test_paths(root);

    const auto r = openstation::zigbee::probe_zigbee_hardware(p);
    assert(r.hardware_present);
    assert(r.uart_path == p.dev_zigbee_uart);
}

} // namespace

int main() {
    test_0008_without_zigbee();
    test_fallback_ttys4_creates_symlink_and_powers_zb_power();
    test_00053_wrong_dtb_diagnostic();
    test_lp_uart_fallback_without_symlink();
    std::printf("zigbee_probe_policy_test: OK\n");
    return 0;
}
