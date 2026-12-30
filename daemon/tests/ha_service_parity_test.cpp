#ifdef NDEBUG
#undef NDEBUG
#endif
#define OPENSTATION_HA_PARITY 1
#include "net/ha_policy.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

int main() {
    namespace h = openstation::ha_policy;
    const std::vector<std::string> domains = {"light","switch","fan","cover","climate","vacuum",
        "media_player","scene","script","sensor","binary_sensor","automation","input_boolean","button",
        "lock","humidifier","water_heater","homeassistant","esphome","custom","",".","..","a/b","abc?x",
        "other.","Foo","дом","esphome.service",std::string("abc\0d",5),std::string(129,'x')};
    const std::vector<std::string> names = {"","turn_on","turn_off","toggle","trigger","lock","unlock",
        "open_cover","close_cover","read_v","echo","restart","foo.bar","/","../x","read?","*",std::string(128,'a'),
        std::string(129,'b'),std::string("ok\0bad",6)};
    const std::vector<std::string> targets = {"","all","light.desk","sensor.a","x.y.z","a.",".b","x.y\n",
        "ab/c.def","x.*","x.1",std::string("a.b\0",4),"a."+std::string(126,'x'),"a."+std::string(127,'x'),
        std::string(128,'x')+"."+std::string(128,'y')};
    unsigned decisions=0, fields=0, sensors=0;
    for (auto list : {&domains,&names,&targets}) for (const auto& text : *list)
        for (auto kind : {h::UiDomain,h::VoiceDomain,h::Name,h::Qualified,h::Entity}) {
            assert(h::field(kind,text)==h::native::field(kind,text));
            ++fields;
        }
    for (const auto& domain : domains) {
        for (const auto& service : names) for (const auto& entity : targets) for (uint8_t flags=0;flags<8;++flags) {
            assert(h::decide(domain,service,entity,flags)==h::native::decide(domain,service,entity,flags));
            ++decisions;
        }
        for (auto dc : {"temperature","humidity","illuminance","battery","power","energy","door","window",
                        "motion","occupancy","presence","smoke","gas","moisture","voltage","foreign",""})
            for (bool filter : {true,false}) {
                assert(h::sensor(domain,dc,filter)==h::native::sensor(domain,dc,filter));
                ++sensors;
            }
    }
    std::printf("PASS HA %u service decisions, %u fields, %u sensors\n",decisions,fields,sensors);
}
