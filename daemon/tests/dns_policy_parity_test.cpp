#include "assistant/dns_auto.hpp"
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <random>
#include <thread>
#include <tuple>

using namespace openstation;

namespace {
size_t reference(const std::vector<DnsProbeResult>& rows, const std::string& current,
                 bool region, bool smart, bool stable, bool keep) {
    auto pick=rows.size(), incumbent=pick;
    auto priority=[&](auto& r) {
        return region && current==r.host ? 2 : (smart && !r.is_smart_dns ? 1 : 0);
    };
    auto latency=[](auto& r) { return r.tls_ms + std::max(0,r.dns_ms); };
    for (size_t i=0;i<rows.size();++i) {
        const auto& r=rows[i];
        if (!r.gemini_ok || !r.dot_ok || r.working_ip.empty() || r.tls_ms<0 ||
            r.manual_only || (region && !r.is_smart_dns)) continue;
        if (r.host==current) incumbent=i;
        if (pick==rows.size() || std::make_pair(priority(r),latency(r)) <
            std::make_pair(priority(rows[pick]),latency(rows[pick]))) pick=i;
    }
    if (stable && !region && incumbent<rows.size() &&
        priority(rows[incumbent])==priority(rows[pick])) {
        const int time=latency(rows[pick]);
        if (keep || latency(rows[incumbent])<=time+std::max(20,time/8)) return incumbent;
    }
    return pick;
}
struct Batch {
    std::array<std::atomic<int>,317> seen{};
    std::atomic<int> busy{0}, peak{0}, calls{0};
    bool cancel=false;
    Batch(){for (auto& i:seen) i.store(0); }
};
extern "C" uint32_t visit(void* raw,size_t i) noexcept {
    auto& batch=*static_cast<Batch*>(raw);
    assert(i<batch.seen.size() && batch.seen[i]++==0);
    ++batch.calls;
    const int active=++batch.busy;
    int peak=batch.peak.load();
    while (active>peak && !batch.peak.compare_exchange_weak(peak,active)) {}
    std::this_thread::sleep_for(std::chrono::microseconds(20));
    --batch.busy;
    return !batch.cancel;
}
}
int main() {
    std::mt19937 rng(29281);
    const auto& providers=known_dns_servers();
    assert(providers.size()>=16);
    std::set<std::string> unique;
    for (const auto& spec:providers) {
        assert(unique.insert(spec.host).second);
        assert(!build_dns_a_question(spec.host).empty());
    }
    for (int k=0;k<20000;++k) {
        const bool busy=rng()%2, enabled=rng()%2, location=rng()%2;
        const int64_t last=rng()%2 ? rng()%86400000 : 0;
        const auto now=last+int64_t(rng()%1800000);
        const auto expected=busy || !enabled ? DnsCheck::None : location ? DnsCheck::Location :
            !last ? DnsCheck::Start : now-last>=900000 ? DnsCheck::Periodic : DnsCheck::None;
        assert(next_dns_check(enabled,busy,location,last,now)==expected);
        std::vector<DnsProbeResult> rows(rng()%17);
        for (size_t j=0;j<rows.size();++j) {
            auto& r=rows[j];
            r.host=std::to_string(j);
            r.gemini_ok=(rng()%3)!=0;
            r.dot_ok=(rng()%4)!=0;
            r.is_smart_dns=(rng()%2)!=0;
            if (rng()%7) r.working_ip="1.1.1."+r.host;
            r.tls_ms=int(rng()%210)-5;
            r.dns_ms=int(rng()%150)-10;
            r.manual_only=(rng()%15)==0;
        }
        const auto current=std::to_string(rng()%10);
        for (int m=0;m<16;++m) {
            const bool region=m&1,smart=m&2,stable=m&4,keep=m&8;
            assert(choose_private_dns(rows,current,region,smart,stable,keep)==
                   reference(rows,current,region,smart,stable,keep));
        }
    }
    Batch batch;
    dns_rust::os_dns_scan(&batch,batch.seen.size(),visit);
    assert(batch.busy==0 && batch.peak<=8 && batch.calls==317);
    for (auto& i:batch.seen) assert(i==1);
    Batch cancel;
    cancel.cancel=true;
    dns_rust::os_dns_scan(&cancel,cancel.seen.size(),visit);
    assert(cancel.busy==0 && cancel.calls>=1 && cancel.calls<=8);
    assert(dns_rust::os_dns_pick(nullptr,77,0)==77);
    assert(dns_rust::os_dns_parse(nullptr,99,1,nullptr,0,nullptr,0)==0);
    assert(dns_rust::os_dns_encode(2,0,nullptr,2,nullptr,9)==0);
    uint8_t bytes[]={1,2,3}, dest[]={42,43};
    assert(dns_rust::os_dns_encode(2,0,bytes,3,dest,2)==0);
    assert(dest[0]==42 && dest[1]==43);
    puts("DNS: 320000 choices, 20000 scheduler checks, bounded workers and cancellation passed");
}
