#include "assistant/giga_am_asr.hpp"
#include "net/http_client.hpp"
#include "onnxruntime_c_api.h"
#include "utils/logger.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <fstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace openstation {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kSampleRate = 16000;
constexpr int kWinSize = 320;      // 20 ms
constexpr int kHopSize = 160;      // 10 ms
constexpr int kNumBins = 161;      // 320 / 2 + 1
constexpr int kNumMels = 64;
constexpr int kBlankTokenId = 1024;
constexpr int kUnkTokenId = 0;
constexpr size_t kMaxChunkSamples = kSampleRate * 25;  // config.yaml step_size=2500 frames (25 s)
constexpr size_t kMaxTotalSamples = kSampleRate * 60;

double hz_to_mel_htk(double hz) {
    return 2595.0 * std::log10(1.0 + hz / 700.0);
}

double mel_to_hz_htk(double mel) {
    return 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0);
}

uint64_t file_size_or_zero(const std::string& path) {
    struct stat st {};
    return (::stat(path.c_str(), &st) == 0 && st.st_size > 0) ? static_cast<uint64_t>(st.st_size) : 0ULL;
}

std::vector<std::string> load_vocab_file(const std::string& path) {
    std::vector<std::string> vocab;
    std::ifstream f(path);
    if (!f) return vocab;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        vocab.push_back(std::move(line));
    }
    return vocab;
}

struct MelTables {
    double win[kWinSize];
    double cos_t[kNumBins * kWinSize];
    double sin_t[kNumBins * kWinSize];
    double fb[kNumMels][kNumBins];

    MelTables() {
        for (int n = 0; n < kWinSize; ++n) {
            win[n] = 0.5 * (1.0 - std::cos(2.0 * kPi * n / kWinSize));  // periodic Hanning
        }
        for (int k = 0; k < kNumBins; ++k) {
            for (int n = 0; n < kWinSize; ++n) {
                const double ang = -2.0 * kPi * k * n / kWinSize;
                cos_t[k * kWinSize + n] = std::cos(ang);
                sin_t[k * kWinSize + n] = std::sin(ang);
            }
        }
        const double m_min = hz_to_mel_htk(0.0);
        const double m_max = hz_to_mel_htk(8000.0);
        double pts[kNumMels + 2];
        for (int i = 0; i < kNumMels + 2; ++i) {
            pts[i] = mel_to_hz_htk(m_min + (m_max - m_min) * i / (kNumMels + 1));
        }
        for (int m = 0; m < kNumMels; ++m) {
            const double f0 = pts[m];
            const double f1 = pts[m + 1];
            const double f2 = pts[m + 2];
            for (int k = 0; k < kNumBins; ++k) {
                const double f = static_cast<double>(k) * kSampleRate / kWinSize;
                if (f >= f0 && f <= f1 && f1 > f0) {
                    fb[m][k] = (f - f0) / (f1 - f0);
                } else if (f > f1 && f <= f2 && f2 > f1) {
                    fb[m][k] = (f2 - f) / (f2 - f1);
                } else {
                    fb[m][k] = 0.0;
                }
            }
        }
    }
};

const MelTables& mel_tables() {
    static const MelTables kTables;
    return kTables;
}

}  // namespace

struct GigaAmAsr::Impl {
    void* dl = nullptr;
    const OrtApi* ort = nullptr;
    OrtEnv* env = nullptr;
    OrtSessionOptions* opts = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* mem = nullptr;
    std::vector<std::string> vocab;
    std::string model_dir;

    ~Impl() {
        if (ort) {
            if (mem) ort->ReleaseMemoryInfo(mem);
            if (session) ort->ReleaseSession(session);
            if (opts) ort->ReleaseSessionOptions(opts);
            if (env) ort->ReleaseEnv(env);
        }
        if (dl) dlclose(dl);
    }
};

GigaAmAsr::GigaAmAsr() = default;
GigaAmAsr::~GigaAmAsr() = default;

GigaAmAsr& GigaAmAsr::shared() {
    static GigaAmAsr* inst = new GigaAmAsr();
    return *inst;
}

