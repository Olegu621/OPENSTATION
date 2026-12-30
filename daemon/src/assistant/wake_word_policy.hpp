#pragma once

#include "hw/voice_gain_policy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace openstation {
#if !defined(OPENSTATION_RUST_WAKE) || defined(OPENSTATION_GATE_PARITY)
#ifdef OPENSTATION_GATE_PARITY
namespace legacy_gate {
#endif


// Computes RMS and peak magnitude (in int16 scale 0..32768) for a normalized [-1, 1] window.
inline void compute_window_rms_and_peak_i16(const float* samples, size_t count,
                                            float& out_rms_i16, float& out_peak_i16) {
    if (!samples || count == 0) {
        out_rms_i16 = 0.0f;
        out_peak_i16 = 0.0f;
        return;
    }
    double sum_sq = 0.0;
    float max_abs = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const float v = samples[i];
        sum_sq += static_cast<double>(v) * v;
        const float av = std::fabs(v);
        if (av > max_abs) max_abs = av;
    }
    out_rms_i16 = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(count))) * 32768.0f;
    out_peak_i16 = max_abs * 32768.0f;
}

// Adaptive idle energy gate that skips continuous Silero VAD ONNX inference on flat room hum,
// while waking immediately on whispers or speech and holding VAD active across inter-syllable gaps.
struct WakeIdleGate {
    static constexpr int kDefaultWakeHoldWins = 22; // ~700 ms @ 32 ms/window

    float stationary_rms = 0.0f;
    bool initialized = false;
    int hold_wins = 0;

    void reset() {
        stationary_rms = 0.0f;
        initialized = false;
        hold_wins = 0;
    }

    float rms_wake_threshold(int mic_sensitivity, float audio_noise_rms) const {
        const float sens_norm = std::clamp(mic_sensitivity, 10, 100) / 100.0f;
        const float ref_rms = initialized
            ? std::clamp(stationary_rms, 25.0f, 800.0f)
            : std::clamp(audio_noise_rms, 25.0f, 800.0f);
        // High sensitivity wakes on +12%..+16% above stationary floor; lower sensitivity needs +24%.
        const float ratio = 1.25f - sens_norm * 0.12f;
        const float margin = 16.0f - sens_norm * 6.0f;
        return std::max(40.0f, ref_rms * ratio + margin);
    }

    float fallback_energy_rms(int mic_sensitivity, float audio_noise_rms) const {
        const float wake_thr = rms_wake_threshold(mic_sensitivity, audio_noise_rms);
        return std::max(380.0f, std::max(dialogue_activity_threshold(audio_noise_rms), wake_thr) * 1.30f);
    }

    // Lower acoustic gate specifically for unvoiced breathy/sibilant whispers where Silero VAD
    // stays below threshold and RMS sits well below the loud-room 380 fallback floor.
    float whisper_energy_rms(int mic_sensitivity, float audio_noise_rms) const {
        return std::max(60.0f, rms_wake_threshold(mic_sensitivity, audio_noise_rms) * 1.15f);
    }

    bool should_bypass_vad(float rms_i16, float peak_i16,
                           float audio_noise_rms, int mic_sensitivity,
                           bool speaker_playing, bool kws_active,
                           int hangover_wins, bool command_open) {
        if (speaker_playing) {
            hold_wins = 0;
            return false;
        }

        if (!initialized) {
            const float init_ref = (audio_noise_rms > 1.0f)
                ? std::min(rms_i16, audio_noise_rms)
                : rms_i16;
            stationary_rms = std::clamp(init_ref, 25.0f, 800.0f);
            initialized = true;
        } else if (!kws_active && !command_open) {
            if (rms_i16 < stationary_rms) {
                stationary_rms = stationary_rms * 0.88f + rms_i16 * 0.12f;
            } else if (rms_i16 <= stationary_rms * 1.65f + 15.0f) {
                stationary_rms = stationary_rms * 0.992f + rms_i16 * 0.008f;
            }
            stationary_rms = std::clamp(stationary_rms, 20.0f, 900.0f);
        }

        if (kws_active || hangover_wins > 0 || command_open) {
            hold_wins = kDefaultWakeHoldWins;
            return false;
        }

        const float wake_thr = rms_wake_threshold(mic_sensitivity, audio_noise_rms);
        // 512-sample stationary room noise commonly hits ~3.7-4.0x RMS peaks (Gaussian tail);
        // use 4.4x wake_thr so stationary hiss stays bypassed while soft whispers/plosives wake VAD.
        const float peak_thr = std::max(210.0f, wake_thr * 4.4f);
        if (rms_i16 > wake_thr || peak_i16 > peak_thr) {
            hold_wins = kDefaultWakeHoldWins;
            return false;
        }

        if (hold_wins > 0) {
            --hold_wins;
            return false;
        }
        return true;
    }
};

