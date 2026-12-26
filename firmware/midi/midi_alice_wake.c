/*
 * midi_alice_wake.c — armhf (glibc) helper for OpenStation on Yandex Station Midi.
 *
 * The OpenStation daemon is a static aarch64-musl binary and cannot dlopen the
 * 32-bit stock Yandex libraries. This helper is a dynamically linked armhf
 * executable (runs on the same kernel via 32-bit compat) that loads the stock
 * /system/vendor/quasar/libs/libyandex_evil.so with dlopen and runs the exact
 * stock wake chain:
 *
 *   VQE preset "cucumber" (4 mics + 4 reference, 3072 frames @ 96 kHz -> 512 @ 16 kHz)
 *   spotter_multi_conf_create("Yandex cucumber", 1)
 *   spotter_conf_read("/system/vendor/quasar/spotter_models/activation/alisa")
 *   spotter_multi_conf_attach_spotter_conf + spotter_create_from_multi_conf(16000, 3, {0,3,4})
 *   feed = int16 interleaved VQE outputs (ProcessedMic 1/0, ProcessedMic 1/3, Mixed 2/0)
 *   events via spotter_get_next_event; EVENT_CONFIRMATION_2ND_STAGE (NPU) / 1ST_STAGE = wake.
 *
 * Protocol with openstationd:
 *   stdin : raw S16_LE interleaved 8 channels x 3072 frames (4 mics, 4 ref) = 49152 B/chunk
 *   stdout: line protocol, flushed per line:
 *             READY chunk=3072 in=96000 out=16000
 *             WAKE alisa event=5 name=...
 *             ERR <message>
 *   stderr: human diagnostics (daemon redirects to /data/openstation/midi_alice_wake.log)
 *
 * Build (host, cross to armhf glibc 2.36 matching the stock rootfs):
 *   zig cc -target arm-linux-gnueabihf.2.36 -O2 -s -o midi_alice_wake midi_alice_wake.c -lm
 *
 * The C API signatures below mirror cheshire's interoperability notes for
 * firmware 0.369.1.46/.50 (yandex_evil.h); no vendor headers or code are used.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct YandexVqeC_Error YandexVqeC_Error;
typedef struct YandexVqeC_Config YandexVqeC_Config;
typedef struct YandexVqeC YandexVqeC;
typedef struct spotter_error spotter_error;
typedef struct spotter_conf spotter_conf;
typedef struct spotter_multi_conf spotter_multi_conf;
typedef struct spotter spotter;

typedef const char *(*t_vqe_err_msg)(const YandexVqeC_Error *);
typedef void (*t_vqe_err_free)(YandexVqeC_Error *);
typedef YandexVqeC_Error *(*t_cfg_from_preset)(const char *, YandexVqeC_Config **);
typedef int (*t_cfg_int)(const YandexVqeC_Config *);
typedef void (*t_cfg_free)(YandexVqeC_Config *);
typedef YandexVqeC_Error *(*t_vqe_create)(const YandexVqeC_Config *, const char *, size_t,
                                          const void *, YandexVqeC **);
typedef void (*t_vqe_free)(YandexVqeC *);
typedef YandexVqeC_Error *(*t_vqe_process)(YandexVqeC *, const float *, size_t, const float *, size_t);
typedef YandexVqeC_Error *(*t_vqe_out_data)(YandexVqeC *, int, int, const float **, size_t *);

typedef const char *(*t_sp_msg)(const spotter_error *);
typedef void (*t_sp_err_free)(spotter_error *);
typedef spotter_conf *(*t_sp_conf_read)(const char *, spotter_error **);
typedef spotter_multi_conf *(*t_mc_create)(const char *, int, spotter_error **);
typedef int (*t_mc_attach)(spotter_multi_conf *, spotter_conf *, spotter_error **);
typedef spotter *(*t_sp_create)(spotter_multi_conf *, unsigned, int, const int *, int, int,
                                spotter_error **);
typedef void (*t_sp_destroy)(spotter *, spotter_error **);
typedef int (*t_sp_submit)(spotter *, const short *, int, spotter_error **);
typedef int (*t_sp_next_event)(spotter *, spotter_error **);
typedef const char *(*t_ev_name)(int);

struct api {
    void *h;
    t_vqe_err_msg vqe_err_msg;
    t_vqe_err_free vqe_err_free;
    t_cfg_from_preset cfg_from_preset;
    t_cfg_int cfg_chunk;
    t_cfg_int cfg_in_rate;
    t_cfg_int cfg_out_rate;
    t_cfg_int cfg_mics;
    t_cfg_int cfg_spk;
    t_cfg_free cfg_free;
    t_vqe_create vqe_create;
    t_vqe_free vqe_free;
    t_vqe_process vqe_process;
    t_vqe_out_data vqe_out_data;
    t_sp_msg sp_msg;
    t_sp_err_free sp_err_free;
    t_sp_conf_read sp_conf_read;
    t_mc_create mc_create;
    t_mc_attach mc_attach;
    t_sp_create sp_create;
    t_sp_destroy sp_destroy;
    t_sp_submit sp_submit;
    t_sp_next_event sp_next_event;
    t_ev_name ev_name;
};

static const char *kDefaultLibsDir = "/system/vendor/quasar/libs";
static const char *kDefaultVqeModels = "/system/vendor/quasar/vqe_models";
static const char *kDefaultAlisaModel = "/system/vendor/quasar/spotter_models/activation/alisa";
static const char *kDefaultMultiPreset = "Yandex cucumber";

static int is_dir(const char *path) {
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static const char *pick_first_dir(const char *env_val, const char *const *cands, size_t n,
                                  const char *fallback) {
    if (env_val && *env_val && is_dir(env_val)) return env_val;
    for (size_t i = 0; i < n; ++i) {
        if (is_dir(cands[i])) return cands[i];
    }
    return (env_val && *env_val) ? env_val : fallback;
}

static void sanitize_single_line(char *s) {
    if (!s) return;
    for (; *s; ++s) {
        if (*s == '\r' || *s == '\n') *s = ' ';
    }
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void say_out_err(const char *msg) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", msg ? msg : "unknown");
    sanitize_single_line(buf);
    fprintf(stderr, "[midi_alice_wake] ERROR: %s\n", buf);
    fflush(stderr);
    printf("ERR %s\n", buf);
    fflush(stdout);
}

static const char *vqe_error_text(struct api *a, YandexVqeC_Error *e) {
    if (!e) return "";
    const char *m = a->vqe_err_msg ? a->vqe_err_msg(e) : "unknown VQE error";
    return m ? m : "unknown VQE error";
}

static const char *sp_error_text(struct api *a, spotter_error *e) {
    if (!e) return "";
    const char *m = a->sp_msg ? a->sp_msg(e) : "unknown spotter error";
    return m ? m : "unknown spotter error";
}

static int resolve_api(struct api *a, const char *libs_dir) {
    static const char *const kPreloads[] = {
        "libnnsdk.so",
        "libtflite.so",
        "libtensorflowlite_c.so",
        "libopenblas.so",
        "libblas.so",
    };
    char path[512];
    char tf[600];
    /* libyandex_evil.so may carry DT_NEEDED companion libs without RUNPATH: preload them globally. */
    for (size_t i = 0; i < sizeof(kPreloads) / sizeof(kPreloads[0]); ++i) {
        snprintf(tf, sizeof(tf), "%s/%s", libs_dir, kPreloads[i]);
        if (access(tf, R_OK) == 0) {
            void *th = dlopen(tf, RTLD_NOW | RTLD_GLOBAL);
            if (!th) {
                fprintf(stderr, "[midi_alice_wake] preload %s failed: %s\n", kPreloads[i], dlerror());
            }
        }
    }
    snprintf(path, sizeof(path), "%s/libyandex_evil.so", libs_dir);
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char *de = dlerror();
        fprintf(stderr, "[midi_alice_wake] dlopen(%s) failed: %s\n", path, de ? de : "?");
        snprintf(tf, sizeof(tf), "dlopen %s failed (%s)", path, de ? de : "?");
        say_out_err(tf);
        return -1;
    }
    a->h = h;