bool GigaAmAsr::model_files_available(const std::string& model_dir, const std::string& ort_lib) {
    return file_size_or_zero(ort_lib) > 100000ULL &&
           file_size_or_zero(model_dir + "/model.onnx") > 100000ULL &&
           file_size_or_zero(model_dir + "/model.weights") > 1000000ULL &&
           file_size_or_zero(model_dir + "/vocab.txt") > 100ULL;
}

std::vector<float> GigaAmAsr::extract_features_htk_mel64(const float* samples, size_t count, int& out_frames) {
    if (!samples || count < static_cast<size_t>(kWinSize)) {
        out_frames = 0;
        return {};
    }
    const int T = static_cast<int>((count - kWinSize) / kHopSize) + 1;
    out_frames = T;
    const auto& tbl = mel_tables();

    std::vector<float> out(static_cast<size_t>(kNumMels) * static_cast<size_t>(T), 0.0f);
    double xw[kWinSize];
    double pwr[kNumBins];
    for (int t = 0; t < T; ++t) {
        const size_t off = static_cast<size_t>(t) * kHopSize;
        for (int n = 0; n < kWinSize; ++n) {
            xw[n] = static_cast<double>(samples[off + n]) * tbl.win[n];
        }
        for (int k = 0; k < kNumBins; ++k) {
            double re = 0.0;
            double im = 0.0;
            const double* ct = &tbl.cos_t[k * kWinSize];
            const double* st = &tbl.sin_t[k * kWinSize];
            for (int n = 0; n < kWinSize; ++n) {
                re += xw[n] * ct[n];
                im += xw[n] * st[n];
            }
            pwr[k] = re * re + im * im;
        }
        for (int m = 0; m < kNumMels; ++m) {
            double e = 0.0;
            const double* w = tbl.fb[m];
            for (int k = 0; k < kNumBins; ++k) {
                e += w[k] * pwr[k];
            }
            if (e < 1e-9) e = 1e-9;
            out[static_cast<size_t>(m) * static_cast<size_t>(T) + static_cast<size_t>(t)] =
                static_cast<float>(std::log(e));
        }
    }
    return out;
}

std::string GigaAmAsr::decode_rnnt_logits(const float* data, int64_t rows, int64_t cols,
                                          const std::vector<std::string>& vocab) {
    if (!data || rows <= 0 || cols <= 0 || vocab.empty()) return {};
    std::string out;
    for (int64_t r = 0; r < rows; ++r) {
        const float* row = data + r * cols;
        int best = 0;
        float best_val = row[0];
        for (int64_t c = 1; c < cols; ++c) {
            if (row[c] > best_val) {
                best_val = row[c];
                best = static_cast<int>(c);
            }
        }
        if (best != kBlankTokenId && best != kUnkTokenId && best < static_cast<int>(vocab.size())) {
            out += vocab[static_cast<size_t>(best)];
        }
    }
    size_t start = 0;
    while (start < out.size() && out[start] == ' ') ++start;
    size_t end = out.size();
    while (end > start && out[end - 1] == ' ') --end;
    return out.substr(start, end - start);
}

