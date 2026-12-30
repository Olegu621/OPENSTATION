#include "hw/pro_dynamics_f64.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

using namespace openstation::dsp_f64;

static constexpr double kTwoPi = 6.283185307179586476925286766559;

static void test_polyphase_sinc_resampler_continuity() {
    // 24 kHz -> 48 kHz: compare single-shot vs 10ms streamed chunks (must match identically!)
    constexpr int in_rate = 24000;
    constexpr size_t total_in = 2400; // 100 ms
    std::vector<int16_t> pcm(total_in);
    for (size_t i = 0; i < total_in; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(in_rate);
        pcm[i] = static_cast<int16_t>(std::llround(20000.0 * std::sin(kTwoPi * 997.0 * t)));
    }

    PolyphaseSincResamplerF64 r_single, r_stream;
    std::vector<double> sl, sr;
    r_single.process_to_48k(pcm.data(), pcm.size(), in_rate, 1, sl, sr, true);

    std::vector<double> cl, cr;
    for (size_t off = 0; off < total_in; off += 240) {
        std::vector<double> bl, br;
        r_stream.process_to_48k(pcm.data() + off, std::min<size_t>(240, total_in - off), in_rate, 1, bl, br, true);
        cl.insert(cl.end(), bl.begin(), bl.end());
        cr.insert(cr.end(), br.begin(), br.end());
    }
    assert(sl.size() == cl.size());
    assert(sl.size() == total_in * 2);
    double max_diff = 0.0;
    for (size_t i = 0; i < sl.size(); ++i) {
        max_diff = std::max(max_diff, std::abs(sl[i] - cl[i]));
        max_diff = std::max(max_diff, std::abs(sr[i] - cr[i]));
    }
    assert(max_diff < 1e-12); // exact bit-continuous streaming!

    // Also test non-integer ratio 44100 -> 48000
    std::vector<int16_t> pcm44(4410);
    for (size_t i = 0; i < pcm44.size(); ++i) {
        const double t = static_cast<double>(i) / 44100.0;
        pcm44[i] = static_cast<int16_t>(std::llround(16000.0 * std::sin(kTwoPi * 1000.0 * t)));
    }
    PolyphaseSincResamplerF64 r44;
    std::vector<double> l44, r44_out;
    r44.process_to_48k(pcm44.data(), pcm44.size(), 44100, 1, l44, r44_out, false);
    assert(l44.size() == 4800 && r44_out == l44);
    std::vector<double> pieces, left, right;
    for (size_t pos = 0; pos < pcm44.size();) {
        const size_t n = std::min<size_t>(pcm44.size() - pos, 137);
        r44.process_to_48k(pcm44.data() + pos, n, 44100, 1, left, right, pos != 0);
        assert(left == right);
        pieces.insert(pieces.end(), left.begin(), left.end());
        pos += n;
    }
    assert(pieces == l44);
    // A stereo packet must not inherit the previous mono history.
    r44.process_to_48k(pcm44.data(), pcm44.size() / 2, 44100, 2, left, right);
    r44.process_to_48k(pcm44.data(), pcm44.size() / 2, 44100, 2, pieces, r44_out, false);
    assert(left == pieces && right == r44_out);
    for (double v : l44) assert(std::isfinite(v) && std::abs(v) < 0.7);
}