#define SYM(field, name)                                                           \
    do {                                                                           \
        void *p = dlsym(h, name);                                                  \
        if (!p) {                                                                  \
            fprintf(stderr, "[midi_alice_wake] missing symbol %s\n", name);        \
            snprintf(tf, sizeof(tf), "missing symbol %s", name);                   \
            say_out_err(tf);                                                       \
            return -1;                                                             \
        }                                                                          \
        memcpy(&a->field, &p, sizeof(a->field));                                   \
    } while (0)
    SYM(vqe_err_msg, "YandexVqeC_Error_GetMessage");
    SYM(vqe_err_free, "YandexVqeC_Error_Free");
    SYM(cfg_from_preset, "YandexVqeC_Config_CreateFromPreset");
    SYM(cfg_chunk, "YandexVqeC_Config_GetInputChunkSize");
    SYM(cfg_in_rate, "YandexVqeC_Config_GetInputSamplingRate");
    SYM(cfg_out_rate, "YandexVqeC_Config_GetOutputSamplingRate");
    SYM(cfg_mics, "YandexVqeC_Config_GetMicsCount");
    SYM(cfg_spk, "YandexVqeC_Config_GetSpeakersCount");
    SYM(cfg_free, "YandexVqeC_Config_Free");
    SYM(vqe_create, "YandexVqeC_Create");
    SYM(vqe_free, "YandexVqeC_Free");
    SYM(vqe_process, "YandexVqeC_Process");
    SYM(vqe_out_data, "YandexVqeC_GetOutputChannelData");
    SYM(sp_msg, "spotter_error_get_message");
    a->sp_err_free = (t_sp_err_free)dlsym(h, "spotter_error_free");
    SYM(sp_conf_read, "spotter_conf_read");
    SYM(mc_create, "spotter_multi_conf_create");
    SYM(mc_attach, "spotter_multi_conf_attach_spotter_conf");
    SYM(sp_create, "spotter_create_from_multi_conf");
    a->sp_destroy = (t_sp_destroy)dlsym(h, "spotter_destroy");
    SYM(sp_submit, "spotter_submit_raw_data");
    SYM(sp_next_event, "spotter_get_next_event");
    a->ev_name = (t_ev_name)dlsym(h, "event_id_to_str");