bool GigaAmAsr::initialize(std::string& error, const std::string& model_dir,
                           const std::string& ort_lib, int num_threads) {
    std::lock_guard<std::mutex> lk(mu_);
    if (impl_ && impl_->session && impl_->model_dir == model_dir) {
        error.clear();
        return true;
    }
    const std::string onnx_path = model_dir + "/model.onnx";
    const std::string weights_path = model_dir + "/model.weights";
    const std::string vocab_path = model_dir + "/vocab.txt";
    if (!model_files_available(model_dir, ort_lib)) {
        error = "Файлы модели Гига Ёж ASR (GigaAM v4) не найдены в " + model_dir;
        last_error_ = error;
        return false;
    }

    auto next = std::make_unique<Impl>();
    next->model_dir = model_dir;
    next->vocab = load_vocab_file(vocab_path);
    if (next->vocab.size() < 1025) {
        error = "Некорректный vocab.txt для GigaAM v4";
        last_error_ = error;
        return false;
    }

    next->dl = dlopen(ort_lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!next->dl) {
        error = "Не удалось загрузить libonnxruntime.so";
        last_error_ = error;
        return false;
    }
    using GetApiBaseFn = const OrtApiBase* (*)(void);
    auto get_base = reinterpret_cast<GetApiBaseFn>(dlsym(next->dl, "OrtGetApiBase"));
    if (!get_base) {
        error = "OrtGetApiBase отсутствует в libonnxruntime.so";
        last_error_ = error;
        return false;
    }
    next->ort = get_base()->GetApi(ORT_API_VERSION);
    if (!next->ort) {
        error = "Версия libonnxruntime.so несовместима (нужен ORT API v28)";
        last_error_ = error;
        return false;
    }
    const OrtApi* ort = next->ort;
    auto check = [&](OrtStatus* st, const char* what) -> bool {
        if (!st) return true;
        error = std::string("GigaAM ORT ") + what + ": " + ort->GetErrorMessage(st);
        ort->ReleaseStatus(st);
        last_error_ = error;
        return false;
    };

    if (!check(ort->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "gigaam_asr", &next->env), "CreateEnv")) return false;
    if (!check(ort->CreateSessionOptions(&next->opts), "CreateSessionOptions")) return false;
    (void)ort->SetIntraOpNumThreads(next->opts, std::clamp(num_threads, 1, 4));
    (void)ort->SetInterOpNumThreads(next->opts, 1);
    (void)ort->SetSessionGraphOptimizationLevel(next->opts, ORT_ENABLE_ALL);

    const auto t0 = std::chrono::steady_clock::now();
    if (!check(ort->CreateSession(next->env, onnx_path.c_str(), next->opts, &next->session), "CreateSession")) {
        return false;
    }
    if (!check(ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &next->mem), "CreateCpuMemoryInfo")) {
        return false;
    }
    load_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    model_bytes_ = file_size_or_zero(onnx_path) + file_size_or_zero(weights_path) + file_size_or_zero(vocab_path);
    impl_ = std::move(next);
    loaded_.store(true, std::memory_order_release);
    last_error_.clear();
    error.clear();
    LOGI("GigaAmAsr", "Loaded GigaAM v4 e2e RNN-T in %.0f ms (%.1f MB)", load_ms_, model_bytes_ / (1024.0 * 1024.0));
    return true;
}

void GigaAmAsr::unload() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!impl_) return;
    impl_.reset();
    loaded_.store(false, std::memory_order_release);
    LOGI("GigaAmAsr", "Unloaded GigaAM v4 ASR");
}

