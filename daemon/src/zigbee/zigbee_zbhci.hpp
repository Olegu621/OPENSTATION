#pragma once

#include "zigbee/zigbee_protocol.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace openstation::zigbee::zbhci {

// Standard Telink ZBHCI frame commands (big-endian uint16 inside MuxFrame: cmd=hi, p2=lo, p3=len_hi, len8=len_lo).
inline constexpr uint16_t kCmdBdbCommissionFormation = 0x0001;
inline constexpr uint16_t kCmdBdbChannelSet = 0x0007;
inline constexpr uint16_t kCmdBdbDongleModeSet = 0x0008;
inline constexpr uint16_t kCmdBdbNodeDelete = 0x0009;
inline constexpr uint16_t kCmdMgmtPermitJoinReq = 0x0034;
inline constexpr uint16_t kCmdMgmtLeaveReq = 0x0035;
inline constexpr uint16_t kCmdLocalInfoReq = 0x0045;

inline constexpr uint16_t kCmdZclAttrRead = 0x0100;
inline constexpr uint16_t kCmdZclOnOffOn = 0x0140;
inline constexpr uint16_t kCmdZclOnOffOff = 0x0141;
inline constexpr uint16_t kCmdZclOnOffToggle = 0x0142;
inline constexpr uint16_t kCmdZclLevelMoveToWithOnOff = 0x0150;
inline constexpr uint16_t kCmdZclColorTempMoveTo = 0x0170;
inline constexpr uint16_t kCmdZclColorHueSatMoveTo = 0x0171;

// Responses / Indications from ZBHCI coprocessor.
inline constexpr uint16_t kRspAck = 0x8000;
inline constexpr uint16_t kRspMgmtPermitJoin = 0x8034;
inline constexpr uint16_t kIndDevAnnce = 0x8040;
inline constexpr uint16_t kIndNodeLeave = 0x8043;
inline constexpr uint16_t kRspLocalInfo = 0x8045;
inline constexpr uint16_t kRspZclAttrRead = 0x8100;
inline constexpr uint16_t kIndZclReport = 0x8102;

inline constexpr uint8_t kStatusSuccess = 0x00;
inline constexpr uint8_t kStatusIncorrectParams = 0x01;
inline constexpr uint8_t kStatusUnhandledCommand = 0x02;
inline constexpr uint8_t kStatusBusy = 0x03;

struct Ack {
    uint16_t orig_cmd = 0;
    uint8_t status = 0;
    uint8_t seq = 0;
};

struct LocalInfo {
    uint8_t dev_type = 0;
    uint8_t flags = 0;
    uint8_t channel = 0;
    uint16_t pan_id = 0xFFFF;
    uint64_t ext_pan_id = 0;
    uint16_t short_addr = 0xFFFE;
    uint64_t ieee = 0;
};

struct DevAnnce {
    uint16_t short_addr = 0xFFFF;
    uint64_t ieee = 0;
    uint8_t capability = 0;
};

inline uint16_t cmd_id(const MuxFrame& mf) {
    return static_cast<uint16_t>((static_cast<uint16_t>(mf.cmd) << 8) | mf.p2);
}

inline void write_be16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

inline uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline std::vector<uint8_t> encode(uint16_t cmd, const std::vector<uint8_t>& payload = {}) {
    return encode_mux_frame(
        static_cast<uint8_t>((cmd >> 8) & 0xFF),
        static_cast<uint8_t>(cmd & 0xFF),
        static_cast<uint8_t>((payload.size() >> 8) & 0xFF),
        payload);
}

inline std::optional<Ack> parse_ack(const MuxFrame& mf) {
    if (cmd_id(mf) != kRspAck || mf.payload.size() < 4) return std::nullopt;
    Ack a;
    a.orig_cmd = read_be16(mf.payload.data());
    a.status = mf.payload[2];
    a.seq = mf.payload[3];
    return a;
}

// Returns true when the coprocessor explicitly rejects our Spinel-over-Mux (0x90xx) frame
// with ZBHCI_CMD_ACKNOWLEDGE status=0x02 (UNHANDLED_COMMAND).
inline bool is_spinel_rejected_by_zbhci(const MuxFrame& mf) {
    const auto ack = parse_ack(mf);
    if (!ack) return false;
    return ((ack->orig_cmd & 0xFF00u) == 0x9000u) && (ack->status == kStatusUnhandledCommand);
}