// Silero VAD ring buffer length handed to sherpa-onnx (seconds of 16 kHz audio).
inline float wake_vad_buffer_seconds(bool quick_commands) {
    return quick_commands ? 20.0f : 6.0f;
}

// Consecutive voiced VAD windows after which the detector is reset: ~70% of its buffer, so a
// never-ending "speech" (TV, music) cannot make sherpa-onnx grow the buffer without bound.
inline size_t wake_vad_reset_windows(bool quick_commands, size_t window_samples) {
    const double samples = wake_vad_buffer_seconds(quick_commands) * 16000.0 * 0.7;
    const size_t win = window_samples == 0 ? 1 : window_samples;
    return static_cast<size_t>(samples) / win;
}

// A rolling history of 32 ms energy/VAD decisions. No additional PCM.
struct WakeAddressHistory {
    enum class Decision { Accept, NoSpeech, Mention };
    struct Frame { float level; bool audible, voiced, sibilant, above_music_floor; };
    static constexpr int capacity = 96;
    std::array<Frame,capacity> frames{};
    int head = 0, count = 0;

    void reset() { head = count = 0; }
    static bool has_sibilance(const float* pcm, size_t count) {
        size_t crossings = 0;
        for (size_t i = 1; i < count; ++i)
            crossings += (pcm[i] < 0.f) != (pcm[i-1] < 0.f);
        return crossings * 3 > count;
    }
    void push(float rms, float floor, bool voiced, bool sibilant = false) {
        frames[head] = {rms, rms >= std::max(32.f, floor * 1.65f), voiced, sibilant,
                        rms >= std::max(40.f, floor * 1.25f)};
        head = (head + 1) % capacity;
        count = std::min(capacity, count + 1);
    }
    const Frame& ago(int index) const {
        return frames[(head + capacity - 1 - index) % capacity];
    }
    // Transport & volume commands have no wake name. Require a short isolated speech
    // burst even over music. Each frame is 32 ms, and one encoder chunk can
    // defer the hit by ~640 ms. Do not treat continuous vocals as commands.
    float music_foreground_threshold(bool& adaptive_bed) const {
        adaptive_bed = false;
        const int win_n = std::min(count, 56);
        if (win_n <= 0) return 0.0f;
        float peak = 0.0f;
        std::array<float, 56> lvl{};
        for (int i = 0; i < win_n; ++i) {
            const float v = ago(i).level;
            lvl[static_cast<size_t>(i)] = v;
            peak = std::max(peak, v);
        }
        float fg_thr = 0.07f * peak;
        if (win_n >= 10) {
            // 25th percentile over ~1.8 s measures the background music bed even when a
            // longer command ("следующая" / "предыдущая") spans ~25-30 frames.
            const int pct_idx = (win_n * 25) / 100;
            std::nth_element(lvl.begin(), lvl.begin() + pct_idx, lvl.begin() + win_n);
            const float bed = lvl[static_cast<size_t>(pct_idx)];
            // Avoid a cliff at 1.95x where normal-volume commands ("тише", "пауза", "дальше")
            // at 1.45x..1.9x over the music bed dropped fg_thr to 0.07*peak and failed 100%.
            if (peak >= bed * 1.45f) {
                adaptive_bed = win_n >= 16 && bed >= 40.f;
                const float adaptive = bed + (peak - bed) * 0.38f;
                fg_thr = std::max(fg_thr, std::min(0.82f * peak, std::max(bed * 1.25f, adaptive)));
            }
        }
        return fg_thr;
    }

