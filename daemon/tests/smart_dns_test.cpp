#include "assistant/dns_auto.hpp"
#include "assistant/smart_dns.hpp"
#include <cassert>
#include <vector>

int main() {
    const std::vector<unsigned char> question = {1,'x',0,0,1,0,1};
    assert(openstation::build_dns_a_question("generativelanguage.googleapis.com").size() == 39);
    std::vector<unsigned char> p = openstation::build_dns_query_packet(0x1234, question);
    p[2] = 0x81; p[3] = 0x80; p[6] = 0; p[7] = 1;
    const unsigned char answer[] = {0xc0,0x0c,0,1,0,1,0,0,0,30,0,4,144,31,159,147};
    p.insert(p.end(), answer, answer + sizeof(answer));
    auto valid = openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question);
    assert(valid.size() == 1 && valid[0] == "144.31.159.147");
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1235, question).empty());
    assert(openstation::parse_smart_dns_reply(p.data(), p.size() - 1, 0x1234, question).empty());
    p[13] = 'y';
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question).empty());
    p[13] = 'x'; p[p.size()-4] = 127;
    assert(openstation::parse_smart_dns_reply(p.data(), p.size(), 0x1234, question).empty());

    // CNAME followed by A record, plus rejection of 0.0.0.0 sinkhole
    std::vector<unsigned char> cname_pkt = openstation::build_dns_query_packet(0, question);
    cname_pkt[2] = 0x81; cname_pkt[3] = 0x80; cname_pkt[6] = 0; cname_pkt[7] = 3;
    const unsigned char cname_rr[] = {0xc0,0x0c,0,5,0,1,0,0,0,60,0,3,1,'p',0};
    const unsigned char sink_rr[]  = {0xc0,0x0c,0,1,0,1,0,0,0,60,0,4,0,0,0,0};
    const unsigned char real_rr[]  = {0xc0,0x0c,0,1,0,1,0,0,0,60,0,4,153,80,200,170};
    cname_pkt.insert(cname_pkt.end(), cname_rr, cname_rr + sizeof(cname_rr));
    cname_pkt.insert(cname_pkt.end(), sink_rr, sink_rr + sizeof(sink_rr));
    cname_pkt.insert(cname_pkt.end(), real_rr, real_rr + sizeof(real_rr));
    auto cname_ips = openstation::parse_smart_dns_reply(cname_pkt.data(), cname_pkt.size(), 0, question);
    assert(cname_ips.size() == 1 && cname_ips[0] == "153.80.200.170");
    // Drop unrelated owners and invalid compression pointers. A valid
    // alias may appear after its address in the answer section.
    auto packet = openstation::build_dns_query_packet(0, question);
    packet[2] = 0x81; packet[3] = 0x80; packet[7] = 1;
    packet.insert(packet.end(), {1,'P',0});
    packet.insert(packet.end(), real_rr+2, real_rr+sizeof(real_rr));
    const auto parse = [&] { return openstation::parse_smart_dns_reply(packet.data(),packet.size(),0,question); };
    assert(parse().empty());
    packet[7] = 2;
    packet.insert(packet.end(), cname_rr,cname_rr+sizeof(cname_rr));
    assert(parse()==cname_ips);
    packet[13]='X';
    assert(parse()==cname_ips);
    packet[19]=0xc0; packet[20]=19;
    assert(parse().empty());
    assert(openstation::build_dns_a_question(std::string("a\0b",3)).empty());
    assert(openstation::build_dns_a_question(std::string(64,'a')).empty());
    assert(openstation::build_dns_query_packet(42,{}).empty());

    // DoH base64url encoding check for generativelanguage.googleapis.com
    auto g_pkt = openstation::build_dns_query_packet(0, openstation::build_dns_a_question("generativelanguage.googleapis.com"));
    assert(openstation::base64url_encode_nopad(g_pkt.data(), g_pkt.size()) ==
           "AAABAAABAAAAAAAAEmdlbmVyYXRpdmVsYW5ndWFnZQpnb29nbGVhcGlzA2NvbQAAAQAB");

    // Pick lowest-ping DNS where Gemini works; never pick faster non-working DNS
    std::vector<openstation::DnsProbeResult> candidates = {
        {"xbox-dns.ru", "Xbox DNS", true, 19, -1, false, "", "blocked", true},
        {"dns.comss.one", "Comss DNS", true, 32, 42, false, "", "1007", false},
        {"free.pereval.top", "Pereval", true, 89, 510, true, "153.80.200.170", "", true},
        {"dns.malw.link", "Malw DNS", true, 46, 300, true, "179.254.166.171", "", false},
    };
    assert(openstation::pick_best_dns_index(candidates, true) == 3); // 46ms malw wins for Gemini proxy IP
    // Android Private DNS strictly requires DoT (TCP/853): must skip 46ms malw (dot_ok=false) and pick pereval!
    assert(openstation::pick_best_private_dns_index(candidates, true) == 2);
    candidates[3].gemini_ok = false;
    assert(openstation::pick_best_dns_index(candidates, true) == 2); // 89ms pereval wins when others fail Gemini
    candidates[2].gemini_ok = false;
    assert(openstation::pick_best_dns_index(candidates, true) == candidates.size());
    assert(openstation::pick_best_dns_index(candidates, false) == 0); // fallback smart DNS ping when require_gemini=false
    // Private DNS fallback picks dot_ok smart DNS (xbox-dns.ru) and never a dot_ok=false server
    assert(openstation::pick_best_private_dns_index(candidates, true) == candidates.size());
    assert(openstation::pick_best_private_dns_index(candidates, false, true) == 0);
    candidates[0].dot_ok = false;
    candidates[2].dot_ok = false;
    assert(openstation::pick_best_private_dns_index(candidates, false, false) == candidates.size());
    using namespace openstation;
    assert(next_dns_check(true, false, false, 1, 900000) == DnsCheck::None);
    assert(next_dns_check(true, false, false, 1, 900001) == DnsCheck::Periodic);
    assert(next_dns_check(true, true, true, 1, 900002) == DnsCheck::None);
    assert(next_dns_check(true, true, false, 1, 900002) == DnsCheck::None);
    assert(next_dns_check(true, false, true, 900000, 900001) == DnsCheck::Location);
    assert(next_dns_check(false, false, true, 1, 999999) == DnsCheck::None);
    assert(next_dns_check(true, false, false, 0, 20) == DnsCheck::Start);
    DnsRecovery recovery;
    recovery.observe("");
    assert(recovery.due(true, false, true, 0, 10) == DnsCheck::None);
    recovery.observe("192.0.2.1");
    assert(recovery.due(true, false, false, 0, 20) == DnsCheck::Start);
    int64_t t = 30;
    for (const int delay : {15000, 60000, 180000}) {
        recovery.completed(t, true);
        assert(recovery.due(true, false, false, t, t + delay - 1) == DnsCheck::None);
        assert(recovery.due(true, true, false, t, t + delay) == DnsCheck::None);
        assert(recovery.due(false, false, false, t, t + delay) == DnsCheck::None);
        assert(recovery.due(true, false, false, t, t + delay) == DnsCheck::Retry);
        assert(recovery.due(true, false, true, t, t + delay) == DnsCheck::Location);
        t += delay;
    }
    recovery.completed(t, true);
    assert(recovery.due(true, false, false, t, t + 300000) == DnsCheck::None);
    assert(recovery.due(true, false, false, t, t + kDnsIntervalMs) == DnsCheck::Periodic);
    recovery.observe("192.0.2.2");
    assert(recovery.due(true, true, false, t, t + 1) == DnsCheck::None);
    assert(recovery.due(true, false, false, t, t + 1) == DnsCheck::Network);
    recovery.completed(t + 2, true);
    assert(recovery.retry_at == t + 15002);
    recovery.completed(t + 3, false);
    assert(recovery.retry_at == 0 && recovery.retry_count == 0);
    recovery.observe("");
    recovery.observe("192.0.2.2");
    assert(recovery.due(true, false, false, t, t + 4) == DnsCheck::Network);
    recovery.completed(t + 4, false);
    assert(recovery.due(true, false, false, t, t + 5) == DnsCheck::None);
    candidates = {
        {"one","",true,1,80,true,"1.1.1.1","",true,45},
        {"two","",true,35,55,true,"2.2.2.2","",true,55},
        {"public","",false,20,20,true,"3.3.3.3","",true,10},
        {"bad","",true,1,1,false,"","",true,1},
        {"doh","",true,1,1,true,"4.4.4.4","",false,1},
    };
    assert(choose_private_dns(candidates,"one",false,true,true)==0); // 15 ms jitter
    assert(choose_private_dns(candidates,"one",false,true,false)==1);
    assert(choose_private_dns(candidates,"one",false,false,false)==2);
    candidates[2].manual_only=true;
    assert(choose_private_dns(candidates,"one",false,false,false)==1);
    candidates[2].manual_only=false;
    assert(choose_private_dns(candidates,"two",true,true,true)==0);
    candidates[0].tls_ms = 210;
    assert(choose_private_dns(candidates,"one",false,true,true)==1);
    assert(choose_private_dns(candidates,"one",false,true,true,true)==0); // verified Live
    assert(choose_private_dns(candidates,"one",true,true,true,true)==1); // explicit denial
    candidates[0].dot_ok=false;
    assert(choose_private_dns(candidates,"one",false,true,true,true)==1); // failed resolver
    candidates[0].dot_ok = candidates[1].dot_ok = false;
    assert(choose_private_dns(candidates,"one",true,true,false)==candidates.size());
    candidates[2].working_ip.clear();
    assert(choose_private_dns(candidates,"one",false,false,false)==candidates.size());
    // Real failure sequence: rotating records at two providers used to
    // win by TLS latency even after the API had refused both of them.
    using Verdict = GeminiSetupCheck;
    const std::string comss = "dns.comss.one", xbox = "xbox-dns.ru", dagami = "dns.dagami.ru";
    candidates = {
        {comss, "", true, 30, 70, true, "192.0.2.1", "", true, 20},
        {xbox, "", true, 25, 100, true, "192.0.2.2", "", true, 15},
        {dagami, "", true, 40, 750, true, "192.0.2.3", "", true, 30},
        {"incomplete", "", true, 2, 1, true, "192.0.2.4", "", false, 1},
        {"public", "", false, 1, 1, true, "192.0.2.5", "", true, 1},
        {"duplicate", "", true, 1, 140, true, "192.0.2.2", "", true, 12}
    };
    DnsLiveHistory history;
    DnsLiveScan first_scan;
    std::vector<std::string> calls;
    const auto only_dagami = [&](const std::string& peer) {
        calls.push_back(peer);
        return peer == "192.0.2.3" ? Verdict::Ready : Verdict::Location;
    };
    assert(first_scan.select(candidates,history,1,comss,"",true,false,only_dagami)==2);
    assert((calls == std::vector<std::string>{"192.0.2.1","192.0.2.2","192.0.2.3"}));
    assert(history.denied_until.size()==2);
    candidates[0].working_ip = "192.0.2.11";
    candidates[1].working_ip = candidates[5].working_ip = "192.0.2.12";
    candidates.resize(5);
    calls.clear();
    DnsLiveScan rotation;
    rotation.location = true;
    assert(rotation.select(candidates,history,2,xbox,"",false,false,only_dagami)==2);
    assert(calls.size()==1 && calls.front()=="192.0.2.3");
    calls.clear();
    DnsLiveScan periodic;
    assert(periodic.select(candidates,history,3,dagami,"192.0.2.3",false,true,only_dagami)==2);
    assert(calls.empty()); // No new Live sessions for the healthy incumbent.
    DnsLiveScan same_ip_new_host;
    assert(same_ip_new_host.select(candidates,history,4,xbox,"192.0.2.3",false,true,only_dagami)==2);
    assert(calls.size()==1); // Confirm before changing Android settings.
    DnsLiveScan expired;
    calls.clear();
    assert(expired.select(candidates,history,kDnsIntervalMs+1,dagami,"192.0.2.3",false,true,only_dagami)==2);
    assert(calls.empty() && history.denied_until.empty());

    DnsLiveScan denied;
    assert(denied.select(candidates,history,1,"","",false,false,
        [](auto&) { return Verdict::Location; })==candidates.size());
    assert(denied.attempted.size()==3 && denied.location && !denied.refused);
    history = {};
    DnsLiveScan key_error;
    assert(key_error.select(candidates,history,1,"","",false,false,
        [](auto&) { return Verdict::Refused; })==candidates.size());
    assert(key_error.attempted.size()==1 && key_error.refused && history.denied_until.empty());
    DnsLiveScan cancelled;
    assert(cancelled.select(candidates,history,1,"","",false,false,
        [](auto&) { return Verdict::Aborted; })==candidates.size());
    assert(cancelled.attempted.size()==1 && cancelled.aborted && history.denied_until.empty());
    assert(!cancelled.retryable() && !denied.retryable() && !key_error.retryable());
    DnsLiveScan mixed;
    DnsLiveHistory mixed_history;
    // A slow smart resolver failed to complete setup, then another peer
    // denied the location. A subsequent attempt can still succeed.
    assert(mixed.select(candidates,mixed_history,1,"","",false,false,
        [](auto& ip) { return ip == "192.0.2.3" ? Verdict::Transport : Verdict::Location; }) == candidates.size());
    assert(mixed.rejected && mixed.transport_failed && mixed.retryable());
    assert(!mixed_history.denied_until.count(dagami));
    DnsRecovery after_timeout;
    after_timeout.completed(10, mixed.retryable());
    assert(after_timeout.due(true,true,false,10,15010)==DnsCheck::None);
    assert(after_timeout.due(true,false,false,10,15010)==DnsCheck::Retry);
    DnsLiveScan second;
    assert(second.select(candidates,mixed_history,15010,"","",false,false,only_dagami)==2);
    DnsLiveScan refusal_after_timeout;
    DnsLiveHistory transient;
    int hits = 0;
    assert(refusal_after_timeout.select(candidates,transient,1,"","",false,false,
        [&](auto&) { return ++hits == 1 ? Verdict::Transport : Verdict::Refused; }) == candidates.size());
    assert(!refusal_after_timeout.retryable());
    DnsLiveScan lost;
    int attempts=0;
    assert(lost.select(candidates,history,1,"","",false,false,
        [&](auto&) { return ++attempts == 1 ? Verdict::Transport : Verdict::Ready; })==1);
    assert(attempts==2 && history.denied_until.empty());
    // Android rejected an otherwise healthy resolver. Do not retry its IP.
    assert(lost.select(candidates,history,1,"","",false,false,
        [](auto&) { return Verdict::Ready; })==2);
    return 0;
}
