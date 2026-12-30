#define OPENSTATION_PCM_PARITY 1
#include "hw/pro_dynamics_f64.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace openstation::dsp_f64;
namespace {

void convert() {
    // A binary64 clock used to drift by one sample at fractional ratios.
    // Check exact length, continuity and independent implementations.
    std::mt19937 gen(729);
    double max_delta = 0.;
    size_t tested = 0, packets = 0;
    for (int rate : {8000,11025,12000,16000,22050,24000,32000,44100,48000,88200,96000,192000}) {
        for (int channels : {1,2,4}) {
            std::vector<int16_t> pcm(rate * channels);
            for (auto& sample : pcm) sample = static_cast<int16_t>(gen());
            ResamplerReference prev;
            PolyphaseSincResamplerF64 current, stream;
            std::vector<double> l,r,a,b,x,y;
            prev.process_to_48k(pcm.data(),rate,rate,channels,a,b,false);
            current.process_to_48k(pcm.data(),rate,rate,channels,l,r,false);
            assert(l.size()==48000 && r.size()==48000 && a.size()==b.size());
            assert(a.size()==48000);
            for (size_t i=0;i<l.size();++i) {
                const double delta=std::max(std::abs(l[i]-a[i]),std::abs(r[i]-b[i]));
                assert(delta<1e-12);
                max_delta=std::max(max_delta,delta);
                if (channels==1) assert(l[i]==r[i]);
            }
            ResamplerReference fallback;
            std::vector<double> fl,fr;
            size_t pos=0, cursor=0;
            while(pos<static_cast<size_t>(rate)){
                const size_t n=std::min<size_t>(rate-pos,pos<32 ? 1 : (1+gen()%512));
                stream.process_to_48k(pcm.data()+pos*channels,n,rate,channels,x,y);
                fallback.process_to_48k(pcm.data()+pos*channels,n,rate,channels,fl,fr);
                assert(fl.size()==x.size() && fr.size()==y.size());
                assert(cursor+fl.size()<=a.size() && cursor+fr.size()<=b.size());
                assert(std::equal(fl.begin(),fl.end(),a.begin()+cursor));
                assert(std::equal(fr.begin(),fr.end(),b.begin()+cursor));
                pos+=n; ++packets;
                assert(cursor+x.size()==(pos*48000ULL+rate-1)/rate && x.size()==y.size());
                assert(std::equal(x.begin(),x.end(),l.begin()+cursor));
                assert(std::equal(y.begin(),y.end(),r.begin()+cursor));
                cursor+=x.size();
            }
            assert(cursor==48000);
            tested+=cursor;
            stream.reset();
            stream.process_to_48k(pcm.data(),rate,rate,channels,x,y);
            assert(x==l && y==r);
            stream.process_to_48k(nullptr,1,rate,channels,x,y);
            assert(x.empty() && y.empty());
        }
    }
    std::printf("PASS PCM %zu frames, %zu packets, exact lengths, delta %.9g\n",
                tested,packets,max_delta);
}

void quantize() {
    std::mt19937 gen(23);
    size_t tested=0;
    constexpr auto inf=std::numeric_limits<double>::infinity();
    for (uint64_t seed : {0ULL, 1ULL, 123456789ULL, ~0ULL}) {
        DitherReference prev(seed);
        TpdfDitherF64 current(seed);
        for (int pass=0; pass<320; ++pass) {
            if (pass%87==0) {current.reset(seed);prev.reset(seed);}
            const bool dither = (pass%4)!=0;
            const size_t n=gen()%1024+8;
            std::vector<double> l(n),r(n);
            for (size_t i=0;i<n;++i) {
                l[i]=static_cast<int>(gen())/1.5e9;
                r[i]=static_cast<int>(gen())/1.5e9;
            }
            l[0]=std::numeric_limits<double>::quiet_NaN();
            l[1]=0.5/32768.; l[2]=-0.5/32768.;
            r[3]=inf; r[4]=-inf; r[5]=0.; r[6]=-1.; r[7]=1.;
            std::vector<int16_t> expected(2*n), out(2*n+2,456);
            assert(prev.encode(l.data(),r.data(),expected.data(),n,dither));
            assert(current.encode(l.data(),r.data(),out.data()+1,n,dither));
            assert(out.front()==456 && out.back()==456);
            assert(std::equal(expected.begin(),expected.end(),out.begin()+1));
            assert(prev.quantize(.5)==current.quantize(.5));
            tested+=2*n;
        }
    }
    std::printf("PASS PCM %zu exact 16-bit samples, 1280 blocks\n",tested);
}

template<class Resampler, class Dither>
long long benchmark(int rate, int channels) {
    std::vector<int16_t> pcm(rate/100*channels), out(1000);
    for(size_t i=0; i<pcm.size(); ++i) pcm[i]=static_cast<int16_t>(std::sin(i*.1)*22571.);
    Resampler converter;
    Dither dither;
    std::vector<double> l,r;
    converter.process_to_48k(pcm.data(),rate/100,rate,channels,l,r);
    volatile int sink=0;
    auto start=std::chrono::steady_clock::now();
    for (int i=0; i<500; ++i) {
        converter.process_to_48k(pcm.data(),rate/100,rate,channels,l,r);
        assert(l.size()<=500 && l.size()>0);
        const bool ok=dither.encode(l.data(),r.data(),out.data(),l.size(),rate!=48000);
        assert(ok);
        sink+=out[i%l.size()];
    }
    auto elapsed=std::chrono::steady_clock::now()-start;
    (void)sink;
    return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
}
}

int main() {
    convert();
    quantize();
    for (int rate : {16000,24000,44100,48000}) {
        int ch=rate<40000?1:2;
        const auto cpp=benchmark<ResamplerReference,DitherReference>(rate,ch);
        const auto rs=benchmark<PolyphaseSincResamplerF64,TpdfDitherF64>(rate,ch);
        std::printf("PCM %d Hz 5s cpp=%lld rust=%lld us\n",rate,cpp,rs);
    }
}