#undef SYM
    return 0;
}

/* High-pass (10 Hz one-pole EMA subtraction) per channel, matching cheshire's prepareInput. */
struct dc_state {
    float y;
};

static float dc_block(struct dc_state *s, float x, float alpha) {
    s->y += alpha * (x - s->y);
    return x - s->y;
}

static int16_t f2s(float v) {
    long r = lrintf(v * 32768.0f);
    if (r > 32767) r = 32767;
    if (r < -32768) r = -32768;
    return (int16_t)r;
}

static int read_full(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return (int)got; /* EOF */
        got += (size_t)n;
    }
    return (int)got;
}

#define CHUNK_FRAMES 3072
#define CAP_CHANNELS 8
#define MICS_N 4
#define SPK_N 4
#define OUT_RATE 16000
#define OUTPUT_SAMPLES 512
#define SKIP_CHUNKS 16 /* ~512 ms: first PDM transient after opening the capture stream */

int main(int argc, char **argv) {
    int check_only = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            printf("midi_alice_wake (OpenStation Midi armhf VQE+spotter)\n");
            return 0;
        }
        if (strcmp(argv[i], "--check") == 0) {
            check_only = 1;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);

    static const char *const kLibsCands[] = {
        "/system/vendor/quasar/libs",
        "/vendor/quasar/libs",
    };
    static const char *const kVqeCands[] = {
        "/system/vendor/quasar/vqe_models",
        "/data/quasar/vqe_models",
        "/system/vendor/quasar/models/vqe",
    };
    static const char *const kAlisaCands[] = {
        "/system/vendor/quasar/spotter_models/activation/alisa",
        "/data/quasar/data/spotter_model/activation/alisa",
        "/data/quasar/data/spotter_model/alisa",
        "/system/vendor/quasar/spotter_models/alisa",
        "/data/quasar/data/spotter_model",
    };
    const char *libs_dir = pick_first_dir(
        getenv("OPENSTATION_YEVIL_DIR"), kLibsCands, sizeof(kLibsCands) / sizeof(kLibsCands[0]), kDefaultLibsDir);
    const char *vqe_models = pick_first_dir(
        getenv("OPENSTATION_VQE_MODELS"), kVqeCands, sizeof(kVqeCands) / sizeof(kVqeCands[0]), kDefaultVqeModels);
    const char *alisa_model = pick_first_dir(
        getenv("OPENSTATION_ALISA_MODEL"), kAlisaCands, sizeof(kAlisaCands) / sizeof(kAlisaCands[0]), kDefaultAlisaModel);
    const char *multi_preset = getenv("OPENSTATION_SPOTTER_PRESET");
    if (!multi_preset || !*multi_preset) multi_preset = kDefaultMultiPreset;

    fprintf(stderr, "[midi_alice_wake] libs=%s vqe_models=%s alisa_model=%s preset='%s'\n",
            libs_dir, vqe_models, alisa_model, multi_preset);
    if (!is_dir(libs_dir)) {
        fprintf(stderr, "[midi_alice_wake] warning: libs dir %s not found\n", libs_dir);
    }

    struct api a;
    memset(&a, 0, sizeof(a));
    if (resolve_api(&a, libs_dir) != 0) return 3;

    char msg[512];
    YandexVqeC_Config *cfg = NULL;
    YandexVqeC_Error *ve = a.cfg_from_preset("cucumber", &cfg);
    if (ve || !cfg) {
        snprintf(msg, sizeof(msg), "VQE preset cucumber failed: %s", vqe_error_text(&a, ve));
        say_out_err(msg);
        return 4;
    }
    const int chunk = a.cfg_chunk(cfg);
    const int in_rate = a.cfg_in_rate(cfg);
    const int out_rate = a.cfg_out_rate(cfg);
    const int mics_n = a.cfg_mics(cfg);
    const int spk_n = a.cfg_spk(cfg);
    fprintf(stderr, "[midi_alice_wake] VQE cucumber: chunk=%d in=%d out=%d mics=%d spk=%d\n",
            chunk, in_rate, out_rate, mics_n, spk_n);
    if (chunk != CHUNK_FRAMES || in_rate != 96000 || out_rate != OUT_RATE || mics_n != MICS_N ||
        spk_n != SPK_N) {
        snprintf(msg, sizeof(msg), "unexpected VQE cucumber geometry chunk=%d in=%d out=%d mics=%d spk=%d",
                 chunk, in_rate, out_rate, mics_n, spk_n);
        say_out_err(msg);
        return 4;
    }

    YandexVqeC *vqe = NULL;
    ve = a.vqe_create(cfg, vqe_models, 0, NULL, &vqe);
    if (ve || !vqe) {
        snprintf(msg, sizeof(msg), "VQE create failed: %s", vqe_error_text(&a, ve));
        say_out_err(msg);
        return 5;
    }

    spotter_error *serr = NULL;
    spotter_conf *conf = a.sp_conf_read(alisa_model, &serr);
    if (serr || !conf) {
        snprintf(msg, sizeof(msg), "spotter_conf_read(%s) failed: %s", alisa_model, sp_error_text(&a, serr));
        say_out_err(msg);
        return 6;
    }
    spotter_multi_conf *mc = a.mc_create(multi_preset, 1, &serr);
    if (serr || !mc) {
        snprintf(msg, sizeof(msg), "multi_conf_create(%s) failed: %s", multi_preset, sp_error_text(&a, serr));
        say_out_err(msg);
        return 7;
    }
    int attach_rc = a.mc_attach(mc, conf, &serr);
    if (serr) {
        snprintf(msg, sizeof(msg), "multi_conf attach failed (rc=%d): %s", attach_rc, sp_error_text(&a, serr));
        say_out_err(msg);
        return 8;
    }
    /* After attach the multi_conf owns conf (do not free it separately). */
    const int channels[3] = {0, 3, 4}; /* VQE outputs: ProcessedMic 1/0, 1/3, Mixed 2/0 */
    spotter *sp = a.sp_create(mc, OUT_RATE, 3, channels, 1, 0, &serr);
    if (serr || !sp) {
        snprintf(msg, sizeof(msg), "spotter_create_from_multi_conf failed: %s", sp_error_text(&a, serr));
        say_out_err(msg);
        return 9;
    }
    fprintf(stderr, "[midi_alice_wake] spotter ready (alisa, channels {0,3,4}, preset '%s', model '%s')\n",
            multi_preset, alisa_model);
    printf("READY chunk=%d in=%d out=%d model=%s\n", chunk, in_rate, out_rate, alisa_model);
    fflush(stdout);
    if (check_only) return 0;

    static int16_t raw[CHUNK_FRAMES * CAP_CHANNELS];
    static float mics[MICS_N * CHUNK_FRAMES];
    static float spk[SPK_N * CHUNK_FRAMES];
    static int16_t feed[OUTPUT_SAMPLES * 3];
    struct dc_state dc_mics[MICS_N];
    struct dc_state dc_spk[SPK_N];
    memset(dc_mics, 0, sizeof(dc_mics));
    memset(dc_spk, 0, sizeof(dc_spk));
    const float dc_alpha = (float)(2.0 * 3.141592653589793 * 10.0 / 96000.0);

    unsigned long long chunk_no = 0;
    unsigned long long wakes = 0;
    unsigned long long vqe_errs = 0;
    unsigned long long submit_full = 0;
    unsigned long long submit_errs = 0;
    double vqe_ms_sum = 0.0;
    double vqe_ms_max = 0.0;
    double stat_t0 = now_ms();
    double last_wake_ms = -1e9;

    for (;;) {
        int got = read_full(STDIN_FILENO, raw, sizeof(raw));
        if (got <= 0) break;
        if (got != (int)sizeof(raw)) {
            fprintf(stderr, "[midi_alice_wake] short read %d/%zu, exiting\n", got, sizeof(raw));
            break;
        }
        ++chunk_no;

        for (int k = 0; k < CHUNK_FRAMES; ++k) {
            const int16_t *row = raw + k * CAP_CHANNELS;
            float *m = mics + k * MICS_N;
            float *s = spk + k * SPK_N;
            for (int c = 0; c < MICS_N; ++c) {
                m[c] = dc_block(&dc_mics[c], (float)row[c] * (1.0f / 32768.0f), dc_alpha);
            }
            for (int c = 0; c < SPK_N; ++c) {
                s[c] = dc_block(&dc_spk[c], (float)row[4 + c] * (1.0f / 32768.0f), dc_alpha);
            }
        }

        double t0 = now_ms();
        ve = a.vqe_process(vqe, mics, (size_t)(MICS_N * CHUNK_FRAMES), spk, (size_t)(SPK_N * CHUNK_FRAMES));
        double vqe_ms = now_ms() - t0;
        if (ve) {
            ++vqe_errs;
            if (vqe_errs <= 5) {
                fprintf(stderr, "[midi_alice_wake] VQE Process error #%llu: %s\n", vqe_errs,
                        vqe_error_text(&a, ve));
            }
            if (a.vqe_err_free) a.vqe_err_free(ve);
            if (vqe_errs > 50) {
                say_out_err("too many VQE Process errors");
                return 10;
            }
            continue;
        }
        vqe_ms_sum += vqe_ms;
        if (vqe_ms > vqe_ms_max) vqe_ms_max = vqe_ms;

        if (chunk_no <= SKIP_CHUNKS) continue; /* capture transient */

        const float *d0 = NULL, *d3 = NULL, *dm = NULL;
        size_t n0 = 0, n3 = 0, nm = 0;
        YandexVqeC_Error *e0 = a.vqe_out_data(vqe, 1, 0, &d0, &n0);
        if (e0 || !d0) {
            if (e0 && a.vqe_err_free) a.vqe_err_free(e0);
            continue;
        }
        YandexVqeC_Error *e3 = a.vqe_out_data(vqe, 1, 3, &d3, &n3);
        if (e3 || !d3) {
            if (e3 && a.vqe_err_free) a.vqe_err_free(e3);
            continue;
        }
        YandexVqeC_Error *em = a.vqe_out_data(vqe, 2, 0, &dm, &nm);
        if (em || !dm) {
            if (em && a.vqe_err_free) a.vqe_err_free(em);
            continue;
        }
        size_t n = n0;
        if (n3 < n) n = n3;
        if (nm < n) n = nm;
        if (n == 0 || n > OUTPUT_SAMPLES) {
            if (n > OUTPUT_SAMPLES) {
                fprintf(stderr, "[midi_alice_wake] unexpected VQE output length %zu, clamped to %d\n",
                        n, OUTPUT_SAMPLES);
                n = OUTPUT_SAMPLES;
            } else {
                continue;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            feed[i * 3 + 0] = f2s(d0[i]);
            feed[i * 3 + 1] = f2s(d3[i]);
            feed[i * 3 + 2] = f2s(dm[i]);
        }
        serr = NULL;
        int rc = a.sp_submit(sp, feed, (int)(n * 3 * sizeof(int16_t)), &serr);
        if (serr) {
            ++submit_errs;
            if (submit_errs <= 5) {
                fprintf(stderr, "[midi_alice_wake] submit error #%llu: %s\n", submit_errs,
                        sp_error_text(&a, serr));
            }
            if (a.sp_err_free) a.sp_err_free(serr);
        } else if (rc == 0) {
            ++submit_full;
        }

        for (;;) {
            serr = NULL;
            int ev = a.sp_next_event(sp, &serr);
            if (serr) {
                fprintf(stderr, "[midi_alice_wake] next_event error: %s\n", sp_error_text(&a, serr));
                if (a.sp_err_free) a.sp_err_free(serr);
                break;
            }
            if (ev == 0) break;
            const char *nm_ev = (a.ev_name && ev > 0) ? a.ev_name(ev) : "?";
            if (ev == 5 || ev == 2) {
                const double t_ev = now_ms();
                if (t_ev - last_wake_ms >= 750.0) {
                    last_wake_ms = t_ev;
                    ++wakes;
                    printf("WAKE alisa event=%d name=%s\n", ev, nm_ev ? nm_ev : "?");
                    fflush(stdout);
                }
            }
            fprintf(stderr, "[midi_alice_wake] event %d (%s) at chunk %llu\n", ev,
                    nm_ev ? nm_ev : "?", chunk_no);
        }

        double stat_now = now_ms();
        if (stat_now - stat_t0 >= 300000.0) {
            unsigned long long processed = chunk_no > SKIP_CHUNKS ? chunk_no - SKIP_CHUNKS : 0;
            fprintf(stderr,
                    "[midi_alice_wake] stat chunks=%llu wakes=%llu vqe_avg=%.2fms vqe_max=%.2fms "
                    "submit_full=%llu submit_err=%llu vqe_err=%llu\n",
                    chunk_no, wakes, processed ? (vqe_ms_sum / (double)(chunk_no - vqe_errs)) : 0.0,
                    vqe_ms_max, submit_full, submit_errs, vqe_errs);
            stat_t0 = stat_now;
        }
    }
    fprintf(stderr, "[midi_alice_wake] stdin closed after %llu chunks, %llu wakes\n", chunk_no, wakes);
    return 0;
}