    // The global floor can climb with playback. Only relax the fixed floor for
    // a detected music command with a measured local bed and a clear peak.
    // Include the entire burst when checking duration and surrounding gaps.
    auto music_foreground() const {
        bool adaptive_bed;
        const float threshold = music_foreground_threshold(adaptive_bed);
        return [threshold, adaptive_bed](const Frame& f) {
            return f.level >= threshold && (f.audible || (adaptive_bed && f.above_music_floor));
        };
    }

    bool isolated_music_word(bool require_s_onset, int max_frames,
                             int min_gap = 5, bool allow_sibilant_only = false,
                             bool guard_dialogue = false) const {
        if (count <= 0) return false;
        const auto foreground = music_foreground();
        int begin = 0;
        while (begin < count && !foreground(ago(begin))) ++begin;
        if (begin < (allow_sibilant_only ? 2 : 3) || begin > (allow_sibilant_only ? 32 : 30) || begin == count) return false;
        int voiced = 0, unvoiced_sibilants = 0, gap = 0, foreground_frames = 0;
        bool strong = false;
        float word_peak = 0.f;
        for (int i = begin; i < count; ++i) {
            const auto& f = ago(i);
            if (!foreground(f)) {
                if (++gap < min_gap) continue;
                // Over loud music + VQE at high mic_sensitivity, crisp short commands
                // ("тише", "стоп") may retain only 1-2 Silero-voiced vowel frames alongside
                // strong sibilance, whereas pure unvoiced music thumps have voiced == 0.
                const bool voice_ok = (voiced >= 2) ||
                                      (voiced == 1 && unvoiced_sibilants >= 1) ||
                                      (allow_sibilant_only && (voiced >= 1 || unvoiced_sibilants >= 2));
                if (!voice_ok || foreground_frames < (strong ? 2 : 3)) return false;
                // Both forms of "следующая" start with /s/. A vowel lasting
                // >=96 ms before that consonant suggests a connected phrase.
                // A band-limited microphone may miss /s/ altogether.
                const int onset = i - gap;
                // A louder syllable in continuous speech can clear the adaptive
                // music threshold. Inspect the 384 ms *before* the word. VAD
                // hangs over after speech, so the trailing frames cannot tell.
                if (guard_dialogue && count > onset + 12) {
                    int conversation = 0;
                    for (int j = 1; j <= 12; ++j) {
                        const auto& prior = ago(onset + j);
                        if (prior.voiced && prior.audible && prior.level >= word_peak * .5f)
                            ++conversation;
                    }
                    if (conversation >= 10) return false;
                }
                if (require_s_onset && onset - begin >= 6) {
                    for (int j = 0; j < 6; ++j) {
                        const auto& frame = ago(onset - j);
                        if (foreground(frame) && frame.sibilant) return j < 3;
                    }
                }
                return true;
            } else {
                if (i - begin >= max_frames) return false;
                gap = 0;
                ++foreground_frames;
                word_peak = std::max(word_peak, f.level);
                strong |= f.audible;
                voiced += f.voiced;
                // A noisy 32 ms window cannot corroborate its own voice detection.
                unvoiced_sibilants += f.sibilant && !f.voiced;
            }
        }
        return false;
    }