bool GigaAmAsr::start_download(std::string& error,
                               const std::atomic<bool>* abort_req,
                               const std::string& model_dir) {
    if (model_files_available(model_dir)) {
        error.clear();
        return true;
    }
    if (downloading_.exchange(true)) {
        error = "Загрузка уже выполняется";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        download_pct_ = 0;
        download_text_ = "Подготовка загрузки…";
        download_error_.clear();
    }
    error.clear();
    std::thread([this, abort_req, model_dir]() {
        struct DlItem {
            const char* name;
            uint64_t approx_bytes;
        };
        static const DlItem kFiles[] = {
            {"config.yaml", 3192ULL},
            {"vocab.txt", 5118ULL},
            {"model.onnx", 2629089ULL},
            {"model.weights", 246003972ULL},
        };
        static constexpr uint64_t kTotalApprox = 248641371ULL;
        static const char* kBaseUrl = "https://huggingface.co/ai-sage/GigaEdge-Models/resolve/main/asr/model/";

        ::mkdir(model_dir.c_str(), 0755);
        uint64_t done_bytes = 0;
        std::string fail;

        for (const auto& item : kFiles) {
            if (abort_req && abort_req->load()) {
                fail = "Загрузка прервана";
                break;
            }
            const std::string dst = model_dir + "/" + item.name;
            const std::string tmp = dst + ".tmp";
            const uint64_t existing = file_size_or_zero(dst);
            if (existing >= (item.approx_bytes * 9) / 10 && existing > 0) {
                done_bytes += existing;
                continue;
            }
            ::unlink(tmp.c_str());
            FILE* f = ::fopen(tmp.c_str(), "wb");
            if (!f) {
                fail = std::string("Не удалось создать файл ") + item.name;
                break;
            }
            bool write_err = false;
            uint64_t file_written = 0;
            HttpClientRequest req;
            req.method = "GET";
            req.url = std::string(kBaseUrl) + item.name;
            req.timeout_ms = 300000;
            req.max_redirects = 5;
            req.max_body_bytes = 320ULL * 1024ULL * 1024ULL;
            req.verify_tls = true;
            req.abort_req = abort_req;
            req.on_body_chunk = [&](const char* data, size_t len) -> bool {
                if (::fwrite(data, 1, len, f) != len) {
                    write_err = true;
                    return false;
                }
                file_written += len;
                const uint64_t total_now = done_bytes + file_written;
                const int pct = static_cast<int>(std::min<uint64_t>(99, (total_now * 100ULL) / kTotalApprox));
                std::lock_guard<std::mutex> lk(mu_);
                if (pct != download_pct_) {
                    download_pct_ = pct;
                    download_text_ = std::string("Скачивание ") + item.name + " · " +
                                     std::to_string(total_now / (1024 * 1024)) + " / " +
                                     std::to_string(kTotalApprox / (1024 * 1024)) + " МБ";
                }
                return true;
            };
            HttpClientResponse r = http_perform(req);
            ::fflush(f);
            ::fsync(::fileno(f));
            ::fclose(f);
            if (!r.ok || r.status_code != 200 || write_err || file_written == 0) {
                ::unlink(tmp.c_str());
                fail = !r.error.empty() ? r.error
                     : write_err ? "Ошибка записи на диск"
                     : ("HTTP " + std::to_string(r.status_code) + " (" + item.name + ")");
                break;
            }
            if (::rename(tmp.c_str(), dst.c_str()) != 0) {
                ::unlink(tmp.c_str());
                fail = std::string("Не удалось сохранить ") + item.name;
                break;
            }
            done_bytes += file_written;
        }

        if (fail.empty() && !model_files_available(model_dir)) {
            fail = "Загруженные файлы модели неполные";
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (fail.empty()) {
                download_pct_ = 100;
                download_text_ = "Модель GigaAM v4 готова";
                download_error_.clear();
                LOGI("GigaAmAsr", "Downloaded GigaAM v4 model (%llu bytes)", static_cast<unsigned long long>(done_bytes));
            } else {
                download_error_ = fail;
                download_text_.clear();
                LOGW("GigaAmAsr", "Download failed: %s", fail.c_str());
            }
        }
        downloading_.store(false);
    }).detach();
    return true;
}

