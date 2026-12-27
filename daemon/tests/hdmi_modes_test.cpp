#include "hw/hdmi_modes.hpp"
#include <cassert>

int main() {
    using namespace openstation::hdmi;
    Modes tv;
    tv.add("  480i60hz \n1080p50hz *\r\n1080p60hz\nnull edid\n\n");
    assert(tv.available.size() == 3 && tv.preferred == "1080p50hz");
    assert(!tv.allows("2160p60hz") && !tv.allows("null"));
    tv.add("1080p60hz\n2160p30hz\n 2160p60hz420* \r\n");
    tv.add("3840x2160p60hz\n2160p30hz\n../2160p\n");
    assert(tv.available.size() == 6);
    assert(tv.allows("2160p60hz420") && tv.allows("3840x2160p60hz"));
    assert(!tv.allows("2160p60hz") && !tv.allows("../2160p"));
    Modes next;
    next.add("1080p50hz\n");
    assert(!next.allows("2160p30hz"));
    next.connected = 0;
    next.add("2160p60hz");
    assert(!next.allows("1080p50hz") && !next.allows("2160p60hz"));
    assert(has_4k_vic("native Mode f1, VIC (native 16):\nColorDeepSupport 80\n16 31 97 4\nAudio"));
    assert(!has_4k_vic("native Mode f1, VIC (native 16):\n16 31 4 19 3 18\nAudio\n97"));
    assert(!has_4k_vic("97\n"));
    return 0;
}