    // True when a KWS quick-command hit fired on the word's trailing syllable (begin < 3)
    // while a valid isolated onset exists before it — caller should wait a few 32 ms frames
    // to confirm trailing silence instead of immediately discarding the command.
    bool music_word_still_trailing(int max_frames, int min_gap = 5) const {
        if (count <= 0) return false;
        const auto foreground = music_foreground();
        int begin = 0;
        while (begin < count && !foreground(ago(begin))) ++begin;
        if (begin >= 3 || begin == count) return false;
        int gap = 0;
        for (int i = begin; i < count; ++i) {
            if (!foreground(ago(i))) {
                if (++gap >= min_gap) return true;
            } else {
                if (i - begin >= max_frames) return false;
                gap = 0;
            }
        }
        return false;
    }
    enum class MusicDecision { Reject, Wait, Accept };
    MusicDecision music_decision(bool require_s_onset, int max_frames, int min_gap = 5,
                                 bool allow_sibilant_only = false, bool guard_dialogue = false) const {
        if (isolated_music_word(require_s_onset, max_frames, min_gap, allow_sibilant_only, guard_dialogue))
            return MusicDecision::Accept;
        // Once the quiet tail has closed, a later burst cannot confirm this hit.
        return music_word_still_trailing(max_frames, min_gap) ? MusicDecision::Wait : MusicDecision::Reject;
    }

    bool isolated_music_word(bool next) const {
        return isolated_music_word(next, next ? 35 : 17);
    }

    // On a long music stream the decoder can return an old token timestamp.
    // Its last chunk may contain only the music bed, with the caller in what
    // would otherwise be considered preceding conversation. Require a sustained
    // foreground syllable bracketed by quieter audio, not a single drum hit.
    bool delayed_foreground_call() const {
        if (count < 52) return false;
        float peak = 0.f;
        for (int i = 0; i < 52; ++i) peak = std::max(peak, ago(i).level);
        int end = 0;
        while (end < 38 && ago(end).level < peak * .35f) ++end;
        if (end < 8 || end >= 38) return false;
        int begin = end, strong = 0;
        while (begin < count && begin - end <= 32 && ago(begin).level >= peak * .35f) {
            const auto& f = ago(begin++);
            if (f.audible && f.voiced && f.level >= peak * .5f) ++strong;
        }
        if (strong < 6 || begin - end > 32 || begin + 8 > count) return false;
        for (int i = begin; i < begin + 8; ++i)
            if (ago(i).level >= peak * .35f) return false;
        return true;
    }

    Decision check(int start_ago_ms, bool playback, int sensitivity = 0, bool music = false) const {
        int audible = 0, voiced = 0, whisper_sibilant = 0;
        const int span = std::clamp(start_ago_ms / 32 + 3, 38, capacity);
        float peak = 0;
        for (int i=0; i<std::min(span,count); ++i) {
            const auto& f = ago(i);
            audible += f.audible;
            voiced += f.voiced && f.audible;
            whisper_sibilant += f.audible && f.sibilant;
            peak = std::max(peak, f.level);
        }
        // Never accept a click or non-sibilant low-frequency thump as an idle name.
        // Over music the hardware VQE can confuse VAD, so use energy only.
        // For quiet unvoiced whispers ("Алиса" whispered), Silero VAD reports voiced=0,
        // but a real whispered wake word produces sustained audible frames (>=160ms) with sibilance.
        const bool whisper_ok = (audible >= 5 && whisper_sibilant >= 2);
        if (audible < 3 || (!playback && voiced < 2 && !whisper_ok)) return Decision::NoSpeech;
        // At high gain the TV can be as loud as a distant caller. Require evidence
        // of a continuous voiced background before treating a name as a mention.
        // Missing timestamps only justify a veto with a full second of context.
        const bool uncertain = start_ago_ms < 0 || start_ago_ms > 2000;
        if ((playback || uncertain) && sensitivity < 80) return Decision::Accept;
        if (uncertain && count < 52) return Decision::Accept;
        if (uncertain && music && playback && delayed_foreground_call()) return Decision::Accept;
        // Look immediately BEFORE the first keyword token, allowing 96 ms
        // of alignment uncertainty. A pause or clear foreground onset
        // separates an address from background conversation.
        int speech = 0, gap = 0;
        float preceding = 0;
        const int begin = uncertain ? 28 : start_ago_ms / 32 + 3;
        if (playback || uncertain) {
            peak = 0;
            for (int i = 0; i < std::min(count, begin); ++i)
                peak = std::max(peak, ago(i).level);
        }
        for (int i=begin; i<std::min(count,begin+21); ++i) {
            const auto& f = ago(i);
            if (!f.audible) {
                if (++gap >= 7) break;
            } else {
                gap = 0;
                speech += f.voiced;
                preceding = std::max(preceding, f.level);
            }
        }
        if (playback || uncertain) {
            // A single loud transient before the name must not suppress a call.
            int sustained = 0;
            double power = 0.0;
            int continuous = 0;
            for (int i = begin; i < std::min(count, begin + 21); ++i) {
                const auto& f = ago(i);
                sustained += f.audible && f.voiced && peak < 1.65f * f.level;
                if (f.audible && f.voiced) {
                    // Cap transients. Natural connected speech alternates
                    // loud vowels with weaker consonants, unlike a flat bed.
                    const double level = std::min(peak, f.level);
                    power += level * level;
                    ++continuous;
                }
            }
            // Only trust this comparison with a known onset and 672 ms of
            // pre-roll. Protect a clear foreground level rise or a pause.
            if (!uncertain && continuous >= 19 && speech >= 19 && sustained >= 4 &&
                power * 4.0 >= 21.0 * peak * peak) return Decision::Mention;
            if (speech >= (uncertain ? 17 : 12) && sustained >= (uncertain ? 12 : 8))
                return Decision::Mention;
        } else if (speech >= 6 && peak < 2.5f * preceding) return Decision::Mention;
        return Decision::Accept;
    }
};