bool GigaAmAsr::recognize(const std::vector<int16_t>& pcm, std::string& text, std::string& error,
                          const std::atomic<bool>* abort) {
    text.clear();
    if (pcm.empty() || pcm.size() > kMaxTotalSamples) {
        error = "Недопустимая длина аудио для GigaAM v4";
        return false;
    }
    if (!is_loaded()) {
        if (!initialize(error)) return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (!impl_ || !impl_->session) {
        error = "Модель GigaAM v4 не загружена";
        return false;
    }
    const OrtApi* ort = impl_->ort;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> audio(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i) {
        audio[i] = static_cast<float>(pcm[i]) / 32768.0f;
    }

    std::string combined;
    static const char* kInNames[2] = {"audio_signal", "length"};
    static const char* kOutNames[1] = {"logits"};

    for (size_t off = 0; off < audio.size(); off += kMaxChunkSamples) {
        if (abort && abort->load()) {
            error = "Отменено";
            return false;
        }
        const size_t chunk_len = std::min(kMaxChunkSamples, audio.size() - off);
        int T = 0;
        std::vector<float> feat = extract_features_htk_mel64(audio.data() + off, chunk_len, T);
        if (T <= 0 || feat.empty()) continue;

        int64_t sig_dims[3] = {1, kNumMels, T};
        int64_t len_val = T;
        int64_t len_dims[1] = {1};
        OrtValue* in_vals[2] = {nullptr, nullptr};
        OrtStatus* st = ort->CreateTensorWithDataAsOrtValue(
            impl_->mem, feat.data(), feat.size() * sizeof(float), sig_dims, 3,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[0]);
        if (st) {
            error = ort->GetErrorMessage(st);
            ort->ReleaseStatus(st);
            ++errors_;
            last_error_ = error;
            return false;
        }
        st = ort->CreateTensorWithDataAsOrtValue(
            impl_->mem, &len_val, sizeof(len_val), len_dims, 1,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &in_vals[1]);
        if (st) {
            error = ort->GetErrorMessage(st);
            ort->ReleaseStatus(st);
            ort->ReleaseValue(in_vals[0]);
            ++errors_;
            last_error_ = error;
            return false;
        }
        OrtValue* out_val = nullptr;
        st = ort->Run(impl_->session, nullptr, kInNames, in_vals, 2, kOutNames, 1, &out_val);
        ort->ReleaseValue(in_vals[0]);
        ort->ReleaseValue(in_vals[1]);
        if (st || !out_val) {
            error = st ? ort->GetErrorMessage(st) : "Пустой вывод GigaAM v4";
            if (st) ort->ReleaseStatus(st);
            ++errors_;
            last_error_ = error;
            return false;
        }

        OrtTensorTypeAndShapeInfo* osi = nullptr;
        st = ort->GetTensorTypeAndShape(out_val, &osi);
        if (st || !osi) {
            error = st ? ort->GetErrorMessage(st) : "Ошибка формы вывода GigaAM v4";
            if (st) ort->ReleaseStatus(st);
            ort->ReleaseValue(out_val);
            ++errors_;
            last_error_ = error;
            return false;
        }
        int64_t od[2] = {0, 0};
        st = ort->GetDimensions(osi, od, 2);
        ort->ReleaseTensorTypeAndShapeInfo(osi);
        float* ptr = nullptr;
        if (!st) st = ort->GetTensorMutableData(out_val, reinterpret_cast<void**>(&ptr));
        if (st || !ptr) {
            error = st ? ort->GetErrorMessage(st) : "Ошибка чтения логитов GigaAM v4";
            if (st) ort->ReleaseStatus(st);
            ort->ReleaseValue(out_val);
            ++errors_;
            last_error_ = error;
            return false;
        }
        const std::string part = decode_rnnt_logits(ptr, od[0], od[1], impl_->vocab);
        ort->ReleaseValue(out_val);
        if (!part.empty()) {
            if (!combined.empty()) combined.push_back(' ');
            combined += part;
        }
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const double audio_sec = static_cast<double>(pcm.size()) / kSampleRate;
    last_ms_ = elapsed_ms;
    last_rtf_ = audio_sec > 0.01 ? (elapsed_ms / 1000.0) / audio_sec : 0.0;
    ++calls_;
    last_error_.clear();
    text = std::move(combined);
    error.clear();
    LOGI("GigaAmAsr", "Transcribed %.2fs audio in %.0f ms (RTF=%.2f): %s",
         audio_sec, elapsed_ms, last_rtf_, text.c_str());
    return true;
}

GigaAmAsrStatus GigaAmAsr::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    GigaAmAsrStatus st;
    st.available = model_files_available();
    st.loaded = loaded_.load(std::memory_order_acquire);
    st.downloading = downloading_.load();
    st.download_pct = download_pct_;
    st.download_text = download_text_;
    st.download_error = download_error_;
    st.load_ms = load_ms_;
    st.last_ms = last_ms_;
    st.last_rtf = last_rtf_;
    st.calls = calls_;
    st.errors = errors_;
    st.model_bytes = model_bytes_;
    st.last_error = last_error_;
    return st;
}

}  // namespace openstation