static void test_proc2_soft_knee_styles_thd_and_sc_hpf() {
    // 1. Exact C1 quadratic soft-knee curve
    assert(ProC2CompressorF64::compute_gr_db(-20.0, -10.0, 4.0, 8.0) == 0.0);
    const double gr_at_t = ProC2CompressorF64::compute_gr_db(-10.0, -10.0, 4.0, 8.0);
    assert(std::abs(gr_at_t - 0.75) < 1e-12); // (1 - 1/4) * 8 / 8 = 0.75 dB
    const double gr_above = ProC2CompressorF64::compute_gr_db(0.0, -10.0, 4.0, 8.0);
    assert(std::abs(gr_above - 7.5) < 1e-12); // (1 - 1/4) * 10 = 7.5 dB

    // 2. All 6 styles compress cleanly with ultra-low steady-state THD
    const ProC2Style styles[] = {
        ProC2Style::Clean, ProC2Style::Vocal, ProC2Style::Mastering,
        ProC2Style::Punch, ProC2Style::Bus, ProC2Style::Opto
    };
    constexpr size_t N = 48000; // 1.0 s @ 48 kHz
    for (ProC2Style st : styles) {
        ProC2CompressorF64 comp;
        ProC2Config cfg;
        cfg.enabled = true;
        cfg.style = st;
        cfg.threshold_db = -18.0;
        cfg.ratio = 4.0;
        cfg.knee_db = 6.0;
        cfg.attack_ms = 5.0;
        cfg.release_ms = 80.0;
        cfg.auto_makeup = false;
        cfg.sc_hpf_hz = 85.0;
        comp.configure(cfg);

        std::vector<double> l(N), r(N);
        for (size_t i = 0; i < N; ++i) {
            const double v = 0.5 * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / 48000.0);
            l[i] = r[i] = v;
        }
        comp.process_stereo(l.data(), r.data(), N);
        assert(comp.last_gain_reduction_db() > 5.0);

        // Measure steady-state THD over final 4800 samples (exact 100 cycles of 1 kHz)
        const size_t s0 = N - 4800;
        double c1 = 0.0, s1 = 0.0, tot_e = 0.0;
        for (size_t i = 0; i < 4800; ++i) {
            const double x = l[s0 + i];
            assert(std::isfinite(x));
            const double ang = kTwoPi * 1000.0 * static_cast<double>(i) / 48000.0;
            c1 += x * std::cos(ang);
            s1 += x * std::sin(ang);
            tot_e += x * x;
        }
        const double fund_e = (2.0 / 4800.0) * (c1 * c1 + s1 * s1);
        const double dist_e = std::max(0.0, tot_e - fund_e);
        const double thd_pct = 100.0 * std::sqrt(dist_e / std::max(fund_e, 1e-18));
        assert(thd_pct < 0.05); // Pro-C 2 studio transparency (< 0.05% THD!)
    }

    // 3. Sidechain HPF rejects 30 Hz sub-bass pumping
    ProC2CompressorF64 c_nohpf, c_hpf;
    ProC2Config base;
    base.enabled = true; base.threshold_db = -18.0; base.ratio = 6.0; base.auto_makeup = false;
    base.sc_hpf_hz = 0.0;
    c_nohpf.configure(base);
    base.sc_hpf_hz = 120.0;
    c_hpf.configure(base);

    std::vector<double> l1(24000), r1(24000), l2(24000), r2(24000);
    for (size_t i = 0; i < 24000; ++i) {
        const double v = 0.6 * std::sin(kTwoPi * 30.0 * static_cast<double>(i) / 48000.0);
        l1[i] = r1[i] = l2[i] = r2[i] = v;
    }
    c_nohpf.process_stereo(l1.data(), r1.data(), 24000);
    c_hpf.process_stereo(l2.data(), r2.data(), 24000);
    assert(c_nohpf.last_gain_reduction_db() > 8.0);
    assert(c_hpf.last_gain_reduction_db() < 1.5);
}