inline float wake_threshold(float configured, int sensitivity) {
    const float sens = std::clamp(sensitivity, 10, 100) / 100.f;
    return std::clamp(configured * (.95f - sens * .35f), .09f, .35f);
}
// Only reduce the decoder bias for the built-in Russian name. A high score
// can complete a partial phonetic match ("Алисина") even at high confidence.
// User keywords and the reply/stop graphs have separate calibrations.
inline float idle_name_score(std::string_view keywords, int sensitivity) {
    constexpr std::string_view stock = "▁а ли са @алиса";
    while (!keywords.empty() && (keywords.back() == '\n' || keywords.back() == '\r'))
        keywords.remove_suffix(1);
    return sensitivity >= 80 && keywords == stock ? .05f : .5f;
}
inline bool use_idle_calibration(bool guard, float threshold, float score) {
    return guard && std::abs(threshold - .20f) < 1e-4f && std::abs(score - 1.5f) < 1e-4f;
}


#ifdef OPENSTATION_GATE_PARITY
} // namespace legacy_gate
#endif
#endif
#ifdef OPENSTATION_RUST_WAKE
struct WakeIdleGate;
struct WakeAddressHistory;
namespace gate_ffi {
extern "C" {
void os_window_energy(const float*, size_t, float*, float*);
bool os_window_sibilance(const float*, size_t);
float os_gate_threshold(const WakeIdleGate*, int, float, unsigned);
bool os_gate_skip(WakeIdleGate*, float, float, float, int, bool, bool, int, bool);
float os_vad_seconds(bool);
size_t os_vad_windows(bool, size_t);
float os_gate_confidence(float, int);
bool os_gate_calibrate(bool, float, float);
float os_gate_bias(const char*, size_t, int);
void os_history_push(WakeAddressHistory*, float, float, bool, bool);
float os_history_foreground(const WakeAddressHistory*, bool*);
bool os_history_delayed(const WakeAddressHistory*);
unsigned char os_history_music(const WakeAddressHistory*, bool, int, int, bool, bool);
int os_history_address(const WakeAddressHistory*, int, bool, int, bool);
}
} // namespace gate_ffi

inline void compute_window_rms_and_peak_i16(const float* pcm, size_t n, float& rms, float& peak) {
    // Separate storage even for a caller passing the same reference twice.
    float level = 0, maximum = 0;
    gate_ffi::os_window_energy(pcm,n,&level,&maximum);
    rms = level;
    peak = maximum;
}

struct WakeIdleGate {
    static constexpr int kDefaultWakeHoldWins = 22;
    float stationary_rms = 0.0f;
    bool initialized = false;
    int hold_wins = 0;