// Verified against real YNDX-00053 rev376f 23-byte 0x8045 payload:
// 00 8f 00 ff ff 00 00 00 00 00 00 00 00 ff fe 3c 0b 4f ff fe 79 4c 2a
inline std::optional<LocalInfo> parse_local_info(const MuxFrame& mf) {
    if (cmd_id(mf) != kRspLocalInfo || mf.payload.size() < 23) return std::nullopt;
    const uint8_t* p = mf.payload.data();
    LocalInfo info;
    info.dev_type = p[0];
    info.flags = p[1];
    info.channel = p[2];
    info.pan_id = read_be16(p + 3);
    info.ext_pan_id = read_be64(p + 5);
    info.short_addr = read_be16(p + 13);
    info.ieee = read_be64(p + 15);
    return info;
}

inline std::optional<DevAnnce> parse_dev_annce(const MuxFrame& mf) {
    if (cmd_id(mf) != kIndDevAnnce || mf.payload.size() < 11) return std::nullopt;
    const uint8_t* p = mf.payload.data();
    DevAnnce a;
    a.short_addr = read_be16(p);
    a.ieee = read_be64(p + 2);
    a.capability = p[10];
    return a;
}

inline std::vector<uint8_t> build_permit_join(uint8_t duration_sec, uint16_t dst_addr = 0xFFFC, uint8_t tc_sig = 0x01) {
    std::vector<uint8_t> pay;
    write_be16(pay, dst_addr);
    pay.push_back(duration_sec);
    pay.push_back(tc_sig);
    return encode(kCmdMgmtPermitJoinReq, pay);
}

inline std::vector<uint8_t> build_channel_set(uint8_t channel) {
    return encode(kCmdBdbChannelSet, {channel});
}

inline std::vector<uint8_t> build_dongle_mode_set(uint8_t mode) {
    return encode(kCmdBdbDongleModeSet, {mode});
}

inline std::vector<uint8_t> build_node_delete(uint64_t ieee_be) {
    std::vector<uint8_t> pay;
    write_be64(pay, ieee_be);
    return encode(kCmdBdbNodeDelete, pay);
}

inline std::vector<uint8_t> build_mgmt_leave(uint16_t short_addr, uint64_t ieee_be) {
    std::vector<uint8_t> pay;
    write_be16(pay, short_addr);
    write_be64(pay, ieee_be);
    pay.push_back(0x00); // rejoin = false
    pay.push_back(0x00); // remove_children = false
    return encode(kCmdMgmtLeaveReq, pay);
}

// dstAddrMode: 0x02 = short unicast; srcEp=1, dstEp=ep
inline std::vector<uint8_t> build_zcl_onoff(uint16_t cmd, uint16_t short_addr, uint8_t dst_ep) {
    std::vector<uint8_t> pay;
    pay.push_back(0x02); // DST_ADDR_MODE_SHORT
    write_be16(pay, short_addr);
    pay.push_back(0x01); // srcEp
    pay.push_back(dst_ep ? dst_ep : 0x01);
    return encode(cmd, pay);
}

inline std::vector<uint8_t> build_zcl_level(uint16_t short_addr, uint8_t dst_ep, uint8_t level, uint16_t transition_ds = 3) {
    std::vector<uint8_t> pay;
    pay.push_back(0x02);
    write_be16(pay, short_addr);
    pay.push_back(0x01);
    pay.push_back(dst_ep ? dst_ep : 0x01);
    pay.push_back(level);
    write_be16(pay, transition_ds);
    return encode(kCmdZclLevelMoveToWithOnOff, pay);
}

inline std::vector<uint8_t> build_zcl_color_temp(uint16_t short_addr, uint8_t dst_ep, uint16_t mireds, uint16_t transition_ds = 3) {
    std::vector<uint8_t> pay;
    pay.push_back(0x02);
    write_be16(pay, short_addr);
    pay.push_back(0x01);
    pay.push_back(dst_ep ? dst_ep : 0x01);
    write_be16(pay, mireds);
    write_be16(pay, transition_ds);
    return encode(kCmdZclColorTempMoveTo, pay);
}

inline std::vector<uint8_t> build_zcl_hue_sat(uint16_t short_addr, uint8_t dst_ep, uint8_t hue, uint8_t sat, uint16_t transition_ds = 3) {
    std::vector<uint8_t> pay;
    pay.push_back(0x02);
    write_be16(pay, short_addr);
    pay.push_back(0x01);
    pay.push_back(dst_ep ? dst_ep : 0x01);
    pay.push_back(hue);
    pay.push_back(sat);
    write_be16(pay, transition_ds);
    return encode(kCmdZclColorHueSatMoveTo, pay);
}

