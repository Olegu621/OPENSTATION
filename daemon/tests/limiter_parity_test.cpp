#define OPENSTATION_LIMITER_PARITY 1
#include "hw/pro_dynamics_f64.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation::dsp_f64;
namespace {
using Chunk = std::array<double, 960>;
constexpr double inf = std::numeric_limits<double>::infinity();
constexpr double invalid = std::numeric_limits<double>::quiet_NaN();

void detector() {
    LimiterReference reference;
    ProL2LimiterF64 rust;
    ProL2Config cfg;
    for (size_t i = 0; i < 48000; ++i) {
        if (i % 79 == 0) {
            cfg.true_peak = (i % 3) != 0;
            cfg.oversampling = i % 2 ? 8 : 4;
            rust.configure(cfg);
            reference.configure(cfg);
        }
        const double left = (i % 31 ? 0. : 1.) + .3 * std::sin(i * .15);
        const double right = .9 * std::cos(i * 1.15);
        double a, b, x, y;
        reference.detect_true_peak_sample(left,right,a,b);
        rust.detect_true_peak_sample(left,right,x,y);
        assert(std::abs(a-x)<1e-12 && std::abs(b-y)<1e-12);
    }
    std::puts("PASS limiter 48000 peak detector pairs");
}

void stream() {
    LimiterReference reference;
    ProL2LimiterF64 rust;
    std::mt19937 rnd(484);
    auto sample = [&] { return (int(rnd() % 65536) - 32768) / 32768.; };
    ProL2Config cfg;
    double worst=0.;
    size_t frames=0;
    for (int block=0;block<2000;++block) {
        if (block%7==0) {
            cfg.style=static_cast<ProL2Style>((block/7)%4);
            cfg.true_peak=block%3 != 0;
            cfg.oversampling=(block%5) ? 4 : 8;
            cfg.lookahead_ms=(block%47)*.1;
            cfg.release_ms=block%871;
            cfg.stereo_link=(block%15)*.1;
            cfg.ceiling_dbtp=-(block%110)*.07;
            cfg.enabled=block%11 != 0;
            if (block%91==0) cfg.release_ms=cfg.stereo_link=invalid;
            if (block%77==0) cfg.ceiling_dbtp=cfg.lookahead_ms=inf;
        }
        reference.configure(cfg);
        rust.configure(cfg);
        if (block%41==0) {
            reference.reset();
            rust.reset();
        }
        const size_t sizes[]={1,7,48,199,240,480,511,512,959,960};
        const size_t n=sizes[block%10];
        const double scale=block%3==0 ? 2.4 : .105;
        Chunk l{},r{};
        for (size_t i=0;i<n;++i) {
            l[i]=block%17 ? sample()*scale : 0.;
            r[i]=block%13 ? sample()*1.92 : 0.;
        }
        if (block%61==0) {
            l[n-1]=inf;
            r[0]=invalid;
        }
        auto x=l,y=r;
        reference.process_stereo(l.data(),r.data(),n);
        rust.process_stereo(x.data(),y.data(),n);
        auto check=[&](double a,double b) {
            assert(std::isfinite(a) && std::isfinite(b));
            const double delta=std::abs(a-b);
            worst=std::max(worst,delta);
            if (delta>2e-8) {
                std::fprintf(stderr,"first difference at %d: %.15g vs %.15g\n",block,a,b);
                assert(false);
            }
        };
        auto ta=reference.telemetry(),tb=rust.telemetry();
        check(ta.last_gr_db,tb.last_gr_db);
        check(ta.max_true_peak_dbtp,tb.max_true_peak_dbtp);
        check(ta.momentary_lufs,tb.momentary_lufs);
        check(ta.short_term_lufs,tb.short_term_lufs);
        const double ceiling=std::pow(10.,(std::isfinite(cfg.ceiling_dbtp)
                             ?std::clamp(cfg.ceiling_dbtp,-6.,-0.05):-1.)/20.);
        for (size_t i=0;i<n;++i) {
            check(l[i],x[i]);
            check(r[i],y[i]);
            if (cfg.enabled) {
                assert(std::abs(x[i])<=ceiling+1e-12);
                assert(std::abs(y[i])<=ceiling+1e-12);
            }
        }
        if (n<l.size()) assert(x[n]==0. && y[n]==0.);
        frames+=n;
    }
    std::printf("PASS limiter %zu frames, 2000 blocks, max error %.9g\n",frames,worst);
}

template<class Effect>
long long benchmark(int rate) {
    Effect limiter;
    ProL2Config p;
    p.oversampling=rate;
    Chunk source{};
    for (size_t i=0;i<source.size();++i) source[i]=1.06*std::sin(i*.1)+.143*std::cos(i*1.7);
    volatile double sink=0.;
    auto start=std::chrono::steady_clock::now();
    for (int i=0;i<500;++i) {
        Chunk left=source,right=source;
        limiter.configure(p);
        limiter.process_stereo(left.data(),right.data(),480);
        sink=left[i%480]+right[479]+limiter.telemetry().last_gr_db;
    }
    auto elapsed=std::chrono::steady_clock::now()-start;
    assert(std::isfinite(sink));
    return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
}
}

int main() {
    detector();
    stream();
    for (int rate : {4,8}) {
        const auto cpp=benchmark<LimiterReference>(rate);
        const auto rust=benchmark<ProL2LimiterF64>(rate);
        std::printf("limiter %dx 240000 frames cpp=%lld rust=%lld us\n",rate,cpp,rust);
    }
}
