#pragma once

#include "assistant/speech_adapters.hpp"
#include <string_view>

namespace openstation::speech::fish_live {

inline std::string event(const std::string& kind, const std::string& text = {}) {
    std::string out(1, kind == "text" ? '\x82' : '\x81');
    mp_detail::pack_str(out, "event");
    mp_detail::pack_str(out, kind);
    if (kind == "text") {
        mp_detail::pack_str(out, "text");
        mp_detail::pack_str(out, text);
    }
    return out;
}

inline std::string start(const std::string& voice) {
    const auto ref = trim(voice);
    std::string out = "\x82\xa5" "event\xa5start\xa7request";
    out.push_back(ref.empty() ? '\x83' : '\x84');
    mp_detail::pack_str(out, "text");
    mp_detail::pack_str(out, "");
    mp_detail::pack_str(out, "format");
    mp_detail::pack_str(out, "mp3");
    mp_detail::pack_str(out, "latency");
    mp_detail::pack_str(out, "balanced");
    if (!ref.empty()) {
        mp_detail::pack_str(out, "reference_id");
        mp_detail::pack_str(out, ref);
    }
    return out;
}

// Fish sends MessagePack maps, not bare MP3 frames. Limit nesting when skipping metadata.
class Reader {
public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}
    bool empty() const { return bytes_.empty(); }
    bool map(uint32_t& n) {
        uint32_t t;
        return integer(1, t) && ((t >= 0x80 && t <= 0x8f && (n = t & 15, true)) ||
                                ((t == 0xde || t == 0xdf) && integer(t == 0xde ? 2 : 4, n)));
    }
    bool str(std::string_view& out, bool bin = false) {
        uint32_t t, n;
        if (!integer(1, t)) return false;
        if (!bin && (t & 0xe0) == 0xa0) return take(t & 31, out);
        const uint32_t first = bin ? 0xc4 : 0xd9;
        return t >= first && t <= first + 2 && integer(1u << (t - first), n) && take(n, out);
    }
    bool skip(unsigned depth = 0) {
        uint32_t t, n = 0;
        if (depth == 8 || !integer(1, t)) return false;
        if (t <= 0x7f || t >= 0xe0 || t == 0xc0 || t == 0xc2 || t == 0xc3) return true;
        if ((t & 0xe0) == 0xa0) n = t & 31;
        else if (t >= 0xc4 && t <= 0xc6) { if (!integer(1u << (t - 0xc4), n)) return false; }
        else if (t >= 0xd9 && t <= 0xdb) { if (!integer(1u << (t - 0xd9), n)) return false; }
        else if (t >= 0xca && t <= 0xd3) n = t <= 0xcb ? (4u << (t - 0xca)) : (1u << ((t - 0xcc) % 4));
        else {
            bool pairs = (t & 0xf0) == 0x80 || t >= 0xde;
            if (t >= 0x80 && t <= 0x9f) n = t & 15;
            else if (t >= 0xdc && t <= 0xdf) { if (!integer(2u << (t & 1), n)) return false; }
            else return false;
            if (n > bytes_.size() / (pairs ? 2 : 1)) return false;
            for (size_t i = 0; i < size_t(n) * (pairs ? 2 : 1); ++i)
                if (!skip(depth + 1)) return false;
            return true;
        }
        std::string_view unused;
        return take(n, unused);
    }
private:
    bool integer(unsigned len, uint32_t& n) {
        std::string_view b;
        if (!take(len, b)) return false;
        n = 0;
        for (unsigned char c : b) n = (n << 8) | c;
        return true;
    }
    bool take(size_t len, std::string_view& out) {
        if (len > bytes_.size()) return false;
        out = bytes_.substr(0, len);
        bytes_.remove_prefix(len);
        return true;
    }
    std::string_view bytes_;
};

enum class Kind { Audio, Finished, Error, Ignore, Invalid };
inline Kind parse(std::string_view bytes, std::string_view& audio) {
    audio = {};
    Reader r(bytes);
    uint32_t n;
    if (!r.map(n) || n > 32) return Kind::Invalid;
    std::string_view kind, reason, data;
    while (n--) {
        std::string_view key;
        if (!r.str(key)) return Kind::Invalid;
        const bool ok = key == "event" ? r.str(kind) : key == "reason" ? r.str(reason) :
                        key == "audio" ? r.str(data, true) : r.skip();
        if (!ok) return Kind::Invalid;
    }
    if (!r.empty() || kind.empty()) return Kind::Invalid;
    if (kind == "finish") return reason == "stop" ? Kind::Finished : Kind::Error;
    if (kind == "error") return Kind::Error;
    if (kind != "audio") return Kind::Ignore;
    audio = data;
    return data.data() ? Kind::Audio : Kind::Invalid;
}

} // namespace openstation::speech::fish_live