    void reset() { *this = {}; }
    float rms_wake_threshold(int s, float noise) const {
        return gate_ffi::os_gate_threshold(this,s,noise,0);
    }
    float fallback_energy_rms(int s, float noise) const {
        return gate_ffi::os_gate_threshold(this,s,noise,1);
    }
    float whisper_energy_rms(int s, float noise) const {
        return gate_ffi::os_gate_threshold(this,s,noise,2);
    }
    bool should_bypass_vad(float rms,float peak,float noise,int sensitivity,
                           bool playing,bool active,int hangover,bool open) {
        return gate_ffi::os_gate_skip(this,rms,peak,noise,sensitivity,playing,active,hangover,open);
    }
};
static_assert(sizeof(WakeIdleGate)==12);

inline float wake_vad_buffer_seconds(bool quick) { return gate_ffi::os_vad_seconds(quick); }
inline size_t wake_vad_reset_windows(bool quick, size_t n) { return gate_ffi::os_vad_windows(quick,n); }

// A single copy of the ring stays in the audio engine. No PCM or object
// addresses survive the call, and no allocation is needed in the detector.
struct WakeAddressHistory {
    enum class Decision { Accept, NoSpeech, Mention };
    enum class MusicDecision { Reject, Wait, Accept };
    struct Frame { float level; bool audible, voiced, sibilant, above_music_floor; };
    static_assert(sizeof(Frame)==8);
    static constexpr int capacity = 96;
    std::array<Frame,capacity> frames{};
    int head = 0, count = 0;
    void reset() { head = count = 0; }
    static bool has_sibilance(const float* pcm, size_t n) {
        return gate_ffi::os_window_sibilance(pcm,n);
    }
    void push(float rms,float floor,bool voiced,bool hiss=false) {
        gate_ffi::os_history_push(this,rms,floor,voiced,hiss);
    }
    const Frame& ago(int index) const { return frames[(head + capacity - 1 - index) % capacity]; }
    float music_foreground_threshold(bool& adaptive) const {
        return gate_ffi::os_history_foreground(this,&adaptive);
    }
    auto music_foreground() const {
        bool adaptive;
        const float threshold=music_foreground_threshold(adaptive);
        return [threshold,adaptive](const Frame& f) {
            return f.level>=threshold && (f.audible || (adaptive && f.above_music_floor));
        };
    }
    bool isolated_music_word(bool require_s,int limit,int gap=5,bool weak=false,bool guard=false) const {
        return (gate_ffi::os_history_music(this,require_s,limit,gap,weak,guard) & 1)!=0;
    }
    bool isolated_music_word(bool next) const { return isolated_music_word(next,next?35:17); }
    bool music_word_still_trailing(int limit,int gap=5) const {
        return (gate_ffi::os_history_music(this,false,limit,gap,false,false) & 2)!=0;
    }
    MusicDecision music_decision(bool require_s,int limit,int gap=5,bool weak=false,bool guard=false) const {
        const auto flags=gate_ffi::os_history_music(this,require_s,limit,gap,weak,guard);
        return (flags&1) ? MusicDecision::Accept : (flags&2) ? MusicDecision::Wait : MusicDecision::Reject;
    }
    bool delayed_foreground_call() const { return gate_ffi::os_history_delayed(this); }
    Decision check(int start,bool playback,int sensitivity=0,bool music=false) const {
        return static_cast<Decision>(gate_ffi::os_history_address(this,start,playback,sensitivity,music));
    }
};
static_assert(sizeof(WakeAddressHistory)==776);

inline float wake_threshold(float value,int sensitivity) { return gate_ffi::os_gate_confidence(value,sensitivity); }
inline float idle_name_score(std::string_view names,int sensitivity) {
    return gate_ffi::os_gate_bias(names.data(),names.size(),sensitivity);
}
inline bool use_idle_calibration(bool guard,float threshold,float score) {
    return gate_ffi::os_gate_calibrate(guard,threshold,score);
}
#endif

} // namespace openstation