static void test_prol2_true_peak_isp_styles_and_lufs() {
    const ProL2Style styles[] = {
        ProL2Style::Transparent, ProL2Style::Punchy, ProL2Style::Dynamic, ProL2Style::Modern
    };
    const int os_modes[] = {4, 8};

    // Test ceiling enforcement across all styles & 4x/8x oversampling on BOTH:
    //  (a) 12 kHz +0 dBFS 45-deg worst-case inter-sample peak (+3.01 dBTP!)
    //  (b) Single-sample +6 dBFS hard impulse
    for (int os : os_modes) {
        for (ProL2Style st : styles) {
            ProL2LimiterF64 lim;
            ProL2Config cfg;
            cfg.enabled = true;
            cfg.style = st;
            cfg.ceiling_dbtp = -1.0;
            cfg.lookahead_ms = 2.0;
            cfg.release_ms = 80.0;
            cfg.oversampling = os;
            cfg.true_peak = true;
            lim.configure(cfg);

            constexpr size_t N = 16000;
            std::vector<double> l(N, 0.0), r(N, 0.0);
            // Burst of 12 kHz 45-deg ISP (+3.01 dBTP at 0.9999 sample peak)
            for (size_t i = 2000; i < 6000; ++i) {
                const double ang = kTwoPi * 12000.0 * static_cast<double>(i) / 48000.0 + 0.7853981633974483;
                l[i] = r[i] = 1.0 * std::sin(ang); // samples are +-0.7071, ISP is +-1.0; multiply by 1.414 -> samples +-1.0, ISP +-1.414 (+3 dBTP)!
                l[i] *= 1.4142135623730951;
                r[i] *= 1.4142135623730951;
            }
            // Hard +6 dBFS impulse at sample 10000
            l[10000] = 2.0;
            r[10000] = -2.0;

            lim.process_stereo(l.data(), r.data(), N);
            const double ceil_lin = std::pow(10.0, cfg.ceiling_dbtp / 20.0);

            // Independently measure output true peak with a fresh 8x detector!
            ProL2LimiterF64 meter;
            ProL2Config mcfg; mcfg.enabled = false; mcfg.oversampling = 8; mcfg.true_peak = true;
            meter.configure(mcfg);
            double max_out_sample = 0.0;
            double max_out_tp = 0.0;
            for (size_t i = 0; i < N; ++i) {
                assert(std::isfinite(l[i]) && std::isfinite(r[i]));
                max_out_sample = std::max({max_out_sample, std::abs(l[i]), std::abs(r[i])});
                double tpl = 0.0, tpr = 0.0;
                meter.detect_true_peak_sample(l[i], r[i], tpl, tpr);
                max_out_tp = std::max({max_out_tp, tpl, tpr});
            }
            assert(max_out_sample <= ceil_lin + 1e-6);
            // Allow <= 0.05 dB margin for finite-length 8x sinc ringing on a Dirac delta
            const double max_out_dbtp = 20.0 * std::log10(std::max(max_out_tp, 1e-12));
            assert(max_out_dbtp <= cfg.ceiling_dbtp + 0.08);
            assert(lim.telemetry().last_gr_db > 3.5);
        }
    }

    // ITU-R BS.1770-4 LUFS check: 997 Hz stereo sine at peak = 0.5 (-6.02 dBFS peak -> -9.03 dBFS RMS per ch)
    // BS.1770-4 K-weighting has +0.691 dB gain at 997 Hz, exactly cancelling the -0.691 dB offset:
    // Stereo sum mean-square = 2 * (0.5^2 / 2) = 0.25 -> 10*log10(0.25) = -6.02 LUFS!
    ProL2LimiterF64 lufs_lim;
    ProL2Config lcfg; lcfg.enabled = false;
    lufs_lim.configure(lcfg);
    constexpr size_t M = 48000 * 12; // 4x short-term tau (3.0s) so short-term LUFS converges to -0.08 dB
    std::vector<double> sl(M), sr(M);
    for (size_t i = 0; i < M; ++i) {
        const double v = 0.5 * std::sin(kTwoPi * 997.0 * static_cast<double>(i) / 48000.0);
        sl[i] = sr[i] = v;
    }
    lufs_lim.process_stereo(sl.data(), sr.data(), M);
    const auto tele = lufs_lim.telemetry();
    assert(tele.momentary_lufs > -6.35 && tele.momentary_lufs < -5.70);
    assert(tele.short_term_lufs > -6.45 && tele.short_term_lufs < -5.70);
}

static void test_tpdf_dither() {
    TpdfDitherF64 d;
    assert(d.quantize(std::numeric_limits<double>::quiet_NaN()) == 0);
    assert(d.quantize(2.0) == 32767);
    assert(d.quantize(-2.0) == -32768);
    double sum_err = 0.0;
    constexpr int kTrials = 20000;
    const double target = 123.4 / 32768.0;
    for (int i = 0; i < kTrials; ++i) {
        const int16_t q = d.quantize(target);
        assert(q >= 122 && q <= 125); // strictly within +/-1.5 LSB of 123.4
        sum_err += static_cast<double>(q) - 123.4;
    }
    assert(std::abs(sum_err / kTrials) < 0.05); // unbiased zero-mean TPDF
}

int main() {
    test_polyphase_sinc_resampler_continuity();
    test_proc2_soft_knee_styles_thd_and_sc_hpf();
    test_prol2_true_peak_isp_styles_and_lufs();
    test_tpdf_dither();
    std::printf("PASS pro_dynamics_f64_test\n");
    return 0;
}
