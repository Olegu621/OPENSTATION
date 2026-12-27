#include "assistant/dns_jobs.hpp"
#include <cassert>

using namespace openstation;
using Kind = DnsJobs::Kind;
int main() {
    DnsJobs jobs;
    assert(!jobs.active() && jobs.poll("").status == 404);
    assert(jobs.take() == Kind::None);
    auto first = jobs.submit(Kind::Compare);
    assert(jobs.active() && jobs.submit(Kind::Compare).body == first.body);
    assert(jobs.submit(Kind::Select).status == 409);
    assert(jobs.take() == Kind::Compare && jobs.take() == Kind::None);
    assert(jobs.poll("1").body == first.body);
    jobs.finish(HttpResponse::json("{}", 409));
    assert(!jobs.active() && jobs.poll("1").status == 409);
    auto second = jobs.submit(Kind::Select);
    assert(second.body != first.body && jobs.poll("1").status == 409);
    assert(jobs.take() == Kind::Select);
    jobs.finish(HttpResponse::json("{}"));
    assert(jobs.poll("1").status == 404 && jobs.poll("2").status == 200);

    std::atomic<bool> abort{false};
    assert(jobs.submit(Kind::Select, true).status == 409 && !jobs.active());
    // Disabling auto mode while a manual selection is still queued.
    jobs.submit(Kind::Select);
    jobs.cancel(abort);
    assert(abort.load() && jobs.take() == Kind::None && jobs.poll("3").status == 409);

    // Changing credentials after dequeue, before the worker enters the scan.
    auto active = jobs.submit(Kind::Select);
    assert(jobs.take() == Kind::Select);
    assert(jobs.submit(Kind::Select, true).body == active.body);
    jobs.cancel(abort);
    assert(!jobs.begin_scan(abort) && abort.load());
    jobs.finish(HttpResponse::json("{}"));
    assert(jobs.poll("4").status == 409 && !jobs.active());

    // Fresh requests can start normally. A location check can interrupt them.
    jobs.submit(Kind::Compare);
    assert(jobs.take() == Kind::Compare && jobs.begin_scan(abort) && !abort.load());
    jobs.cancel(abort);
    assert(abort.load());
    jobs.finish(HttpResponse::json("{}"));
    assert(jobs.poll("5").status == 409 && !jobs.active());
    assert(jobs.begin_scan(abort) && !abort.load());
}