// Build ZBHCI ZCL_ATTR_READ (0x0100): dstMode(1)=0x02, dstAddr(2 BE), srcEp(1), dstEp(1),
// profileId(2 BE)=0x0104, dir(1)=0, clusterId(2 BE), numAttr(1), attrIds(2 BE each).
inline std::vector<uint8_t> build_zcl_attr_read(uint16_t short_addr, uint8_t dst_ep,
                                                uint16_t cluster_id,
                                                const std::vector<uint16_t>& attr_ids) {
    std::vector<uint8_t> pay;
    pay.push_back(0x02);
    write_be16(pay, short_addr);
    pay.push_back(0x01);
    pay.push_back(dst_ep ? dst_ep : 0x01);
    write_be16(pay, 0x0104);
    pay.push_back(0x00);
    write_be16(pay, cluster_id);
    pay.push_back(static_cast<uint8_t>(attr_ids.size()));
    for (uint16_t aid : attr_ids) write_be16(pay, aid);
    return encode(kCmdZclAttrRead, pay);
}

struct ZclAttrMsg {
    uint16_t short_addr = 0xFFFF;
    uint8_t src_ep = 1;
    uint8_t dst_ep = 1;
    uint16_t cluster_id = 0;
    std::vector<uint8_t> zcl_frame; // synthesized standard ZCL ReportAttributes (0x0A) or ReadAttributesRsp (0x01)
};

// Parse Telink ZBHCI kIndZclReport (0x8102) and kRspZclAttrRead (0x8100) into a standard ZCL payload
// so ZigbeeManager::handle_zcl_message() decodes sensors, switches, lights, and Basic model/manufacturer!
inline std::optional<ZclAttrMsg> parse_zcl_attr_msg(const MuxFrame& mf) {
    const uint16_t cid = cmd_id(mf);
    const uint8_t* p = mf.payload.data();
    const size_t len = mf.payload.size();
    if (cid == kIndZclReport) {
        if (len < 7) return std::nullopt;
        ZclAttrMsg m;
        m.short_addr = read_be16(p);
        m.src_ep = p[2] ? p[2] : 1;
        m.dst_ep = p[3];
        m.cluster_id = read_be16(p + 4);
        const uint8_t num_attr = p[6];
        m.zcl_frame = {0x18, 0x00, 0x0A}; // server->client, disable default rsp, ReportAttributes (0x0A)
        size_t off = 7;
        uint8_t parsed_cnt = 0;
        for (uint8_t i = 0; i < num_attr && off + 3 <= len; ++i) {
            const uint16_t aid = read_be16(p + off);
            const uint8_t dtype = p[off + 2];
            off += 3;
            const size_t val_start = off;
            int64_t iv = 0; uint64_t uv = 0; bool bv = false; std::string sv;
            if (!skip_or_read_zcl_value(p, len, off, dtype, iv, uv, bv, sv)) break;
            write_le16(m.zcl_frame, aid);
            m.zcl_frame.push_back(dtype);
            m.zcl_frame.insert(m.zcl_frame.end(), p + val_start, p + off);
            ++parsed_cnt;
        }
        if (parsed_cnt == 0) return std::nullopt;
        return m;
    }
    if (cid == kRspZclAttrRead) {
        if (len < 8) return std::nullopt;
        ZclAttrMsg m;
        m.short_addr = read_be16(p);
        m.src_ep = p[2] ? p[2] : 1;
        m.dst_ep = p[3];
        const uint8_t seq = p[4];
        m.cluster_id = read_be16(p + 5);
        const uint8_t num_attr = p[7];
        m.zcl_frame = {0x18, seq, 0x01}; // ReadAttributesResponse (0x01)
        size_t off = 8;
        uint8_t parsed_cnt = 0;
        for (uint8_t i = 0; i < num_attr && off + 3 <= len; ++i) {
            const uint16_t aid = read_be16(p + off);
            const uint8_t st = p[off + 2];
            off += 3;
            write_le16(m.zcl_frame, aid);
            m.zcl_frame.push_back(st);
            if (st == 0x00) {
                if (off >= len) return std::nullopt;
                const uint8_t dtype = p[off++];
                const size_t val_start = off;
                int64_t iv = 0; uint64_t uv = 0; bool bv = false; std::string sv;
                if (!skip_or_read_zcl_value(p, len, off, dtype, iv, uv, bv, sv)) break;
                m.zcl_frame.push_back(dtype);
                m.zcl_frame.insert(m.zcl_frame.end(), p + val_start, p + off);
            }
            ++parsed_cnt;
        }
        if (parsed_cnt == 0) return std::nullopt;
        return m;
    }
    return std::nullopt;
}

} // namespace openstation::zigbee::zbhci
